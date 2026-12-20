// SPDX-License-Identifier: GPL-3.0-only
#include "P1AdaptiveRank.h"
#include "P1AdaptiveMath.h"

#include "P1Bench.h"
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
#include <cmath>
#include <cstdio>
#include <cstring>

namespace p1_adapt {
namespace {

constexpr unsigned CandidateCount = 100;
constexpr unsigned PassCount = 2;
constexpr unsigned StageCount = 3;
constexpr unsigned StageDuos[StageCount] = {50, 200, 500};
constexpr unsigned StageActive[StageCount] = {100, 90, 50};
constexpr unsigned StageRetained[StageCount] = {90, 50, 2};
constexpr unsigned ControlDuos = 128;
constexpr unsigned HoldoutDuos = 5000;
constexpr unsigned HoldoutBlockDuos = 250; // 20 chronological 500-pair blocks.
constexpr int64_t DeadlineUs =
        static_cast<int64_t>(MaxRuntimeSeconds) * 1000000;
static_assert(max_trial_budget() == MaxTrials);

struct Moments {
    uint32_t n = 0;
    double mean = 0;
    double m2 = 0;
    void add(double x) {
        ++n;
        const double d = x - mean;
        mean += d / n;
        m2 += d * (x - mean);
    }
    double sd() const {
        return n > 1 ? std::sqrt(m2 / (n - 1u)) : 0;
    }
};

struct Score {
    double mean = 0;
    double sd = 0;
    uint16_t duos = 0;
    bool retained = false;
};
struct PassResult {
    std::array<Score, CandidateCount> scores{};
    std::array<uint8_t, CandidateCount> order{};
    double block_mean_us = 0;
    double block_sd_us = 0;
};
struct StageResult {
    PassResult pass[PassCount]{};
    uint8_t active_candidates = 0;
};

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> active{false};
std::atomic<bool> cancelled{false};
State pending_state = State::Running; // Published only after Stop releases CAN.
Config config{};
Summary live{};
int64_t began_us = 0;
std::array<std::array<Moments, CandidateCount>, PassCount> scores{};
std::array<StageResult, StageCount> published{};
Moments order_bias{};

uint32_t random_next(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

void error(const char *message) {
    pending_state = State::Error;
    portENTER_CRITICAL(&mux);
    std::snprintf(live.error, sizeof(live.error), "%s", message);
    portEXIT_CRITICAL(&mux);
}

void inconclusive(const char *message) {
    pending_state = State::Inconclusive;
    portENTER_CRITICAL(&mux);
    std::snprintf(live.reason, sizeof(live.reason), "%s", message);
    portEXIT_CRITICAL(&mux);
}

bool budget_ok() {
    if (cancelled.load()) return false;
    if (esp_timer_get_time() - began_us > DeadlineUs) {
        inconclusive("elapsed_time_cap");
        return false;
    }
    if (live.attempted >= MaxTrials) {
        inconclusive("authorization_trial_cap");
        return false;
    }
    return true;
}

bool capture(const p1_alt::Pin &logical,
             const p1_shuffle::Shuffle &shuffle,
             uint16_t *ack_ticks) {
    if (!budget_ok()) return false;
    const p1_alt::Pin wire = p1_alt::toWire(logical, shuffle);
    // The diagnostic uses a stable Safe spacing for both rank and holdout.
    esp_rom_delay_us(5000);
    const p1_bench::Probe probe =
            p1_bench::authorization_trial(wire, true, 50, false);
    portENTER_CRITICAL(&mux);
    ++live.attempted;
    live.unexpected_frames += probe.unexpected_frames;
    live.nonstandard_replies += probe.nonstandard_reply_count;
    if (probe.authorized) live.positive_observed = true;
    portEXIT_CRITICAL(&mux);
    if (probe.authorized) { error("positive_reply_observed"); return false; }
    if (probe.unexpected_frames || probe.nonstandard_reply_count) {
        portENTER_CRITICAL(&mux);
        ++live.can_faults;
        portEXIT_CRITICAL(&mux);
        error("unexpected_can_frame");
        return false;
    }
    const bool timing_ok = probe.timing_valid &&
            probe.frame_association_valid &&
            probe.rmt_resolution_hz == 80000000 &&
            probe.request_ack_low_ticks >= 80 &&
            probe.ack_end_to_sof_ticks > 1280 &&
            probe.request_sof_to_reply_sof_ticks >
                    probe.ack_end_to_sof_ticks &&
            probe.reply_low_to_low_ns > 0;
    if (probe.error != p1_bench::ProbeError::None ||
        !probe.reply_valid || !timing_ok) {
        const bool capture_fault =
                probe.error == p1_bench::ProbeError::CaptureFault ||
                (probe.error == p1_bench::ProbeError::None && !timing_ok);
        portENTER_CRITICAL(&mux);
        if (capture_fault) ++live.capture_faults;
        else ++live.can_faults;
        portEXIT_CRITICAL(&mux);
        error(capture_fault ? "rmt_capture_or_edge_fault" :
                              "can_reply_or_link_fault");
        return false;
    }
    *ack_ticks = probe.ack_end_to_sof_ticks;
    portENTER_CRITICAL(&mux);
    ++live.valid;
    portEXIT_CRITICAL(&mux);
    return true;
}

bool matched_frames(uint8_t a_byte, uint8_t b_byte,
                    const p1_shuffle::Shuffle &shuffle, uint32_t &rng,
                    p1_alt::Pin &a, p1_alt::Pin &b) {
    if (p1_matched_filler::find_shared_bcd_tail(
            0, nullptr, p1_alt::bcd(a_byte), p1_alt::bcd(b_byte),
            rng, shuffle, a, b, false))
        return true;
    error("matched_filler_unavailable");
    return false;
}

// One ABBA/BAAB crossover uses identical filler in four requests. A and B
// each occupy the first and second request once. The mean of two A-B paired
// differences cancels a first/second refractory effect and linear drift.
bool duo(uint8_t a_byte, uint8_t b_byte,
         const p1_shuffle::Shuffle &shuffle, uint32_t &rng,
         double *delta_us, double *order_us) {
    p1_alt::Pin a{}, b{};
    if (!matched_frames(a_byte, b_byte, shuffle, rng, a, b)) return false;
    const bool a_first = (random_next(rng) & 1u) != 0;
    uint16_t ticks[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        const bool is_a = a_first ? (i == 0 || i == 3) :
                                    (i == 1 || i == 2);
        if (!capture(is_a ? a : b, shuffle, &ticks[i])) return false;
    }
    *delta_us = abba_difference_us(ticks[0], ticks[1], ticks[2],
                                   ticks[3], a_first);
    *order_us = abba_order_bias_us(ticks[0], ticks[1],
                                  ticks[2], ticks[3]);
    order_bias.add(*order_us);
    portENTER_CRITICAL(&mux);
    live.pairs_completed += 2;
    ++live.a_first_pairs;
    ++live.b_first_pairs;
    portEXIT_CRITICAL(&mux);
    return true;
}

void shuffle_active(std::array<uint8_t, CandidateCount> &order,
                    unsigned count, uint32_t &rng) {
    for (unsigned i = count; i > 1; --i)
        std::swap(order[i - 1], order[random_next(rng) % i]);
}

bool revalidate(uint32_t part) {
    const p1_bench::IdentifyResult check = p1_bench::revalidate_identity();
    if (check.code != p1_bench::IdentifyCode::Ok || check.part != part) {
        error("p1_live_part_changed");
        return false;
    }
    return true;
}

bool run_pass(unsigned stage, unsigned pass,
              const std::array<uint8_t, CandidateCount> &active_set,
              unsigned active_count, const p1_shuffle::Shuffle &shuffle,
              uint32_t part, uint32_t &rng,
              Moments &block_noise) {
    std::array<uint8_t, CandidateCount> order = active_set;
    portENTER_CRITICAL(&mux);
    live.phase = Phase::Rank;
    live.stage = static_cast<uint8_t>(stage + 1u);
    live.pass = static_cast<uint8_t>(pass + 1u);
    portEXIT_CRITICAL(&mux);
    for (unsigned block = 0; block < StageDuos[stage]; ++block) {
        if (!budget_ok()) return false;
        if (block && block % 10u == 0u && !revalidate(part)) return false;
        shuffle_active(order, active_count, rng);
        double block_sum = 0;
        unsigned block_count = 0;
        for (unsigned i = 0; i < active_count; ++i) {
            const uint8_t candidate = order[i];
            if (candidate == 0) continue; // Public reference; no self-trial.
            portENTER_CRITICAL(&mux);
            live.candidate = candidate;
            portEXIT_CRITICAL(&mux);
            double delta = 0, order_delta = 0;
            if (!duo(candidate, 0, shuffle, rng,
                     &delta, &order_delta)) return false;
            scores[pass][candidate].add(delta);
            block_sum += delta;
            ++block_count;
            if ((live.pairs_completed & 63u) == 0u) vTaskDelay(1);
        }
        if (block_count) block_noise.add(block_sum / block_count);
    }
    return true;
}

std::array<uint8_t, CandidateCount> pooled_order(
        const std::array<uint8_t, CandidateCount> &active_set,
        unsigned active_count) {
    std::array<uint8_t, CandidateCount> order = active_set;
    std::stable_sort(order.begin(), order.begin() + active_count,
            [](uint8_t a, uint8_t b) {
        const double aa = scores[0][a].mean + scores[1][a].mean;
        const double bb = scores[0][b].mean + scores[1][b].mean;
        return aa > bb;
    });
    return order;
}

void publish_stage(unsigned stage,
                   const std::array<uint8_t, CandidateCount> &active_set,
                   unsigned active_count, const Moments block_noise[2],
                   std::array<uint8_t, CandidateCount> &next_set) {
    // Keep the ~6 KB publish buffer off the 16 KB CAN/RMT worker stack.
    static StageResult result{};
    result = StageResult{};
    result.active_candidates = static_cast<uint8_t>(active_count);
    const auto pooled = pooled_order(active_set, active_count);
    next_set = pooled;
    for (unsigned pass = 0; pass < PassCount; ++pass) {
        PassResult &p = result.pass[pass];
        p.order = active_set;
        // Pruned historical rows remain visible, after current-tier rows.
        std::stable_sort(p.order.begin(), p.order.begin() + active_count,
                [pass](uint8_t a, uint8_t b) {
            return scores[pass][a].mean > scores[pass][b].mean;
        });
        p.block_mean_us = block_noise[pass].mean;
        p.block_sd_us = block_noise[pass].sd();
        for (unsigned c = 0; c < CandidateCount; ++c) {
            p.scores[c].mean = scores[pass][c].mean;
            p.scores[c].sd = scores[pass][c].sd();
            p.scores[c].duos = static_cast<uint16_t>(scores[pass][c].n);
            p.scores[c].retained =
                    std::find(pooled.begin(),
                              pooled.begin() + StageRetained[stage],
                              static_cast<uint8_t>(c)) !=
                    pooled.begin() + StageRetained[stage];
        }
    }
    // Median empirical paired noise across sampled nonreference candidates.
    std::array<double, CandidateCount> noise{};
    unsigned noise_count = 0;
    for (unsigned i = 0; i < active_count; ++i) {
        const uint8_t c = active_set[i];
        if (c) noise[noise_count++] =
                (scores[0][c].sd() + scores[1][c].sd()) / 2.0;
    }
    std::sort(noise.begin(), noise.begin() + noise_count);
    portENTER_CRITICAL(&mux);
    published[stage] = result;
    live.completed_stages = static_cast<uint8_t>(stage + 1u);
    live.paired_sd_median_us = noise_count ? noise[noise_count / 2u] : 0;
    live.order_bias_mean_us = order_bias.mean;
    live.order_bias_sd_us = order_bias.sd();
    portEXIT_CRITICAL(&mux);
}

bool calibration(const p1_shuffle::Shuffle &shuffle, uint32_t &rng) {
    portENTER_CRITICAL(&mux);
    live.phase = Phase::Calibrate;
    portEXIT_CRITICAL(&mux);
    Moments control{};
    for (unsigned i = 0; i < ControlDuos; ++i) {
        double delta = 0, bias = 0;
        if (!duo(0, 0, shuffle, rng, &delta, &bias)) return false;
        control.add(delta);
        if ((i & 31u) == 31u) vTaskDelay(1);
    }
    portENTER_CRITICAL(&mux);
    live.control_mean_us = control.mean;
    live.control_sd_us = control.sd();
    live.order_bias_mean_us = order_bias.mean;
    live.order_bias_sd_us = order_bias.sd();
    portEXIT_CRITICAL(&mux);
    return true;
}

bool holdout(uint8_t leader, uint8_t rival,
             const p1_shuffle::Shuffle &shuffle,
             uint32_t part, uint32_t &rng) {
    portENTER_CRITICAL(&mux);
    live.phase = Phase::Holdout;
    live.holdout_candidate = leader;
    live.holdout_rival = rival;
    portEXIT_CRITICAL(&mux);
    Moments all{}, blocks{};
    unsigned positive = 0, negative = 0;
    for (unsigned block = 0; block < HoldoutDuos / HoldoutBlockDuos;
         ++block) {
        if (!revalidate(part)) return false;
        Moments current{};
        for (unsigned i = 0; i < HoldoutBlockDuos; ++i) {
            double delta = 0, bias = 0;
            if (!duo(leader, rival, shuffle, rng,
                     &delta, &bias)) return false;
            all.add(delta);
            current.add(delta);
            if ((i & 31u) == 31u) vTaskDelay(1);
        }
        blocks.add(current.mean);
        if (current.mean > 0) ++positive;
        else if (current.mean < 0) ++negative;
        portENTER_CRITICAL(&mux);
        live.holdout_pairs = static_cast<uint16_t>(all.n * 2u);
        live.holdout_mean_us = all.mean;
        live.holdout_sd_us = all.sd();
        live.holdout_block_sd_us = blocks.sd();
        live.holdout_positive_blocks = static_cast<uint8_t>(positive);
        live.holdout_negative_blocks = static_cast<uint8_t>(negative);
        portEXIT_CRITICAL(&mux);
    }
    if (!revalidate(part)) return false;
    // The t19 interval uses 20 chronological block means, not 10,000 pairs
    // treated as independent. This is exploratory pairwise support only.
    const double margin = 2.093 * blocks.sd() / std::sqrt(20.0);
    portENTER_CRITICAL(&mux);
    live.holdout_ci_low_us = blocks.mean - margin;
    live.holdout_ci_high_us = blocks.mean + margin;
    live.rank_stable = live.holdout_ci_low_us > 0;
    portEXIT_CRITICAL(&mux);
    return true;
}

void run() {
    const Config selected = config;
    const p1_bench::IdentifyResult identity = p1_bench::identify();
    if ((identity.code != p1_bench::IdentifyCode::Ok &&
         identity.code != p1_bench::IdentifyCode::AlreadyIdentified) ||
        !identity.part) {
        error("p1_live_identify_failed"); return;
    }
    if (selected.expected_part && selected.expected_part != identity.part) {
        error("p1_live_part_changed"); return;
    }
    const p1_shuffle::Selection selection = p1_shuffle::select(
            identity.part,
            selected.manual_shuffle ? &selected.shuffle : nullptr);
    if (!selection.valid) { error("invalid_p1_shuffle"); return; }
    portENTER_CRITICAL(&mux);
    live.part = identity.part;
    live.shuffle = selection.shuffle;
    std::snprintf(live.shuffle_source, sizeof(live.shuffle_source), "%s",
                  selection.overridden ? "manual" :
                  selection.known_part ? "table" : "default");
    portEXIT_CRITICAL(&mux);

    uint32_t rng = esp_random() | 1u;
    if (!calibration(selection.shuffle, rng)) return;
    std::array<uint8_t, CandidateCount> active_set{};
    for (unsigned i = 0; i < CandidateCount; ++i)
        active_set[i] = static_cast<uint8_t>(i);
    unsigned active_count = CandidateCount;
    for (unsigned stage = 0; stage < StageCount; ++stage) {
        Moments block_noise[2]{};
        for (unsigned pass = 0; pass < PassCount; ++pass) {
            if (!run_pass(stage, pass, active_set, active_count,
                          selection.shuffle, identity.part, rng,
                          block_noise[pass])) return;
        }
        std::array<uint8_t, CandidateCount> next_set{};
        publish_stage(stage, active_set, active_count,
                      block_noise, next_set);
        active_set = next_set;
        active_count = StageRetained[stage];
    }
    if (!revalidate(identity.part)) return;
    const StageResult &last = published[StageCount - 1u];
    const uint8_t first = last.pass[0].order[0];
    const uint8_t second = last.pass[1].order[0];
    portENTER_CRITICAL(&mux);
    live.leader[0] = first;
    live.leader[1] = second;
    portEXIT_CRITICAL(&mux);
    if (first != second) {
        inconclusive("independent_pass_leaders_differ");
        return;
    }
    // The rival is the highest pooled finalist other than the agreed leader.
    auto pooled = pooled_order(active_set, StageRetained[StageCount - 2u]);
    uint8_t rival = 0;
    bool found = false;
    for (unsigned i = 0; i < StageRetained[StageCount - 2u]; ++i) {
        if (pooled[i] != first) {
            rival = pooled[i];
            found = true;
            break;
        }
    }
    if (!found) { error("holdout_rival_unavailable"); return; }
    if (!holdout(first, rival, selection.shuffle, identity.part, rng)) return;
    if (!live.rank_stable) inconclusive("heldout_interval_overlaps_zero");
    else {
        pending_state = State::Done;
        portENTER_CRITICAL(&mux);
        std::snprintf(live.reason, sizeof(live.reason), "%s",
                      "pairwise_rank_supported_only");
        portEXIT_CRITICAL(&mux);
    }
}

void worker(void *) {
    run();
    const auto stopped = p1_bench::stop_checked();
    const auto bus = p2_bench::snapshot();
    const bool released = pending_state == State::Done ?
        p1_bench::clean_exit(stopped, bus) :
        p1_bench::clean_failed_start(stopped, bus);
    portENTER_CRITICAL(&mux);
    if (!released) {
        live.state = State::Error;
        std::snprintf(live.error, sizeof(live.error), "%s",
                      "p1_adapt_transport_release_failed");
    } else if (cancelled.load() && pending_state == State::Running) {
        live.state = State::Cancelled;
        std::snprintf(live.reason, sizeof(live.reason), "%s", "operator_stop");
    } else if (pending_state == State::Running) {
        live.state = State::Inconclusive;
        std::snprintf(live.reason, sizeof(live.reason), "%s",
                      "worker_ended_without_decision");
    } else live.state = pending_state;
    live.phase = Phase::Complete;
    live.elapsed_sec = static_cast<uint32_t>(
            (esp_timer_get_time() - began_us) / 1000000);
    live.order_bias_mean_us = order_bias.mean;
    live.order_bias_sd_us = order_bias.sd();
    portEXIT_CRITICAL(&mux);
    active.store(false);
    vTaskDelete(nullptr);
}

} // namespace

bool start(const Config &requested, uint32_t *session_id) {
    if (!session_id || active.load() ||
        (requested.manual_shuffle && !p1_shuffle::valid(requested.shuffle)) ||
        !std::memchr(requested.module_id, 0, sizeof(requested.module_id)))
        return false;
    config = requested;
    cancelled.store(false);
    pending_state = State::Running;
    order_bias = Moments{};
    scores = decltype(scores){};
    published = decltype(published){};
    began_us = esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    live = Summary{};
    live.session_id = esp_random() | 1u;
    live.state = State::Running;
    live.phase = Phase::Identify;
    std::memcpy(live.module_id, requested.module_id,
                sizeof(live.module_id));
    *session_id = live.session_id;
    portEXIT_CRITICAL(&mux);
    active.store(true);
    if (xTaskCreate(worker, "p1_adapt_rank", 16384, nullptr, 6, nullptr) !=
        pdPASS) {
        active.store(false);
        error("p1_adapt_worker_unavailable");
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

Summary snapshot() {
    portENTER_CRITICAL(&mux);
    Summary copy = live;
    portEXIT_CRITICAL(&mux);
    if (copy.state == State::Running && copy.session_id && began_us)
        copy.elapsed_sec = static_cast<uint32_t>(
                (esp_timer_get_time() - began_us) / 1000000);
    return copy;
}

bool page(uint32_t session_id, uint8_t stage, uint8_t pass,
          uint8_t offset, Page &out) {
    if (!session_id || stage >= StageCount || pass >= PassCount ||
        offset >= CandidateCount || offset % 20u) return false;
    portENTER_CRITICAL(&mux);
    if (session_id != live.session_id || stage >= live.completed_stages) {
        portEXIT_CRITICAL(&mux);
        return false;
    }
    const PassResult &data = published[stage].pass[pass];
    out = Page{};
    out.session_id = live.session_id;
    out.part = live.part;
    out.shuffle = live.shuffle;
    std::memcpy(out.module_id, live.module_id, sizeof(out.module_id));
    out.stage = stage;
    out.pass = pass;
    out.offset = offset;
    out.count = 20;
    out.active_candidates = published[stage].active_candidates;
    out.block_mean_us = data.block_mean_us;
    out.block_sd_us = data.block_sd_us;
    for (unsigned i = 0; i < 20; ++i) {
        const uint8_t byte = data.order[offset + i];
        const Score &score = data.scores[byte];
        out.rows[i] = {static_cast<uint8_t>(offset + i + 1u),
                       byte, score.mean, score.sd, score.duos,
                       static_cast<uint16_t>(score.duos * 2u),
                       score.retained};
    }
    portEXIT_CRITICAL(&mux);
    return true;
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

const char *phase_name(Phase phase) {
    switch (phase) {
        case Phase::Identify: return "identify";
        case Phase::Calibrate: return "calibrate";
        case Phase::Rank: return "rank";
        case Phase::Holdout: return "holdout";
        case Phase::Complete: return "complete";
    }
    return "complete";
}

} // namespace p1_adapt
