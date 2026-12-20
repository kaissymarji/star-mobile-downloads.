// SPDX-License-Identifier: GPL-3.0-only
#include "P1RankValidation.h"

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

namespace p1_rank_validation {
namespace {

constexpr unsigned kCandidates = 100;
constexpr unsigned kReference = 0;
constexpr unsigned kBlocksPerPass = 100;
constexpr unsigned kPasses = 2;
constexpr int64_t kDeadlineUs = 15LL * 60 * 1000 * 1000;

struct Moments {
    unsigned count = 0;
    double mean = 0;
    double m2 = 0;

    void add(double value) {
        ++count;
        const double delta = value - mean;
        mean += delta / count;
        m2 += delta * (value - mean);
    }
    double sd() const {
        return count > 1 ? std::sqrt(m2 / (count - 1u)) : 0;
    }
};

struct Score {
    double ack_mean_us = 0;
    double ack_sd_us = 0;
    double sof_mean_us = 0;
    double sof_sd_us = 0;
};

struct CompletedPass {
    std::array<Score, kCandidates> scores{};
    std::array<uint8_t, kCandidates> ack_order{};
    std::array<uint8_t, kCandidates> sof_order{};
    std::array<uint8_t, kCandidates> sof_rank{};
};

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> active{false};
std::atomic<bool> cancel_requested{false};
PairRankConfig worker_config{};
PairRankSummary live{};
CompletedPass completed[kPasses]{};

uint32_t random_next(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

void random_candidates(std::array<uint8_t, 99> &order,
                       uint32_t &state) {
    for (unsigned i = 0; i < order.size(); ++i)
        order[i] = static_cast<uint8_t>(i + 1u);
    for (unsigned i = order.size(); i > 1; --i)
        std::swap(order[i - 1], order[random_next(state) % i]);
}

void fail(const char *message) {
    portENTER_CRITICAL(&mux);
    live.state = State::Error;
    std::snprintf(live.error, sizeof(live.error), "%s", message);
    portEXIT_CRITICAL(&mux);
}

bool capture(const p1_alt::Pin &logical,
             const p1_shuffle::Shuffle &shuffle,
             uint16_t *ack_ticks, uint32_t *sof_ticks) {
    if (cancel_requested.load()) return false;
    const p1_alt::Pin wire = p1_alt::toWire(logical, shuffle);
    esp_rom_delay_us(5000); // Stable bounded control, independent of P1 UI tier.
    const p1_bench::Probe probe =
            p1_bench::authorization_trial(wire, true, 50, false);
    portENTER_CRITICAL(&mux);
    ++live.attempted;
    live.unexpected_frames += probe.unexpected_frames;
    live.nonstandard_replies += probe.nonstandard_reply_count;
    if (probe.authorized) live.positive_observed = true;
    portEXIT_CRITICAL(&mux);
    if (probe.authorized) { fail("positive_reply_observed"); return false; }
    if (probe.unexpected_frames || probe.nonstandard_reply_count) {
        portENTER_CRITICAL(&mux);
        ++live.can_faults;
        portEXIT_CRITICAL(&mux);
        fail("unexpected_can_frame"); return false;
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
        fail(capture_fault ? "rmt_capture_or_edge_fault" :
             "can_reply_or_link_fault");
        return false;
    }
    *ack_ticks = probe.ack_end_to_sof_ticks;
    *sof_ticks = probe.request_sof_to_reply_sof_ticks;
    portENTER_CRITICAL(&mux);
    ++live.valid;
    portEXIT_CRITICAL(&mux);
    return true;
}

bool matched_pair(uint8_t candidate,
                  const p1_shuffle::Shuffle &shuffle,
                  uint32_t &rng, p1_alt::Pin &a, p1_alt::Pin &b) {
    return p1_matched_filler::find_shared_bcd_tail(
        0, nullptr, p1_alt::bcd(candidate), p1_alt::bcd(kReference),
        rng, shuffle, a, b, true);
}

void publish_pass(unsigned pass_index,
                  const std::array<Moments, kCandidates> &ack,
                  const std::array<Moments, kCandidates> &sof) {
    CompletedPass result{};
    for (unsigned i = 0; i < kCandidates; ++i) {
        result.scores[i] = {ack[i].mean, ack[i].sd(),
                            sof[i].mean, sof[i].sd()};
        result.ack_order[i] = static_cast<uint8_t>(i);
        result.sof_order[i] = static_cast<uint8_t>(i);
    }
    std::stable_sort(result.ack_order.begin(), result.ack_order.end(),
                     [&](uint8_t a, uint8_t b) {
        return result.scores[a].ack_mean_us >
               result.scores[b].ack_mean_us;
    });
    std::stable_sort(result.sof_order.begin(), result.sof_order.end(),
                     [&](uint8_t a, uint8_t b) {
        return result.scores[a].sof_mean_us >
               result.scores[b].sof_mean_us;
    });
    for (unsigned i = 0; i < kCandidates; ++i)
        result.sof_rank[result.sof_order[i]] =
                static_cast<uint8_t>(i + 1u);
    portENTER_CRITICAL(&mux);
    completed[pass_index] = result;
    for (unsigned i = 0; i < 10; ++i) {
        live.ack_top[pass_index][i] = result.ack_order[i];
        live.sof_top[pass_index][i] = result.sof_order[i];
    }
    live.completed_passes = static_cast<uint8_t>(pass_index + 1u);
    portEXIT_CRITICAL(&mux);
}

void run() {
    const PairRankConfig config = worker_config;
    const int64_t began_us = esp_timer_get_time();
    const p1_bench::IdentifyResult identity = p1_bench::identify();
    if ((identity.code != p1_bench::IdentifyCode::Ok &&
         identity.code != p1_bench::IdentifyCode::AlreadyIdentified) ||
        !identity.part) {
        fail("p1_live_identify_failed"); return;
    }
    if (config.expected_part && config.expected_part != identity.part) {
        fail("p1_live_part_changed"); return;
    }
    const p1_shuffle::Selection selection = p1_shuffle::select(
            identity.part, config.manual_shuffle ? &config.shuffle : nullptr);
    if (!selection.valid) { fail("invalid_p1_shuffle"); return; }
    portENTER_CRITICAL(&mux);
    live.part = identity.part;
    live.shuffle = selection.shuffle;
    live.state = State::Running;
    portEXIT_CRITICAL(&mux);

    uint32_t rng = esp_random() | 1u;
    for (unsigned pass_index = 0; pass_index < kPasses; ++pass_index) {
        std::array<Moments, kCandidates> ack{};
        std::array<Moments, kCandidates> sof{};
        portENTER_CRITICAL(&mux);
        live.pass = static_cast<uint8_t>(pass_index + 1u);
        live.block = 0;
        portEXIT_CRITICAL(&mux);
        for (unsigned block = 0; block < kBlocksPerPass; ++block) {
            if (cancel_requested.load()) return;
            if (esp_timer_get_time() - began_us > kDeadlineUs) {
                fail("pair_rank_deadline"); return;
            }
            if (block && block % 10u == 0u) {
                const p1_bench::IdentifyResult check =
                        p1_bench::revalidate_identity();
                if (check.code != p1_bench::IdentifyCode::Ok ||
                    check.part != identity.part) {
                    fail("p1_live_part_changed"); return;
                }
            }
            std::array<uint8_t, 99> order{};
            random_candidates(order, rng);
            for (uint8_t candidate : order) {
                if (cancel_requested.load()) return;
                portENTER_CRITICAL(&mux);
                live.candidate = candidate;
                portEXIT_CRITICAL(&mux);
                p1_alt::Pin a{}, b{};
                if (!matched_pair(candidate, selection.shuffle,
                                  rng, a, b)) {
                    fail("matched_filler_unavailable"); return;
                }
                const bool a_first = (random_next(rng) & 1u) != 0;
                uint16_t ack_a = 0, ack_b = 0;
                uint32_t sof_a = 0, sof_b = 0;
                for (unsigned i = 0; i < 2; ++i) {
                    const bool is_a = (i == 0) == a_first;
                    if (!capture(is_a ? a : b, selection.shuffle,
                                 is_a ? &ack_a : &ack_b,
                                 is_a ? &sof_a : &sof_b)) return;
                }
                ack[candidate].add(
                        (static_cast<int32_t>(ack_a) - ack_b) / 80.0);
                sof[candidate].add(
                        (static_cast<int64_t>(sof_a) - sof_b) / 80.0);
                portENTER_CRITICAL(&mux);
                ++live.pairs_completed;
                portEXIT_CRITICAL(&mux);
                if ((live.pairs_completed & 31u) == 0u) vTaskDelay(1);
            }
            portENTER_CRITICAL(&mux);
            live.block = static_cast<uint8_t>(block + 1u);
            portEXIT_CRITICAL(&mux);
        }
        for (unsigned candidate = 1; candidate < kCandidates; ++candidate)
            if (ack[candidate].count != kBlocksPerPass ||
                sof[candidate].count != kBlocksPerPass) {
                fail("pair_rank_incomplete_candidate"); return;
            }
        publish_pass(pass_index, ack, sof);
    }
}

void worker(void *) {
    run();
    const auto stopped = p1_bench::stop_checked();
    const auto bus = p2_bench::snapshot();
    portENTER_CRITICAL(&mux);
    const bool completed = live.state != State::Error &&
        !cancel_requested.load();
    const bool released = completed ? p1_bench::clean_exit(stopped, bus) :
                                      p1_bench::clean_failed_start(stopped, bus);
    if (!released) {
        live.state = State::Error;
        std::snprintf(live.error, sizeof(live.error), "%s",
                      "p1_pair_rank_transport_release_failed");
    }
    if (live.state != State::Error)
        live.state = cancel_requested.load() ? State::Cancelled : State::Done;
    portEXIT_CRITICAL(&mux);
    active.store(false);
    vTaskDelete(nullptr);
}

} // namespace

bool start_pair_rank(const PairRankConfig &config) {
    if (running() ||
        (config.manual_shuffle && !p1_shuffle::valid(config.shuffle)))
        return false;
    worker_config = config;
    cancel_requested.store(false);
    portENTER_CRITICAL(&mux);
    live = {};
    completed[0] = {};
    completed[1] = {};
    live.state = State::Identify;
    portEXIT_CRITICAL(&mux);
    active.store(true);
    if (xTaskCreate(worker, "p1_pair_rank", 16384, nullptr, 6, nullptr) !=
        pdPASS) {
        active.store(false);
        fail("p1_pair_rank_worker_unavailable");
        return false;
    }
    return true;
}

PairRankSummary pair_rank_snapshot() {
    portENTER_CRITICAL(&mux);
    const PairRankSummary copy = live;
    portEXIT_CRITICAL(&mux);
    return copy;
}

bool pair_rank_page(uint8_t pass, uint8_t offset, PairRankPage &out) {
    if (pass >= kPasses || offset >= kCandidates ||
        offset % 20u != 0u) return false;
    portENTER_CRITICAL(&mux);
    if (pass >= live.completed_passes) {
        portEXIT_CRITICAL(&mux);
        return false;
    }
    out = {};
    out.pass = pass;
    out.offset = offset;
    out.count = static_cast<uint8_t>(
            std::min<unsigned>(20u, kCandidates - offset));
    for (unsigned i = 0; i < out.count; ++i) {
        const uint8_t ordinal = completed[pass].ack_order[offset + i];
        const Score &score = completed[pass].scores[ordinal];
        out.rows[i] = {ordinal,
                       static_cast<uint8_t>(offset + i + 1u),
                       score.ack_mean_us, score.ack_sd_us,
                       completed[pass].sof_rank[ordinal],
                       score.sof_mean_us, score.sof_sd_us};
    }
    portEXIT_CRITICAL(&mux);
    return true;
}

bool pair_rank_running() { return active.load(); }
void pair_rank_request_cancel() { cancel_requested.store(true); }

} // namespace p1_rank_validation
