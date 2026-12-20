// SPDX-License-Identifier: GPL-3.0-only
#include "P1All100Rank.h"

#include "CemSessionProfile.hpp"
#include "P1AdaptiveMath.h"
#include "P1All100RankMath.h"
#include "P1All100RankReason.h"
#include "P1Bench.h"
#include "P1DepthPolicy.h"
#include "P1Search.h"
#include "P1MatchedFiller.h"
#include "p1_alt_profile.hpp"

#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace p1_all100_rank {
namespace {

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> active{false};
std::atomic<bool> cancelled{false};
Config config{};
Status live{};
std::array<Row, Candidates> rows{};
State pending_state = State::Running;
int64_t began_us = 0;

uint32_t random_next(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

bool valid_prefix(uint8_t position, const std::array<uint8_t, 2> &prefix) {
    if (position > 2) return false;
    for (unsigned i = 0; i < 2; ++i) {
        if (i >= position && prefix[i] != 0) return false;
        if (i < position && ((prefix[i] >> 4) > 9 ||
                             (prefix[i] & 15u) > 9)) return false;
    }
    return true;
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
        fail("p1_all100_time_cap");
        return false;
    }
    portENTER_CRITICAL(&mux);
    const uint32_t attempted = live.attempted;
    portEXIT_CRITICAL(&mux);
    if (attempted >= MaxTrials) {
        fail("p1_all100_request_cap");
        return false;
    }
    return true;
}

bool same_part(uint32_t part) {
    const p1_bench::IdentifyResult check = p1_bench::revalidate_identity();
    if (check.code == p1_bench::IdentifyCode::Ok && check.part == part)
        return true;
    fail("p1_all100_part_changed");
    return false;
}

bool capture(const p1_alt::Pin &logical,
             const p1_shuffle::Shuffle &shuffle, uint32_t spacing_us,
             uint16_t *ticks) {
    if (!ticks || !budget_ok()) return false;
    const p1_alt::Pin mapped = p1_alt::toWire(logical, shuffle);
    p1_wire::Pin wire{};
    for (unsigned i = 0; i < wire.size(); ++i) wire[i] = mapped[i];
    esp_rom_delay_us(spacing_us);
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
    ++live.attempted;
    if (good) ++live.valid;
    else if (rmt_fault) ++live.capture_faults;
    else ++live.can_faults;
    live.unexpected_frames += probe.unexpected_frames;
    live.nonstandard_replies += probe.nonstandard_reply_count;
    if (probe.authorized) ++live.positive_replies;
    portEXIT_CRITICAL(&mux);
    if (!good) {
        fail(probe.authorized ? "p1_all100_unexpected_positive" :
             probe.unexpected_frames || probe.nonstandard_reply_count ?
                 "p1_all100_bus_chatter" :
             rmt_fault ? "p1_all100_rmt_capture_fault" :
                         "p1_all100_can_reply_fault");
        return false;
    }
    *ticks = probe.ack_end_to_sof_ticks;
    return true;
}

bool matched_frames(const Config &selected,
                    const p1_shuffle::Shuffle &shuffle,
                    uint8_t candidate, uint32_t &rng,
                    p1_alt::Pin &a, p1_alt::Pin &b) {
    if (selected.position <= 2 &&
        p1_matched_filler::find_shared_bcd_tail(
            selected.position,
            selected.position ? selected.prefix.data() : nullptr,
            p1_alt::bcd(candidate), p1_alt::bcd(0),
            rng, shuffle, a, b, true))
        return true;
    fail("p1_all100_matched_filler_unavailable");
    return false;
}

bool duo(const Config &selected, const p1_shuffle::Shuffle &shuffle,
         uint8_t candidate, uint32_t &rng, double *signal) {
    p1_alt::Pin a{}, b{};
    if (!matched_frames(selected, shuffle, candidate, rng, a, b))
        return false;
    const bool a_first = (random_next(rng) & 1u) != 0;
    uint16_t ticks[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        const bool use_a = a_first ? (i == 0 || i == 3) :
                                     (i == 1 || i == 2);
        if (!capture(use_a ? a : b, shuffle, selected.spacing_us,
                     &ticks[i])) return false;
    }
    *signal = p1_adapt::abba_difference_us(
        ticks[0], ticks[1], ticks[2], ticks[3], a_first);
    return true;
}

bool run_block(const Config &selected,
               const p1_shuffle::Shuffle &shuffle, uint8_t candidate,
               uint32_t seed, double *trimmed_mean, double *median) {
    uint32_t rng = seed;
    std::array<double, DuosPerBlock> values{};
    for (unsigned i = 0; i < DuosPerBlock; ++i) {
        if (!duo(selected, shuffle, candidate, rng, &values[i]))
            return false;
        if ((i & 63u) == 0u) vTaskDelay(1);
    }
    std::sort(values.begin(), values.end());
    constexpr unsigned trim = DuosPerBlock / 10u;
    double sum = 0;
    for (unsigned i = trim; i < DuosPerBlock - trim; ++i)
        sum += values[i];
    *trimmed_mean = sum / (DuosPerBlock - 2u * trim);
    *median = (values[DuosPerBlock / 2u - 1u] +
               values[DuosPerBlock / 2u]) / 2.0;
    return true;
}

void summarize() {
    std::array<Row, Candidates> copy{};
    portENTER_CRITICAL(&mux);
    copy = rows;
    portEXIT_CRITICAL(&mux);
    std::array<p1_depth::CandidateEvidence, Candidates> evidence{};
    for (unsigned candidate = 0; candidate < Candidates; ++candidate) {
        evidence[candidate].block_mean_us = copy[candidate].block_mean_us;
        evidence[candidate].completed_blocks = static_cast<uint8_t>(
            copy[candidate].blocks[0] + copy[candidate].blocks[1]);
    }
    const p1_depth::Decision decision = p1_depth::decide(evidence);
    const bool agree = decision.pass_leader[0] ==
        decision.pass_leader[1] &&
        decision.pass_leader[0] == decision.leader;
    pending_state = decision.confident ? State::Done : State::Inconclusive;
    portENTER_CRITICAL(&mux);
    live.pass_leader = decision.pass_leader;
    live.pooled_leader = decision.leader;
    live.leaders_agree = agree;
    live.combined_top3_accepted = decision.confident;
    live.pooled_top3 = decision.top_candidates;
    live.pass_top3 = decision.pass_top_candidates;
    live.pooled_leader_pass_rank = decision.leader_pass_rank;
    live.pass_near_tie_count = decision.pass_near_tie_count;
    live.top3_overlap_count = decision.top3_overlap_count;
    live.near_tie_count = decision.near_tie_count;
    live.pooled_margin_us = decision.pooled_margin_us;
    std::snprintf(live.reason, sizeof(live.reason), "%s",
                  decision_reason(decision.reason));
    portEXIT_CRITICAL(&mux);
}

void run() {
    const Config selected = config;
    const p1_bench::IdentifyResult identity = p1_bench::identify();
    if ((identity.code != p1_bench::IdentifyCode::Ok &&
         identity.code != p1_bench::IdentifyCode::AlreadyIdentified) ||
        !identity.part ||
        (selected.expected_part && identity.part != selected.expected_part)) {
        fail("p1_all100_live_identify_failed");
        return;
    }
    if (!same_part(identity.part)) return;
    const p1_shuffle::Selection choice = p1_shuffle::select(
        identity.part, selected.manual_shuffle ? &selected.shuffle : nullptr);
    if (!choice.valid) { fail("p1_all100_shuffle_invalid"); return; }
    cem_session::Profile profile{};
    std::snprintf(profile.id, sizeof(profile.id), "%s", ProfileId);
    profile.rank_spacing_us = selected.spacing_us;
    profile.max_rank_requests = MaxTrials;
    profile.rank_policy = WorkerAffinityCpu1 ? 3 : 2;
    profile.shuffle = choice.shuffle;
    const uint32_t fingerprint =
        cem_session::profile_fingerprint(profile);
    if (!fingerprint) { fail("p1_all100_profile_invalid"); return; }
    portENTER_CRITICAL(&mux);
    live.part = identity.part;
    live.shuffle = choice.shuffle;
    live.profile_fingerprint = fingerprint;
    std::snprintf(live.shuffle_source, sizeof(live.shuffle_source), "%s",
                  choice.overridden ? "manual" :
                  choice.known_part ? "table" : "default");
    if (!live.module_id[0])
        std::snprintf(live.module_id, sizeof(live.module_id),
                      "P1-%lu", static_cast<unsigned long>(identity.part));
    portEXIT_CRITICAL(&mux);

    for (unsigned block = 0; block < BlocksPerPass; ++block) {
        for (unsigned pass = 0; pass < Passes; ++pass) {
            if (cancelled.load() || !same_part(identity.part)) return;
            uint32_t rng = esp_random() | 1u;
            std::array<uint8_t, Candidates> order{};
            for (unsigned i = 0; i < Candidates; ++i)
                order[i] = static_cast<uint8_t>(i);
            for (unsigned i = Candidates - 1; i > 0; --i)
                std::swap(order[i], order[random_next(rng) % (i + 1u)]);
            for (uint8_t candidate : order) {
                if (cancelled.load()) return;
                portENTER_CRITICAL(&mux);
                live.active_pass = static_cast<uint8_t>(pass + 1u);
                live.active_block = static_cast<uint8_t>(block + 1u);
                live.active_candidate = candidate;
                portEXIT_CRITICAL(&mux);
                double mean = 0, median = 0;
                if (!run_block(selected, choice.shuffle, candidate,
                               random_next(rng) | 1u,
                               &mean, &median)) return;
                portENTER_CRITICAL(&mux);
                Row &row = rows[candidate];
                const unsigned previous = row.blocks[pass];
                row.block_mean_us[2u * pass + block] = mean;
                row.trimmed_mean_us[pass] =
                    (row.trimmed_mean_us[pass] * previous + mean) /
                    (previous + 1u);
                row.median_us[pass] =
                    (row.median_us[pass] * previous + median) /
                    (previous + 1u);
                row.blocks[pass] = static_cast<uint8_t>(previous + 1u);
                row.pooled_mean_us =
                    (row.trimmed_mean_us[0] * row.blocks[0] +
                     row.trimmed_mean_us[1] * row.blocks[1]) /
                    (row.blocks[0] + row.blocks[1]);
                ++live.completed_cells;
                portEXIT_CRITICAL(&mux);
            }
        }
    }
    summarize();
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
                      "p1_all100_transport_release_failed");
    } else if (cancelled.load() && pending_state == State::Running) {
        live.state = State::Cancelled;
        std::snprintf(live.reason, sizeof(live.reason), "%s",
                      "operator_stop");
    } else if (pending_state == State::Running) {
        live.state = State::Error;
        std::snprintf(live.error, sizeof(live.error), "%s",
                      "rank_ended_without_decision");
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
        !valid_prefix(requested.position, requested.prefix) ||
        (requested.spacing_us != 5000 && requested.spacing_us != 1000) ||
        (requested.manual_shuffle && !p1_shuffle::valid(requested.shuffle)) ||
        !std::memchr(requested.module_id, 0, sizeof(requested.module_id)) ||
        (requested.module_id[0] &&
         !cem_session::valid_token(requested.module_id))) return false;
    config = requested;
    cancelled.store(false);
    pending_state = State::Running;
    began_us = esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    live = Status{};
    rows = decltype(rows){};
    for (unsigned i = 0; i < Candidates; ++i)
        rows[i].candidate = static_cast<uint8_t>(i);
    live.state = State::Running;
    live.session_id = esp_random() | 1u;
    std::snprintf(live.profile_id, sizeof(live.profile_id), "%s", ProfileId);
    live.position = requested.position;
    live.prefix = requested.prefix;
    live.spacing_us = requested.spacing_us;
    std::memcpy(live.module_id, requested.module_id,
                sizeof(live.module_id));
    *session_id = live.session_id;
    portEXIT_CRITICAL(&mux);
    active.store(true);
    const BaseType_t created = WorkerAffinityCpu1 ?
        xTaskCreatePinnedToCore(worker, "p1_all100_rank", 16384,
                                nullptr, 6, nullptr, 1) :
        xTaskCreate(worker, "p1_all100_rank", 16384,
                    nullptr, 6, nullptr);
    if (created != pdPASS) {
        active.store(false);
        fail("p1_all100_worker_unavailable");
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

bool page(uint32_t session_id, unsigned page_index,
          std::array<Row, PageSize> *out) {
    if (!out || !session_id || page_index >= Candidates / PageSize)
        return false;
    portENTER_CRITICAL(&mux);
    const bool match = session_id == live.session_id;
    if (match)
        for (unsigned i = 0; i < PageSize; ++i)
            (*out)[i] = rows[page_index * PageSize + i];
    portEXIT_CRITICAL(&mux);
    return match;
}

const char *state_name(State state) {
    switch (state) {
        case State::Idle: return "idle";
        case State::Running: return "running";
        case State::Done: return "done";
        case State::Inconclusive: return "inconclusive";
        case State::Cancelled: return "cancelled";
        case State::Error: return "error";
    }
    return "error";
}

} // namespace p1_all100_rank
