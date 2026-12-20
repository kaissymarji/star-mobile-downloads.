// SPDX-License-Identifier: GPL-3.0-only
#include "P1PacingPilot.h"

#include "P1Bench.h"
#include "P1AdaptiveMath.h"
#include "P1PacingPilotMath.h"
#include "P1Search.h"
#include "P1MatchedFiller.h"
#include "p1_alt_profile.hpp"

#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <array>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace p1_pace_pilot {
namespace {

struct Moments {
    unsigned n = 0;
    double mean = 0;
    double m2 = 0;
    void add(double value) {
        ++n;
        const double delta = value - mean;
        mean += delta / n;
        m2 += delta * (value - mean);
    }
    double sd() const { return n > 1 ? std::sqrt(m2 / (n - 1u)) : 0; }
};

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> active{false};
std::atomic<bool> cancelled{false};
Config config{};
Status live{};
std::array<Block, Blocks> completed{};
State pending_state = State::Running;
int64_t began_us = 0;

uint32_t random_next(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

void fail(const char *message) {
    pending_state = State::Error;
    portENTER_CRITICAL(&mux);
    std::snprintf(live.error, sizeof(live.error), "%s", message);
    portEXIT_CRITICAL(&mux);
}

bool budget_ok() {
    if (cancelled.load()) return false;
    if (esp_timer_get_time() - began_us >
        static_cast<int64_t>(MaxRuntimeSeconds) * 1000000) {
        fail("p1_pace_pilot_time_cap");
        return false;
    }
    const Status current = snapshot();
    if (current.safe.attempted + current.fast.attempted >= MaxTrials) {
        fail("p1_pace_pilot_trial_cap");
        return false;
    }
    return true;
}

bool same_part(uint32_t part) {
    const p1_bench::IdentifyResult check = p1_bench::revalidate_identity();
    if (check.code == p1_bench::IdentifyCode::Ok && check.part == part)
        return true;
    fail("p1_pace_pilot_part_changed");
    return false;
}

bool capture(const p1_alt::Pin &logical,
             const p1_shuffle::Shuffle &shuffle, Tier tier,
             uint16_t *ack_ticks) {
    if (!ack_ticks || !budget_ok()) return false;
    const p1_alt::Pin mapped = p1_alt::toWire(logical, shuffle);
    p1_wire::Pin wire{};
    for (unsigned i = 0; i < wire.size(); ++i) wire[i] = mapped[i];
    esp_rom_delay_us(tier == Tier::Safe ? SafeSpacingUs : FastSpacingUs);
    const p1_bench::Probe probe =
        p1_bench::authorization_trial(wire, true, 50, false);
    const bool timing_ok = probe.timing_valid &&
        probe.frame_association_valid &&
        probe.rmt_resolution_hz == 80000000 &&
        probe.request_ack_low_ticks >= 80 &&
        probe.ack_end_to_sof_ticks > 1280 &&
        probe.request_sof_to_reply_sof_ticks >
            probe.ack_end_to_sof_ticks &&
        probe.reply_low_to_low_ns > 0;
    const bool good = probe.error == p1_bench::ProbeError::None &&
        probe.reply_valid && !probe.unexpected_frames &&
        !probe.nonstandard_reply_count && !probe.authorized && timing_ok;
    const bool rmt_fault = probe.error == p1_bench::ProbeError::CaptureFault ||
        (probe.error == p1_bench::ProbeError::None && !timing_ok);
    portENTER_CRITICAL(&mux);
    TierStatus &status = tier == Tier::Safe ? live.safe : live.fast;
    ++status.attempted;
    if (good) ++status.valid;
    else if (rmt_fault) ++status.capture_faults;
    else ++status.can_faults;
    status.unexpected_frames += probe.unexpected_frames;
    status.nonstandard_replies += probe.nonstandard_reply_count;
    if (probe.authorized) ++status.positive_replies;
    portEXIT_CRITICAL(&mux);
    if (!good) {
        fail(probe.authorized ? "unexpected_positive_trial" :
             probe.unexpected_frames || probe.nonstandard_reply_count ?
                 "p1_pace_pilot_bus_chatter" :
             rmt_fault ? "p1_pace_pilot_rmt_capture_fault" :
                         "p1_pace_pilot_can_reply_fault");
        return false;
    }
    *ack_ticks = probe.ack_end_to_sof_ticks;
    return true;
}

bool matched_frames(const Config &selected,
                    const p1_shuffle::Shuffle &shuffle, uint32_t &rng,
                    p1_alt::Pin &a, p1_alt::Pin &b) {
    p1_alt::Pin dummy_filler{};
    if (!logical_pair(selected.position, selected.prefix,
                      selected.a, selected.b, dummy_filler, &a, &b))
        return false;
    if (p1_matched_filler::find_shared_bcd_tail(
            selected.position,
            selected.position ? selected.prefix.data() : nullptr,
            selected.a, selected.b, rng, shuffle, a, b, false))
        return true;
    fail("p1_pace_pilot_matched_filler_unavailable");
    return false;
}

bool duo(const Config &selected, const p1_shuffle::Shuffle &shuffle,
         uint32_t &rng, Tier tier, double *signal_us,
         double *order_bias_us) {
    p1_alt::Pin a{}, b{};
    if (!matched_frames(selected, shuffle, rng, a, b))
        return false;
    const bool a_first = (random_next(rng) & 1u) != 0;
    uint16_t ticks[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        const bool use_a = a_first ? (i == 0 || i == 3) :
                                     (i == 1 || i == 2);
        if (!capture(use_a ? a : b, shuffle, tier, &ticks[i])) return false;
    }
    *signal_us = p1_adapt::abba_difference_us(
        ticks[0], ticks[1], ticks[2], ticks[3], a_first);
    *order_bias_us = p1_adapt::abba_order_bias_us(
        ticks[0], ticks[1], ticks[2], ticks[3]);
    return true;
}

bool run_tier(const Config &selected,
              const p1_shuffle::Shuffle &shuffle, uint32_t seed,
              Tier tier, double *block_signal, double *block_median,
              double *block_order_bias) {
    uint32_t rng = seed;
    std::array<double, DuosPerBlock> signals{};
    std::array<double, DuosPerBlock> order_values{};
    for (unsigned i = 0; i < DuosPerBlock; ++i) {
        double signal = 0, bias = 0;
        if (!duo(selected, shuffle, rng, tier, &signal, &bias)) return false;
        signals[i] = signal;
        order_values[i] = bias;
        if ((i & 63u) == 0u) vTaskDelay(1);
    }
    // Trim the most extreme 10% at each end within each chronological block.
    // This prevents an occasional ESP housekeeping pause from controlling a
    // whole block while preserving the independent 20-block CI geometry.
    std::sort(signals.begin(), signals.end());
    std::sort(order_values.begin(), order_values.end());
    constexpr unsigned trim = DuosPerBlock / 10u;
    double signal_sum = 0, order_sum = 0;
    for (unsigned i = trim; i < DuosPerBlock - trim; ++i) {
        signal_sum += signals[i];
        order_sum += order_values[i];
    }
    *block_signal = signal_sum / (DuosPerBlock - 2u * trim);
    *block_median =
        (signals[DuosPerBlock / 2u - 1u] + signals[DuosPerBlock / 2u]) / 2.0;
    *block_order_bias = order_sum / (DuosPerBlock - 2u * trim);
    return true;
}

void publish_tier(Tier tier, const Moments &signal,
                  const Moments &median, const Moments &order_bias) {
    portENTER_CRITICAL(&mux);
    TierStatus &status = tier == Tier::Safe ? live.safe : live.fast;
    status.completed_blocks = static_cast<uint8_t>(signal.n);
    status.signal_mean_us = signal.mean;
    status.median_mean_us = median.mean;
    status.signal_block_sd_us = signal.sd();
    status.order_bias_mean_us = order_bias.mean;
    if (signal.n == Blocks) {
        const double margin = 2.093 * signal.sd() / std::sqrt(20.0);
        status.signal_ci_low_us = signal.mean - margin;
        status.signal_ci_high_us = signal.mean + margin;
    }
    portEXIT_CRITICAL(&mux);
}

void run() {
    const Config selected = config;
    const p1_bench::IdentifyResult identity = p1_bench::identify();
    if ((identity.code != p1_bench::IdentifyCode::Ok &&
         identity.code != p1_bench::IdentifyCode::AlreadyIdentified) ||
        !identity.part ||
        (selected.expected_part && identity.part != selected.expected_part)) {
        fail("p1_pace_pilot_live_identify_failed");
        return;
    }
    if (!same_part(identity.part)) return;
    const p1_shuffle::Selection choice = p1_shuffle::select(
        identity.part,
        selected.manual_shuffle ? &selected.shuffle : nullptr);
    if (!choice.valid) { fail("p1_pace_pilot_shuffle_invalid"); return; }
    portENTER_CRITICAL(&mux);
    live.part = identity.part;
    live.shuffle = choice.shuffle;
    std::snprintf(live.shuffle_source, sizeof(live.shuffle_source), "%s",
                  choice.overridden ? "manual" :
                  choice.known_part ? "table" : "default");
    portEXIT_CRITICAL(&mux);

    Moments signal[2]{}, median[2]{}, order_bias[2]{}, tier_difference{};
    for (unsigned block_index = 0; block_index < Blocks; ++block_index) {
        if (cancelled.load()) return;
        if (!same_part(identity.part)) return;
        const uint32_t seed = esp_random() | 1u;
        double block_signal[2]{}, block_median[2]{}, block_bias[2]{};
        for (unsigned order = 0; order < 2; ++order) {
            const Tier tier = static_cast<Tier>(tier_at(block_index, order));
            const unsigned ti = static_cast<unsigned>(tier);
            portENTER_CRITICAL(&mux);
            live.active_tier = tier;
            portEXIT_CRITICAL(&mux);
            // Resetting the RNG to the same seed replays identical matched
            // BCD filler and ABBA/BAAB order in Safe and Fast tiers.
            if (!run_tier(selected, choice.shuffle, seed, tier,
                          &block_signal[ti], &block_median[ti],
                          &block_bias[ti])) return;
            signal[ti].add(block_signal[ti]);
            median[ti].add(block_median[ti]);
            order_bias[ti].add(block_bias[ti]);
            publish_tier(tier, signal[ti], median[ti], order_bias[ti]);
            if (!same_part(identity.part)) return;
        }
        tier_difference.add(block_signal[1] - block_signal[0]);
        Block row{};
        row.index = static_cast<uint8_t>(block_index);
        row.safe_signal_us = block_signal[0];
        row.fast_signal_us = block_signal[1];
        row.safe_median_us = block_median[0];
        row.fast_median_us = block_median[1];
        row.safe_order_bias_us = block_bias[0];
        row.fast_order_bias_us = block_bias[1];
        portENTER_CRITICAL(&mux);
        completed[block_index] = row;
        live.completed_blocks = static_cast<uint8_t>(block_index + 1u);
        live.fast_minus_safe_mean_us = tier_difference.mean;
        live.fast_minus_safe_block_sd_us = tier_difference.sd();
        if (tier_difference.n == Blocks) {
            const double margin = 2.093 * tier_difference.sd() /
                                  std::sqrt(20.0);
            live.fast_minus_safe_ci_low_us = tier_difference.mean - margin;
            live.fast_minus_safe_ci_high_us = tier_difference.mean + margin;
        }
        portEXIT_CRITICAL(&mux);
    }
    pending_state = State::Done;
    portENTER_CRITICAL(&mux);
    std::snprintf(live.reason, sizeof(live.reason), "%s",
                  "safe_fast_paired_blocks_complete");
    portEXIT_CRITICAL(&mux);
}

void worker(void *) {
    run();
    const auto stopped = p1_bench::stop_checked();
    const auto bus = p2_bench::snapshot();
    const bool released = pending_state == State::Done ?
        p1_bench::clean_exit(stopped, bus) :
        p1_bench::clean_failed_start(stopped, bus);
    portENTER_CRITICAL(&mux);
    live.can_released = released;
    if (!released) {
        live.state = State::Error;
        std::snprintf(live.error, sizeof(live.error), "%s",
                      "p1_pace_transport_release_failed");
    } else if (cancelled.load() && pending_state == State::Running) {
        live.state = State::Cancelled;
        std::snprintf(live.reason, sizeof(live.reason), "%s",
                      "operator_stop");
    } else if (pending_state == State::Running) {
        live.state = State::Error;
        std::snprintf(live.error, sizeof(live.error), "%s",
                      "pilot_ended_without_decision");
    } else live.state = pending_state;
    live.elapsed_sec = static_cast<uint32_t>(
        (esp_timer_get_time() - began_us) / 1000000);
    portEXIT_CRITICAL(&mux);
    active.store(false);
    vTaskDelete(nullptr);
}

} // namespace

bool start(const Config &requested, uint32_t *session_id) {
    if (!session_id || active.load() ||
        requested.a > 99 || requested.b > 99 ||
        requested.a == requested.b ||
        !valid_prefix(requested.position, requested.prefix) ||
        (requested.manual_shuffle && !p1_shuffle::valid(requested.shuffle)) ||
        !std::memchr(requested.module_id, 0, sizeof(requested.module_id)))
        return false;
    config = requested;
    cancelled.store(false);
    pending_state = State::Running;
    began_us = esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    live = Status{};
    completed = decltype(completed){};
    live.session_id = esp_random() | 1u;
    live.state = State::Running;
    live.position = requested.position;
    live.prefix = requested.prefix;
    live.a = requested.a;
    live.b = requested.b;
    std::memcpy(live.module_id, requested.module_id,
                sizeof(live.module_id));
    *session_id = live.session_id;
    portEXIT_CRITICAL(&mux);
    active.store(true);
    // The ESP32-S3 sdkconfig uses both cores; the command/main task is on
    // CPU0. Pin this timing loop to CPU1 without masking CAN/RMT interrupts.
    if (xTaskCreatePinnedToCore(worker, "p1_pace_pilot", 16384,
                                nullptr, 6, nullptr, 1) != pdPASS) {
        active.store(false);
        fail("p1_pace_pilot_worker_unavailable");
        portENTER_CRITICAL(&mux);
        live.state = State::Error;
        portEXIT_CRITICAL(&mux);
        return false;
    }
    return true;
}

bool request_cancel(uint32_t session_id) {
    portENTER_CRITICAL(&mux);
    const bool match = active.load() && session_id &&
                       live.session_id == session_id;
    portEXIT_CRITICAL(&mux);
    if (match) cancelled.store(true);
    return match;
}

bool running() { return active.load(); }

Status snapshot() {
    portENTER_CRITICAL(&mux);
    Status copy = live;
    portEXIT_CRITICAL(&mux);
    if (copy.state == State::Running && copy.session_id && began_us)
        copy.elapsed_sec = static_cast<uint32_t>(
            (esp_timer_get_time() - began_us) / 1000000);
    return copy;
}

bool block(uint32_t session_id, unsigned index, Block *out) {
    if (!out || index >= Blocks) return false;
    portENTER_CRITICAL(&mux);
    const bool okay = session_id && live.session_id == session_id &&
                      index < live.completed_blocks;
    if (okay) *out = completed[index];
    portEXIT_CRITICAL(&mux);
    return okay;
}

const char *state_name(State state) {
    switch (state) {
        case State::Idle: return "idle";
        case State::Running: return "running";
        case State::Done: return "done";
        case State::Cancelled: return "cancelled";
        case State::Error: return "error";
    }
    return "error";
}

const char *tier_name(Tier tier) {
    return tier == Tier::Fast ? "fast" : "safe";
}

} // namespace p1_pace_pilot
