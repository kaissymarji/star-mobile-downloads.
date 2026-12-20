// SPDX-License-Identifier: GPL-3.0-only
#include "P1PrefixSweep.h"

#include "P1Bench.h"

#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <atomic>
#include <cstdio>
#include <cstring>

namespace p1_prefix_sweep {
namespace {

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> active{false};
std::atomic<bool> cancelled{false};
Config config{};
Status live{};
p1_wire::Pin verified_wire{};
State pending_state = State::Running; // Published only after FF C8/CAN cleanup.
int64_t began_us = 0;

void fail(const char *message) {
    pending_state = State::Error;
    portENTER_CRITICAL(&mux);
    std::snprintf(live.error, sizeof(live.error), "%s", message);
    portEXIT_CRITICAL(&mux);
}

bool same_live_part(uint32_t expected) {
    const p1_bench::IdentifyResult check = p1_bench::revalidate_identity();
    if (check.code == p1_bench::IdentifyCode::Ok && check.part == expected)
        return true;
    fail("p1_live_part_changed");
    return false;
}

bool clean_reply(const p1_bench::Probe &probe) {
    return probe.error == p1_bench::ProbeError::None &&
           probe.reply_valid && !probe.unexpected_frames &&
           !probe.nonstandard_reply_count;
}

void account_probe(const p1_bench::Probe &probe) {
    portENTER_CRITICAL(&mux);
    ++live.attempted;
    live.unexpected_frames += probe.unexpected_frames;
    live.nonstandard_replies += probe.nonstandard_reply_count;
    if (probe.authorized) live.positive_observed = true;
    if (clean_reply(probe)) ++live.valid;
    else ++live.can_faults;
    portEXIT_CRITICAL(&mux);
}

bool accepted_and_confirmed(const p1_wire::Pin &pin, uint32_t part) {
    if (!same_live_part(part)) return false;
    esp_rom_delay_us(SafeSpacingUs);
    const p1_bench::Probe repeat =
        p1_bench::authorization_trial(pin, false, 1000, false);
    account_probe(repeat);
    if (!clean_reply(repeat) || !repeat.authorized) {
        fail("p1_positive_not_verified");
        return false;
    }
    portENTER_CRITICAL(&mux);
    verified_wire = pin;
    live.pin_verified = true;
    std::snprintf(live.reason, sizeof(live.reason), "%s",
                  "same_pin_and_live_part_confirmed");
    portEXIT_CRITICAL(&mux);
    pending_state = State::Found;
    return true;
}

void run() {
    const Config selected = config;
    const p1_bench::IdentifyResult identity = p1_bench::identify();
    if ((identity.code != p1_bench::IdentifyCode::Ok &&
         identity.code != p1_bench::IdentifyCode::AlreadyIdentified) ||
        !identity.part || identity.part != selected.expected_part) {
        fail("p1_live_identify_or_part_failed");
        return;
    }
    if (!same_live_part(identity.part)) return;
    const p1_shuffle::Selection selection = p1_shuffle::select(
        identity.part,
        selected.manual_shuffle ? &selected.shuffle : nullptr);
    if (!selection.valid) { fail("invalid_p1_shuffle"); return; }
    portENTER_CRITICAL(&mux);
    live.part = identity.part;
    live.shuffle = selection.shuffle;
    std::snprintf(live.shuffle_source, sizeof(live.shuffle_source), "%s",
                  selection.overridden ? "manual" :
                  selection.known_part ? "table" : "default");
    portEXIT_CRITICAL(&mux);

    bool fast_usable = selected.auto_fast;
    for (uint32_t index = 0; index < MaxCandidates; ) {
        if (cancelled.load()) return;
        if (esp_timer_get_time() - began_us >
            static_cast<int64_t>(MaxRuntimeSeconds) * 1000000) {
            fail("p1_prefix_sweep_time_cap");
            return;
        }
        if (index && index % 4096u == 0u && !same_live_part(identity.part))
            return;
        const p1_alt::Pin logical = candidate(selected.logical_prefix, index);
        const p1_alt::Pin mapped = p1_alt::toWire(logical, selection.shuffle);
        p1_wire::Pin wire{};
        for (unsigned i = 0; i < wire.size(); ++i) wire[i] = mapped[i];
        const bool use_fast = fast_usable && index >= 32u;
        const uint32_t spacing = use_fast ? FastSpacingUs : SafeSpacingUs;
        portENTER_CRITICAL(&mux);
        live.spacing_us = spacing;
        portEXIT_CRITICAL(&mux);
        esp_rom_delay_us(spacing);
        const p1_bench::Probe probe =
            p1_bench::authorization_trial(wire, false, 1000, false);
        account_probe(probe);

        // A paired positive CAN reply takes precedence over any parallel
        // capture or transport fault. Never discard the candidate that the
        // CEM accepted; confirm it against the same live part without RMT.
        if (probe.reply_valid && probe.authorized) {
            portENTER_CRITICAL(&mux);
            ++live.candidates_tested;
            live.next_index = index + 1u;
            portEXIT_CRITICAL(&mux);
            if (probe.unexpected_frames || probe.nonstandard_reply_count) {
                fail("p1_positive_with_bus_chatter");
                return;
            }
            accepted_and_confirmed(wire, identity.part);
            return;
        }

        if (!clean_reply(probe)) {
            if (probe.unexpected_frames || probe.nonstandard_reply_count) {
                fail("p1_bus_chatter_or_nonstandard_reply");
                return;
            }
            if (use_fast) {
                fast_usable = false;
                portENTER_CRITICAL(&mux);
                ++live.pacing_fallbacks;
                live.spacing_us = SafeSpacingUs;
                live.fast_calibrated = false;
                portEXIT_CRITICAL(&mux);
                if (!same_live_part(identity.part)) return;
                continue; // Retry this exact suffix at Safe spacing.
            }
            fail("p1_prefix_sweep_can_or_reply_fault");
            return;
        }
        portENTER_CRITICAL(&mux);
        ++live.candidates_tested;
        live.next_index = index + 1u;
        if (fast_usable && index >= 63u) live.fast_calibrated = true;
        portEXIT_CRITICAL(&mux);
        ++index;
        if ((index & 63u) == 0u) vTaskDelay(1);
    }
    pending_state = State::Exhausted;
    portENTER_CRITICAL(&mux);
    std::snprintf(live.reason, sizeof(live.reason), "%s",
                  "all_1000000_suffixes_rejected");
    portEXIT_CRITICAL(&mux);
}

void worker(void *) {
    run();
    const auto stopped = p1_bench::stop_checked();
    const auto bus = p2_bench::snapshot();
    const bool released = pending_state == State::Found ?
        p1_bench::clean_exit(stopped, bus) :
        p1_bench::clean_failed_start(stopped, bus);
    portENTER_CRITICAL(&mux);
    live.can_released = stopped.can_released && !bus.can_ready;
    live.rmt_released = stopped.rmt_released && !bus.rmt_ready;
    live.exit_tx_fault = stopped.exit_tx_fault();
    if (!released) {
        live.state = State::Error;
        live.pin_verified = false;
        verified_wire.fill(0);
        std::snprintf(live.error, sizeof(live.error), "%s",
                      "p1_prefix_exit_or_release_failed");
    } else if (cancelled.load() && pending_state == State::Running) {
        live.state = State::Cancelled;
        std::snprintf(live.reason, sizeof(live.reason), "%s",
                      "operator_stop");
    } else if (pending_state == State::Running) {
        live.state = State::Error;
        std::snprintf(live.error, sizeof(live.error), "%s",
                      "worker_ended_without_decision");
    } else live.state = pending_state;
    live.elapsed_sec = static_cast<uint32_t>(
        (esp_timer_get_time() - began_us) / 1000000);
    live.spacing_us = 0;
    portEXIT_CRITICAL(&mux);
    active.store(false);
    vTaskDelete(nullptr);
}

} // namespace

bool start(const Config &requested, uint32_t *session_id) {
    if (!session_id || active.load() || !requested.expected_part ||
        !valid_prefix(requested.logical_prefix) ||
        (requested.manual_shuffle && !p1_shuffle::valid(requested.shuffle)) ||
        !std::memchr(requested.module_id, 0, sizeof(requested.module_id)))
        return false;
    config = requested;
    cancelled.store(false);
    pending_state = State::Running;
    began_us = esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    live = Status{};
    verified_wire.fill(0);
    live.session_id = esp_random() | 1u;
    live.state = State::Running;
    live.logical_prefix = requested.logical_prefix;
    std::memcpy(live.module_id, requested.module_id,
                sizeof(live.module_id));
    *session_id = live.session_id;
    portEXIT_CRITICAL(&mux);
    active.store(true);
    if (xTaskCreate(worker, "p1_prefix_sweep", 12288,
                    nullptr, 6, nullptr) != pdPASS) {
        active.store(false);
        fail("p1_prefix_worker_unavailable");
        portENTER_CRITICAL(&mux);
        live.state = State::Error;
        live.elapsed_sec = static_cast<uint32_t>(
            (esp_timer_get_time() - began_us) / 1000000);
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

bool reveal_verified(uint32_t session_id, p1_wire::Pin *out_wire_pin) {
    if (!out_wire_pin || running()) return false;
    portENTER_CRITICAL(&mux);
    const bool valid = session_id && session_id == live.session_id &&
        live.state == State::Found && live.pin_verified &&
        live.can_released && live.rmt_released && !live.exit_tx_fault &&
        p1_wire::valid_pin(verified_wire);
    if (valid) *out_wire_pin = verified_wire;
    portEXIT_CRITICAL(&mux);
    return valid;
}

const char *state_name(State state) {
    switch (state) {
        case State::Idle: return "idle";
        case State::Running: return "running";
        case State::Found: return "found";
        case State::Exhausted: return "exhausted";
        case State::Cancelled: return "cancelled";
        case State::Error: return "error";
    }
    return "error";
}

} // namespace p1_prefix_sweep
