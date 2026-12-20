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
#include <atomic>
#include <cmath>
#include <cstdio>

namespace p1_rank_validation {
namespace {

constexpr uint16_t kBlockPairs = 500;
constexpr int64_t kDeadlineUs = 15LL * 60 * 1000 * 1000;
portMUX_TYPE pair_mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> pair_active{false};
std::atomic<bool> pair_cancel{false};
PairConfig pair_config{};
PairSummary pair_live{};
std::array<PairBlock, 20> pair_blocks{};

struct Moments {
    unsigned count = 0;
    double mean = 0;
    double m2 = 0;
    double minimum = 0;
    double maximum = 0;

    void add(double value) {
        if (count == 0) minimum = maximum = value;
        else { minimum = std::min(minimum, value);
               maximum = std::max(maximum, value); }
        ++count;
        const double delta = value - mean;
        mean += delta / count;
        m2 += delta * (value - mean);
    }

    PairBlock result() const {
        PairBlock out{};
        if (!count) return out;
        const double sd = count > 1 ? std::sqrt(m2 / (count - 1u)) : 0;
        const double margin = count > 1 ?
                1.96 * sd / std::sqrt(static_cast<double>(count)) : 0;
        out.pairs = static_cast<uint16_t>(count);
        out.mean_us = mean;
        out.sd_us = sd;
        out.ci_low_us = mean - margin;
        out.ci_high_us = mean + margin;
        out.min_us = minimum;
        out.max_us = maximum;
        return out;
    }
};

uint32_t random_next(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

bool valid_bcd(uint8_t value) {
    return (value >> 4) <= 9 && (value & 15u) <= 9;
}

void fail(const char *message) {
    portENTER_CRITICAL(&pair_mux);
    pair_live.state = State::Error;
    std::snprintf(pair_live.error, sizeof(pair_live.error), "%s", message);
    portEXIT_CRITICAL(&pair_mux);
}

bool capture(const p1_alt::Pin &logical,
             const p1_shuffle::Shuffle &shuffle, uint16_t *ack_ticks,
             uint32_t *sof_ticks) {
    if (pair_cancel.load()) return false;
    const p1_alt::Pin wire = p1_alt::toWire(logical, shuffle);
    // The controlled test uses the stable 5 ms spacing for every request.
    esp_rom_delay_us(5000);
    const p1_bench::Probe probe =
            p1_bench::authorization_trial(wire, true, 50, false);
    portENTER_CRITICAL(&pair_mux);
    ++pair_live.attempted;
    pair_live.unexpected_frames += probe.unexpected_frames;
    pair_live.nonstandard_replies += probe.nonstandard_reply_count;
    if (probe.authorized) pair_live.positive_observed = true;
    portEXIT_CRITICAL(&pair_mux);
    if (probe.authorized) { fail("positive_reply_observed"); return false; }
    if (probe.unexpected_frames || probe.nonstandard_reply_count) {
        portENTER_CRITICAL(&pair_mux);
        ++pair_live.can_faults;
        portEXIT_CRITICAL(&pair_mux);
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
        portENTER_CRITICAL(&pair_mux);
        if (capture_fault) ++pair_live.capture_faults;
        else ++pair_live.can_faults;
        portEXIT_CRITICAL(&pair_mux);
        fail(capture_fault ? "rmt_capture_or_edge_fault" :
             "can_reply_or_link_fault");
        return false;
    }
    *ack_ticks = probe.ack_end_to_sof_ticks;
    *sof_ticks = probe.request_sof_to_reply_sof_ticks;
    portENTER_CRITICAL(&pair_mux);
    ++pair_live.valid;
    portEXIT_CRITICAL(&pair_mux);
    return true;
}

void publish_block(const Moments &ack_block, const Moments &ack_overall,
                   const Moments &sof_block, const Moments &sof_overall) {
    PairBlock row = ack_block.result();
    const PairBlock total = ack_overall.result();
    const PairBlock sof_row = sof_block.result();
    const PairBlock sof_total = sof_overall.result();
    row.sof_mean_us = sof_row.mean_us;
    row.sof_sd_us = sof_row.sd_us;
    row.sof_ci_low_us = sof_row.ci_low_us;
    row.sof_ci_high_us = sof_row.ci_high_us;
    portENTER_CRITICAL(&pair_mux);
    const unsigned index = pair_live.completed_blocks;
    if (index < pair_blocks.size()) {
        pair_blocks[index] = row;
        ++pair_live.completed_blocks;
        if (row.mean_us > 0) ++pair_live.positive_blocks;
        else if (row.mean_us < 0) ++pair_live.negative_blocks;
    }
    pair_live.mean_us = total.mean_us;
    pair_live.sd_us = total.sd_us;
    pair_live.ci_low_us = total.ci_low_us;
    pair_live.ci_high_us = total.ci_high_us;
    pair_live.sof_mean_us = sof_total.mean_us;
    pair_live.sof_sd_us = sof_total.sd_us;
    pair_live.sof_ci_low_us = sof_total.ci_low_us;
    pair_live.sof_ci_high_us = sof_total.ci_high_us;
    portEXIT_CRITICAL(&pair_mux);
}

void run_pair() {
    const PairConfig config = pair_config;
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
    portENTER_CRITICAL(&pair_mux);
    pair_live.part = identity.part;
    pair_live.shuffle = selection.shuffle;
    pair_live.state = State::Running;
    portEXIT_CRITICAL(&pair_mux);
    uint32_t rng = esp_random() | 1u;
    Moments ack_overall{}, ack_block{}, sof_overall{}, sof_block{};
    for (unsigned pair = 0; pair < config.pairs; ++pair) {
        if (pair_cancel.load()) return;
        if (esp_timer_get_time() - began_us > kDeadlineUs) {
            fail("pair_holdout_deadline"); return;
        }
        if (pair && pair % (2u * kBlockPairs) == 0u) {
            const p1_bench::IdentifyResult check =
                    p1_bench::revalidate_identity();
            if (check.code != p1_bench::IdentifyCode::Ok ||
                check.part != identity.part) {
                fail("p1_live_part_changed"); return;
            }
        }
        p1_alt::Pin a{}, b{};
        if (!p1_matched_filler::find_shared_bcd_tail(
                config.position,
                config.position ? config.prefix.data() : nullptr,
                p1_alt::bcd(config.candidate_a),
                p1_alt::bcd(config.candidate_b),
                rng, selection.shuffle, a, b, false)) {
            fail("matched_filler_unavailable");
            return;
        }
        const bool a_first = (random_next(rng) & 1u) != 0;
        uint16_t ack_a = 0, ack_b = 0;
        uint32_t sof_a = 0, sof_b = 0;
        for (unsigned order = 0; order < 2; ++order) {
            const bool is_a = (order == 0) == a_first;
            if (!capture(is_a ? a : b, selection.shuffle,
                         is_a ? &ack_a : &ack_b,
                         is_a ? &sof_a : &sof_b)) return;
        }
        const double ack_delta_us =
                (static_cast<int32_t>(ack_a) - ack_b) / 80.0;
        const double sof_delta_us =
                (static_cast<int64_t>(sof_a) - sof_b) / 80.0;
        ack_overall.add(ack_delta_us);
        ack_block.add(ack_delta_us);
        sof_overall.add(sof_delta_us);
        sof_block.add(sof_delta_us);
        portENTER_CRITICAL(&pair_mux);
        pair_live.pairs_completed = static_cast<uint16_t>(pair + 1u);
        portEXIT_CRITICAL(&pair_mux);
        if (ack_block.count == kBlockPairs || pair + 1u == config.pairs) {
            publish_block(ack_block, ack_overall,
                          sof_block, sof_overall);
            ack_block = {};
            sof_block = {};
        }
        if ((pair & 31u) == 31u) vTaskDelay(1);
    }
}

void pair_worker(void *) {
    run_pair();
    const auto stopped = p1_bench::stop_checked();
    const auto bus = p2_bench::snapshot();
    portENTER_CRITICAL(&pair_mux);
    const bool completed = pair_live.state != State::Error &&
        !pair_cancel.load();
    const bool released = completed ? p1_bench::clean_exit(stopped, bus) :
                                      p1_bench::clean_failed_start(stopped, bus);
    if (!released) {
        pair_live.state = State::Error;
        std::snprintf(pair_live.error, sizeof(pair_live.error), "%s",
                      "p1_pair_transport_release_failed");
    }
    if (pair_live.state != State::Error)
        pair_live.state = pair_cancel.load() ? State::Cancelled : State::Done;
    portEXIT_CRITICAL(&pair_mux);
    pair_active.store(false);
    vTaskDelete(nullptr);
}

} // namespace

bool start_pair(const PairConfig &config) {
    if (running() || config.position > 2 ||
        config.candidate_a >= 100 || config.candidate_b >= 100 ||
        config.candidate_a == config.candidate_b ||
        config.pairs < 1 || config.pairs > 10000 ||
        (config.manual_shuffle && !p1_shuffle::valid(config.shuffle)))
        return false;
    for (unsigned i = 0; i < config.position; ++i)
        if (!valid_bcd(config.prefix[i])) return false;
    pair_config = config;
    pair_cancel.store(false);
    portENTER_CRITICAL(&pair_mux);
    pair_live = {};
    pair_blocks = {};
    pair_live.state = State::Identify;
    pair_live.position = config.position;
    pair_live.candidate_a = config.candidate_a;
    pair_live.candidate_b = config.candidate_b;
    pair_live.pairs_requested = config.pairs;
    portEXIT_CRITICAL(&pair_mux);
    pair_active.store(true);
    if (xTaskCreate(pair_worker, "p1_pair_hold", 8192, nullptr, 6, nullptr) !=
        pdPASS) {
        pair_active.store(false);
        fail("p1_pair_worker_unavailable");
        return false;
    }
    return true;
}

PairSummary pair_snapshot() {
    portENTER_CRITICAL(&pair_mux);
    const PairSummary copy = pair_live;
    portEXIT_CRITICAL(&pair_mux);
    return copy;
}

bool pair_page(uint8_t offset, PairPage &out) {
    if (offset >= 20 || offset % 10u != 0u) return false;
    portENTER_CRITICAL(&pair_mux);
    if (offset >= pair_live.completed_blocks) {
        portEXIT_CRITICAL(&pair_mux);
        return false;
    }
    out = {};
    out.offset = offset;
    out.count = static_cast<uint8_t>(std::min<unsigned>(
            10u, pair_live.completed_blocks - offset));
    for (unsigned i = 0; i < out.count; ++i)
        out.rows[i] = pair_blocks[offset + i];
    portEXIT_CRITICAL(&pair_mux);
    return true;
}

bool pair_running() { return pair_active.load(); }
void pair_request_cancel() { pair_cancel.store(true); }

} // namespace p1_rank_validation
