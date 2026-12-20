// SPDX-License-Identifier: GPL-3.0-only
// P2 CEM transport and RXD timing capture. The JSON P2 search worker uses
// these primitives only after live identity and timing preflight.
#include <cstdio>
#include <cstring>
#include <cctype>
#include <cstdarg>
#include <algorithm>
#include <array>
#include <atomic>
#include "driver/gpio.h"
#include "driver/twai.h"
#include "driver/rmt_rx.h"
#include "esp_private/rmt.h" // Verify the actual RX clock for each platform.
#include "esp_err.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "protocol.hpp"
#include "p2_search.h"
#include "p2_bench.hpp"
#include "P1DualMetricPolicy.h"
#include "P2CaptureRecovery.h"
#include "P2ExitPolicy.h"
#include "P2Pacing.h"
#include "CemFingerprintPolicy.h"
#include "CemObdFingerprintPolicy.h"

namespace p2_bench {

bool emit_text = true;
struct EmitScope {
    bool previous;
    explicit EmitScope(bool requested) : previous(emit_text) { emit_text = requested; }
    ~EmitScope() { emit_text = previous; }
};
int p2_log_printf(const char *format, ...) {
    if (!emit_text) return 0;
    va_list args;
    va_start(args, format);
    const int n = vprintf(format, args);
    va_end(args);
    return n;
}
int p2_log_puts(const char *line) { return emit_text ? ::puts(line) : 0; }
#define printf p2_log_printf
#define puts p2_log_puts

void log_unexpected_unlock_status(const char *context,
                                  const TrialExchange &trial) {
    // Use the raw serial diagnostic stream even when a bounded calibration
    // suppresses routine per-trial output. The status and all reply bytes
    // remain available before the caller returns its existing fault code.
    std::fprintf(stdout,
        "# P2 AUTH CAN context=%s kind=unexpected_status id=0x%08lx "
        "ext=%u dlc=%u status=0x%02x data="
        "%02x %02x %02x %02x %02x %02x %02x %02x\n",
        context, static_cast<unsigned long>(trial.reply.id),
        trial.reply.extended ? 1u : 0u,
        static_cast<unsigned>(trial.reply.length),
        static_cast<unsigned>(trial.reply_status),
        static_cast<unsigned>(trial.reply.data[0]),
        static_cast<unsigned>(trial.reply.data[1]),
        static_cast<unsigned>(trial.reply.data[2]),
        static_cast<unsigned>(trial.reply.data[3]),
        static_cast<unsigned>(trial.reply.data[4]),
        static_cast<unsigned>(trial.reply.data[5]),
        static_cast<unsigned>(trial.reply.data[6]),
        static_cast<unsigned>(trial.reply.data[7]));
    std::fflush(stdout);
}

constexpr gpio_num_t kCanTx = GPIO_NUM_4;
constexpr gpio_num_t kCanRx = GPIO_NUM_5;
// ESP32-S3 GPIO matrix permits the same input to feed TWAI and RMT. GPIO6
// with an extra RXD wire is a compile-time fallback for a live driver conflict.
constexpr gpio_num_t kRmtRx = static_cast<gpio_num_t>(P2_RMT_RX_GPIO);
constexpr uint32_t kP2RmtHz = 10'000'000;
constexpr uint32_t kP1RmtHz = 80'000'000;
constexpr uint32_t kP2RmtIdleNs = 2'000'000;
// ESP32-S3 RMT duration field is 15 bits: 390 us is below 32767/80 MHz.
constexpr uint32_t kP1RmtIdleNs = 390'000;
uint32_t actual_rmt_hz = 0;
uint32_t tick_ns(uint32_t ticks) {
    if (!actual_rmt_hz) return 0;
    return static_cast<uint32_t>((static_cast<uint64_t>(ticks) *
                                  1'000'000'000ULL + actual_rmt_hz / 2) /
                                 actual_rmt_hz);
}
constexpr size_t kRmtSymbols = 512;

bool can_ready = false;
bool can_no_ack = false;
bool identified = false;
bool prog_mode = false;
uint32_t identified_part = 0;
char identified_serial_candidate[13]{};
char identified_fingerprint[16]{};
bool identified_repeat_confirmed = false;
bool last_identify_exit_tx_fault = false;
bool last_identify_transport_release_fault = false;
ConnectionMode selected_connection_mode = ConnectionMode::Bench;
CatchProgressCallback catch_progress_callback = nullptr;
std::atomic<bool> catch_active{false};
std::atomic<bool> catch_cancel_requested{false};
bool rmt_ready = false;
rmt_channel_handle_t rx_channel = nullptr;
QueueHandle_t rx_done_queue = nullptr;
alignas(4) rmt_symbol_word_t symbols[kRmtSymbols];
struct StampedRmtEvent {
    rmt_rx_done_event_data_t event{};
    int64_t done_us = 0;
};

bool rmt_done(rmt_channel_handle_t, const rmt_rx_done_event_data_t *event, void *user) {
    BaseType_t wake = pdFALSE;
    auto *queue = static_cast<QueueHandle_t>(user);
    const StampedRmtEvent stamped{*event, esp_timer_get_time()};
    xQueueSendFromISR(queue, &stamped, &wake);
    return wake == pdTRUE;
}

bool release_transport();

bool ensure_can(bool no_ack = false) {
    // A failed RMT delete must be retried before a new CAN session can reuse
    // the channel or its ISR queue.
    if (rmt_ready && !can_ready && !release_transport()) return false;
    if (can_ready && can_no_ack == no_ack) return true;
    if (can_ready && !release_transport()) return false;
    twai_general_config_t general = TWAI_GENERAL_CONFIG_DEFAULT(
            kCanTx, kCanRx, no_ack ? TWAI_MODE_NO_ACK : TWAI_MODE_NORMAL);
    general.rx_queue_len = 32;
    twai_timing_config_t timing = TWAI_TIMING_CONFIG_500KBITS();
    twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    esp_err_t err = twai_driver_install(&general, &timing, &filter);
    if (err != ESP_OK) {
        printf("# P2 ERROR twai_install=%s\n", esp_err_to_name(err));
        return false;
    }
    err = twai_start();
    if (err != ESP_OK) {
        printf("# P2 ERROR twai_start=%s\n", esp_err_to_name(err));
        twai_driver_uninstall();
        return false;
    }
    can_ready = true;
    can_no_ack = no_ack;
    return true;
}

bool ensure_rmt(uint32_t requested_hz) {
    if (requested_hz != kP1RmtHz && requested_hz != kP2RmtHz)
        return false;
    if (rmt_ready && actual_rmt_hz == requested_hz) return true;
    if (!can_ready) return false;
    // A platform switch may retain the TWAI session. Recreate only the RX
    // channel, so P2 keeps its 2 ms/10 MHz capture and P1 gets 390 us/80 MHz.
    if (rmt_ready) {
        if (rmt_disable(rx_channel) != ESP_OK ||
            rmt_del_channel(rx_channel) != ESP_OK) return false;
        rx_channel = nullptr;
        rmt_ready = false;
        actual_rmt_hz = 0;
        vQueueDelete(rx_done_queue);
        rx_done_queue = nullptr;
    }
    rx_done_queue = xQueueCreate(1, sizeof(StampedRmtEvent));
    if (!rx_done_queue) return false;
    rmt_rx_channel_config_t config{};
    config.gpio_num = kRmtRx;
    config.clk_src = RMT_CLK_SRC_DEFAULT;
    config.resolution_hz = requested_hz;
    config.mem_block_symbols = kRmtSymbols;
    config.flags.with_dma = true;
    esp_err_t err = rmt_new_rx_channel(&config, &rx_channel);
    if (err == ESP_OK) {
        uint32_t resolved_hz = 0;
        err = rmt_get_channel_resolution(rx_channel, &resolved_hz);
        if (err == ESP_OK && resolved_hz != requested_hz)
            err = ESP_ERR_INVALID_STATE;
        if (err == ESP_OK) actual_rmt_hz = resolved_hz;
    }
    if (err == ESP_OK) {
        rmt_rx_event_callbacks_t cbs{};
        cbs.on_recv_done = rmt_done;
        err = rmt_rx_register_event_callbacks(rx_channel, &cbs, rx_done_queue);
    }
    if (err == ESP_OK) err = rmt_enable(rx_channel);
    if (err != ESP_OK) {
        printf("# P2 ERROR rmt_init=%s\n", esp_err_to_name(err));
        if (rx_channel) rmt_del_channel(rx_channel);
        rx_channel = nullptr;
        actual_rmt_hz = 0;
        vQueueDelete(rx_done_queue);
        rx_done_queue = nullptr;
        return false;
    }
    rmt_ready = true;
    return true;
}

// Cancel the pending timing capture and re-arm the existing channel. Do not
// delete a DMA-backed RMT channel or its ISR queue while the search is live.
// TWAI and the identified CEM session remain intact.
bool reset_rmt() {
    if (!rx_channel || !rx_done_queue || !rmt_ready) return false;
    const esp_err_t disabled = rmt_disable(rx_channel);
    if (disabled != ESP_OK) {
        printf("# P2 ERROR rmt_reset_disable=%s\n", esp_err_to_name(disabled));
        return false;
    }
    xQueueReset(rx_done_queue);
    const esp_err_t enabled = rmt_enable(rx_channel);
    if (enabled != ESP_OK) {
        printf("# P2 ERROR rmt_reset_enable=%s\n", esp_err_to_name(enabled));
        return false;
    }
    return true;
}

bool tx(const uint8_t data[8], bool single_shot = false) {
    twai_message_t msg{};
    msg.identifier = p2::kTxId;
    msg.extd = 1;
    msg.ss = single_shot ? 1 : 0;
    msg.data_length_code = 8;
    memcpy(msg.data, data, 8);
    esp_err_t err = twai_transmit(&msg, pdMS_TO_TICKS(50));
    if (err != ESP_OK) printf("# P2 ERROR can_tx=%s\n", esp_err_to_name(err));
    return err == ESP_OK;
}

p2::Frame to_frame(const twai_message_t &msg) {
    p2::Frame out{};
    out.id = msg.identifier;
    out.extended = msg.extd != 0;
    out.length = msg.data_length_code;
    memcpy(out.data, msg.data, 8);
    return out;
}

bool is_cem_bootloader_frame(const twai_message_t &msg) {
    if (!msg.extd || msg.rtr || msg.data_length_code != 8) return false;
    if (msg.identifier == p2::kRxId)
        return msg.data[0] == 0x50 &&
               (msg.data[1] == 0x8E || msg.data[1] == 0xB9);
    if (msg.identifier == p2::kTxId)
        return (msg.data[0] == 0xFF &&
                (msg.data[1] == 0x86 || msg.data[1] == 0xC8)) ||
               (msg.data[0] == 0x50 &&
                (msg.data[1] == 0x88 || msg.data[1] == 0xBE));
    return false;
}

void drain_rx() {
    twai_message_t msg{};
    for (int i = 0; i < 32 && twai_receive(&msg, 0) == ESP_OK; ++i) {}
}

bool wait_part(uint32_t *part, uint32_t timeout_ms) {
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    twai_message_t msg{};
    do {
        if (twai_receive(&msg, pdMS_TO_TICKS(10)) == ESP_OK &&
            p2::parse_part_reply(to_frame(msg), part)) return true;
    } while (xTaskGetTickCount() < deadline);
    return false;
}

// This probe runs before the first P2 programming frame, including recovery
// after a lost session. A P3 VIN reply is sufficient to veto the P2 burst;
// ordinary background traffic alone is not evidence of a P3 CEM.
bool p3_vin_reply_present() {
    twai_message_t msg{};
    const int64_t passive_until = esp_timer_get_time() + 150000;
    while (esp_timer_get_time() < passive_until) {
        // Background standard-ID traffic alone cannot identify a P3 CEM.
        twai_receive(&msg, pdMS_TO_TICKS(10));
    }
    twai_message_t request{};
    request.identifier = 0x726;
    request.data_length_code = 8;
    request.ss = 1;
    const uint8_t vin_request[8] = {3, 0x22, 0xF1, 0x90, 0, 0, 0, 0};
    memcpy(request.data, vin_request, sizeof(vin_request));
    if (twai_transmit(&request, pdMS_TO_TICKS(50)) != ESP_OK) return false;
    const int64_t until = esp_timer_get_time() + 150000;
    while (esp_timer_get_time() < until) {
        if (twai_receive(&msg, pdMS_TO_TICKS(10)) == ESP_OK &&
            !msg.extd && !msg.rtr && msg.identifier == 0x72E &&
            msg.data_length_code == 8) return true;
    }
    return false;
}

bool obd2_bus_quiet() {
    if (selected_connection_mode != ConnectionMode::Obd2) return true;
    const int64_t until = esp_timer_get_time() + 250000;
    twai_message_t msg{};
    while (esp_timer_get_time() < until) {
        if (twai_receive(&msg, pdMS_TO_TICKS(10)) != ESP_OK) continue;
        if (is_cem_bootloader_frame(msg)) continue;
        return false;
    }
    return true;
}

struct ExitTransmitResult {
    bool attempted = false;
    uint8_t queued = 0;
    uint8_t errors = 0;
    bool bus_healthy = false;
};

ExitTransmitResult leave_programming_mode_checked() {
    ExitTransmitResult result{};
    if (!can_ready || !prog_mode) return result;
    result.attempted = true;
    twai_status_info_t state{};
    if (twai_get_status_info(&state) != ESP_OK ||
        state.state != TWAI_STATE_RUNNING) {
        prog_mode = false;
        return result;
    }
    // An earlier authorization/Identify frame must not be mistaken for the
    // exit frame. Wait for the old TX queue to drain, then clear stale alerts.
    for (unsigned wait = 0; wait < 10 && state.msgs_to_tx; ++wait) {
        vTaskDelay(1);
        if (twai_get_status_info(&state) != ESP_OK ||
            state.state != TWAI_STATE_RUNNING) {
            prog_mode = false;
            return result;
        }
    }
    if (state.msgs_to_tx) {
        // An unACKed old frame could stay in the controller indefinitely.
        // Clear the waiting queue, but never claim the pending frame exited.
        if (twai_clear_transmit_queue() != ESP_OK) {
            prog_mode = false;
            return result;
        }
        for (unsigned wait = 0; wait < 10 && state.msgs_to_tx; ++wait) {
            vTaskDelay(1);
            if (twai_get_status_info(&state) != ESP_OK ||
                state.state != TWAI_STATE_RUNNING) {
                prog_mode = false;
                return result;
            }
        }
        if (state.msgs_to_tx) {
            printf("# P2 EXIT pending_tx_before_ffc8=%lu\n",
                   static_cast<unsigned long>(state.msgs_to_tx));
            prog_mode = false;
            return result;
        }
    }
    constexpr uint32_t ExitAlerts = TWAI_ALERT_TX_SUCCESS |
                                    TWAI_ALERT_TX_FAILED |
                                    TWAI_ALERT_BUS_OFF;
    uint32_t stale = 0;
    if (twai_reconfigure_alerts(ExitAlerts, &stale) != ESP_OK) {
        prog_mode = false;
        return result;
    }
    const uint8_t reset[8] = {0xFF, 0xC8, 0, 0, 0, 0, 0, 0};
    for (unsigned i = 0; i < p2_exit::MaxAttempts; ++i) {
        // TX_SUCCESS must belong to this FF C8. The queue is idle and old
        // alerts are drained before each single-shot transmit.
        for (unsigned n = 0; n < 4 &&
             twai_read_alerts(&stale, 0) == ESP_OK; ++n) {}
        if (twai_get_status_info(&state) != ESP_OK ||
            state.state != TWAI_STATE_RUNNING || state.msgs_to_tx) break;
        const bool queued = tx(reset, true);
        if (queued) ++result.queued;
        uint32_t alerts = 0;
        if (queued) {
            const int64_t deadline = esp_timer_get_time() + 100000;
            while (esp_timer_get_time() < deadline) {
                uint32_t raised = 0;
                const esp_err_t read = twai_read_alerts(
                    &raised, pdMS_TO_TICKS(10) + 1);
                if (read == ESP_OK) {
                    alerts |= raised;
                    if (alerts & ExitAlerts) break;
                } else if (read != ESP_ERR_TIMEOUT) break;
            }
        }
        twai_status_info_t after{};
        const bool status_ok = twai_get_status_info(&after) == ESP_OK;
        const p2_exit::Observation observed{
            queued,
            (alerts & TWAI_ALERT_TX_SUCCESS) != 0,
            (alerts & TWAI_ALERT_TX_FAILED) != 0,
            (alerts & TWAI_ALERT_BUS_OFF) != 0,
            status_ok && after.state == TWAI_STATE_RUNNING,
            status_ok && after.msgs_to_tx == 0};
        const p2_exit::Decision decision = p2_exit::decide(observed, i);
        if (decision != p2_exit::Decision::Delivered) ++result.errors;
        if (decision == p2_exit::Decision::Delivered) {
            result.bus_healthy = true; // This FF C8 received a CAN TX ACK.
            break;
        }
        if (decision == p2_exit::Decision::Fault) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    printf("# P2 EXIT ff_c8_acked=%u queued=%u unconfirmed=%u\n",
           result.bus_healthy ? 1u : 0u,
           static_cast<unsigned>(result.queued),
           static_cast<unsigned>(result.errors));
    prog_mode = false;
    return result;
}

bool enter_programming_mode() {
    const uint8_t enter[8] = {0xFF, 0x86, 0, 0, 0, 0, 0, 0};
    drain_rx();
    for (unsigned i = 0; i < 1000; ++i) {
        if (!tx(enter)) return false;
        prog_mode = true;
        // IDF default FreeRTOS tick is 10 ms; pdMS_TO_TICKS(5) would be zero.
        esp_rom_delay_us(5000);
        if ((i % 10) == 9) vTaskDelay(1); // Feed idle tasks during the 5-second burst.
    }
    drain_rx();
    return true;
}

void clear_identity() {
    identified = false;
    identified_part = 0;
    identified_serial_candidate[0] = 0;
    identified_fingerprint[0] = 0;
    identified_repeat_confirmed = false;
}

bool release_transport() {
    bool released_without_error = true;
    if (rmt_ready) {
        const esp_err_t disabled = rmt_disable(rx_channel);
        const esp_err_t deleted = rmt_del_channel(rx_channel);
        if (disabled != ESP_OK || deleted != ESP_OK) {
            printf("# P2 ERROR rmt_release disable=%s delete=%s\n",
                   esp_err_to_name(disabled), esp_err_to_name(deleted));
            released_without_error = false;
        }
        if (deleted == ESP_OK) {
            rx_channel = nullptr;
            rmt_ready = false;
            actual_rmt_hz = 0;
        }
    }
    // Do not free the callback queue if the DMA channel could still use it.
    if (rx_done_queue && !rmt_ready) {
        vQueueDelete(rx_done_queue);
        rx_done_queue = nullptr;
    }
    if (can_ready) {
        // BUS_OFF may not be stoppable; uninstall still releases the driver.
        const esp_err_t stopped = twai_stop();
        if (stopped != ESP_OK) {
            printf("# P2 ERROR twai_stop=%s\n", esp_err_to_name(stopped));
            released_without_error = false;
        }
        if (twai_driver_uninstall() != ESP_OK) return false;
        can_ready = false;
    }
    can_no_ack = false;
    prog_mode = false; // A stopped transport cannot prove CEM programming state.
    return released_without_error && !rmt_ready && !can_ready;
}

// A failed Identify must never leave a bootloader or timing transport owned by
// this platform. Preserve the diagnostic that caused Identify to fail unless
// the local TWAI/RMT teardown itself failed.
IdentifyResult failed_identify(IdentifyResult failure) {
    clear_identity();
    const bool exit_required = prog_mode;
    const ExitTransmitResult exit = leave_programming_mode_checked();
    const bool exit_fault = (exit_required && !exit.attempted) ||
        (exit.attempted &&
         (!exit.queued || !exit.bus_healthy));
    if (exit_fault) {
        printf("# P2 IDENTIFY cleanup_exit_fault queued=%u errors=%u healthy=%u\n",
               static_cast<unsigned>(exit.queued),
               static_cast<unsigned>(exit.errors),
               exit.bus_healthy ? 1u : 0u);
    }
    const bool released = release_transport();
    const bool release_fault = !released || can_ready || rmt_ready ||
        prog_mode || rx_channel || rx_done_queue;
    last_identify_exit_tx_fault = exit_fault;
    last_identify_transport_release_fault = release_fault;
    failure.cleanup_exit_tx_fault = exit_fault;
    failure.cleanup_transport_release_fault = release_fault;
    failure.code = identify_failure_after_cleanup(failure.code,
                                                  release_fault);
    if (exit_fault || release_fault)
        printf("# P2 IDENTIFY cleanup exit_tx_fault=%u transport_release_fault=%u\n",
               exit_fault ? 1u : 0u, release_fault ? 1u : 0u);
    return failure;
}

struct PartProbe {
    bool sent = false;
    bool transmit_failed = false;
    bool replied = false;
    uint32_t part = 0;
};

PartProbe probe_part(unsigned attempts) {
    const uint8_t request[8] = {p2::kCemId, 0x88, 0, 0, 0, 0, 0, 0};
    PartProbe probe;
    for (unsigned i = 0; i < attempts && !probe.replied; ++i) {
        drain_rx();
        if (!tx(request)) {
            probe.transmit_failed = true;
            return probe;
        }
        probe.sent = true;
        probe.replied = wait_part(&probe.part, 300);
    }
    return probe;
}

struct FingerprintProbe {
    cem_fingerprint::Assessment assessment{};
    bool changed_part = false;
    bool obd_probe = false;
    cem_obd_fingerprint::Evidence obd_evidence{};
};

// A vehicle bus can wake during either 300 ms identity reply window. Keep the
// optional 50 90 query separate from the bench probe: every received frame is
// inspected, and counter drift or a full RX queue is never treated as a clean
// unsupported-command timeout.
void log_obd_probe_frame(const char *phase, const twai_message_t &msg,
                         bool expected) {
    std::fprintf(stdout,
        "# P2 OBD ID1 frame phase=%s expected=%u id=0x%08lx ext=%u "
        "rtr=%u dlc=%u data=%02x %02x %02x %02x %02x %02x %02x %02x\n",
        phase, expected ? 1u : 0u,
        static_cast<unsigned long>(msg.identifier), msg.extd ? 1u : 0u,
        msg.rtr ? 1u : 0u, static_cast<unsigned>(msg.data_length_code),
        static_cast<unsigned>(msg.data[0]),
        static_cast<unsigned>(msg.data[1]),
        static_cast<unsigned>(msg.data[2]),
        static_cast<unsigned>(msg.data[3]),
        static_cast<unsigned>(msg.data[4]),
        static_cast<unsigned>(msg.data[5]),
        static_cast<unsigned>(msg.data[6]),
        static_cast<unsigned>(msg.data[7]));
    std::fflush(stdout);
}

void observe_obd_probe_status(const twai_status_info_t &before,
                              cem_obd_fingerprint::Evidence &evidence) {
    twai_status_info_t now{};
    if (twai_get_status_info(&now) != ESP_OK ||
        now.state != TWAI_STATE_RUNNING) {
        evidence.bus_fault = true;
        return;
    }
    if (now.bus_error_count != before.bus_error_count ||
        now.tx_failed_count != before.tx_failed_count ||
        now.rx_missed_count != before.rx_missed_count ||
        now.rx_overrun_count != before.rx_overrun_count ||
        now.arb_lost_count != before.arb_lost_count ||
        now.tx_error_counter != before.tx_error_counter ||
        now.rx_error_counter != before.rx_error_counter)
        evidence.error_counters_moved = true;
}

bool obd_probe_snapshot(twai_status_info_t &before,
                        cem_obd_fingerprint::Evidence &evidence) {
    if (!can_ready || twai_get_status_info(&before) != ESP_OK) {
        evidence.bus_fault = true;
        return false;
    }
    if (before.state != TWAI_STATE_RUNNING || before.msgs_to_tx)
        evidence.bus_fault = true;
    if (before.msgs_to_rx) {
        evidence.bus_fault = true;
        twai_message_t msg{};
        for (uint32_t i = 0; i < before.msgs_to_rx && i < 32; ++i) {
            if (twai_receive(&msg, 0) != ESP_OK) break;
            ++evidence.stray_frames;
            log_obd_probe_frame("preexisting", msg, false);
        }
    }
    return !evidence.bus_fault;
}

void inspect_obd_probe_tail(const char *phase,
                            cem_obd_fingerprint::Evidence &evidence) {
    twai_status_info_t after{};
    if (twai_get_status_info(&after) != ESP_OK) {
        evidence.bus_fault = true;
        return;
    }
    if (after.state != TWAI_STATE_RUNNING || after.msgs_to_tx)
        evidence.bus_fault = true;
    if (!after.msgs_to_rx) return;
    // A frame that arrived on the exact deadline is still traffic. Inspect
    // queued frames before failing, rather than silently draining them.
    evidence.bus_fault = true;
    twai_message_t msg{};
    for (uint32_t i = 0; i < after.msgs_to_rx && i < 32; ++i) {
        if (twai_receive(&msg, 0) != ESP_OK) break;
        ++evidence.stray_frames;
        log_obd_probe_frame(phase, msg, false);
    }
}

// Strict quiet is deliberately stronger than the ordinary OBD quiet check:
// after a 50 88 reply has settled, even another bootloader frame is stale
// evidence and must not disappear into a drain before the optional query.
bool obd_probe_quiet(const char *phase,
                     cem_obd_fingerprint::Evidence &evidence) {
    twai_status_info_t before{};
    if (!obd_probe_snapshot(before, evidence)) return false;
    const int64_t deadline = esp_timer_get_time() + 250000;
    twai_message_t msg{};
    while (esp_timer_get_time() < deadline) {
        const esp_err_t received = twai_receive(&msg, pdMS_TO_TICKS(10));
        if (received == ESP_OK) {
            ++evidence.stray_frames;
            log_obd_probe_frame(phase, msg, false);
            evidence.bus_fault = true;
            break;
        }
        if (received != ESP_ERR_TIMEOUT) {
            evidence.bus_fault = true;
            break;
        }
        observe_obd_probe_status(before, evidence);
        if (evidence.bus_fault || evidence.error_counters_moved) break;
    }
    observe_obd_probe_status(before, evidence);
    inspect_obd_probe_tail(phase, evidence);
    return !evidence.bus_fault && !evidence.error_counters_moved &&
           !evidence.stray_frames;
}

cem_serial_probe::Assessment probe_5090_obd2_once(
        const char *phase, cem_obd_fingerprint::Evidence &evidence) {
    if (!obd_probe_quiet(phase, evidence)) return {};
    twai_status_info_t before{};
    if (!obd_probe_snapshot(before, evidence)) return {};
    const uint8_t request[8] = {0x50, 0x90, 0, 0, 0, 0, 0, 0};
    if (!tx(request)) {
        evidence.tx_ok = false;
        return {};
    }
    p2::Frame raw{}, unsupported_raw{}, first_unexpected{};
    bool seen = false;
    bool unsupported_seen = false;
    uint8_t unexpected = 0;
    const int64_t deadline = esp_timer_get_time() + 300000;
    twai_message_t msg{};
    while (esp_timer_get_time() < deadline) {
        const esp_err_t received = twai_receive(&msg, pdMS_TO_TICKS(10));
        if (received == ESP_OK) {
            const p2::Frame frame = to_frame(msg);
            if (!msg.rtr && p2::is_raw_5096_reply(frame) &&
                !seen && !unsupported_seen) {
                raw = frame;
                seen = true;
                log_obd_probe_frame(phase, msg, true);
            } else if (!msg.rtr && msg.extd &&
                       msg.identifier == p2::kRxId &&
                       msg.data_length_code == 8 &&
                       msg.data[0] == 0x50 && msg.data[1] != 0x96 &&
                       !seen && !unsupported_seen) {
                // One explicit CEM 'unsupported' envelope can use a manual
                // module label after an independent same-part recheck.
                unsupported_raw = frame;
                unsupported_seen = true;
                log_obd_probe_frame(phase, msg, false);
            } else {
                if (unexpected < UINT8_MAX) ++unexpected;
                ++evidence.stray_frames;
                if (unexpected == 1) first_unexpected = frame;
                log_obd_probe_frame(phase, msg, false);
                evidence.bus_fault = true;
            }
        } else if (received != ESP_ERR_TIMEOUT) {
            evidence.bus_fault = true;
        }
        observe_obd_probe_status(before, evidence);
        if (evidence.bus_fault || evidence.error_counters_moved) break;
    }
    observe_obd_probe_status(before, evidence);
    inspect_obd_probe_tail(phase, evidence);
    if (!seen && unsupported_seen && !unexpected)
        return cem_serial_probe::parse(unsupported_raw);
    return cem_serial_probe::assess(seen, raw, unexpected,
                                    first_unexpected);
}

void recheck_part_obd2(uint32_t expected_part,
                       cem_obd_fingerprint::Evidence &evidence) {
    if (!obd_probe_quiet("part_precheck", evidence)) return;
    twai_status_info_t before{};
    if (!obd_probe_snapshot(before, evidence)) return;
    const uint8_t request[8] = {p2::kCemId, 0x88, 0, 0, 0, 0, 0, 0};
    if (!tx(request)) {
        evidence.tx_ok = false;
        return;
    }
    const int64_t deadline = esp_timer_get_time() + 300000;
    twai_message_t msg{};
    while (esp_timer_get_time() < deadline) {
        const esp_err_t received = twai_receive(&msg, pdMS_TO_TICKS(10));
        if (received == ESP_OK) {
            const p2::Frame frame = to_frame(msg);
            uint32_t part = 0;
            if (!evidence.part_replied && !msg.rtr &&
                p2::parse_part_reply(frame, &part)) {
                evidence.part_replied = true;
                evidence.same_part = part == expected_part;
                log_obd_probe_frame("part_recheck", msg, true);
            } else {
                ++evidence.stray_frames;
                log_obd_probe_frame("part_recheck", msg, false);
                evidence.bus_fault = true;
            }
        } else if (received != ESP_ERR_TIMEOUT) {
            evidence.bus_fault = true;
        }
        observe_obd_probe_status(before, evidence);
        if (evidence.bus_fault || evidence.error_counters_moved) break;
    }
    observe_obd_probe_status(before, evidence);
    inspect_obd_probe_tail("part_recheck_tail", evidence);
}

cem_serial_probe::Assessment probe_5090_once() {
    const uint8_t request[8] = {0x50, 0x90, 0, 0, 0, 0, 0, 0};
    p2::Frame raw{}, first_unexpected{};
    bool seen = false;
    uint8_t unexpected = 0;
    drain_rx();
    if (!tx(request)) return {};
    // The experimental bench command used this same 300 ms window. A
    // missing/unsupported reply only disables the optional fingerprint;
    // it never disqualifies a freshly identified nonzero part.
    const int64_t deadline = esp_timer_get_time() + 300000;
    twai_message_t msg{};
    while (esp_timer_get_time() < deadline) {
        if (twai_receive(&msg, pdMS_TO_TICKS(10)) != ESP_OK) continue;
        const p2::Frame frame = to_frame(msg);
        if (!msg.rtr && p2::is_raw_5096_reply(frame) && !seen) {
            raw = frame;
            seen = true;
            continue;
        }
        if (unexpected < UINT8_MAX) ++unexpected;
        if (unexpected == 1) first_unexpected = frame;
    }
    return cem_serial_probe::assess(seen, raw, unexpected,
                                    first_unexpected);
}

FingerprintProbe probe_fingerprint(uint32_t expected_part) {
    FingerprintProbe out{};
    if (!identified || !expected_part || !can_ready || !prog_mode) {
        if (selected_connection_mode == ConnectionMode::Obd2) {
            out.obd_probe = true;
            out.obd_evidence.bus_fault = true;
        }
        return out;
    }
    if (selected_connection_mode == ConnectionMode::Obd2) {
        out.obd_probe = true;
        auto &evidence = out.obd_evidence;
        evidence.first = probe_5090_obd2_once("first", evidence);
        if (evidence.bus_fault || evidence.error_counters_moved ||
            evidence.stray_frames || !evidence.tx_ok) return out;
        evidence.second = probe_5090_obd2_once("second", evidence);
        if (evidence.bus_fault || evidence.error_counters_moved ||
            evidence.stray_frames || !evidence.tx_ok) return out;
        recheck_part_obd2(expected_part, evidence);
        if (evidence.bus_fault || evidence.error_counters_moved ||
            evidence.stray_frames || !evidence.tx_ok) return out;
        // The same quiet period must hold after the query before the search
        // or a checkpoint decision can use the observed fingerprint.
        obd_probe_quiet("post_probe", evidence);
        if (cem_obd_fingerprint::decide(evidence) ==
            cem_obd_fingerprint::Decision::Accept)
            out.assessment = cem_fingerprint::assess(
                evidence.first, evidence.second, true);
        return out;
    }
    // Keep the proven isolated-bench observation unchanged.
    const auto first = probe_5090_once();
    if (!first.format_valid()) return out;
    const auto second = probe_5090_once();
    if (!second.format_valid()) {
        out.assessment = cem_fingerprint::assess(first, second, false);
        return out;
    }
    bool equal = true;
    for (unsigned i = 0; i < 12; ++i)
        equal = equal && first.digits[i] == second.digits[i];
    if (!equal) {
        out.assessment = cem_fingerprint::assess(first, second, false);
        return out;
    }
    const PartProbe part = probe_part(1);
    out.changed_part = part.replied && part.part != expected_part;
    out.assessment = cem_fingerprint::assess(first, second,
            part.replied && part.part == expected_part);
    return out;
}

IdentifyResult finish_identify(uint32_t part, const char *context,
                               const char *previous_fingerprint = nullptr) {
    identified = true;
    identified_part = part;
    const FingerprintProbe observed = probe_fingerprint(part);
    if (observed.obd_probe) {
        const auto &evidence = observed.obd_evidence;
        const auto reason = cem_obd_fingerprint::reason(evidence);
        printf("# P2 OBD ID1 result=%s first=%s second=%s part_replied=%u "
               "same_part=%u stray=%lu\n",
               cem_obd_fingerprint::reason_name(reason),
               cem_serial_probe::state_name(evidence.first.state),
               cem_serial_probe::state_name(evidence.second.state),
               evidence.part_replied ? 1u : 0u,
               evidence.same_part ? 1u : 0u,
               static_cast<unsigned long>(evidence.stray_frames));
        // A successful 50 88 recheck is mandatory even when 50 90 is cleanly
        // unsupported. Keep this runtime guard as well as the pure policy so
        // a future policy change cannot silently turn a lost CEM into a
        // manual-label Identify success.
        if (cem_obd_fingerprint::decide(evidence) ==
                cem_obd_fingerprint::Decision::Abort ||
            !evidence.part_replied || !evidence.same_part) {
            const IdentifyCode code =
                reason == cem_obd_fingerprint::Reason::TransmitFailed ?
                    IdentifyCode::CanTransmitFailed :
                evidence.bus_fault || evidence.error_counters_moved ||
                    evidence.stray_frames ?
                    IdentifyCode::Obd2BusNotQuiet :
                !evidence.part_replied ? IdentifyCode::NoValidReply :
                !evidence.same_part ? IdentifyCode::LivePartMismatch :
                reason == cem_obd_fingerprint::Reason::InconsistentToken ?
                    IdentifyCode::LiveFingerprintMismatch :
                    IdentifyCode::Obd2BusNotQuiet;
            return failed_identify({code, part});
        }
    }
    if (observed.changed_part)
        return failed_identify({IdentifyCode::LivePartMismatch, part});
    const auto &fingerprint = observed.assessment;
    if (previous_fingerprint && previous_fingerprint[0]) {
        if (!fingerprint.token[0])
            return failed_identify(
                    {IdentifyCode::LiveFingerprintUnavailable, part});
        if (std::strcmp(previous_fingerprint, fingerprint.token) != 0)
            return failed_identify(
                    {IdentifyCode::LiveFingerprintMismatch, part});
    }
    last_identify_exit_tx_fault = false;
    last_identify_transport_release_fault = false;
    std::memcpy(identified_serial_candidate, fingerprint.candidate,
                sizeof(identified_serial_candidate));
    std::memcpy(identified_fingerprint, fingerprint.token,
                sizeof(identified_fingerprint));
    identified_repeat_confirmed = fingerprint.repeated &&
                                  fingerprint.part_rechecked;
    IdentifyResult out{IdentifyCode::Ok, part};
    std::memcpy(out.serial_candidate, identified_serial_candidate,
                sizeof(out.serial_candidate));
    std::memcpy(out.identity_fingerprint, identified_fingerprint,
                sizeof(out.identity_fingerprint));
    out.identity_repeat_confirmed = identified_repeat_confirmed;
    printf("# P2 IDENTITY context=%s part=%lu candidate=%s repeat=%u\n",
           context, static_cast<unsigned long>(part),
           out.serial_candidate, out.identity_repeat_confirmed ? 1u : 0u);
    return out;
}

IdentifyResult identify_obd2_cold_boot() {
    // No-ACK TWAI mode keeps the bounded catch transmitting while the CEM
    // +30 fuse is out and no other ECU can acknowledge CAN frames. Switch
    // back to normal, acknowledged CAN before timing or authorization trials.
    if (!ensure_can(true)) return {IdentifyCode::CanInitFailed, 0};
    if (p3_vin_reply_present()) {
        return {IdentifyCode::P3ModuleDetected, 0};
    }
    const uint8_t enter[8] = {0xFF, 0x86, 0, 0, 0, 0, 0, 0};
    const uint8_t request[8] = {p2::kCemId, 0x88, 0, 0, 0, 0, 0, 0};
    drain_rx();
    if (!tx(enter, true)) return {IdentifyCode::CanTransmitFailed, 0};
    prog_mode = true;
    esp_rom_delay_us(5000);
    PartProbe probe = probe_part(1); // Immediate FF86 + 50 88 attempt.
    if (probe.transmit_failed) return {IdentifyCode::CanTransmitFailed, 0};
    if (!probe.replied || probe.part == 0) {
        struct CatchGuard {
            CatchGuard() {
                catch_cancel_requested.store(false);
                catch_active.store(true);
            }
            ~CatchGuard() {
                catch_active.store(false);
                catch_cancel_requested.store(false);
            }
        } guard;
        const int64_t deadline = esp_timer_get_time() + 30000000;
        int64_t next_request = 0;
        int64_t next_notice = 0;
        unsigned frames = 0;
        if (catch_progress_callback)
            catch_progress_callback("catching_bootloader", 30000, 0);
        while (esp_timer_get_time() < deadline) {
            if (catch_cancel_requested.load()) {
                if (catch_progress_callback)
                    catch_progress_callback("catch_cancelled", 0, 0);
                return {IdentifyCode::CatchCancelled, 0};
            }
            if (!tx(enter, true)) return {IdentifyCode::CanTransmitFailed, 0};
            prog_mode = true;
            ++frames;
            const int64_t now = esp_timer_get_time();
            if (now >= next_request) {
                if (!tx(request, true)) return {IdentifyCode::CanTransmitFailed, 0};
                next_request = now + 100000;
            }
            twai_message_t msg{};
            for (unsigned i = 0; i < 32 && twai_receive(&msg, 0) == ESP_OK;
                 ++i) {
                uint32_t part = 0;
                if (p2::parse_part_reply(to_frame(msg), &part) && part != 0) {
                    probe.replied = true;
                    probe.part = part;
                    break;
                }
            }
            if (probe.replied && probe.part != 0) break;
            if (catch_progress_callback && now >= next_notice) {
                const uint32_t remaining = static_cast<uint32_t>(
                        std::max<int64_t>(0, deadline - now) / 1000);
                catch_progress_callback("catching_bootloader", remaining, 0);
                next_notice = now + 1000000;
            }
            esp_rom_delay_us(5000);
            if ((frames & 15u) == 0u) vTaskDelay(1);
        }
        if (!probe.replied || probe.part == 0) {
            if (catch_progress_callback)
                catch_progress_callback("catch_timeout", 0, 0);
            return {IdentifyCode::NoValidReply, 0};
        }
    }
    if (catch_progress_callback)
        catch_progress_callback("catch_identified", 0, probe.part);
    // An identity seen in No-ACK mode is not sufficient to start a search.
    // Rebuild TWAI in normal mode and require the same electronic part reply.
    // The part alone does not uniquely identify a physical CEM.
    if (!release_transport())
        return {IdentifyCode::TransportReleaseFailed, 0};
    if (!ensure_can())
        return {IdentifyCode::CanInitFailed, 0};
    if (!tx(enter)) return {IdentifyCode::CanTransmitFailed, 0};
    prog_mode = true;
    const PartProbe confirmed = probe_part(3);
    if (!confirmed.replied || confirmed.part == 0)
        return {confirmed.transmit_failed ? IdentifyCode::CanTransmitFailed :
                IdentifyCode::NoValidReply, 0};
    if (confirmed.part != probe.part)
        return {IdentifyCode::LivePartMismatch, confirmed.part};
    if (!obd2_bus_quiet())
        return {IdentifyCode::Obd2BusNotQuiet, 0};
    return finish_identify(confirmed.part, "obd2_cold_boot");
}

IdentifyResult identify(bool verbose) {
    EmitScope log_scope(verbose);
    if (identified) {
        // A cached part number is never treated as a fresh module identity.
        return revalidate_identity(verbose);
    }
    if (can_ready) {
        twai_status_info_t state{};
        if (twai_get_status_info(&state) != ESP_OK ||
            state.state != TWAI_STATE_RUNNING) {
            if (!release_transport())
                return failed_identify(
                        {IdentifyCode::TransportReleaseFailed, 0});
        }
    }
    if (selected_connection_mode == ConnectionMode::Obd2) {
        const IdentifyResult result = identify_obd2_cold_boot();
        return result.code == IdentifyCode::Ok ? result :
               failed_identify(result);
    }
    if (!ensure_can())
        return failed_identify({IdentifyCode::CanInitFailed, 0});
    printf("# P2 IDENTIFY begin bench=hs_500k\n");
    if (p3_vin_reply_present()) {
        return failed_identify({IdentifyCode::P3ModuleDetected, 0});
    }
    if (!enter_programming_mode()) {
        printf("# P2 IDENTIFY failed reason=can_transmit\n");
        return failed_identify({IdentifyCode::CanTransmitFailed, 0});
    }
    PartProbe probe = probe_part(3);
    if (!probe.replied || probe.part == 0) {
        printf("# P2 IDENTIFY failed reason=%s part=%lu\n",
               probe.replied ? "invalid_zero_part" : "no_valid_reply",
               static_cast<unsigned long>(probe.part));
        return failed_identify({probe.transmit_failed ?
                IdentifyCode::CanTransmitFailed : IdentifyCode::NoValidReply,
                probe.part});
    }
    if (!obd2_bus_quiet()) {
        if (!enter_programming_mode()) {
            return failed_identify({IdentifyCode::CanTransmitFailed, 0});
        }
        probe = probe_part(3);
        if (!probe.replied || probe.part == 0 || !obd2_bus_quiet()) {
            return failed_identify({IdentifyCode::Obd2BusNotQuiet, 0});
        }
    }
    const IdentifyResult completed = finish_identify(probe.part, "bench");
    if (completed.code != IdentifyCode::Ok) return completed;
    printf("# P2 IDENTIFY ok part=%lu cem_type=%s profile=cem_p2_500k timing=unvalidated\n",
           static_cast<unsigned long>(probe.part),
           p2::p2_cem_type_name(probe.part));
    return completed;
}

IdentifyResult revalidate_identity(bool verbose) {
    EmitScope log_scope(verbose);
    if (!identified || identified_part == 0) {
        return failed_identify({IdentifyCode::NoValidReply, 0});
    }
    const uint32_t expected_part = identified_part;
    char previous_fingerprint[16]{};
    std::memcpy(previous_fingerprint, identified_fingerprint,
                sizeof(previous_fingerprint));
    printf("# P2 IDENTIFY live_recheck begin expected=%lu\n",
           static_cast<unsigned long>(expected_part));
    twai_status_info_t state{};
    const bool running = can_ready &&
        twai_get_status_info(&state) == ESP_OK && state.state == TWAI_STATE_RUNNING;
    if (running && prog_mode) {
        const PartProbe probe = probe_part(1);
        if (probe.replied) {
            if (probe.part == expected_part) {
                if (!obd2_bus_quiet()) {
                    return failed_identify({IdentifyCode::Obd2BusNotQuiet, 0});
                }
                printf("# P2 IDENTIFY live_recheck ok part=%lu\n",
                       static_cast<unsigned long>(probe.part));
                return finish_identify(probe.part, "live_recheck",
                                       previous_fingerprint);
            }
            printf("# P2 IDENTIFY live_recheck failed reason=part_changed part=%lu expected=%lu\n",
                   static_cast<unsigned long>(probe.part),
                   static_cast<unsigned long>(expected_part));
            return failed_identify({IdentifyCode::LivePartMismatch,
                                    probe.part});
        }
    }
    // No fresh response: old identity is invalid before any recovery traffic.
    // Rebuild TWAI so a power interruption/bus-off cannot leave a stale handle.
    clear_identity();
    if (selected_connection_mode == ConnectionMode::Obd2) {
        if (!release_transport())
            return failed_identify(
                    {IdentifyCode::TransportReleaseFailed, 0});
        const IdentifyResult recovered = identify(false);
        if (recovered.code != IdentifyCode::Ok) return recovered;
        if (recovered.part != expected_part) {
            return failed_identify({IdentifyCode::LivePartMismatch,
                                    recovered.part});
        }
        if (previous_fingerprint[0] &&
            !recovered.identity_fingerprint[0])
            return failed_identify(
                    {IdentifyCode::LiveFingerprintUnavailable,
                     recovered.part});
        if (previous_fingerprint[0] &&
            std::strcmp(previous_fingerprint,
                        recovered.identity_fingerprint) != 0)
            return failed_identify(
                    {IdentifyCode::LiveFingerprintMismatch,
                     recovered.part});
        return recovered;
    }
    if (!release_transport()) {
        printf("# P2 IDENTIFY live_recheck failed reason=can_release\n");
        return failed_identify({IdentifyCode::TransportReleaseFailed, 0});
    }
    if (!ensure_can()) {
        printf("# P2 IDENTIFY live_recheck failed reason=can_reset\n");
        return failed_identify({IdentifyCode::CanInitFailed, 0});
    }
    if (p3_vin_reply_present()) {
        return failed_identify({IdentifyCode::P3ModuleDetected, 0});
    }
    if (!enter_programming_mode()) {
        return failed_identify({IdentifyCode::CanTransmitFailed, 0});
    }
    const PartProbe retry = probe_part(3);
    if (!retry.replied || retry.part != expected_part) {
        return failed_identify({retry.transmit_failed ?
                IdentifyCode::CanTransmitFailed :
                retry.replied ? IdentifyCode::LivePartMismatch :
                IdentifyCode::NoValidReply, retry.part});
    }
    if (!obd2_bus_quiet()) {
        return failed_identify({IdentifyCode::Obd2BusNotQuiet, 0});
    }
    const IdentifyResult completed = finish_identify(retry.part,
            "recovered_live_recheck", previous_fingerprint);
    if (completed.code != IdentifyCode::Ok) return completed;
    printf("# P2 IDENTIFY live_recheck recovered part=%lu\n",
           static_cast<unsigned long>(retry.part));
    return completed;
}

static TrialExchange exchange_trial_once(const p2::Frame &request,
                                         uint32_t reply_timeout_ms,
                                         bool reset_on_timeout,
                                         uint32_t rmt_idle_ns,
                                         bool capture_timing,
                                         bool strict_frames) {
    TrialExchange out;
    if (!identified || identified_part == 0) {
        out.error = TrialError::IdentityRequired;
        return out;
    }
    if (!request.extended || request.id != p2::kTxId || request.length != 8 ||
        request.data[0] != p2::kCemId || request.data[1] != 0xBE) return out;
    twai_status_info_t state{};
    if (!can_ready || twai_get_status_info(&state) != ESP_OK ||
        state.state != TWAI_STATE_RUNNING) {
        clear_identity();
        out.error = TrialError::CanUnavailable;
        return out;
    }
    if (capture_timing && !ensure_rmt(
            rmt_idle_ns == kP1RmtIdleNs ? kP1RmtHz : kP2RmtHz)) {
        out.error = TrialError::CaptureUnavailable;
        out.capture_fault = CaptureFault::Init;
        return out;
    }
    twai_message_t queued{};
    for (unsigned i = 0; i < 32 && twai_receive(&queued, 0) == ESP_OK;
         ++i) {
        if ((selected_connection_mode == ConnectionMode::Obd2 || strict_frames) &&
            !is_cem_bootloader_frame(queued) &&
            out.unexpected_frames < UINT8_MAX) ++out.unexpected_frames;
    }
    if (capture_timing) {
        xQueueReset(rx_done_queue);
        rmt_receive_config_t capture{};
        capture.signal_range_min_ns = 250;
        capture.signal_range_max_ns = rmt_idle_ns;
        const esp_err_t err = rmt_receive(rx_channel, symbols,
                                          sizeof(symbols), &capture);
        if (err != ESP_OK) {
            printf("# P2 ERROR rmt_receive=%s\n", esp_err_to_name(err));
            out.error = TrialError::CaptureUnavailable;
            out.capture_fault = CaptureFault::Start;
            out.rmt_start_error = static_cast<int32_t>(err);
            return out;
        }
    }
    if (!tx(request.data, true)) {
        clear_identity();
        out.error = TrialError::CanUnavailable;
        if (capture_timing) {
            rmt_disable(rx_channel);
            rmt_enable(rx_channel);
        }
        return out;
    }
    out.tx_ok = true;
    // A valid response must be paired by CAN ID/header. Capturing a pulse is
    // not enough to call a trial successful.
    const int64_t reply_wait_start_us = esp_timer_get_time();
    const TickType_t deadline = xTaskGetTickCount() +
        pdMS_TO_TICKS(std::max<uint32_t>(reply_timeout_ms, 10));
    twai_message_t msg{};
    int64_t reply_observed_us = 0;
    do {
        if (twai_receive(&msg, pdMS_TO_TICKS(10)) == ESP_OK) {
            if (p2::parse_unlock_reply(to_frame(msg), &out.reply_status)) {
                out.paired_reply = true;
                out.reply = to_frame(msg);
                reply_observed_us = esp_timer_get_time();
                break;
            }
            if (strict_frames && msg.extd && !msg.rtr &&
                msg.identifier == p2::kRxId) {
                if (!out.nonstandard_reply_seen) {
                    out.first_nonstandard_reply = to_frame(msg);
                    out.nonstandard_reply_seen = true;
                }
                if (out.logged_nonstandard_replies <
                    TrialExchange::kLoggedNonstandardReplies)
                    out.nonstandard_replies[out.logged_nonstandard_replies++] =
                            to_frame(msg);
                if (out.nonstandard_reply_count < UINT8_MAX)
                    ++out.nonstandard_reply_count;
            }
            if ((selected_connection_mode == ConnectionMode::Obd2 || strict_frames) &&
                !is_cem_bootloader_frame(msg) &&
                out.unexpected_frames < UINT8_MAX) ++out.unexpected_frames;
        }
    } while (xTaskGetTickCount() < deadline);
    out.reply_wait_us = static_cast<uint32_t>(
            (reply_observed_us ? reply_observed_us : esp_timer_get_time()) -
            reply_wait_start_us);

    if (!capture_timing) {
        for (unsigned i = 0; i < 32 && twai_receive(&queued, 0) == ESP_OK;
             ++i) {
            if ((selected_connection_mode == ConnectionMode::Obd2 || strict_frames) &&
                !is_cem_bootloader_frame(queued) &&
                out.unexpected_frames < UINT8_MAX) ++out.unexpected_frames;
        }
        twai_status_info_t after{};
        const bool bus_clean = twai_get_status_info(&after) == ESP_OK &&
                after.state == TWAI_STATE_RUNNING &&
                after.bus_error_count == state.bus_error_count &&
                after.tx_failed_count == state.tx_failed_count &&
                after.rx_missed_count == state.rx_missed_count &&
                after.rx_overrun_count == state.rx_overrun_count &&
                after.arb_lost_count == state.arb_lost_count;
        if (!out.paired_reply) {
            clear_identity();
            out.error = TrialError::ReplyTimeout;
        } else if (!bus_clean) {
            out.error = TrialError::CanUnavailable;
        } else {
            out.error = out.unexpected_frames ?
                    TrialError::BusChatter : TrialError::None;
        }
        return out;
    }

    StampedRmtEvent stamped{};
    const int64_t rmt_wait_start_us = esp_timer_get_time();
    // A 10 ms wait is only one tick at 100 Hz and may expire almost
    // immediately when called just before the next tick boundary.
    const BaseType_t rmt_received =
        xQueueReceive(rx_done_queue, &stamped, pdMS_TO_TICKS(10) + 1);
    out.rmt_wait_us = static_cast<uint32_t>(
            esp_timer_get_time() - rmt_wait_start_us);
    if (rmt_received == pdTRUE) {
        const rmt_rx_done_event_data_t &event = stamped.event;
        out.rmt_done = true;
        if (reply_observed_us) {
            out.rmt_reply_delta_valid = true;
            out.rmt_done_minus_reply_us =
                    stamped.done_us - reply_observed_us;
        }
        out.capture_complete = event.num_symbols > 0 && event.num_symbols < kRmtSymbols;
        out.symbols = static_cast<uint16_t>(std::min(event.num_symbols, kRmtSymbols));
        if (!out.capture_complete) out.capture_fault = CaptureFault::Incomplete;
        // Each symbol contains two consecutive pulse levels. Keep the scan
        // bounded to the DMA buffer and discard any empty half symbols.
        static std::array<p2::Pulse, kRmtSymbols * 2> pulses{};
        size_t count = 0;
        const size_t capped = std::min(event.num_symbols, kRmtSymbols);
        for (size_t i = 0; i < capped; ++i) {
            const rmt_symbol_word_t &s = event.received_symbols[i];
            if (s.duration0) pulses[count++] = {s.level0 != 0, s.duration0};
            if (s.duration1) pulses[count++] = {s.level1 != 0, s.duration1};
        }
        out.pulse_count = static_cast<uint16_t>(count);
        p2::PulseGapPlacement placement{};
        out.gap_valid = out.capture_complete &&
            p2::longest_internal_recessive_gap_placement(
                    pulses.data(), count, &placement);
        if (out.capture_complete && !out.gap_valid)
            out.capture_fault = CaptureFault::InvalidGap;
        if (out.gap_valid) {
            out.gap_ticks = placement.ticks;
            out.rmt_resolution_hz = actual_rmt_hz;
            if (placement.index > 0 && !pulses[placement.index - 1].high)
                out.request_ack_low_ticks = pulses[placement.index - 1].ticks;
            if (placement.index + 1 < count &&
                !pulses[placement.index + 1].high)
                out.reply_sof_low_ticks = pulses[placement.index + 1].ticks;
            // RMT started before TWAI transmit. On the checked quiet bus the
            // first dominant pulse is the request SOF, and the dominant pulse
            // after the long recessive gap is the reply SOF. Keep this full
            // frame timestamp separate from the production ACK-to-SOF gap.
            p2::request_sof_to_reply_sof_ticks(
                    pulses.data(), count, placement,
                    &out.request_sof_to_reply_sof_ticks);
            out.gap_ns = tick_ns(placement.ticks);
            out.gap_us = out.gap_ns / 1000;
            out.gap_pulse_index = placement.index;
            out.dominant_before_gap = placement.dominant_before;
            out.dominant_after_gap = placement.dominant_after;
            out.capture_span_ns = tick_ns(placement.span_ticks);
            out.gap_start_ns = tick_ns(placement.start_ticks);
            out.gap_end_ns = tick_ns(placement.end_ticks);
            // Preserve short raw windows around both metrics for a bounded
            // host audit. These fields are diagnostic and do not affect the
            // P1 or P2 search timing decisions.
            const size_t gap_start = placement.index > 4 ?
                placement.index - 4 : 0;
            out.raw_gap_start = static_cast<uint16_t>(gap_start);
            out.raw_gap_count = static_cast<uint16_t>(std::min<size_t>(
                TrialExchange::kRawWindow, count - gap_start));
            for (unsigned i = 0; i < out.raw_gap_count; ++i)
                out.raw_gap[i] = pulses[gap_start + i];
            p1_dual_metric::LowToLow low_to_low{};
            if (p1_dual_metric::reply_max_low_to_low(
                    pulses.data(), count, placement.index, &low_to_low)) {
                out.reply_low_to_low_ns = tick_ns(low_to_low.ticks);
                out.reply_low_to_low_first = low_to_low.first_low_index;
                out.reply_low_to_low_next = low_to_low.next_low_index;
                out.reply_low_to_low_pairs = low_to_low.pairs;
                const size_t reply_start = low_to_low.first_low_index > 4 ?
                    low_to_low.first_low_index - 4 : 0;
                out.raw_reply_start = static_cast<uint16_t>(reply_start);
                out.raw_reply_count = static_cast<uint16_t>(std::min<size_t>(
                    TrialExchange::kRawWindow, count - reply_start));
                for (unsigned i = 0; i < out.raw_reply_count; ++i)
                    out.raw_reply[i] = pulses[reply_start + i];
            }
        }
    } else {
        out.capture_fault = CaptureFault::Timeout;
        // The search wrapper does a single full RMT recreation before its
        // retry. Keep the legacy soft reset for diagnostics without retry.
        if (reset_on_timeout) {
            rmt_disable(rx_channel);
            rmt_enable(rx_channel);
        }
    }
    for (unsigned i = 0; i < 32 && twai_receive(&queued, 0) == ESP_OK;
         ++i) {
        if ((selected_connection_mode == ConnectionMode::Obd2 || strict_frames) &&
            !is_cem_bootloader_frame(queued) &&
            out.unexpected_frames < UINT8_MAX) ++out.unexpected_frames;
    }
    twai_status_info_t after{};
    const bool bus_degraded = twai_get_status_info(&after) != ESP_OK ||
            after.state != TWAI_STATE_RUNNING ||
            after.bus_error_count != state.bus_error_count ||
            after.tx_failed_count != state.tx_failed_count ||
            after.rx_missed_count != state.rx_missed_count ||
            after.rx_overrun_count != state.rx_overrun_count ||
            after.arb_lost_count != state.arb_lost_count;
    if (out.unexpected_frames ||
        (bus_degraded &&
         (selected_connection_mode == ConnectionMode::Obd2 || strict_frames))) {
        out.error = TrialError::BusChatter;
    } else if (bus_degraded) {
        out.error = TrialError::CanUnavailable;
    } else if (!out.paired_reply) {
        clear_identity(); // Reply timeout invalidates CEM identity.
        out.error = TrialError::ReplyTimeout;
    } else if (!out.capture_complete || !out.gap_valid) {
        if (out.capture_fault == CaptureFault::None)
            out.capture_fault = !out.capture_complete ?
                    CaptureFault::Incomplete : CaptureFault::InvalidGap;
        out.error = TrialError::CaptureUnavailable;
    } else {
        out.error = TrialError::None;
    }
    return out;
}

TrialExchange exchange_trial(const p2::Frame &request, uint32_t reply_timeout_ms,
                             bool verbose, bool retry_capture_once,
                             uint32_t rmt_idle_ns, bool capture_timing,
                             bool strict_frames) {
    EmitScope log_scope(verbose);
    if (rmt_idle_ns != kP1RmtIdleNs &&
        rmt_idle_ns != kP2RmtIdleNs &&
        rmt_idle_ns != 1000000 && rmt_idle_ns != 750000 &&
        rmt_idle_ns != 500000) {
        TrialExchange invalid{};
        invalid.error = TrialError::InvalidRequest;
        return invalid;
    }
    auto one_trial = [&]() {
        return exchange_trial_once(request, reply_timeout_ms,
                                   !retry_capture_once, rmt_idle_ns,
                                   capture_timing, strict_frames);
    };
    if (!retry_capture_once || !capture_timing) return one_trial();
    return p2_capture::with_one_retry(one_trial, []() { return reset_rmt(); });
}

bool reset_capture() { return reset_rmt(); }

TimingSummary timing_diagnostic(bool verbose) {
    EmitScope log_scope(verbose);
    TimingSummary summary;
    if (!identified || identified_part == 0) {
        summary.error = TimingError::IdentifyFirst;
        printf("# P2 ERROR identify_p2_cem_first\n");
        return summary;
    }
    summary.preflight = revalidate_identity(false);
    summary.identified = summary.preflight.code == IdentifyCode::Ok;
    if (!summary.identified) {
        summary.error = TimingError::LiveIdentityLost;
        printf("# P2 TIMING blocked reason=live_identity_lost code=%u part=%lu\n",
               static_cast<unsigned>(summary.preflight.code),
               static_cast<unsigned long>(summary.preflight.part));
        return summary;
    }
    // Valid BCD format but intentionally arbitrary. A reply status of zero is
    // reported; this POC never stores or labels it a recovered PIN.
    const uint8_t trial_pin[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    constexpr unsigned trials = TimingSummary::kMaxSamples;
    std::array<uint32_t, trials> good_gaps{};
    unsigned good = 0, paired = 0, captures = 0, attempted = 0;
    for (unsigned i = 0; i < trials; ++i) {
        const p2::Frame request = p2::make_unlock_trial(trial_pin);
        const TrialExchange result = exchange_trial(request, 10, false, false,
                                                    kP2RmtIdleNs, true, true);
        ++attempted;
        summary.attempted = attempted;
        summary.samples[i] = {
            result.paired_reply, result.capture_complete, result.gap_valid,
            result.reply_status, result.symbols, result.gap_ns
        };
        const bool unexpected_status = unexpected_unlock_status(result);
        if (result.paired_reply) ++paired;
        if (result.capture_complete) ++captures;
        if (!unexpected_status && result.paired_reply &&
            result.capture_complete && result.gap_valid) {
            good_gaps[good++] = result.gap_ns;
        }
        printf("# P2 TIMING sample=%u paired=%u status=%02X rmt_done=%u symbols=%u "
               "gap_valid=%u gap_ns=%lu\n",
               i + 1, result.paired_reply ? 1 : 0, result.reply_status,
               result.capture_complete ? 1 : 0,
               static_cast<unsigned>(result.symbols),
               result.gap_valid ? 1 : 0,
               static_cast<unsigned long>(result.gap_ns));
        // Authorization is independent of the RMT measurement. A valid
        // positive CAN reply must survive even a failed timing capture.
        if (result.paired_reply && result.reply_status == 0) {
            summary.trial_accepted = true;
            for (unsigned byte = 0; byte < p2::kPinLength; ++byte)
                summary.accepted_wire_pin[byte] = request.data[2 + byte];
            puts("# P2 TIMING stopped reason=trial_accepted_verify_required");
            break;
        }
        if (unexpected_status) {
            log_unexpected_unlock_status("timing_preflight", result);
            summary.error = TimingError::CanUnavailable;
            puts("# P2 TIMING stopped reason=unexpected_unlock_status");
            break;
        }
        if (result.error == TrialError::CanUnavailable ||
            result.error == TrialError::ReplyTimeout ||
            result.error == TrialError::IdentityRequired) {
            summary.error = TimingError::CanUnavailable;
            summary.identified = false;
            puts("# P2 TIMING stopped reason=can_reply_lost");
            break;
        }
        if (result.error != TrialError::None) {
            summary.error = TimingError::CaptureUnavailable;
            puts("# P2 TIMING stopped reason=rmt_capture_invalid");
            break;
        }
        esp_rom_delay_us(p2_pacing::SafeSpacingUs);
        if (((i + 1u) & 7u) == 0u) vTaskDelay(1);
    }
    twai_status_info_t can_status{};
    if (twai_get_status_info(&can_status) == ESP_OK) {
        summary.tx_errors = can_status.tx_error_counter;
        summary.rx_errors = can_status.rx_error_counter;
        summary.bus_errors = can_status.bus_error_count;
        summary.rx_missed = can_status.rx_missed_count;
        summary.arbitration_lost = can_status.arb_lost_count;
        printf("# P2 CAN state=%u tx_err=%lu rx_err=%lu bus_err=%lu "
               "rx_missed=%lu arb_lost=%lu\n",
               static_cast<unsigned>(can_status.state),
               static_cast<unsigned long>(can_status.tx_error_counter),
               static_cast<unsigned long>(can_status.rx_error_counter),
               static_cast<unsigned long>(can_status.bus_error_count),
               static_cast<unsigned long>(can_status.rx_missed_count),
               static_cast<unsigned long>(can_status.arb_lost_count));
    }
    if (good) {
        std::sort(good_gaps.begin(), good_gaps.begin() + good);
        summary.min_ns = good_gaps[0];
        summary.median_ns = good_gaps[good / 2];
        summary.max_ns = good_gaps[good - 1];
        printf("# P2 TIMING summary attempted=%u paired=%u captured=%u valid=%u "
               "min_ns=%lu median_ns=%lu max_ns=%lu\n",
               attempted, paired, captures, good,
               static_cast<unsigned long>(good_gaps[0]),
               static_cast<unsigned long>(good_gaps[good / 2]),
               static_cast<unsigned long>(good_gaps[good - 1]));
    } else {
        printf("# P2 TIMING summary attempted=%u paired=%u captured=%u valid=0 "
               "reason=missing_paired_reply_or_complete_capture\n",
               attempted, paired, captures);
    }
    summary.paired = paired;
    summary.captured = captures;
    summary.valid = good;
    return summary;
}

SpeedSummary speed_diagnostic(bool verbose) {
    EmitScope log_scope(verbose);
    SpeedSummary out;
    if (!identified || identified_part == 0) {
        out.error = TimingError::IdentifyFirst;
        return out;
    }
    out.preflight = revalidate_identity(false);
    if (out.preflight.code != IdentifyCode::Ok) {
        out.error = TimingError::LiveIdentityLost;
        return out;
    }
    const uint8_t trial_pin[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    const p2::Frame request = p2::make_unlock_trial(trial_pin);
    auto run_cohort = [&](SpeedCohort &cohort, uint32_t spacing_us) {
        cohort.spacing_us = spacing_us;
        twai_status_info_t before{};
        if (twai_get_status_info(&before) != ESP_OK ||
            before.state != TWAI_STATE_RUNNING) {
            out.error = TimingError::CanUnavailable;
            return;
        }
        uint64_t gap_sum_ns = 0;
        for (unsigned i = 0; i < SpeedCohort::kTrials; ++i) {
            const TrialExchange trial = exchange_trial(request, 10, false,
                    false, kP2RmtIdleNs, true, true);
            const bool unexpected_status = unexpected_unlock_status(trial);
            ++cohort.attempted;
            if (trial.paired_reply) ++cohort.paired;
            if (trial.capture_complete) ++cohort.captured;
            if (!unexpected_status && trial.paired_reply &&
                trial.capture_complete &&
                trial.gap_valid && trial.gap_ns) {
                ++cohort.valid;
                gap_sum_ns += trial.gap_ns;
            }
            if (trial.paired_reply && trial.reply_status == 0) {
                out.trial_accepted = true;
                break;
            }
            if (unexpected_status) {
                log_unexpected_unlock_status("speed_diagnostic", trial);
                out.error = TimingError::CanUnavailable;
                break;
            }
            if (trial.error != TrialError::None) {
                out.error = trial.error == TrialError::CaptureUnavailable ?
                    TimingError::CaptureUnavailable : TimingError::CanUnavailable;
                break;
            }
            if (spacing_us >= p2_pacing::LegacySafeSpacingUs) {
                vTaskDelay(pdMS_TO_TICKS(spacing_us / 1000));
            } else {
                if (spacing_us) esp_rom_delay_us(spacing_us);
                if (((i + 1u) & 31u) == 0u) vTaskDelay(1);
            }
        }
        if (cohort.valid)
            cohort.mean_gap_ns = static_cast<uint32_t>(gap_sum_ns / cohort.valid);
        twai_status_info_t after{};
        if (twai_get_status_info(&after) != ESP_OK ||
            after.state != TWAI_STATE_RUNNING) {
            out.error = TimingError::CanUnavailable;
            return;
        }
        cohort.bus_errors = after.bus_error_count - before.bus_error_count;
        cohort.tx_errors = after.tx_error_counter - before.tx_error_counter;
        cohort.rx_errors = after.rx_error_counter - before.rx_error_counter;
        if (cohort.bus_errors || cohort.tx_errors || cohort.rx_errors)
            out.error = TimingError::CanUnavailable;
    };
    run_cohort(out.safe, p2_pacing::SafeSpacingUs);
    if (out.error == TimingError::None && !out.trial_accepted)
        run_cohort(out.fast, p2_pacing::FastSpacingUs);
    out.passed = out.error == TimingError::None && !out.trial_accepted &&
        out.safe.attempted == SpeedCohort::kTrials &&
        out.fast.attempted == SpeedCohort::kTrials &&
        out.safe.paired == SpeedCohort::kTrials &&
        out.fast.paired == SpeedCohort::kTrials &&
        out.safe.captured == SpeedCohort::kTrials &&
        out.fast.captured == SpeedCohort::kTrials &&
        out.safe.valid == SpeedCohort::kTrials &&
        out.fast.valid == SpeedCohort::kTrials;
    return out;
}

static p2::Frame varied_probe_request(unsigned index) {
    static constexpr unsigned strides[6] = {1, 3, 7, 9, 11, 13};
    static constexpr unsigned batches[6] = {0, 11, 17, 23, 31, 37};
    static constexpr unsigned starts[6] = {0, 11, 22, 33, 44, 55};
    const unsigned value = index % 100;
    const unsigned batch = index / 100;
    uint8_t pin[6] = {};
    for (unsigned position = 0; position < 6; ++position) {
        pin[position] = p2::toBcd(static_cast<uint8_t>(
                (value * strides[position] + batch * batches[position] +
                 starts[position]) % 100));
    }
    return p2::make_unlock_trial(pin);
}

static AutoPacingCohort auto_pacing_cohort(uint32_t spacing_us,
                                           uint32_t rmt_idle_ns,
                                           bool *trial_accepted,
                                           uint8_t accepted_wire_pin[6],
                                           bool capture_timing = true) {
    AutoPacingCohort out;
    out.spacing_us = spacing_us;
    out.rmt_idle_ns = rmt_idle_ns;
    twai_status_info_t before{};
    if (!can_ready || twai_get_status_info(&before) != ESP_OK ||
        before.state != TWAI_STATE_RUNNING) {
        out.error = TrialError::CanUnavailable;
        return out;
    }
    auto observe_can = [&](const twai_status_info_t &status) {
        if (status.state != TWAI_STATE_RUNNING ||
            status.bus_error_count < before.bus_error_count) {
            out.error = TrialError::CanUnavailable;
            return;
        }
        out.bus_errors = status.bus_error_count - before.bus_error_count;
        out.tx_failed = status.tx_failed_count - before.tx_failed_count;
        out.rx_missed = status.rx_missed_count - before.rx_missed_count;
        out.rx_overrun = status.rx_overrun_count - before.rx_overrun_count;
        out.arbitration_lost = status.arb_lost_count - before.arb_lost_count;
        out.tx_errors = std::max(out.tx_errors,
                static_cast<uint32_t>(status.tx_error_counter));
        out.rx_errors = std::max(out.rx_errors,
                static_cast<uint32_t>(status.rx_error_counter));
        if (out.bus_errors || out.tx_errors || out.rx_errors ||
            out.tx_failed || out.rx_missed || out.rx_overrun ||
            out.arbitration_lost)
            out.error = TrialError::CanUnavailable;
    };
    observe_can(before);
    std::array<uint32_t, AutoPacingCohort::kTrials> captured_gaps{};
    unsigned captured_gap_count = 0;
    const int64_t started_us = esp_timer_get_time();
    for (unsigned i = 0; i < AutoPacingCohort::kTrials &&
                         out.error == TrialError::None; ++i) {
        // The same 64 varied BCD requests are sent at each pace, so a clean
        // cohort covers the trial-frame patterns used by a real search.
        const p2::Frame request = varied_probe_request(i);
        const TrialExchange trial = exchange_trial_once(
                request, 50, true, rmt_idle_ns,
                capture_timing, true);
        const bool unexpected_status = unexpected_unlock_status(trial);
        const bool margin_ok = !capture_timing ||
                (trial.gap_ns > 0 && trial.gap_ns + 80000u < rmt_idle_ns);
        ++out.attempted;
        if (trial.paired_reply) ++out.paired;
        if (trial.capture_complete) ++out.captured;
        if (!unexpected_status && trial.paired_reply && (!capture_timing ||
            (trial.capture_complete && trial.gap_valid && margin_ok))) {
            ++out.valid;
            if (capture_timing && captured_gap_count < captured_gaps.size())
                captured_gaps[captured_gap_count++] = trial.gap_ns;
        }
        if (trial.paired_reply && trial.reply_status == 0) {
            *trial_accepted = true;
            for (unsigned byte = 0; byte < p2::kPinLength; ++byte)
                accepted_wire_pin[byte] = request.data[2 + byte];
            break;
        }
        if (unexpected_status) {
            log_unexpected_unlock_status("auto_pacing", trial);
            out.unexpected_status = true;
            out.error = TrialError::CanUnavailable;
            break;
        }
        if (trial.error != TrialError::None || !margin_ok) {
            out.error = trial.error == TrialError::None ?
                    TrialError::CaptureUnavailable : trial.error;
            out.capture_fault = !margin_ok && trial.capture_fault == CaptureFault::None ?
                    CaptureFault::InvalidGap : trial.capture_fault;
            break;
        }
        twai_status_info_t state{};
        if (twai_get_status_info(&state) != ESP_OK) {
            out.error = TrialError::CanUnavailable;
            break;
        }
        observe_can(state);
        if (out.error != TrialError::None) break;
        if (spacing_us >= p2_pacing::LegacySafeSpacingUs) {
            vTaskDelay(pdMS_TO_TICKS(spacing_us / 1000));
        } else {
            const uint32_t dither_us = capture_timing ? (esp_random() & 31u) : 0u;
            if (spacing_us + dither_us)
                esp_rom_delay_us(spacing_us + dither_us);
            if (((i + 1u) & 31u) == 0u) vTaskDelay(1);
        }
    }
    if (capture_timing && captured_gap_count >= 8u) {
        std::sort(captured_gaps.begin(),
                  captured_gaps.begin() + captured_gap_count);
        const uint32_t q25 = captured_gaps[captured_gap_count / 4u];
        const uint32_t q75 = captured_gaps[(captured_gap_count * 3u) / 4u];
        out.jitter_ns = std::max<uint32_t>(200u, q75 - q25);
    }
    twai_status_info_t after{};
    if (twai_get_status_info(&after) != ESP_OK)
        out.error = TrialError::CanUnavailable;
    else
        observe_can(after);
    out.elapsed_us = static_cast<uint64_t>(esp_timer_get_time() - started_us);
    if (out.elapsed_us)
        out.attempts_per_second = static_cast<uint32_t>(
                static_cast<uint64_t>(out.attempted) * 1000000u /
                out.elapsed_us);
    out.passed = !*trial_accepted && out.error == TrialError::None &&
        out.attempted == AutoPacingCohort::kTrials &&
        out.paired == out.attempted &&
        (!capture_timing || out.captured == out.attempted) &&
        out.valid == out.attempted;
    return out;
}

AutoPacingSummary auto_calibrate_pacing(uint32_t expected_part, bool verbose,
                                        AutoPacingLimit limit) {
    EmitScope log_scope(verbose);
    AutoPacingSummary out;
    if (expected_part == 0 || !identified || identified_part == 0) {
        out.error = TimingError::IdentifyFirst;
        return out;
    }
    out.preflight = revalidate_identity(false);
    if (out.preflight.code != IdentifyCode::Ok ||
        out.preflight.part != expected_part) {
        out.error = TimingError::LiveIdentityLost;
        return out;
    }
    const auto fail_safe = [&]() {
        out.ready = false;
        out.error = out.safe.error == TrialError::CaptureUnavailable ?
                TimingError::CaptureUnavailable : TimingError::CanUnavailable;
    };
    const auto restore_safe = [&]() {
        // A lost frame invalidates the old programming session. Reacquire
        // the same part and prove Safe transport again before searching.
        out.recovered_after_failure = true;
        out.ready = false;
        const StopResult stopped = stop_checked(false);
        if (!stopped.exited_and_released()) {
            out.preflight = {IdentifyCode::TransportReleaseFailed, 0};
            out.error = TimingError::CanUnavailable;
            return false;
        }
        const IdentifyResult recovered = identify(false);
        if (recovered.code != IdentifyCode::Ok ||
            recovered.part != expected_part) {
            out.error = TimingError::LiveIdentityLost;
            return false;
        }
        out.safe = auto_pacing_cohort(p2_pacing::SafeSpacingUs,
                p2_pacing::SafeRmtIdleNs, &out.trial_accepted,
                out.accepted_wire_pin);
        if (!out.safe.passed) {
            if (!out.trial_accepted) fail_safe();
            return false;
        }
        out.ready = true;
        out.selected_spacing_us = p2_pacing::SafeSpacingUs;
        out.selected_rmt_idle_ns = p2_pacing::SafeRmtIdleNs;
        out.selected_rank_spacing_us = p2_pacing::SafeSpacingUs;
        out.selected_rank_rmt_idle_ns = p2_pacing::SafeRmtIdleNs;
        return true;
    };
    const auto abort_on_cohort_special = [&](const AutoPacingCohort &cohort) {
        if (out.trial_accepted) {
            out.ready = false;
            return true;
        }
        if (cohort.unexpected_status) {
            out.ready = false;
            out.error = TimingError::CanUnavailable;
            return true;
        }
        return false;
    };
    const auto can_remained_clean = [](const AutoPacingCohort &cohort) {
        return cohort.attempted > 0 && cohort.paired == cohort.attempted &&
               cohort.error == TrialError::CaptureUnavailable &&
               !cohort.bus_errors && !cohort.tx_errors && !cohort.rx_errors &&
               !cohort.tx_failed && !cohort.rx_missed && !cohort.rx_overrun &&
               !cohort.arbitration_lost;
    };

    out.safe = auto_pacing_cohort(p2_pacing::SafeSpacingUs,
            p2_pacing::SafeRmtIdleNs, &out.trial_accepted,
            out.accepted_wire_pin);
    if (!out.safe.passed) {
        if (!out.trial_accepted) fail_safe();
        return out;
    }
    out.ready = true;
    out.selected_spacing_us = p2_pacing::SafeSpacingUs;
    out.selected_rmt_idle_ns = p2_pacing::SafeRmtIdleNs;
    out.selected_rank_spacing_us = p2_pacing::SafeSpacingUs;
    out.selected_rank_rmt_idle_ns = p2_pacing::SafeRmtIdleNs;
    if (limit == AutoPacingLimit::Safe) return out;

    // 1. Calibrate untimed Brute CAN-only pacing first so any bus-level
    // recovery happens before final RMT timing calibration.
    out.fast = auto_pacing_cohort(p2_pacing::FastCanOnlySpacingUs,
            p2_pacing::SafeRmtIdleNs, &out.trial_accepted,
            out.accepted_wire_pin, false);
    if (abort_on_cohort_special(out.fast)) return out;
    if (!out.fast.passed) {
        if (!restore_safe()) return out;
    } else {
        out.selected_spacing_us = p2_pacing::FastCanOnlySpacingUs;
        if (limit == AutoPacingLimit::Turbo) {
            out.turbo = auto_pacing_cohort(p2_pacing::TurboCanOnlySpacingUs,
                    p2_pacing::SafeRmtIdleNs, &out.trial_accepted,
                    out.accepted_wire_pin, false);
            if (abort_on_cohort_special(out.turbo)) return out;
            if (out.turbo.passed) {
                out.selected_spacing_us = p2_pacing::TurboCanOnlySpacingUs;
                // Probe 0 us back-to-back CAN-only Brute pacing (~1,180-1,300/s)
                // once 350 us passes, falling back cleanly to 350 us if rejected.
                out.ultra = auto_pacing_cohort(p2_pacing::UltraCanOnlySpacingUs,
                        p2_pacing::SafeRmtIdleNs, &out.trial_accepted,
                        out.accepted_wire_pin, false);
                if (abort_on_cohort_special(out.ultra)) return out;
                if (out.ultra.passed) {
                    out.selected_spacing_us = p2_pacing::UltraCanOnlySpacingUs;
                } else {
                    if (!restore_safe()) return out;
                    out.turbo = auto_pacing_cohort(p2_pacing::TurboCanOnlySpacingUs,
                            p2_pacing::SafeRmtIdleNs, &out.trial_accepted,
                            out.accepted_wire_pin, false);
                    if (abort_on_cohort_special(out.turbo)) return out;
                    if (out.turbo.passed) {
                        out.selected_spacing_us = p2_pacing::TurboCanOnlySpacingUs;
                    } else {
                        if (!restore_safe()) return out;
                        out.fast = auto_pacing_cohort(p2_pacing::FastCanOnlySpacingUs,
                                p2_pacing::SafeRmtIdleNs, &out.trial_accepted,
                                out.accepted_wire_pin, false);
                        if (abort_on_cohort_special(out.fast)) return out;
                        if (out.fast.passed)
                            out.selected_spacing_us = p2_pacing::FastCanOnlySpacingUs;
                        else if (!restore_safe())
                            return out;
                    }
                }
            } else {
                if (!restore_safe()) return out;
                out.fast = auto_pacing_cohort(p2_pacing::FastCanOnlySpacingUs,
                        p2_pacing::SafeRmtIdleNs, &out.trial_accepted,
                        out.accepted_wire_pin, false);
                if (abort_on_cohort_special(out.fast)) return out;
                if (out.fast.passed)
                    out.selected_spacing_us = p2_pacing::FastCanOnlySpacingUs;
                else if (!restore_safe())
                    return out;
            }
        }
    }

    // 2. Independently calibrate timed Profile/Rank RMT pacing (Fast 1.0 ms
    // RMT idle + 350 us spacing, then Turbo 0.5 ms RMT idle + 0 us spacing).
    const uint32_t proven_brute_spacing = out.selected_spacing_us;
    const auto restore_keeping_brute = [&]() {
        if (!restore_safe()) return false;
        if (proven_brute_spacing != p2_pacing::SafeSpacingUs) {
            AutoPacingCohort recheck = auto_pacing_cohort(
                    proven_brute_spacing, p2_pacing::SafeRmtIdleNs,
                    &out.trial_accepted, out.accepted_wire_pin, false);
            if (abort_on_cohort_special(recheck)) return false;
            if (recheck.passed) {
                out.selected_spacing_us = proven_brute_spacing;
                if (proven_brute_spacing == p2_pacing::UltraCanOnlySpacingUs)
                    out.ultra = recheck;
                else if (proven_brute_spacing == p2_pacing::TurboCanOnlySpacingUs)
                    out.turbo = recheck;
                else
                    out.fast = recheck;
            } else if (!restore_safe()) {
                return false;
            }
        }
        return true;
    };

    out.rank_fast = auto_pacing_cohort(p2_pacing::FastRankSpacingUs,
            p2_pacing::FastRmtIdleNs, &out.trial_accepted,
            out.accepted_wire_pin, true);
    if (abort_on_cohort_special(out.rank_fast)) return out;
    if (!out.rank_fast.passed) {
        if (can_remained_clean(out.rank_fast)) {
            if (!reset_rmt() && !restore_keeping_brute()) return out;
        } else {
            if (!restore_keeping_brute()) return out;
        }
        return out;
    }
    out.selected_rank_spacing_us = p2_pacing::FastRankSpacingUs;
    out.selected_rank_rmt_idle_ns = p2_pacing::FastRmtIdleNs;
    if (limit == AutoPacingLimit::Fast) return out;

    out.rank_turbo = auto_pacing_cohort(p2_pacing::TurboSpacingUs,
            p2_pacing::TurboRmtIdleNs, &out.trial_accepted,
            out.accepted_wire_pin, true);
    if (abort_on_cohort_special(out.rank_turbo)) return out;
    if (out.rank_turbo.passed) {
        // Select Turbo for Auto Rank when 0 us + 500 us RMT idle keeps
        // 64-sample IQR jitter reasonable relative to Fast.
        const bool jitter_clean = out.rank_fast.jitter_ns == 0 ||
                out.rank_turbo.jitter_ns <=
                    (out.rank_fast.jitter_ns * 3u) / 2u + 800u;
        if (jitter_clean) {
            out.selected_rank_spacing_us = p2_pacing::TurboSpacingUs;
            out.selected_rank_rmt_idle_ns = p2_pacing::TurboRmtIdleNs;
            return out;
        }
        // Turbo passed transport, so probe intermediate 750 us RMT + 50 us spacing.
        out.rank_medium = auto_pacing_cohort(p2_pacing::MediumRankSpacingUs,
                p2_pacing::MediumRmtIdleNs, &out.trial_accepted,
                out.accepted_wire_pin, true);
        if (abort_on_cohort_special(out.rank_medium)) return out;
        if (out.rank_medium.passed) {
            const bool med_jitter_clean = out.rank_fast.jitter_ns == 0 ||
                    out.rank_medium.jitter_ns <=
                        (out.rank_fast.jitter_ns * 3u) / 2u + 800u;
            if (med_jitter_clean) {
                out.selected_rank_spacing_us = p2_pacing::MediumRankSpacingUs;
                out.selected_rank_rmt_idle_ns = p2_pacing::MediumRmtIdleNs;
            }
            return out;
        }
    }
    // Turbo RMT failed (e.g. wide-gap CEM with ACK-to-SOF gap in 420..670 us).
    // Recover RMT, probe intermediate 750 us RMT + 50 us spacing (~600/s), and
    // otherwise re-prove 1.0 ms Fast RMT before launching Rank.
    const AutoPacingCohort &last_failed =
            out.rank_turbo.passed ? out.rank_medium : out.rank_turbo;
    if (can_remained_clean(last_failed)) {
        if (!reset_rmt() && !restore_keeping_brute()) return out;
    } else if (!restore_keeping_brute()) {
        return out;
    }
    if (!out.rank_turbo.passed) {
        out.rank_medium = auto_pacing_cohort(p2_pacing::MediumRankSpacingUs,
                p2_pacing::MediumRmtIdleNs, &out.trial_accepted,
                out.accepted_wire_pin, true);
        if (abort_on_cohort_special(out.rank_medium)) return out;
        if (out.rank_medium.passed) {
            const bool med_jitter_clean = out.rank_fast.jitter_ns == 0 ||
                    out.rank_medium.jitter_ns <=
                        (out.rank_fast.jitter_ns * 3u) / 2u + 800u;
            if (med_jitter_clean) {
                out.selected_rank_spacing_us = p2_pacing::MediumRankSpacingUs;
                out.selected_rank_rmt_idle_ns = p2_pacing::MediumRmtIdleNs;
            }
            return out;
        }
        if (can_remained_clean(out.rank_medium)) {
            if (!reset_rmt() && !restore_keeping_brute()) return out;
        } else if (!restore_keeping_brute()) {
            return out;
        }
    }
    out.rank_fast = auto_pacing_cohort(p2_pacing::FastRankSpacingUs,
            p2_pacing::FastRmtIdleNs, &out.trial_accepted,
            out.accepted_wire_pin, true);
    if (abort_on_cohort_special(out.rank_fast)) return out;
    if (out.rank_fast.passed) {
        out.selected_rank_spacing_us = p2_pacing::FastRankSpacingUs;
        out.selected_rank_rmt_idle_ns = p2_pacing::FastRmtIdleNs;
    } else if (can_remained_clean(out.rank_fast)) {
        if (!reset_rmt()) restore_keeping_brute();
    } else {
        restore_keeping_brute();
    }
    return out;
}

PaceProbeSummary pace_probe(uint32_t expected_part, uint32_t spacing_us,
                            uint32_t rmt_idle_ns, PaceProbePattern pattern,
                            bool verbose) {
    EmitScope log_scope(verbose);
    PaceProbeSummary out;
    out.spacing_us = spacing_us;
    out.rmt_idle_ns = rmt_idle_ns;
    out.pattern = pattern;
    out.reply_timeout_ms = p2::Config{}.replyTimeoutMs;
    if (expected_part == 0 ||
        (pattern != PaceProbePattern::Fixed &&
         pattern != PaceProbePattern::Varied) ||
        (rmt_idle_ns != 2000000 && rmt_idle_ns != 1000000 &&
         rmt_idle_ns != 750000 && rmt_idle_ns != 500000) ||
        (spacing_us != 10000 && spacing_us != 9000 &&
         spacing_us != 8000 && spacing_us != 7000 &&
         spacing_us != 5000 && spacing_us != 2500 &&
         spacing_us != 1000 && spacing_us != 800 &&
         spacing_us != 500 && spacing_us != 350 &&
         spacing_us != 50 && spacing_us != 0)) {
        out.error = TrialError::InvalidRequest;
        return out;
    }
    // The caller identifies first; this second live query binds the trial
    // cohort to the same CEM before any unlock request is transmitted.
    out.preflight = revalidate_identity(false);
    if (out.preflight.code != IdentifyCode::Ok ||
        out.preflight.part != expected_part) {
        out.error = TrialError::IdentityRequired;
        return out;
    }
    twai_status_info_t before{};
    if (twai_get_status_info(&before) != ESP_OK ||
        before.state != TWAI_STATE_RUNNING) {
        out.error = TrialError::CanUnavailable;
        return out;
    }
    const uint8_t trial_pin[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    const p2::Frame fixed_request = p2::make_unlock_trial(trial_pin);
    // Static storage avoids large allocations on the USB command task stack.
    static std::array<uint32_t, PaceProbeSummary::kTrials> gaps{};
    static std::array<uint16_t, PaceProbeSummary::kTrials> symbol_counts{};
    static std::array<uint32_t, PaceProbeSummary::kTrials> reply_waits{};
    const int64_t start_us = esp_timer_get_time();
    for (unsigned i = 0; i < PaceProbeSummary::kTrials; ++i) {
        p2::Frame varied_request{};
        const p2::Frame *request = &fixed_request;
        if (pattern == PaceProbePattern::Varied) {
            varied_request = varied_probe_request(i);
            request = &varied_request;
        }
        const TrialExchange trial = exchange_trial_once(
                *request, out.reply_timeout_ms, true, rmt_idle_ns, true,
                true);
        const bool unexpected_status = unexpected_unlock_status(trial);
        ++out.attempted;
        out.capture_fault = trial.capture_fault;
        out.first_capture_fault = trial.first_capture_fault;
        out.rmt_done = trial.rmt_done;
        out.symbols = trial.symbols;
        out.capture_retries = trial.capture_retries;
        out.reply_status = trial.reply_status;
        out.reply_wait_us = trial.reply_wait_us;
        out.rmt_wait_us = trial.rmt_wait_us;
        out.rmt_start_error = trial.rmt_start_error;
        out.rmt_done_minus_reply_us = trial.rmt_done_minus_reply_us;
        out.rmt_reply_delta_valid = trial.rmt_reply_delta_valid;
        if (trial.paired_reply) reply_waits[out.paired++] = trial.reply_wait_us;
        if (trial.error == TrialError::ReplyTimeout) ++out.reply_timeouts;
        if (trial.capture_complete) ++out.captured;
        if (!unexpected_status && trial.paired_reply &&
            trial.capture_complete &&
            trial.gap_valid && trial.gap_ns) {
            gaps[out.valid] = trial.gap_ns;
            symbol_counts[out.valid] = trial.symbols;
            ++out.valid;
        }
        if (trial.paired_reply && trial.reply_status == 0) {
            out.accepted = true;
            break;
        }
        if (unexpected_status) {
            log_unexpected_unlock_status("pace_probe", trial);
            out.error = TrialError::CanUnavailable;
            break;
        }
        if (trial.error != TrialError::None) {
            out.error = trial.error;
            break;
        }
        if (!trial.paired_reply || !trial.capture_complete ||
            !trial.gap_valid || !trial.gap_ns) {
            out.error = TrialError::CaptureUnavailable;
            break;
        }
        if (spacing_us == 10000) {
            vTaskDelay(pdMS_TO_TICKS(10));
        } else {
            if (spacing_us) esp_rom_delay_us(spacing_us);
            // Even the zero-added-delay cohort yields to system tasks.
            if (((i + 1u) & 15u) == 0u) vTaskDelay(1);
        }
    }
    out.elapsed_us = static_cast<uint64_t>(esp_timer_get_time() - start_us);
    if (out.elapsed_us) {
        out.attempts_per_second = static_cast<uint32_t>(
                static_cast<uint64_t>(out.attempted) * 1000000u /
                out.elapsed_us);
    }
    if (out.valid) {
        std::sort(gaps.begin(), gaps.begin() + out.valid);
        std::sort(symbol_counts.begin(), symbol_counts.begin() + out.valid);
        out.gap_min_ns = gaps[0];
        out.gap_median_ns = gaps[out.valid / 2];
        out.gap_max_ns = gaps[out.valid - 1];
        out.symbols_min = symbol_counts[0];
        out.symbols_median = symbol_counts[out.valid / 2];
        out.symbols_max = symbol_counts[out.valid - 1];
    }
    if (out.paired) {
        std::sort(reply_waits.begin(), reply_waits.begin() + out.paired);
        out.reply_wait_min_us = reply_waits[0];
        out.reply_wait_median_us = reply_waits[out.paired / 2];
        out.reply_wait_max_us = reply_waits[out.paired - 1];
    }
    twai_status_info_t after{};
    if (twai_get_status_info(&after) != ESP_OK ||
        after.state != TWAI_STATE_RUNNING) {
        if (out.error == TrialError::None) out.error = TrialError::CanUnavailable;
        return out;
    }
    out.bus_errors = after.bus_error_count - before.bus_error_count;
    out.tx_errors = after.tx_error_counter - before.tx_error_counter;
    out.rx_errors = after.rx_error_counter - before.rx_error_counter;
    if ((out.bus_errors || out.tx_errors || out.rx_errors) &&
        out.error == TrialError::None)
        out.error = TrialError::CanUnavailable;
    return out;
}

void set_connection_mode(ConnectionMode mode) {
    selected_connection_mode = mode;
}

ConnectionMode connection_mode() { return selected_connection_mode; }

void set_catch_progress_callback(CatchProgressCallback callback) {
    catch_progress_callback = callback;
}

void request_catch_cancel() {
    if (catch_active.load()) catch_cancel_requested.store(true);
}

Status snapshot() {
    Status s;
    s.part = identified_part;
    s.identified = identified;
    s.can_ready = can_ready;
    s.rmt_ready = rmt_ready;
    s.programming_mode = prog_mode;
    std::memcpy(s.serial_candidate, identified_serial_candidate,
                sizeof(s.serial_candidate));
    std::memcpy(s.identity_fingerprint, identified_fingerprint,
                sizeof(s.identity_fingerprint));
    s.identity_repeat_confirmed = identified_repeat_confirmed;
    s.identify_exit_tx_fault = last_identify_exit_tx_fault;
    s.identify_transport_release_fault =
        last_identify_transport_release_fault;
    return s;
}

void status() {
    printf("# P2 STATUS part=%lu identified=%u can=%u rmt=%u prog_mode=%u "
           "search=%s\n",
           static_cast<unsigned long>(identified_part), identified ? 1 : 0,
           can_ready ? 1 : 0, rmt_ready ? 1 : 0, prog_mode ? 1 : 0,
           P2_SEARCH_EXPERIMENTAL ? "experimental" : "blocked");
}

StopResult stop_checked(bool verbose) {
    EmitScope log_scope(verbose);
    clear_identity();
    const ExitTransmitResult exit = leave_programming_mode_checked();
    const bool released = release_transport();
    StopResult result{};
    result.exit_attempted = exit.attempted;
    result.exit_frames_queued = exit.queued;
    result.exit_tx_errors = exit.errors;
    result.exit_bus_healthy = exit.bus_healthy;
    result.transport_release_ok = released;
    result.can_released = !can_ready;
    result.rmt_released = !rmt_ready && !rx_channel && !rx_done_queue;
    result.programming_mode_cleared = !prog_mode;
    printf("# P2 STOP %s exit_queued=%u exit_errors=%u\n",
           result.release_fault() ? "transport_release_failed" : "idle",
           static_cast<unsigned>(result.exit_frames_queued),
           static_cast<unsigned>(result.exit_tx_errors));
    return result;
}

void stop(bool verbose) {
    (void)stop_checked(verbose);
}

#if CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE
RawIdentityProbeResult probe_unverified_5090() {
    RawIdentityProbeResult out{};
    // The command dispatcher enforces this as well. No undocumented request
    // is ever sent on an in-car OBD2 connection.
    if (selected_connection_mode != ConnectionMode::Bench) {
        out.error = RawIdentityProbeError::WrongMode;
        return out;
    }
    out.identify = identify(false); // Fresh 50 88 part read and P3 guard.
    if ((out.identify.code == IdentifyCode::Ok ||
         out.identify.code == IdentifyCode::AlreadyIdentified) &&
        out.identify.part != 0 && identified && can_ready && prog_mode) {
        const uint8_t request[8] = {0x50, 0x90, 0, 0, 0, 0, 0, 0};
        drain_rx();
        if (!tx(request)) {
            out.error = RawIdentityProbeError::CanTransmitFailed;
        } else {
            out.request_queued = true;
            const int64_t deadline = esp_timer_get_time() + 300000;
            twai_message_t message{};
            while (esp_timer_get_time() < deadline) {
                if (twai_receive(&message, pdMS_TO_TICKS(10)) != ESP_OK)
                    continue;
                const p2::Frame frame = to_frame(message);
                if (!message.rtr && p2::is_raw_5096_reply(frame)) {
                    if (!out.raw_reply_seen) {
                        out.raw_reply_seen = true;
                        out.raw_reply = frame;
                        continue;
                    }
                    // Two replies to one request could be two CEMs on the
                    // bench or a delayed duplicate; do not infer identity.
                }
                if (out.unexpected_frames < UINT8_MAX)
                    ++out.unexpected_frames;
                if (out.unexpected_frames == 1)
                    out.first_unexpected = frame;
            }
            out.error = out.unexpected_frames ?
                RawIdentityProbeError::UnexpectedFrame :
                !out.raw_reply_seen ? RawIdentityProbeError::NoReply :
                                      RawIdentityProbeError::None;
            if (out.raw_reply_seen) {
                const PartProbe check = probe_part(1);
                out.part_rechecked = check.replied &&
                    check.part == out.identify.part;
                if (check.transmit_failed)
                    out.error = RawIdentityProbeError::CanTransmitFailed;
                else if (!out.part_rechecked)
                    out.error = RawIdentityProbeError::LivePartMismatch;
            }
        }
    } else {
        out.error = RawIdentityProbeError::IdentifyFailed;
    }
    // Even on a timeout, release the bootloader/CAN transport. FF C8 has no
    // ECU acknowledgement: this verifies local TX queueing and TWAI/RMT
    // release, not that the CEM has booted its normal application.
    out.release = stop_checked(false);
    if (out.release.release_fault() ||
        (out.request_queued && !out.release.exited_and_released()))
        out.error = RawIdentityProbeError::TransportReleaseFailed;
    return out;
}
#endif

void command(char *line) {
    for (char *p = line; *p; ++p) *p = static_cast<char>(std::toupper(static_cast<unsigned char>(*p)));
    if (strcmp(line, "HELP") == 0) {
        puts("# P2 HELP commands=HELP,STATUS,IDENTIFY,TIMING,STOP,START");
    } else if (strcmp(line, "STATUS") == 0) {
        status();
    } else if (strcmp(line, "IDENTIFY") == 0) {
        identify();
    } else if (strcmp(line, "TIMING") == 0) {
        timing_diagnostic();
    } else if (strcmp(line, "STOP") == 0) {
        stop();
    } else if (strcmp(line, "START") == 0) {
        // The worker is intentionally exposed only through the JSON protocol.
        puts("# P2 SEARCH use_json_p2start");
    } else {
        printf("# P2 ERROR unknown_command=%s\n", line);
    }
}

} // namespace p2_bench
