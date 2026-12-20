// SPDX-License-Identifier: GPL-3.0-only
#include "P1DepthSearch.h"

#include "CemSessionProfile.hpp"
#include "CemPhysicalBindingPolicy.h"
#include "CemGeneratedModulePolicy.h"
#include "P1DepthBranch.h"
#include "P1DepthFreshInit.h"
#include "P1DepthProfile.h"
#include "P1B3PreorderPolicy.h"
#include "P1MatchedFiller.h"
#include "P1BeamPlan.h"
#include "P1FoundPin.h"
#include "P1FramOwner.h"
#include "P1AdaptiveMath.h"
#include "P1Bench.h"
#include "P1CaptureRecovery.h"
#include "P1Search.h"
#include "RollingRate.h"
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
#include <limits>

namespace p1_depth_app {
namespace {

using p1_depth_profile::make_profile;
using p1_depth_profile::make_branch_profile;

constexpr unsigned MaxDuosPerBlock = 250;
constexpr double ScoreScale = 64.0; // 1/64 us journal resolution.
constexpr uint32_t SweepSaveInterval = 4096;
bool turbo_rank_usable = false;
uint32_t last_position_rank_calls = RankCallsPerPosition;

portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> active{false};
std::atomic<bool> cancel{false};
void (*led_tick)() = nullptr;
Config config{};
Status live{};

bool use_legacy_400k_rank() {
    return config.legacy_profile || config.legacy_beam_profile ||
           config.legacy_v7_tree_profile;
}

uint32_t active_rank_calls_per_position() {
    return use_legacy_400k_rank() ? LegacyRankCallsPerPosition :
                                    RankCallsPerPosition;
}

uint32_t calibrated_fast_rank_spacing_us() {
    if (use_legacy_400k_rank()) return LegacyFastSpacingUs;
    return turbo_rank_usable ? TurboRankSpacingUs : FastSweepSpacingUs;
}

uint32_t safe_rank_spacing_us() {
    return use_legacy_400k_rank() ? LegacyRankSpacingUs : RankSpacingUs;
}

p1_wire::Pin verified_wire{};
std::array<std::array<p1_depth::CandidateEvidence, 100>, 3> all_evidence{};
p2::IdfFramBytes fram{I2C_NUM_0};
p1_depth_journal::Journal journal{fram};
p1_beam::Store beam_store{fram};
p1_tree::Store tree_store{fram};
p1_found_pin::Store found_store{fram};
uint8_t archive_record[p1_depth_journal::ArchiveMaxBytes] = {};
uint32_t archived_generation = 0, archived_crc = 0;
struct ArchiveImport {
    p1_depth_journal::Record expected{};
    uint16_t size = 0, next = 0;
    uint32_t crc = 0;
    bool active = false;
    bool discard_unarchived = false;
    uint8_t bytes[p1_depth_journal::ArchiveMaxBytes] = {};
};
ArchiveImport archive_import{};
p1_depth_journal::Record resume_record{};
bool resuming = false;
bool branch_mode_active = false;
BranchConfig branch_config{};
uint32_t required_fingerprint = 0;
State pending = State::Starting;
int64_t began_us = 0;
uint32_t elapsed_base_seconds = 0;
RollingRate3s rolling;

uint8_t sweep_depth_after_b2(const p1_depth::Decision &decision) {
    if (config.legacy_profile || config.legacy_beam_profile)
        return p1_depth::sweepDepthAfterB2Legacy(decision);
    if (config.legacy_v7_tree_profile)
        return p1_depth::sweepDepthAfterB2(decision);
    return p1_depth::sweepDepthAfterB2Tournament(decision);
}

const char *b2_fallback_reason(const p1_depth::Decision &decision) {
    if (!decision.confident)
        return "B2_two_pass_evidence_inconclusive_depth2";
    return decision.near_tie_count == 1u &&
           decision.runner_up_lower_margin_us <= 0 ?
        "B2_block_drift_depth2" : "B2_near_tie_depth2";
}

uint64_t durable_attempts_minimum(const p1_depth_journal::Record &record) {
    if (p1_depth_journal::branch_mode(record.requested_depth))
        return record.next_suffix;
    const auto &tree = tree_store.current();
    if (p1_tree::valid(tree) && p1_tree::bound(tree, record)) {
        const bool ranking = record.phase ==
                p1_depth_journal::Phase::Rank &&
            ((tree.stage == p1_tree::Stage::RankB1 &&
              record.rank_position == 1 &&
              record.prefix[0] == tree.b0[tree.root]) ||
             (tree.stage == p1_tree::Stage::RankB2 &&
              record.rank_position == 2 &&
              record.prefix[0] == tree.b0[tree.root] &&
              record.prefix[1] == tree.b1[tree.b1_cursor]));
        const bool sweeping =
            (record.phase == p1_depth_journal::Phase::Sweep ||
             record.phase == p1_depth_journal::Phase::Incomplete ||
             record.phase == p1_depth_journal::Phase::Found ||
             record.phase == p1_depth_journal::Phase::Exhausted) &&
            p1_depth_journal::beam_sweep_position(record.rank_position) &&
            record.prefix[0] == tree.b0[tree.root] &&
            record.prefix[1] == tree.b1[tree.b1_cursor] &&
            record.active_depth ==
                (tree.stage == p1_tree::Stage::SweepDepth3 ? 3 : 2) &&
            p1_depth_journal::beam_cursor(record.rank_position) ==
                (tree.stage == p1_tree::Stage::SweepDepth3 ?
                    tree.b2_cursor :
                    p1_depth_journal::depth_value(
                        record.requested_depth) == 2 ?
                        tree.b1_cursor : 0u);
        const uint64_t cell_calls = use_legacy_400k_rank() ?
            uint64_t(record.completed_cells) * 1000u :
            record.completed_cells <= 200u ?
                uint64_t(record.completed_cells) *
                    96u :
                200ull * 96u;
        if (ranking || sweeping)
            return tree.completed_calls + (ranking ?
                cell_calls : record.next_suffix);
    }
    const uint8_t rank_position = p1_depth_journal::rank_position_value(
        record.rank_position);
    const uint64_t prior_beam =
        p1_depth_journal::beam_sweep_position(record.rank_position) ?
        static_cast<uint64_t>(p1_depth_journal::beam_cursor(
            record.rank_position)) *
            p1_depth_journal::suffix_space(record.active_depth) : 0u;
    const uint64_t cell_calls = use_legacy_400k_rank() ?
        uint64_t(record.completed_cells) * 1000u :
        record.completed_cells <= 200u ?
            uint64_t(record.completed_cells) *
                96u :
            200ull * 96u;
    return static_cast<uint64_t>(rank_position) *
               active_rank_calls_per_position() +
           cell_calls + prior_beam + record.next_suffix;
}

uint32_t elapsed_now() {
    const int64_t delta = esp_timer_get_time() - began_us;
    const uint64_t total = static_cast<uint64_t>(elapsed_base_seconds) +
        static_cast<uint64_t>(delta > 0 ? delta / 1000000 : 0);
    return total > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(total);
}

void set_fault(const char *reason, bool lockout = false) {
    pending = State::Error;
    portENTER_CRITICAL(&mux);
    std::snprintf(lockout ? live.lockout : live.fault,
                  lockout ? sizeof(live.lockout) : sizeof(live.fault),
                  "%s", reason);
    portEXIT_CRITICAL(&mux);
}

uint32_t random_next(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

std::array<uint8_t, 100> candidate_order(uint32_t seed, unsigned group) {
    std::array<uint8_t, 100> order{};
    for (unsigned i = 0; i < order.size(); ++i)
        order[i] = static_cast<uint8_t>(i);
    uint32_t rng = (seed ^ ((group + 1u) * 0x9e3779b9u)) | 1u;
    for (unsigned i = 99; i > 0; --i)
        std::swap(order[i], order[random_next(rng) % (i + 1u)]);
    return order;
}

uint32_t cell_seed(uint32_t rank_seed, unsigned group,
                   unsigned candidate) {
    return (rank_seed ^ ((group + 1u) * 0x85ebca6bu) ^
            ((candidate + 1u) * 0xc2b2ae35u)) | 1u;
}

bool same_part(uint32_t part) {
    const auto check = p1_bench::revalidate_identity();
    if (check.code == p1_bench::IdentifyCode::Ok && check.part == part &&
        (!cem_fingerprint::token_namespace(live.module_id) ||
         (check.identity_repeat_confirmed &&
          std::strcmp(check.identity_fingerprint, live.module_id) == 0)))
        return true;
    set_fault(cem_fingerprint::token_namespace(live.module_id) ?
        "p1_depth_live_fingerprint_changed_or_unavailable" :
        "p1_depth_live_part_changed", true);
    return false;
}

bool recover_same_part_after_fast_fault(uint32_t part) {
    // A Fast reply timeout invalidates the transport's cached identity.
    // Re-enter/probe live programming mode before retrying at Safe. A changed
    // electronic part is a lockout, never an automatic module swap.
    const auto check = p1_bench::revalidate_identity();
    if (check.code == p1_bench::IdentifyCode::Ok)
        return check.part == part &&
            (!cem_fingerprint::token_namespace(live.module_id) ||
             (check.identity_repeat_confirmed &&
              std::strcmp(check.identity_fingerprint, live.module_id) == 0)) ?
            true : (set_fault("p1_depth_live_identity_changed", true), false);
    const auto fresh = p1_bench::identify();
    if ((fresh.code == p1_bench::IdentifyCode::Ok ||
         fresh.code == p1_bench::IdentifyCode::AlreadyIdentified) &&
        fresh.part == part &&
        (!cem_fingerprint::token_namespace(live.module_id) ||
         (fresh.identity_repeat_confirmed &&
          std::strcmp(fresh.identity_fingerprint, live.module_id) == 0)))
        return true;
    set_fault("p1_depth_fast_reidentify_failed", true);
    return false;
}

bool clean_reply(const p1_bench::Probe &probe) {
    return probe.error == p1_bench::ProbeError::None &&
           probe.reply_valid && probe.paired_reply &&
           !probe.unexpected_frames && !probe.nonstandard_reply_count;
}

bool valid_timing(const p1_bench::Probe &probe) {
    return probe.timing_valid && probe.frame_association_valid &&
           probe.rmt_resolution_hz == 80000000 &&
           probe.request_ack_low_ticks >= 80 &&
           probe.ack_end_to_sof_ticks > 1280 &&
           probe.request_sof_to_reply_sof_ticks >
               probe.ack_end_to_sof_ticks &&
           probe.reply_low_to_low_ns > 0;
}

void account(const p1_bench::Probe &probe, bool timed) {
    portENTER_CRITICAL(&mux);
    ++live.authorization_calls;
    if (timed && (probe.error == p1_bench::ProbeError::CaptureFault ||
                  (probe.error == p1_bench::ProbeError::None &&
                   !valid_timing(probe)))) {
        ++live.capture_faults;
        if (!probe.frame_association_valid) ++live.association_faults;
    }
    else if (probe.error != p1_bench::ProbeError::None)
        ++live.can_faults;
    live.unexpected_frames += probe.unexpected_frames;
    live.nonstandard_replies += probe.nonstandard_reply_count;
    if (probe.reply_valid && probe.authorized)
        live.positive_observed = true;
    const uint64_t calls = live.authorization_calls;
    portEXIT_CRITICAL(&mux);
    if ((calls & 63u) == 0u) {
        const uint32_t rate = rolling.observe(esp_timer_get_time(), calls);
        portENTER_CRITICAL(&mux);
        live.live_rate = rate;
        portEXIT_CRITICAL(&mux);
    }
}

void record_capture_fault(const p1_bench::Probe &probe,
                          uint32_t spacing_us) {
    const char *name = p1_capture_recovery::fault_name(probe);
    portENTER_CRITICAL(&mux);
    std::snprintf(live.last_capture_fault,
                  sizeof(live.last_capture_fault), "%s", name);
    portEXIT_CRITICAL(&mux);
    std::printf("# P1 DEPTH CAPTURE subtype=%s spacing_us=%lu "
                "ack_ticks=%u gap_ticks=%u reply_sof_ticks=%u "
                "symbols=%u reply_wait_us=%lu\n", name,
                static_cast<unsigned long>(spacing_us),
                probe.request_ack_low_ticks, probe.ack_end_to_sof_ticks,
                probe.reply_sof_low_ticks, probe.rmt_symbols,
                static_cast<unsigned long>(probe.reply_wait_us));
}

bool confirm_positive(const p1_wire::Pin &wire, uint32_t part,
                      const p1_shuffle::Shuffle &shuffle,
                      const p1_bench::Probe &first) {
    // A paired positive CAN reply wins over a parallel RMT capture fault,
    // but never over stray traffic, changed identity, or a failed repeat.
    if (!first.reply_valid || !first.paired_reply || !first.authorized ||
        first.unexpected_frames || first.nonstandard_reply_count) {
        set_fault("p1_positive_nonstandard_or_unpaired");
        return false;
    }
    if (!same_part(part)) return false;
    esp_rom_delay_us(SafeSweepSpacingUs);
    const auto second = p1_bench::authorization_trial(wire, false, 1000,
                                                      false);
    account(second, false);
    if (!clean_reply(second) || !second.authorized ||
        !p1_shuffle::valid(shuffle) ||
        (config.manual_shuffle && config.shuffle != shuffle) ||
        live.shuffle != shuffle) {
        set_fault("p1_positive_repeat_not_verified");
        return false;
    }
    portENTER_CRITICAL(&mux);
    verified_wire = wire;
    live.pin_verified = true;
    portEXIT_CRITICAL(&mux);
    pending = State::Found;
    return true;
}

enum class TrialResult : uint8_t { Negative, Found, Fault };

TrialResult timed_trial(const p1_alt::Pin &logical,
                        const p1_shuffle::Shuffle &shuffle, uint32_t part,
                        uint16_t *ticks,
                        uint32_t spacing_us = RankSpacingUs,
                        bool allow_fallback = false) {
    const auto mapped = p1_alt::toWire(logical, shuffle);
    p1_wire::Pin wire{};
    for (unsigned i = 0; i < 6; ++i) wire[i] = mapped[i];
    esp_rom_delay_us(spacing_us);
    auto probe = p1_bench::authorization_trial(wire, true, 50, false);
    account(probe, true);
    if (probe.reply_valid && probe.authorized)
        return confirm_positive(wire, part, shuffle, probe) ?
               TrialResult::Found : TrialResult::Fault;
    bool timing_ok = valid_timing(probe);
    if (probe.error == p1_bench::ProbeError::CaptureFault ||
        (probe.error == p1_bench::ProbeError::None && !timing_ok))
        record_capture_fault(probe, spacing_us);
    if (!cancel.load() &&
        p1_capture_recovery::retryable(probe, timing_ok)) {
        // The CAN reply was a paired, canonical rejection. Discard only its
        // faulty RMT sample, re-arm RX, and retry this same wire candidate at
        // the same spacing. No rank cell or sweep offset is advanced here.
        if (!p1_bench::reset_capture()) {
            std::printf("# P1 DEPTH CAPTURE reset_failed "
                        "after=%s\n",
                        p1_capture_recovery::fault_name(probe));
            set_fault("p1_rank_rmt_reset_failed");
            return TrialResult::Fault;
        }
        portENTER_CRITICAL(&mux);
        ++live.capture_retries;
        portEXIT_CRITICAL(&mux);
        esp_rom_delay_us(spacing_us);
        probe = p1_bench::authorization_trial(wire, true, 50, false);
        account(probe, true);
        if (probe.reply_valid && probe.authorized)
            return confirm_positive(wire, part, shuffle, probe) ?
                   TrialResult::Found : TrialResult::Fault;
        timing_ok = valid_timing(probe);
        if (probe.error == p1_bench::ProbeError::CaptureFault ||
            (probe.error == p1_bench::ProbeError::None && !timing_ok))
            record_capture_fault(probe, spacing_us);
    }
    if (!clean_reply(probe) || !timing_ok) {
        if (!allow_fallback || probe.unexpected_frames ||
            probe.nonstandard_reply_count)
            set_fault(probe.unexpected_frames ||
                      probe.nonstandard_reply_count ?
                      "p1_rank_bus_chatter" :
                      !timing_ok ? "p1_rank_rmt_capture_fault" :
                                   "p1_rank_can_reply_fault");
        return TrialResult::Fault;
    }
    *ticks = probe.ack_end_to_sof_ticks;
    return TrialResult::Negative;
}

bool matched_pair(uint8_t position,
                  const std::array<uint8_t, 2> &prefix,
                  uint8_t candidate, uint32_t &rng,
                  const p1_shuffle::Shuffle &shuffle,
                  p1_alt::Pin &a, p1_alt::Pin &b) {
    if (position <= 2 &&
        p1_matched_filler::find_shared_bcd_tail(
            position, position ? prefix.data() : nullptr,
            p1_alt::bcd(candidate), p1_alt::bcd(0),
            rng, shuffle, a, b, true))
        return true;
    set_fault("p1_rank_matched_filler_unavailable");
    return false;
}

TrialResult rank_block(uint8_t position,
                       const std::array<uint8_t, 2> &prefix,
                       uint8_t candidate, uint32_t seed,
                       const p1_shuffle::Shuffle &shuffle, uint32_t part,
                       uint32_t spacing_us,
                       unsigned duos_count,
                       unsigned trim_count,
                       double *mean_out) {
    if (duos_count == 0 || duos_count > MaxDuosPerBlock ||
        2u * trim_count >= duos_count) return TrialResult::Fault;
    uint32_t rng = seed;
    std::array<double, MaxDuosPerBlock> values{};
    for (unsigned duo = 0; duo < duos_count; ++duo) {
        if (cancel.load()) return TrialResult::Fault;
        p1_alt::Pin a{}, b{};
        if (!matched_pair(position, prefix, candidate, rng, shuffle,
                          a, b)) return TrialResult::Fault;
        const bool a_first = (random_next(rng) & 1u) != 0;
        uint16_t ticks[4]{};
        for (unsigned j = 0; j < 4; ++j) {
            const bool use_a = a_first ? j == 0 || j == 3 :
                                         j == 1 || j == 2;
            const auto result = timed_trial(use_a ? a : b, shuffle,
                                            part, &ticks[j], spacing_us);
            if (result != TrialResult::Negative) return result;
        }
        values[duo] = p1_adapt::abba_difference_us(
            ticks[0], ticks[1], ticks[2], ticks[3], a_first);
        if (led_tick) led_tick();
        if ((duo & 127u) == 127u) vTaskDelay(1);
    }
    std::sort(values.begin(), values.begin() + duos_count);
    double sum = 0;
    for (unsigned i = trim_count; i < duos_count - trim_count; ++i)
        sum += values[i];
    *mean_out = sum / (duos_count - 2u * trim_count);
    return TrialResult::Negative;
}

bool quantize(double value, int16_t *out) {
    if (!out || !std::isfinite(value) ||
        value < -512.0 || value > 511.984375) return false;
    const long rounded = std::lround(value * ScoreScale);
    if (rounded < INT16_MIN || rounded > INT16_MAX) return false;
    *out = static_cast<int16_t>(rounded);
    return true;
}

void set_rank_summary(unsigned position, const p1_depth::Decision &d) {
    portENTER_CRITICAL(&mux);
    auto &row = live.rank[position];
    row.complete = true;
    live.rank_evidence_mask |= static_cast<uint8_t>(1u << position);
    row.confident = d.confident;
    row.leader = d.leader;
    row.pass_leaders = d.pass_leader;
    row.top_candidates = d.top_candidates;
    row.pass_top_candidates = d.pass_top_candidates;
    row.top_candidates_count =
        d.reason == p1_depth::RankReason::InvalidEvidence ?
            0 : p1_depth::RankedAlternates;
    row.leader_pass_rank = d.leader_pass_rank;
    row.pass_near_tie_count = d.pass_near_tie_count;
    row.top3_overlap_count = d.top3_overlap_count;
    row.near_tie_count = d.near_tie_count;
    row.pooled_margin_us = d.pooled_margin_us;
    row.reason = d.reason;
    row.min_lower_margin_us = d.min_lower_margin_us;
    portEXIT_CRITICAL(&mux);
}

// Run `rounds` shuffled equal-stuffing rounds across `active_count` candidates
// (`position <= 2`) without dynamic heap allocation, updating live progress
// and checking live CEM identity (`same_part`) every 2,500 timed frames.
bool run_tournament_rounds(
        uint8_t position,
        const std::array<uint8_t, 2> &prefix,
        const uint8_t *active_candidates,
        unsigned active_count,
        unsigned rounds,
        uint32_t seed,
        const p1_shuffle::Shuffle &shuffle,
        uint32_t part,
        uint32_t spacing_us,
        int64_t position_start,
        uint16_t progress_cell_base,
        unsigned progress_done_base,
        unsigned progress_total_work,
        uint32_t &frames_since_part_check,
        std::array<double, p1_depth::Candidates> &sum_us,
        std::array<uint32_t, p1_depth::Candidates> &sample_cnt) {
    if (!active_candidates || active_count == 0 ||
        active_count > p1_depth::Candidates || position > 2) {
        set_fault("p1_rank_tournament_args_invalid");
        return false;
    }
    uint32_t rng = seed | 1u;
    std::array<uint8_t, p1_depth::Candidates> perm{};
    std::array<double, p1_depth::Candidates> round_vals{};
    std::array<bool, p1_depth::Candidates> is_paired{};
    std::array<bool, p1_depth::Candidates> first_is_candidate{};
    std::array<p1_alt::Pin, p1_depth::Candidates> first_frame{};
    std::array<p1_alt::Pin, p1_depth::Candidates> second_frame{};
    for (unsigned i = 0; i < active_count; ++i)
        perm[i] = active_candidates[i];

    for (unsigned rnd = 0; rnd < rounds; ++rnd) {
        if (cancel.load()) return false;
        if (esp_timer_get_time() - position_start >
            static_cast<int64_t>(MaxRankSecondsPerPosition) * 1000000) {
            set_fault("p1_rank_position_time_cap");
            return false;
        }
        for (unsigned i = active_count; i > 1u; --i) {
            const unsigned j = random_next(rng) % i;
            const uint8_t tmp = perm[i - 1u];
            perm[i - 1u] = perm[j];
            perm[j] = tmp;
        }

        std::array<uint8_t, 6> base_tail{};
        for (unsigned k = 0; k < 6u; ++k)
            base_tail[k] = p1_alt::bcd(random_next(rng) % 100u);
        p1_alt::Pin ref_probe{};
        for (unsigned k = 0; k < position; ++k) ref_probe[k] = prefix[k];
        // Rotate the reference byte. A fixed 0x55 reference made B0=55 a
        // zero-step filler match on every round, biasing its trial cadence.
        ref_probe[position] = p1_alt::bcd(random_next(rng) % 100u);
        for (unsigned k = position + 1u; k < 6u; ++k)
            ref_probe[k] = base_tail[k];
        const int target_stuff =
            p1_matched_filler::frame_stuff_count(ref_probe, shuffle);

        // Prepare every filler before the first CAN request of this round.
        // Candidate-dependent stuffing search can take 0..128 steps (or a
        // paired fallback); doing it between timed trials falsely correlates
        // the measured CEM gap with the candidate number.
        for (unsigned idx = 0; idx < active_count; ++idx) {
            if ((idx & 31u) == 31u && cancel.load()) return false;
            const uint8_t cand_ord = perm[idx];
            const uint8_t cand_bcd = p1_alt::bcd(cand_ord);
            p1_alt::Pin single_pin{};
            if (p1_matched_filler::try_match_round_stuff(
                    position, position ? prefix.data() : nullptr,
                    cand_bcd, base_tail, target_stuff, shuffle,
                    single_pin, 128u)) {
                first_frame[idx] = single_pin;
                is_paired[idx] = false;
            } else {
                p1_alt::Pin a{}, b{};
                if (!p1_matched_filler::find_shared_bcd_tail(
                        position, position ? prefix.data() : nullptr,
                        cand_bcd, cand_bcd == 0x55u ? 0x25u : 0x55u,
                        rng, shuffle, a, b, true)) {
                    set_fault("p1_rank_matched_filler_unavailable");
                    return false;
                }
                const bool a_first = (random_next(rng) & 1u) != 0;
                first_frame[idx] = a_first ? a : b;
                second_frame[idx] = a_first ? b : a;
                first_is_candidate[idx] = a_first;
                is_paired[idx] = true;
            }
        }

        for (unsigned idx = 0; idx < active_count; ++idx) {
            if ((idx & 31u) == 31u && cancel.load()) return false;
            if (frames_since_part_check >= 2500u) {
                frames_since_part_check = 0;
                if (!same_part(part)) return false;
            }
            uint16_t t0 = 0;
            const auto r0 = timed_trial(first_frame[idx], shuffle,
                                        part, &t0, spacing_us);
            if (r0 != TrialResult::Negative) return false;
            ++frames_since_part_check;
            if (is_paired[idx]) {
                uint16_t t1 = 0;
                const auto r1 = timed_trial(second_frame[idx], shuffle,
                                            part, &t1, spacing_us);
                if (r1 != TrialResult::Negative) return false;
                round_vals[idx] = first_is_candidate[idx] ?
                    (static_cast<double>(t0) - static_cast<double>(t1)) / 80.0 :
                    (static_cast<double>(t1) - static_cast<double>(t0)) / 80.0;
                ++frames_since_part_check;
            } else {
                round_vals[idx] = static_cast<double>(t0) / 80.0;
            }
            if ((frames_since_part_check & 255u) == 0u) vTaskDelay(1);
        }

        p1_depth_progressive::accumulate_round_residuals(
            perm.data(), round_vals.data(), is_paired.data(),
            active_count, sum_us, sample_cnt);

        if (led_tick) led_tick();
        if (progress_total_work > 0u) {
            const unsigned done_work =
                progress_done_base + (rnd + 1u) * active_count;
            const unsigned sub_cells = std::min<unsigned>(
                99u, (done_work * 99u) / progress_total_work);
            const uint16_t ui_cells =
                static_cast<uint16_t>(progress_cell_base + sub_cells);
            portENTER_CRITICAL(&mux);
            if (ui_cells > live.rank_completed_cells)
                live.rank_completed_cells = ui_cells;
            portEXIT_CRITICAL(&mux);
        }
    }
    return true;
}

bool rank_position(p1_depth_journal::Record &record, uint32_t part,
                   const p1_shuffle::Shuffle &shuffle,
                   p1_depth::Decision *decision,
                   p1_depth::Order *pooled_order) {
    if (!decision || !pooled_order) return false;
    const int64_t position_start = esp_timer_get_time();
    const bool legacy_400k = use_legacy_400k_rank();
    const uint32_t spacing = p1_depth_journal::rank_fast(
        record.requested_depth, record.rank_position) ?
        calibrated_fast_rank_spacing_us() : safe_rank_spacing_us();
    portENTER_CRITICAL(&mux);
    live.rank_evidence_mask &= static_cast<uint8_t>(
        ~(1u << record.rank_position));
    live.rank[record.rank_position].complete = false;
    portEXIT_CRITICAL(&mux);
    auto &evidence = all_evidence[record.rank_position];
    evidence = {};
    std::array<int16_t, p1_depth_journal::ScoreCells> saved{};
    p1_depth_journal::Record loaded{};
    if (journal.load(loaded, &saved) !=
        p1_depth_journal::LoadStatus::Loaded ||
        loaded.session_id != record.session_id ||
        loaded.rank_position != record.rank_position ||
        loaded.completed_cells != record.completed_cells) {
        set_fault("p1_rank_checkpoint_reload_failed");
        return false;
    }
    portENTER_CRITICAL(&mux);
    live.rank_run_generation[record.rank_position] = journal.generation();
    live.rank_run_seed[record.rank_position] = record.rank_seed;
    live.rank_prefix[record.rank_position] = record.prefix;
    portEXIT_CRITICAL(&mux);

    if (legacy_400k) {
        for (unsigned group = 0; group < 4; ++group) {
            const auto order = candidate_order(record.rank_seed, group);
            for (unsigned slot = 0; slot < 100; ++slot) {
                if (cancel.load()) return false;
                if (esp_timer_get_time() - position_start >
                    static_cast<int64_t>(MaxRankSecondsPerPosition) * 1000000) {
                    set_fault("p1_rank_position_time_cap"); return false;
                }
                const unsigned cell = group * 100u + slot;
                const uint8_t candidate = order[slot];
                double mean = 0;
                if (cell < record.completed_cells)
                    mean = saved[cell] / ScoreScale;
                else {
                    if (cell && cell % 25u == 0u && !same_part(part))
                        return false;
                    const auto result = rank_block(record.rank_position,
                        record.prefix, candidate,
                        cell_seed(record.rank_seed, group, candidate),
                        shuffle, part, spacing,
                        p1_depth_progressive::LegacyDuosPerBlock,
                        p1_depth_progressive::LegacyTrim, &mean);
                    if (result != TrialResult::Negative) return false;
                    vTaskDelay(1);
                    int16_t score = 0;
                    if (!quantize(mean, &score) ||
                        !journal.append_score(score, elapsed_now())) {
                        set_fault("p1_rank_checkpoint_write_failed");
                        return false;
                    }
                    record = journal.current();
                    mean = score / ScoreScale;
                    portENTER_CRITICAL(&mux);
                    live.rank_completed_cells = record.completed_cells;
                    live.checkpoint_generation = journal.generation();
                    live.saved_attempts_minimum =
                        durable_attempts_minimum(record);
                    portEXIT_CRITICAL(&mux);
                }
                const unsigned policy_block = (group % 2u) * 2u + group / 2u;
                auto &entry = evidence[candidate];
                entry.block_mean_us[policy_block] = mean;
                ++entry.completed_blocks;
            }
        }
        *decision = config.legacy_profile || config.legacy_beam_profile ?
            p1_depth::decide_legacy(evidence) : p1_depth::decide(evidence);
        *pooled_order = p1_depth::pooledOrder(evidence);
        last_position_rank_calls = LegacyRankCallsPerPosition;
        set_rank_summary(record.rank_position, *decision);
        return true;
    }

    // v58 Adaptive Early-Dominance 4-Stage Equal-Stuffing Shuffled Tournament:
    //   - Clean bench CEMs (`se <= 0.78` us at 160 rounds + independent 2-pass
    //     dominance agreement): `100x160` + `56x160` + `2 x (22x140 + 8x380)` =
    //     37,200 frames/byte (~60s/byte at 613/s -> ~3.5-5.2 min total to PIN).
    //   - Broadband noisy buses or ambiguous finalists: seamlessly extends in
    //     place to the full `144,000`-frame Deep tournament budget.
    uint32_t frames_since_part_check = 0;
    uint32_t position_calls_accum = 0;
    double stage1_se_us = 99.0;
    bool stage1_fast_clean = false;
    bool stage2_fast_clean = false;
    bool pass_a_fast_dominant = false;
    uint8_t pass_a_fast_leader = 255u;

    for (unsigned group = 0; group < 4u; ++group) {
        const unsigned group_cell_begin = group * 100u;
        const unsigned group_cell_end = group_cell_begin + 100u;
        const auto order = candidate_order(record.rank_seed, group);
        std::array<double, p1_depth::Candidates> computed_means{};
        computed_means.fill(p1_depth_progressive::EliminatedScoreUs);

        if (record.completed_cells < group_cell_end) {
            std::array<double, p1_depth::Candidates> sum_us{};
            std::array<uint32_t, p1_depth::Candidates> sample_cnt{};

            if (group == 0u) {
                std::array<uint8_t, p1_depth::Candidates> all100{};
                for (unsigned i = 0; i < p1_depth::Candidates; ++i)
                    all100[i] = static_cast<uint8_t>(i);
                const unsigned fast_work =
                    p1_depth::Candidates *
                    p1_depth_progressive::Stage1FastRounds;
                if (!run_tournament_rounds(
                        record.rank_position, record.prefix,
                        all100.data(), p1_depth::Candidates,
                        p1_depth_progressive::Stage1FastRounds,
                        cell_seed(record.rank_seed, 0u, 0x91u),
                        shuffle, part, spacing, position_start,
                        0u, 0u, fast_work, frames_since_part_check,
                        sum_us, sample_cnt))
                    return false;
                position_calls_accum += fast_work;
                for (unsigned c = 0; c < p1_depth::Candidates; ++c)
                    computed_means[c] = sample_cnt[c] ?
                        (sum_us[c] / sample_cnt[c]) : 0.0;
                stage1_se_us = p1_depth_progressive::bulk_se_iqr(
                    computed_means.data(), p1_depth::Candidates);
                stage1_fast_clean =
                    (stage1_se_us <=
                     p1_depth_progressive::FastNoiseFloorSeThresholdUs);
                portENTER_CRITICAL(&mux);
                live.rank_calls_per_position = stage1_fast_clean ?
                    p1_depth_progressive::FastProgressiveRankCallsPerPosition :
                    RankCallsPerPosition;
                portEXIT_CRITICAL(&mux);

                if (!stage1_fast_clean) {
                    const unsigned ext_rounds =
                        p1_depth_progressive::Stage1Rounds -
                        p1_depth_progressive::Stage1FastRounds;
                    const unsigned deep_work =
                        p1_depth::Candidates *
                        p1_depth_progressive::Stage1Rounds;
                    if (!run_tournament_rounds(
                            record.rank_position, record.prefix,
                            all100.data(), p1_depth::Candidates,
                            ext_rounds,
                            cell_seed(record.rank_seed, 0u, 0x93u),
                            shuffle, part, spacing, position_start,
                            0u, fast_work, deep_work,
                            frames_since_part_check, sum_us, sample_cnt))
                        return false;
                    position_calls_accum +=
                        p1_depth::Candidates * ext_rounds;
                    for (unsigned c = 0; c < p1_depth::Candidates; ++c)
                        computed_means[c] = sample_cnt[c] ?
                            (sum_us[c] / sample_cnt[c]) : 0.0;
                }
            } else if (group == 1u) {
                const auto s2_mask =
                    p1_depth_progressive::select_stage2_survivors(evidence);
                std::array<uint8_t, p1_depth::Candidates> s2_list{};
                unsigned s2_count = 0;
                for (unsigned c = 0; c < p1_depth::Candidates; ++c)
                    if (s2_mask[c]) s2_list[s2_count++] = static_cast<uint8_t>(c);
                const unsigned first_rounds = stage1_fast_clean ?
                    p1_depth_progressive::Stage2FastRounds :
                    p1_depth_progressive::Stage2Rounds;
                const unsigned first_work = s2_count * first_rounds;
                if (!run_tournament_rounds(
                        record.rank_position, record.prefix,
                        s2_list.data(), s2_count,
                        first_rounds,
                        cell_seed(record.rank_seed, 1u, 0x92u),
                        shuffle, part, spacing, position_start,
                        100u, 0u, first_work, frames_since_part_check,
                        sum_us, sample_cnt))
                    return false;
                position_calls_accum += first_work;

                if (stage1_fast_clean) {
                    std::array<double, p1_depth::Candidates> surv_means{};
                    for (unsigned i = 0; i < s2_count; ++i) {
                        const uint8_t c = s2_list[i];
                        surv_means[i] = sample_cnt[c] ?
                            (sum_us[c] / sample_cnt[c]) : 0.0;
                    }
                    const double se1 = p1_depth_progressive::bulk_se_iqr(
                        surv_means.data(), s2_count);
                    stage2_fast_clean =
                        (se1 <=
                         p1_depth_progressive::FastNoiseFloorSeThresholdUs);
                    if (!stage2_fast_clean) {
                        portENTER_CRITICAL(&mux);
                        live.rank_calls_per_position = RankCallsPerPosition;
                        portEXIT_CRITICAL(&mux);
                        const unsigned ext_rounds =
                            p1_depth_progressive::Stage2Rounds -
                            p1_depth_progressive::Stage2FastRounds;
                        const unsigned deep_work =
                            s2_count * p1_depth_progressive::Stage2Rounds;
                        if (!run_tournament_rounds(
                                record.rank_position, record.prefix,
                                s2_list.data(), s2_count,
                                ext_rounds,
                                cell_seed(record.rank_seed, 1u, 0x94u),
                                shuffle, part, spacing, position_start,
                                100u, first_work, deep_work,
                                frames_since_part_check, sum_us, sample_cnt))
                            return false;
                        position_calls_accum += s2_count * ext_rounds;
                    }
                }

                for (unsigned c = 0; c < p1_depth::Candidates; ++c) {
                    if (s2_mask[c])
                        computed_means[c] = sample_cnt[c] ?
                            (sum_us[c] / sample_cnt[c]) : 0.0;
                    else
                        computed_means[c] =
                            p1_depth_progressive::EliminatedScoreUs;
                }
            } else {
                const auto fin_mask =
                    p1_depth_progressive::select_tournament_finalists(evidence);
                std::array<uint8_t, p1_depth::Candidates> fin_list{};
                unsigned fin_count = 0;
                for (unsigned c = 0; c < p1_depth::Candidates; ++c)
                    if (fin_mask[c]) fin_list[fin_count++] = static_cast<uint8_t>(c);

                const unsigned tier_b_keep = std::min<unsigned>(
                    fin_count, p1_depth_progressive::FinalistTierBSurvivors);
                const bool try_fast_pass = stage2_fast_clean &&
                    (group == 2u || pass_a_fast_dominant);

                const unsigned init_a_rounds = try_fast_pass ?
                    p1_depth_progressive::FinalistFastTierARounds :
                    p1_depth_progressive::FinalistTierARounds;
                const unsigned init_b_rounds = try_fast_pass ?
                    p1_depth_progressive::FinalistFastTierBRounds :
                    p1_depth_progressive::FinalistTierBRounds;
                const unsigned init_a_work = fin_count * init_a_rounds;
                const unsigned init_total_work =
                    init_a_work + tier_b_keep * init_b_rounds;

                if (!run_tournament_rounds(
                        record.rank_position, record.prefix,
                        fin_list.data(), fin_count,
                        init_a_rounds,
                        cell_seed(record.rank_seed, group, 0xa1u),
                        shuffle, part, spacing, position_start,
                        static_cast<uint16_t>(group_cell_begin),
                        0u, init_total_work, frames_since_part_check,
                        sum_us, sample_cnt))
                    return false;
                position_calls_accum += init_a_work;

                const double w_prior = stage2_fast_clean ?
                    static_cast<double>(
                        p1_depth_progressive::Stage1FastRounds +
                        p1_depth_progressive::Stage2FastRounds) :
                    static_cast<double>(
                        p1_depth_progressive::Stage1Rounds +
                        p1_depth_progressive::Stage2Rounds);
                std::array<uint8_t, p1_depth::Candidates> tier_b = fin_list;
                p1_depth_progressive::sort_ordinals_desc(
                    tier_b.data(), fin_count, [&](uint8_t c) {
                        const double prior = 0.5 *
                            (evidence[c].block_mean_us[0] +
                             evidence[c].block_mean_us[2]);
                        return (prior * w_prior + sum_us[c]) /
                               (w_prior + std::max<uint32_t>(1u, sample_cnt[c]));
                    });

                if (tier_b_keep > 0u &&
                    !run_tournament_rounds(
                        record.rank_position, record.prefix,
                        tier_b.data(), tier_b_keep,
                        init_b_rounds,
                        cell_seed(record.rank_seed, group, 0xb2u),
                        shuffle, part, spacing, position_start,
                        static_cast<uint16_t>(group_cell_begin),
                        init_a_work, init_total_work, frames_since_part_check,
                        sum_us, sample_cnt))
                    return false;
                position_calls_accum += tier_b_keep * init_b_rounds;

                std::array<uint8_t, p1_depth::Candidates> final_tier_b = tier_b;
                if (try_fast_pass && tier_b_keep >= 4u) {
                    std::array<double, p1_depth::Candidates> fast_means{};
                    for (unsigned c = 0; c < p1_depth::Candidates; ++c)
                        fast_means[c] = sample_cnt[c] ?
                            (sum_us[c] / sample_cnt[c]) : -1e9;
                    const auto dom =
                        p1_depth_progressive::evaluate_fast_pass_dominance(
                            tier_b.data(), tier_b_keep,
                            fast_means.data(), stage1_se_us);
                    const bool lock_fast = (group == 2u) ?
                        dom.dominant :
                        (dom.dominant && dom.leader == pass_a_fast_leader);
                    if (lock_fast) {
                        if (group == 2u) {
                            pass_a_fast_dominant = true;
                            pass_a_fast_leader = dom.leader;
                        }
                    } else {
                        if (group == 2u) pass_a_fast_dominant = false;
                        const unsigned ext_a =
                            p1_depth_progressive::FinalistTierARounds -
                            p1_depth_progressive::FinalistFastTierARounds;
                        const unsigned ext_b =
                            p1_depth_progressive::FinalistTierBRounds -
                            p1_depth_progressive::FinalistFastTierBRounds;
                        const unsigned deep_total =
                            fin_count *
                                p1_depth_progressive::FinalistTierARounds +
                            tier_b_keep *
                                p1_depth_progressive::FinalistTierBRounds;
                        if (!run_tournament_rounds(
                                record.rank_position, record.prefix,
                                fin_list.data(), fin_count, ext_a,
                                cell_seed(record.rank_seed, group, 0xa3u),
                                shuffle, part, spacing, position_start,
                                static_cast<uint16_t>(group_cell_begin),
                                init_total_work, deep_total,
                                frames_since_part_check, sum_us, sample_cnt))
                            return false;
                        position_calls_accum += fin_count * ext_a;

                        // Re-select Top-8 after all 22 finalists complete 480
                        // rounds so any late-rising finalist enters Tier B.
                        final_tier_b = fin_list;
                        p1_depth_progressive::sort_ordinals_desc(
                            final_tier_b.data(), fin_count, [&](uint8_t c) {
                                const double prior = 0.5 *
                                    (evidence[c].block_mean_us[0] +
                                     evidence[c].block_mean_us[2]);
                                return (prior * w_prior + sum_us[c]) /
                                       (w_prior +
                                        std::max<uint32_t>(1u, sample_cnt[c]));
                            });
                        if (!run_tournament_rounds(
                                record.rank_position, record.prefix,
                                final_tier_b.data(), tier_b_keep, ext_b,
                                cell_seed(record.rank_seed, group, 0xb4u),
                                shuffle, part, spacing, position_start,
                                static_cast<uint16_t>(group_cell_begin),
                                init_total_work + fin_count * ext_a,
                                deep_total, frames_since_part_check,
                                sum_us, sample_cnt))
                            return false;
                        position_calls_accum += tier_b_keep * ext_b;
                    }
                }

                std::array<bool, p1_depth::Candidates> in_tier_b{};
                double min_tier_b = 1e9;
                for (unsigned i = 0; i < tier_b_keep; ++i) {
                    const uint8_t c = final_tier_b[i];
                    in_tier_b[c] = true;
                    const double m = sample_cnt[c] ?
                        (sum_us[c] / sample_cnt[c]) : 0.0;
                    if (m < min_tier_b) min_tier_b = m;
                }
                if (min_tier_b > 1e8) min_tier_b = 0.0;

                for (unsigned c = 0; c < p1_depth::Candidates; ++c) {
                    if (!fin_mask[c]) {
                        computed_means[c] =
                            p1_depth_progressive::EliminatedScoreUs;
                        continue;
                    }
                    double m = sample_cnt[c] ?
                        (sum_us[c] / sample_cnt[c]) : 0.0;
                    if (!in_tier_b[c] && m >= min_tier_b)
                        m = min_tier_b - (1.0 / ScoreScale);
                    computed_means[c] = m;
                }
            }
            if (!same_part(part)) return false;
        }

        const unsigned policy_block = (group % 2u) * 2u + group / 2u;
        for (unsigned slot = 0; slot < 100u; ++slot) {
            if (cancel.load()) return false;
            const unsigned cell = group_cell_begin + slot;
            const uint8_t candidate = order[slot];
            double mean = 0.0;
            if (cell < record.completed_cells) {
                mean = saved[cell] / ScoreScale;
            } else {
                int16_t score = p1_depth_progressive::EliminatedScoreRaw;
                if (!p1_depth::isEliminatedBlock(computed_means[candidate])) {
                    const double clamped = std::max(-399.0,
                        std::min(511.0, computed_means[candidate]));
                    if (!quantize(clamped, &score)) {
                        set_fault("p1_rank_checkpoint_write_failed");
                        return false;
                    }
                }
                if (!journal.append_score(score, elapsed_now())) {
                    set_fault("p1_rank_checkpoint_write_failed");
                    return false;
                }
                record = journal.current();
                mean = score / ScoreScale;
                portENTER_CRITICAL(&mux);
                live.rank_completed_cells = record.completed_cells;
                live.checkpoint_generation = journal.generation();
                live.saved_attempts_minimum =
                    durable_attempts_minimum(record);
                portEXIT_CRITICAL(&mux);
            }
            auto &entry = evidence[candidate];
            entry.block_mean_us[policy_block] = mean;
            ++entry.completed_blocks;
        }

        // Reconstruct adaptive regime state seamlessly when replaying saved
        // FRAM groups across a mid-byte power cut.
        if (group == 0u && position_calls_accum == 0u) {
            std::array<double, p1_depth::Candidates> m0{};
            for (unsigned c = 0; c < p1_depth::Candidates; ++c)
                m0[c] = evidence[c].block_mean_us[0];
            stage1_se_us = p1_depth_progressive::bulk_se_iqr(
                m0.data(), p1_depth::Candidates);
            stage1_fast_clean =
                (stage1_se_us <=
                 p1_depth_progressive::FastNoiseFloorSeThresholdUs);
            position_calls_accum += stage1_fast_clean ?
                (p1_depth::Candidates *
                 p1_depth_progressive::Stage1FastRounds) :
                (p1_depth::Candidates *
                 p1_depth_progressive::Stage1Rounds);
        } else if (group == 1u &&
                   position_calls_accum <=
                       p1_depth::Candidates *
                       p1_depth_progressive::Stage1Rounds) {
            // Check whether Group 1 ran this boot or was replayed from FRAM.
            std::array<double, p1_depth::Candidates> surv{};
            unsigned sn = 0;
            for (unsigned c = 0; c < p1_depth::Candidates; ++c)
                if (!p1_depth::isEliminatedBlock(evidence[c].block_mean_us[2]))
                    surv[sn++] = evidence[c].block_mean_us[2];
            if (!stage2_fast_clean && stage1_fast_clean && sn >= 6u) {
                const double se1 =
                    p1_depth_progressive::bulk_se_iqr(surv.data(), sn);
                stage2_fast_clean =
                    (se1 <=
                     p1_depth_progressive::FastNoiseFloorSeThresholdUs);
            }
        } else if (group == 2u && !pass_a_fast_dominant && stage2_fast_clean) {
            std::array<uint8_t, p1_depth::Candidates> fin{};
            std::array<double, p1_depth::Candidates> pm{};
            unsigned fn = 0;
            for (unsigned c = 0; c < p1_depth::Candidates; ++c) {
                pm[c] = evidence[c].block_mean_us[1];
                if (!p1_depth::isEliminatedBlock(pm[c]))
                    fin[fn++] = static_cast<uint8_t>(c);
            }
            p1_depth_progressive::sort_ordinals_desc(
                fin.data(), fn, [&](uint8_t c) { return pm[c]; });
            const unsigned keep = std::min<unsigned>(
                fn, p1_depth_progressive::FinalistTierBSurvivors);
            if (keep >= 4u) {
                const auto dom =
                    p1_depth_progressive::evaluate_fast_pass_dominance(
                        fin.data(), keep, pm.data(), stage1_se_us);
                if (dom.dominant) {
                    pass_a_fast_dominant = true;
                    pass_a_fast_leader = dom.leader;
                }
            }
        }
    }

    last_position_rank_calls = position_calls_accum >=
            p1_depth_progressive::FastProgressiveRankCallsPerPosition ?
        position_calls_accum : active_rank_calls_per_position();
    portENTER_CRITICAL(&mux);
    live.rank_calls_per_position = last_position_rank_calls;
    portEXIT_CRITICAL(&mux);

    *decision = p1_depth::decide_tournament(evidence);
    *pooled_order = p1_depth::pooledOrder_tournament(evidence);
    set_rank_summary(record.rank_position, *decision);
    return true;
}

bool rank_with_safe_fallback(p1_depth_journal::Record &record,
        uint32_t part, const p1_shuffle::Shuffle &shuffle,
        p1_depth::Decision *decision, p1_depth::Order *order) {
    const unsigned position = record.rank_position;
    const bool fast = p1_depth_journal::rank_fast(
        record.requested_depth, position);
    const bool completed = rank_position(record, part, shuffle,
                                         decision, order);
    // In v57's 144,000-call tournament, step down from Fast to 260/s Safe ONLY
    // on real transport/RMT capture faults, never on statistical near-ties.
    const bool retry_on_weak_evidence =
        use_legacy_400k_rank() && p1_depth::needsSafeRankRetry(*decision);
    if (completed && (!fast || !retry_on_weak_evidence)) return true;
    const bool timing_or_reply_fault =
        std::strcmp(live.fault, "p1_rank_rmt_capture_fault") == 0 ||
        std::strcmp(live.fault, "p1_rank_can_reply_fault") == 0;
    if (!fast || (!completed && !timing_or_reply_fault) ||
        pending == State::Found || cancel.load() ||
        !recover_same_part_after_fast_fault(part)) return false;
    turbo_rank_usable = false;
    record.requested_depth = p1_depth_journal::with_rank_fast(
        record.requested_depth, position, false);
    record.completed_cells = 0;
    record.score_crc = 0;
    record.rank_seed = esp_random() | 1u;
    if (record.rank_seed == journal.current().rank_seed)
        record.rank_seed ^= 2u;
    record.elapsed_seconds = elapsed_now();
    if (!journal.update(record)) {
        set_fault("p1_rank_safe_restart_checkpoint_failed");
        return false;
    }
    record = journal.current();
    portENTER_CRITICAL(&mux);
    live.fault[0] = 0;
    live.rank_completed_cells = 0;
    live.rank_spacing_us = safe_rank_spacing_us();
    live.saved_attempts_minimum = durable_attempts_minimum(record);
    ++live.pacing_fallbacks;
    if (completed)
        std::snprintf(live.fallback_reason,
            sizeof(live.fallback_reason), "%s",
            "fast_two_pass_rank_inconsistent_safe_retry");
    portEXIT_CRITICAL(&mux);
    pending = State::Ranking;
    return rank_position(record, part, shuffle, decision, order);
}

p1_beam::Plan initial_beam_plan(
        const p1_depth_journal::Record &record,
        const p1_depth::Decision &decision) {
    p1_beam::Plan plan{};
    plan.part = record.part;
    plan.session = record.session_id;
    plan.fingerprint = record.profile_fingerprint;
    plan.identity_hash = p1_beam::identity_hash(record);
    plan.stage = p1_beam::Stage::RankB1;
    plan.beam_count = p1_beam::Width;
    const double leader = p1_beam::pooled_score(
        all_evidence[0][decision.leader]);
    for (unsigned i = 0; i < p1_beam::Width; ++i) {
        const uint8_t candidate = decision.top_candidates[i];
        plan.beam[i].prefix[0] = p1_alt::bcd(candidate);
        plan.beam[i].cost = p1_beam::beam_cost(0, leader,
            p1_beam::pooled_score(all_evidence[0][candidate]));
    }
    return plan;
}

p1_tree::Plan initial_tree_plan(
        const p1_depth_journal::Record &record,
        const p1_depth::Decision &decision) {
    p1_tree::Plan plan{};
    plan.part = record.part;
    plan.session = record.session_id;
    plan.fingerprint = record.profile_fingerprint;
    plan.identity_hash = p1_beam::identity_hash(record);
    plan.completed_calls = use_legacy_400k_rank() ?
        LegacyRankCallsPerPosition : last_position_rank_calls;
    for (unsigned i = 0; i < p1_beam::Width; ++i)
        plan.b0[i] = p1_alt::bcd(decision.top_candidates[i]);
    return plan;
}

void publish_tree(const p1_tree::Plan &plan) {
    portENTER_CRITICAL(&mux);
    live.beam_active = true;
    live.beam_stage = static_cast<uint8_t>(plan.stage);
    live.beam_cursor = plan.stage == p1_tree::Stage::RankB1 ?
        plan.root : plan.stage == p1_tree::Stage::RankB2 ||
        plan.stage == p1_tree::Stage::SweepDepth2 ?
        static_cast<uint8_t>(plan.root * 3u + plan.b1_cursor) :
        static_cast<uint8_t>(plan.root * 9u +
            plan.b1_cursor * 3u + plan.b2_cursor);
    live.beam_count = plan.stage == p1_tree::Stage::RankB1 ? 3u :
        plan.stage == p1_tree::Stage::RankB2 ||
        plan.stage == p1_tree::Stage::SweepDepth2 ? 9u : 27u;
    portEXIT_CRITICAL(&mux);
}

void publish_beam(const p1_beam::Plan &plan) {
    portENTER_CRITICAL(&mux);
    live.beam_active = true;
    live.beam_stage = static_cast<uint8_t>(plan.stage);
    live.beam_cursor = plan.cursor;
    live.beam_count = plan.beam_count;
    portEXIT_CRITICAL(&mux);
}

bool preflight(uint32_t part, const p1_shuffle::Shuffle &shuffle,
               bool *fast_clean) {
    if (!fast_clean) return false;
    *fast_clean = false;
    turbo_rank_usable = false;
    const uint32_t safe_us = safe_rank_spacing_us();
    const uint32_t fast_us = use_legacy_400k_rank() ?
        LegacyFastSpacingUs : FastSweepSpacingUs;
    // Live P1 CEM validation showed 80 us Turbo inter-frame gap introduces
    // 9S12 ISR phase jitter that triggers two-pass rank disagreement and
    // forces 2,500 us Safe re-runs; Auto uses 250 us Fast for clean 1-shot
    // RMT ranking while keeping 0 us Turbo for untimed sweep().
    const bool allow_turbo = !use_legacy_400k_rank() &&
        config.rank_pacing == RankPacing::Turbo;
    const unsigned max_tier =
        config.rank_pacing == RankPacing::Safe ? 1u :
        allow_turbo ? 3u : 2u;
    uint32_t rng = esp_random() | 1u;
    for (unsigned tier = 0; tier < max_tier; ++tier) {
        const uint32_t tier_us = tier == 0 ? safe_us :
            tier == 1 ? fast_us : TurboRankSpacingUs;
        for (unsigned i = 0; i < 24; ++i) {
            if (cancel.load()) return false;
            p1_alt::Pin logical{};
            for (uint8_t &byte : logical)
                byte = p1_alt::bcd(random_next(rng) % 100u);
            uint16_t ticks = 0;
            const auto result = timed_trial(logical, shuffle, part, &ticks,
                tier_us, tier != 0);
            if (result == TrialResult::Found) return false;
            if (result == TrialResult::Negative) continue;
            if (tier == 0 || pending == State::Error ||
                !recover_same_part_after_fast_fault(part)) return false;
            const uint32_t fallback_us = tier == 2 ? fast_us : safe_us;
            const auto check = timed_trial(logical, shuffle, part, &ticks,
                                           fallback_us);
            if (check != TrialResult::Negative) return false;
            portENTER_CRITICAL(&mux);
            ++live.pacing_fallbacks;
            portEXIT_CRITICAL(&mux);
            return same_part(part);
        }
        if (tier == 1) *fast_clean = true;
        if (tier == 2) turbo_rank_usable = true;
    }
    return same_part(part);
}

bool calibrate_sweep(uint32_t part,
                     const p1_shuffle::Shuffle &shuffle,
                     uint32_t *selected_spacing_us) {
    if (!selected_spacing_us) return false;
    const uint32_t safe_us = use_legacy_400k_rank() ?
        LegacyRankSpacingUs : SafeSweepSpacingUs;
    const uint32_t fast_us = use_legacy_400k_rank() ?
        LegacyFastSpacingUs : FastSweepSpacingUs;
    *selected_spacing_us = safe_us;
    const bool allow_turbo = !use_legacy_400k_rank() &&
        (config.rank_pacing == RankPacing::Auto ||
         config.rank_pacing == RankPacing::Turbo);
    const unsigned max_tier =
        config.rank_pacing == RankPacing::Safe ? 1u :
        allow_turbo ? 3u : 2u;
    uint32_t rng = esp_random() | 1u;
    uint32_t proven_us = safe_us;
    for (unsigned tier = 0; tier < max_tier; ++tier) {
        const uint32_t tier_us = tier == 0 ? safe_us :
            tier == 1 ? fast_us : TurboSweepSpacingUs;
        bool tier_ok = true;
        for (unsigned i = 0; i < 24; ++i) {
            if (cancel.load()) return false;
            p1_alt::Pin logical{};
            for (uint8_t &byte : logical)
                byte = p1_alt::bcd(random_next(rng) % 100u);
            const auto mapped = p1_alt::toWire(logical, shuffle);
            p1_wire::Pin wire{};
            for (unsigned b = 0; b < 6; ++b) wire[b] = mapped[b];
            if (tier_us) esp_rom_delay_us(tier_us);
            const auto probe = p1_bench::authorization_trial(
                wire, false, 200, false);
            account(probe, false);
            if (probe.reply_valid && probe.authorized) {
                confirm_positive(wire, part, shuffle, probe);
                return false;
            }
            if (clean_reply(probe)) continue;
            tier_ok = false;
            if (tier == 0 || probe.unexpected_frames ||
                probe.nonstandard_reply_count ||
                !recover_same_part_after_fast_fault(part)) {
                set_fault("p1_depth_sweep_preflight_fault");
                return false;
            }
            portENTER_CRITICAL(&mux);
            ++live.pacing_fallbacks;
            portEXIT_CRITICAL(&mux);
            break;
        }
        if (!tier_ok) break;
        proven_us = tier_us;
    }
    *selected_spacing_us = proven_us;
    portENTER_CRITICAL(&mux);
    live.fast_calibrated = proven_us < safe_us;
    live.sweep_spacing_us = proven_us;
    portEXIT_CRITICAL(&mux);
    return same_part(part);
}

// Fail-closed 6-duo B3 timing pre-order before a fresh SweepDepth3 leaf.
// Persists the top 11 B3 BCDs into P1B7 bytes 48..59 before Phase::Sweep
// begins, and aborts immediately on any unrecovered timing/CAN fault or
// failed live module identity check (`same_part`) so no sweep trials are sent.
bool preorder_tree_b3_or_fail(const p1_depth_journal::Record &record,
                              uint32_t part,
                              const p1_shuffle::Shuffle &shuffle,
                              p1_tree::Plan &next_plan) {
    const uint32_t safe_us = safe_rank_spacing_us();
    const uint32_t initial_us = p1_depth_journal::rank_fast(
        record.requested_depth, 2) ?
        calibrated_fast_rank_spacing_us() : safe_us;
    portENTER_CRITICAL(&mux);
    live.state = State::Ranking;
    live.rank_spacing_us = initial_us;
    portEXIT_CRITICAL(&mux);
    pending = State::Ranking;
    const uint32_t seed1 = (esp_random() ^ 0x5bd1e995u) | 1u;
    const uint32_t seed2 = (esp_random() ^ 0x9e3779b9u) | 1u;
    return p1_b3_preorder::populate_tree_leaf_or_fail(
        next_plan, shuffle, initial_us, safe_us, seed1, seed2,
        [] { return pending == State::Found; },
        [] { return cancel.load(); },
        [] {
            bool eligible = false;
            portENTER_CRITICAL(&mux);
            eligible = live.lockout[0] == '\0' &&
                (std::strcmp(live.fault, "p1_rank_rmt_capture_fault") == 0 ||
                 std::strcmp(live.fault, "p1_rank_can_reply_fault") == 0);
            portEXIT_CRITICAL(&mux);
            return eligible;
        },
        [part] { return recover_same_part_after_fast_fault(part); },
        [](uint32_t retry_spacing_us) {
            portENTER_CRITICAL(&mux);
            live.fault[0] = '\0';
            live.rank_spacing_us = retry_spacing_us;
            ++live.pacing_fallbacks;
            portEXIT_CRITICAL(&mux);
            pending = State::Ranking;
        },
        [] {
            bool has_fault = false;
            portENTER_CRITICAL(&mux);
            has_fault = live.fault[0] != '\0' || live.lockout[0] != '\0';
            portEXIT_CRITICAL(&mux);
            if (!has_fault) set_fault("p1_b3_preorder_failed");
            else pending = State::Error;
        },
        [part] { return same_part(part); },
        [part, &shuffle](const p1_alt::Pin &pin, uint32_t spacing_us,
                         uint16_t *ticks_out) {
            const auto res = timed_trial(pin, shuffle, part,
                                         ticks_out, spacing_us);
            return res == TrialResult::Negative ?
                       p1_b3_preorder::TrialOutcome::Negative :
                   res == TrialResult::Found ?
                       p1_b3_preorder::TrialOutcome::Found :
                       p1_b3_preorder::TrialOutcome::Fault;
        },
        [] { set_fault("p1_rank_matched_filler_unavailable"); },
        [](unsigned cand) {
            if (led_tick) led_tick();
            if ((cand & 15u) == 15u) vTaskDelay(1);
        });
}

bool save_offset(p1_depth_journal::Record &record, uint32_t index,
                 p1_depth_journal::Phase phase) {
    record.next_suffix = index;
    record.phase = phase;
    record.elapsed_seconds = elapsed_now();
    if (!journal.update(record)) {
        set_fault("p1_depth_checkpoint_write_failed");
        return false;
    }
    record = journal.current();
    portENTER_CRITICAL(&mux);
    live.suffix_index = index;
    live.checkpoint_generation = journal.generation();
    live.saved_attempts_minimum = durable_attempts_minimum(record);
    live.checkpoint_resumable =
        phase != p1_depth_journal::Phase::Exhausted;
    portEXIT_CRITICAL(&mux);
    return true;
}

bool sweep(p1_depth_journal::Record &record, uint32_t part,
           const p1_shuffle::Shuffle &shuffle,
           const p1_depth::Order &outer_order, uint8_t b2,
           bool more_prefix = false, bool planned_paths = false) {
    const auto slice = p1_depth::slice(record.active_depth,
        record.next_suffix, config.max_suffix_requests);
    if (slice.after_completion == p1_depth::Coverage::Invalid ||
        !p1_depth::validOrder(outer_order)) {
        set_fault("p1_depth_sweep_geometry_invalid"); return false;
    }
    p1_depth::Pin prefix{};
    prefix[0] = record.prefix[0];
    prefix[1] = record.prefix[1];
    prefix[2] = b2;
    if (!p1_depth::validBcd(prefix[0]) ||
        !p1_depth::validBcd(prefix[1]) ||
        !p1_depth::validBcd(prefix[2])) {
        set_fault("p1_depth_prefix_invalid"); return false;
    }
    portENTER_CRITICAL(&mux);
    live.state = State::Sweeping;
    live.active_depth = record.active_depth;
    live.suffix_total = slice.total;
    live.suffix_budget = config.max_suffix_requests;
    live.suffix_index = record.next_suffix;
    portEXIT_CRITICAL(&mux);
    pending = State::Sweeping;
    uint32_t active_spacing_us = use_legacy_400k_rank() ?
        LegacyRankSpacingUs : SafeSweepSpacingUs;
    const uint32_t safe_us = active_spacing_us;
    const uint32_t fast_us = use_legacy_400k_rank() ?
        LegacyFastSpacingUs : FastSweepSpacingUs;
    if (!calibrate_sweep(part, shuffle, &active_spacing_us)) return false;
    const uint32_t start = record.next_suffix;
    for (uint32_t index = start; index < slice.end_exclusive; ) {
        if (cancel.load()) {
            save_offset(record, index, p1_depth_journal::Phase::Incomplete);
            return false;
        }
        if ((index & (SweepSaveInterval - 1u)) == 0u &&
            !same_part(part)) return false;
        p1_depth::Pin logical{};
        if (!p1_depth::suffixLogicalFromValidatedOrder(
                prefix, record.active_depth, index,
                outer_order, &logical)) {
            set_fault("p1_depth_suffix_map_failed"); return false;
        }
        const auto mapped = p1_alt::toWire(logical, shuffle);
        p1_wire::Pin wire{};
        for (unsigned i = 0; i < 6; ++i) wire[i] = mapped[i];
        if (active_spacing_us) esp_rom_delay_us(active_spacing_us);
        const auto probe = p1_bench::authorization_trial(wire, false,
                                                          1000, false);
        account(probe, false);
        if (probe.reply_valid && probe.authorized) {
            if (!confirm_positive(wire, part, shuffle, probe)) return false;
            save_offset(record, index, p1_depth_journal::Phase::Sweep);
            return false;
        }
        if (!clean_reply(probe)) {
            if (probe.unexpected_frames || probe.nonstandard_reply_count) {
                set_fault("p1_depth_bus_chatter"); return false;
            }
            if (active_spacing_us >= safe_us ||
                !recover_same_part_after_fast_fault(part)) {
                set_fault("p1_depth_safe_can_reply_fault"); return false;
            }
            // Step down Turbo -> Fast -> Safe and retry this exact suffix.
            active_spacing_us = active_spacing_us < fast_us ? fast_us : safe_us;
            portENTER_CRITICAL(&mux);
            ++live.pacing_fallbacks;
            live.sweep_spacing_us = active_spacing_us;
            live.fast_calibrated = active_spacing_us < safe_us;
            portEXIT_CRITICAL(&mux);
            continue;
        }
        ++index;
        portENTER_CRITICAL(&mux);
        live.suffix_index = index;
        ++live.suffix_slice_attempted;
        portEXIT_CRITICAL(&mux);
        if ((index & (SweepSaveInterval - 1u)) == 0u &&
            !save_offset(record, index,
                         p1_depth_journal::Phase::Sweep)) return false;
        if (led_tick) led_tick();
        if ((index & 511u) == 511u) vTaskDelay(1);
    }
    const bool all_space = slice.end_exclusive == slice.total;
    if (!save_offset(record, slice.end_exclusive,
        all_space && !more_prefix ? p1_depth_journal::Phase::Exhausted :
                                   p1_depth_journal::Phase::Incomplete))
        return false;
    pending = sweep_terminal_state(all_space, more_prefix, planned_paths,
                                   record.active_depth);
    return true;
}

bool prepare_beam_rank(p1_depth_journal::Record &record,
                       const p1_beam::Plan &plan, unsigned position) {
    if (plan.cursor >= plan.beam_count ||
        record.phase != p1_depth_journal::Phase::Rank) {
        set_fault("p1_beam_rank_cursor_invalid", true); return false;
    }
    const auto &parent = plan.beam[plan.cursor].prefix;
    const bool same_parent = record.rank_position == position &&
        record.prefix[0] == parent[0] &&
        (position == 1 || record.prefix[1] == parent[1]);
    if (same_parent) return true;
    if (record.completed_cells != p1_depth_journal::ScoreCells ||
        record.rank_position > position ||
        record.rank_position + 1u < position) {
        set_fault("p1_beam_rank_transition_invalid", true); return false;
    }
    auto next = record;
    next.active_depth = p1_depth_journal::BeamRankDepthMarker;
    next.rank_position = static_cast<uint8_t>(position);
    next.prefix[0] = parent[0];
    next.prefix[1] = position == 2 ? parent[1] : 0;
    next.completed_cells = 0;
    next.score_crc = 0;
    next.rank_seed = esp_random() | 1u;
    if (next.rank_seed == record.rank_seed) next.rank_seed ^= 2u;
    next.elapsed_seconds = elapsed_now();
    if (!journal.advance_beam_parent(next)) {
        set_fault("p1_beam_rank_transition_write_failed"); return false;
    }
    record = journal.current();
    portENTER_CRITICAL(&mux);
    live.rank_position = static_cast<uint8_t>(position);
    live.rank_completed_cells = 0;
    live.checkpoint_generation = journal.generation();
    live.saved_attempts_minimum = durable_attempts_minimum(record);
    portEXIT_CRITICAL(&mux);
    return true;
}

bool prepare_beam_sweep(p1_depth_journal::Record &record,
                        const p1_beam::Plan &plan) {
    const uint8_t depth = plan.stage == p1_beam::Stage::SweepDepth2 ? 2 : 3;
    const uint8_t rank_position =
        depth == 2 && config.requested_depth == 2 ? 1 : 2;
    if (!plan.beam_count || plan.cursor >= plan.beam_count) {
        set_fault("p1_beam_sweep_cursor_invalid", true); return false;
    }
    if (record.phase == p1_depth_journal::Phase::Rank) {
        if (record.completed_cells != p1_depth_journal::ScoreCells ||
            record.rank_position != rank_position) {
            set_fault("p1_beam_sweep_rank_transition_invalid", true);
            return false;
        }
        auto next = record;
        next.phase = p1_depth_journal::Phase::Sweep;
        next.active_depth = depth;
        next.rank_position = p1_depth_journal::packed_beam_position(
            rank_position, plan.cursor);
        next.prefix[0] = plan.beam[plan.cursor].prefix[0];
        next.prefix[1] = plan.beam[plan.cursor].prefix[1];
        next.elapsed_seconds = elapsed_now();
        if (!journal.update(next)) {
            set_fault("p1_beam_sweep_transition_write_failed");
            return false;
        }
        record = journal.current();
    } else if (record.phase == p1_depth_journal::Phase::Sweep ||
               record.phase == p1_depth_journal::Phase::Incomplete) {
        if (!p1_depth_journal::beam_sweep_position(
                record.rank_position) ||
            record.active_depth != depth ||
            p1_depth_journal::rank_position_value(
                record.rank_position) != rank_position) {
            set_fault("p1_beam_sweep_checkpoint_mismatch", true);
            return false;
        }
        const uint8_t saved_cursor = p1_depth_journal::beam_cursor(
            record.rank_position);
        if (saved_cursor != plan.cursor) {
            if (saved_cursor + 1u != plan.cursor ||
                record.next_suffix != p1_depth::suffixSpace(depth)) {
                set_fault("p1_beam_sweep_cursor_mismatch", true);
                return false;
            }
            auto next = record;
            next.phase = p1_depth_journal::Phase::Sweep;
            next.rank_position = p1_depth_journal::packed_beam_position(
                rank_position, plan.cursor);
            next.prefix[0] = plan.beam[plan.cursor].prefix[0];
            next.prefix[1] = plan.beam[plan.cursor].prefix[1];
            next.next_suffix = 0;
            next.elapsed_seconds = elapsed_now();
            if (!journal.switch_beam_prefix(next)) {
                set_fault("p1_beam_sweep_cursor_write_failed");
                return false;
            }
            record = journal.current();
        }
    } else {
        set_fault("p1_beam_sweep_phase_invalid", true); return false;
    }
    if (record.prefix[0] != plan.beam[plan.cursor].prefix[0] ||
        record.prefix[1] != plan.beam[plan.cursor].prefix[1]) {
        set_fault("p1_beam_sweep_prefix_mismatch", true); return false;
    }
    portENTER_CRITICAL(&mux);
    live.active_depth = depth;
    live.suffix_index = record.next_suffix;
    live.suffix_total = p1_depth::suffixSpace(depth);
    live.checkpoint_resumable = record.next_suffix <
        p1_depth::suffixSpace(depth);
    live.checkpoint_generation = journal.generation();
    live.saved_attempts_minimum = durable_attempts_minimum(record);
    portEXIT_CRITICAL(&mux);
    return true;
}

bool run_beam(p1_depth_journal::Record &record, p1_beam::Plan &plan,
              uint32_t part, const p1_shuffle::Shuffle &shuffle) {
    publish_beam(plan);
    while (plan.stage == p1_beam::Stage::RankB1 ||
           plan.stage == p1_beam::Stage::RankB2) {
        if (cancel.load()) return false;
        const unsigned pos = plan.stage == p1_beam::Stage::RankB1 ? 1u : 2u;
        if (!prepare_beam_rank(record, plan, pos)) return false;
        portENTER_CRITICAL(&mux);
        live.state = State::Ranking;
        live.rank_position = static_cast<uint8_t>(pos);
        live.rank_completed_cells = record.completed_cells;
        live.rank_spacing_us = p1_depth_journal::rank_fast(
            record.requested_depth, pos) ?
            calibrated_fast_rank_spacing_us() : safe_rank_spacing_us();
        portEXIT_CRITICAL(&mux);
        pending = State::Ranking;
        p1_depth::Decision decision{};
        p1_depth::Order order{};
        if (!rank_with_safe_fallback(record, part, shuffle,
                                     &decision, &order)) return false;
        if (!p1_depth::canExploreTopK(decision)) {
            set_fault("p1_beam_rank_evidence_invalid"); return false;
        }
        if (pos == 1 && !decision.confident) {
            portENTER_CRITICAL(&mux);
            std::snprintf(live.fallback_reason,
                sizeof(live.fallback_reason), "%s",
                "B1_two_pass_low_confidence_topK");
            portEXIT_CRITICAL(&mux);
        }
        p1_beam::Plan next = plan;
        const bool fallback_b2 = pos == 2 &&
            sweep_depth_after_b2(decision) == 2;
        if (fallback_b2) {
            next.stage = p1_beam::Stage::SweepDepth2;
            next.cursor = 0;
            next.next_count = 0;
            next.next = {};
            portENTER_CRITICAL(&mux);
            std::snprintf(live.fallback_reason,
                sizeof(live.fallback_reason), "%s",
                b2_fallback_reason(decision));
            portEXIT_CRITICAL(&mux);
        } else {
            if (!p1_beam::append_conditional_top(next, decision,
                    all_evidence[pos], pos)) {
                set_fault("p1_beam_rank_plan_invalid"); return false;
            }
            if (next.cursor + 1u < next.beam_count) ++next.cursor;
            else {
                if (!next.next_count) {
                    set_fault("p1_beam_rank_empty_next", true); return false;
                }
                next.beam = next.next;
                next.beam_count = next.next_count;
                next.next = {};
                next.next_count = 0;
                next.cursor = 0;
                next.stage = pos == 1 ?
                    (config.requested_depth == 2 ?
                        p1_beam::Stage::SweepDepth2 :
                        p1_beam::Stage::RankB2) :
                    p1_beam::Stage::SweepDepth3;
            }
        }
        if (!p1_beam::valid(next) || !beam_store.save(next)) {
            set_fault("p1_beam_rank_plan_write_failed"); return false;
        }
        plan = next;
        publish_beam(plan);
        // The completed 400-cell log is still committed. The next loop (or
        // sweep preparation) advances the P1S5 header after the plan slot,
        // making an interrupted transition idempotent on resume.
    }
    if (!prepare_beam_sweep(record, plan)) return false;
    for (;;) {
        if (cancel.load()) return false;
        const bool more = plan.cursor + 1u < plan.beam_count;
        const uint8_t b2 = plan.stage == p1_beam::Stage::SweepDepth3 ?
            plan.beam[plan.cursor].prefix[2] : 0;
        const auto outer = p1_depth::identityOrder();
        if (!sweep(record, part, shuffle, outer, b2, more, true)) return false;
        const uint32_t total = p1_depth::suffixSpace(record.active_depth);
        if (record.next_suffix < total) {
            // An explicit maxSuffixRequests is a bounded diagnostic slice.
            // The default production run keeps the same durable session and
            // continues the next on-chip slice without another USB command.
            if (!config.auto_continue) return true;
            continue;
        }
        if (!more) return true;
        auto next_plan = plan;
        ++next_plan.cursor;
        if (!beam_store.save(next_plan)) {
            set_fault("p1_beam_next_prefix_plan_write_failed");
            return false;
        }
        plan = next_plan;
        publish_beam(plan);
        if (!prepare_beam_sweep(record, plan)) return false;
        if (!config.auto_continue) {
            pending = State::Incomplete;
            return true;
        }
    }
}

bool prepare_tree_rank(p1_depth_journal::Record &record,
                       const p1_tree::Plan &plan) {
    const uint8_t position = plan.stage == p1_tree::Stage::RankB1 ? 1 : 2;
    const uint8_t b0 = plan.b0[plan.root];
    const uint8_t b1 = position == 2 ? plan.b1[plan.b1_cursor] : 0;
    const bool same = record.phase == p1_depth_journal::Phase::Rank &&
        record.active_depth == p1_depth_journal::BeamRankDepthMarker &&
        record.rank_position == position && record.prefix[0] == b0 &&
        record.prefix[1] == b1;
    if (same) return true;
    auto next = record;
    next.phase = p1_depth_journal::Phase::Rank;
    next.active_depth = p1_depth_journal::BeamRankDepthMarker;
    next.rank_position = position;
    next.prefix = {b0, b1};
    next.completed_cells = 0;
    next.score_crc = 0;
    next.next_suffix = 0;
    next.rank_seed = esp_random() | 1u;
    if (next.rank_seed == record.rank_seed) next.rank_seed ^= 2u;
    next.elapsed_seconds = elapsed_now();
    bool committed = false;
    if (record.phase == p1_depth_journal::Phase::Rank &&
        record.completed_cells == p1_depth_journal::ScoreCells &&
        (position == record.rank_position ||
         position == record.rank_position + 1u))
        committed = journal.advance_beam_parent(next);
    else if ((record.phase == p1_depth_journal::Phase::Sweep ||
              record.phase == p1_depth_journal::Phase::Incomplete) &&
             record.next_suffix ==
                 p1_depth_journal::suffix_space(record.active_depth))
        committed = journal.return_to_beam_rank(next);
    if (!committed) {
        set_fault("p1_tree_rank_transition_invalid", true);
        return false;
    }
    record = journal.current();
    portENTER_CRITICAL(&mux);
    live.rank_position = position;
    live.rank_completed_cells = 0;
    live.checkpoint_generation = journal.generation();
    live.saved_attempts_minimum = durable_attempts_minimum(record);
    portEXIT_CRITICAL(&mux);
    return true;
}

bool prepare_tree_sweep(p1_depth_journal::Record &record,
                        const p1_tree::Plan &plan) {
    const uint8_t depth = plan.stage == p1_tree::Stage::SweepDepth3 ? 3 : 2;
    const uint8_t rank_position =
        depth == 2 && config.requested_depth == 2 ? 1 : 2;
    const uint8_t cursor = depth == 3 ? plan.b2_cursor :
        config.requested_depth == 2 ? plan.b1_cursor : 0;
    const uint8_t b0 = plan.b0[plan.root];
    const uint8_t b1 = plan.b1[plan.b1_cursor];
    if (record.phase == p1_depth_journal::Phase::Rank) {
        if (record.completed_cells != p1_depth_journal::ScoreCells ||
            record.rank_position != rank_position ||
            record.prefix[0] != b0 ||
            (rank_position == 2 && record.prefix[1] != b1)) {
            set_fault("p1_tree_sweep_rank_mismatch", true); return false;
        }
        auto next = record;
        next.phase = p1_depth_journal::Phase::Sweep;
        next.active_depth = depth;
        next.rank_position = p1_depth_journal::packed_beam_position(
            rank_position, cursor);
        next.prefix = {b0, b1};
        next.next_suffix = 0;
        next.elapsed_seconds = elapsed_now();
        if (!journal.update(next)) {
            set_fault("p1_tree_sweep_transition_failed"); return false;
        }
        record = journal.current();
    } else if (record.phase == p1_depth_journal::Phase::Sweep ||
               record.phase == p1_depth_journal::Phase::Incomplete) {
        const uint8_t saved_cursor = p1_depth_journal::beam_cursor(
            record.rank_position);
        if (!p1_depth_journal::beam_sweep_position(
                record.rank_position) ||
            p1_depth_journal::rank_position_value(
                record.rank_position) != rank_position ||
            record.active_depth != depth) {
            set_fault("p1_tree_sweep_checkpoint_mismatch", true);
            return false;
        }
        if (saved_cursor != cursor || record.prefix[0] != b0 ||
            record.prefix[1] != b1) {
            if (saved_cursor + 1u != cursor ||
                record.next_suffix != p1_depth_journal::suffix_space(depth)) {
                set_fault("p1_tree_sweep_cursor_mismatch", true);
                return false;
            }
            auto next = record;
            next.phase = p1_depth_journal::Phase::Sweep;
            next.rank_position = p1_depth_journal::packed_beam_position(
                rank_position, cursor);
            next.prefix = {b0, b1};
            next.next_suffix = 0;
            next.elapsed_seconds = elapsed_now();
            if (!journal.switch_beam_prefix(next)) {
                set_fault("p1_tree_sweep_cursor_write_failed");
                return false;
            }
            record = journal.current();
        }
    } else {
        set_fault("p1_tree_sweep_phase_invalid", true); return false;
    }
    portENTER_CRITICAL(&mux);
    live.active_depth = depth;
    live.suffix_index = record.next_suffix;
    live.suffix_total = p1_depth::suffixSpace(depth);
    live.checkpoint_resumable = record.next_suffix <
        p1_depth::suffixSpace(depth) || p1_tree::more_paths(plan);
    live.checkpoint_generation = journal.generation();
    live.saved_attempts_minimum = durable_attempts_minimum(record);
    portEXIT_CRITICAL(&mux);
    return true;
}

bool run_tree(p1_depth_journal::Record &record, p1_tree::Plan &plan,
              uint32_t part, const p1_shuffle::Shuffle &shuffle) {
    publish_tree(plan);
    for (;;) {
        if (cancel.load()) return false;
        if (plan.stage == p1_tree::Stage::RankB1 ||
            plan.stage == p1_tree::Stage::RankB2) {
            if (!prepare_tree_rank(record, plan)) return false;
            const uint8_t position = record.rank_position;
            portENTER_CRITICAL(&mux);
            live.state = State::Ranking;
            live.rank_position = position;
            live.rank_completed_cells = record.completed_cells;
            live.rank_spacing_us = p1_depth_journal::rank_fast(
                record.requested_depth, position) ?
                calibrated_fast_rank_spacing_us() : safe_rank_spacing_us();
            portEXIT_CRITICAL(&mux);
            pending = State::Ranking;
            p1_depth::Decision decision{};
            p1_depth::Order order{};
            if (!rank_with_safe_fallback(record, part, shuffle,
                                         &decision, &order)) return false;
            if (!p1_depth::canExploreTopK(decision)) {
                set_fault("p1_tree_rank_evidence_invalid"); return false;
            }
            auto next = plan;
            if (!p1_tree::after_rank(next, position, decision,
                    config.requested_depth == 2,
                    use_legacy_400k_rank() ?
                        LegacyRankCallsPerPosition :
                        last_position_rank_calls,
                    !use_legacy_400k_rank())) {
                set_fault("p1_tree_plan_write_failed"); return false;
            }
            // Freeze outer sweep priority in FRAM BEFORE prepare_tree_sweep
            // commits Phase::Sweep (next_suffix = 0). Once a branch enters
            // Phase::Sweep, plan.b3_top_count and plan.b3_top are immutable
            // across slices, stops, power cycles, and archive restores.
            if (!use_legacy_400k_rank() && position == 2) {
                if (next.stage == p1_tree::Stage::SweepDepth2) {
                    next.b3_top_count =
                        static_cast<uint8_t>(next.b3_top.size());
                    for (unsigned i = 0; i < next.b3_top.size(); ++i)
                        next.b3_top[i] = order[i];
                } else if (next.stage == p1_tree::Stage::SweepDepth3) {
                    if (!preorder_tree_b3_or_fail(record, part, shuffle, next))
                        return false;
                }
            }
            if (!p1_tree::valid(next) || !tree_store.save(next)) {
                set_fault("p1_tree_plan_write_failed"); return false;
            }
            if (position == 2 &&
                next.stage == p1_tree::Stage::SweepDepth2) {
                portENTER_CRITICAL(&mux);
                std::snprintf(live.fallback_reason,
                    sizeof(live.fallback_reason), "%s",
                    b2_fallback_reason(decision));
                portEXIT_CRITICAL(&mux);
            }
            plan = next;
            publish_tree(plan);
            continue;
        }

        if (!prepare_tree_sweep(record, plan)) return false;
        const uint32_t total = p1_depth::suffixSpace(record.active_depth);
        const bool more = p1_tree::more_paths(plan);
        if (record.next_suffix < total) {
            const uint8_t b2 = plan.stage ==
                    p1_tree::Stage::SweepDepth3 ?
                plan.b2[plan.b2_cursor] : 0;
            const p1_depth::Order outer = plan.b3_top_count > 0 ?
                p1_depth_progressive::prioritized_outer_order(
                    plan.b3_top, plan.b3_top_count) :
                p1_depth::identityOrder();
            if (!sweep(record, part, shuffle, outer, b2, more, true)) return false;
            if (record.next_suffix < total) {
                if (!config.auto_continue) return true;
                continue;
            }
        }
        if (!more) return true;
        auto next = plan;
        if (!p1_tree::after_sweep(next, total,
                config.requested_depth == 2)) {
            set_fault("p1_tree_next_parent_write_failed");
            return false;
        }
        if (!use_legacy_400k_rank() &&
            next.stage == p1_tree::Stage::SweepDepth3) {
            if (!preorder_tree_b3_or_fail(record, part, shuffle, next))
                return false;
        }
        if (!p1_tree::valid(next) || !tree_store.save(next)) {
            set_fault("p1_tree_next_parent_write_failed");
            return false;
        }
        plan = next;
        publish_tree(plan);
        if (!config.auto_continue) {
            pending = State::Incomplete;
            return true;
        }
    }
}

void run() {
    const Config selected = config;
    p1_bench::set_connection_mode(selected.obd2 ?
        p1_bench::ConnectionMode::Obd2 :
        p1_bench::ConnectionMode::Bench);
    // Invalidate any cached identity before a fresh live handshake. The USB
    // dispatcher has already rejected concurrent P1/P2/P3 workers.
    const auto initial_stop = p1_bench::stop_checked();
    if (!p1_bench::clean_failed_start(initial_stop,
                                      p2_bench::snapshot())) {
        set_fault("p1_depth_start_release_failed", true);
        return;
    }
    p1_bench::IdentifyResult identity{};
    const unsigned tries = selected.obd2 ? 1u : 3u;
    for (unsigned i = 0; i < tries && !cancel.load(); ++i) {
        identity = p1_bench::identify();
        if ((identity.code == p1_bench::IdentifyCode::Ok ||
             identity.code == p1_bench::IdentifyCode::AlreadyIdentified) &&
            identity.part) break;
        const auto retry_stop = p1_bench::stop_checked();
        if (!p1_bench::clean_failed_start(retry_stop,
                                          p2_bench::snapshot())) {
            set_fault("p1_depth_retry_release_failed", true);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (cancel.load()) return;
    if (!identity.part ||
        (identity.code != p1_bench::IdentifyCode::Ok &&
         identity.code != p1_bench::IdentifyCode::AlreadyIdentified) ||
        (selected.expected_part && selected.expected_part != identity.part)) {
        set_fault("p1_depth_live_identify_failed", true); return;
    }
    if (cem_fingerprint::token_namespace(live.module_id) &&
        (!cem_fingerprint::token_valid(live.module_id) ||
         !identity.identity_repeat_confirmed ||
         std::strcmp(identity.identity_fingerprint, live.module_id))) {
        set_fault("p1_depth_live_fingerprint_mismatch_or_unavailable", true);
        return;
    }
    if (!resuming && !branch_mode_active &&
        identity.identity_repeat_confirmed &&
        identity.identity_fingerprint[0]) {
        portENTER_CRITICAL(&mux);
        const bool token_replaced = p1_depth_fresh_init::replace_module_token(
            live.module_id, identity.identity_fingerprint);
        portEXIT_CRITICAL(&mux);
        if (!token_replaced) {
            set_fault("p1_depth_live_fingerprint_invalid", true); return;
        }
    }
    if (!same_part(identity.part)) return;
    auto choice = p1_shuffle::select(identity.part,
        selected.manual_shuffle ? &selected.shuffle : nullptr);
    if (!choice.valid) {
        set_fault("p1_depth_shuffle_invalid", true); return;
    }
    const auto profile = branch_mode_active ?
        make_branch_profile(branch_config, choice.shuffle) :
        make_profile(selected, choice.shuffle);
    const uint32_t base_fingerprint =
        cem_session::profile_fingerprint(profile);
    const uint32_t fingerprint = branch_mode_active ?
        p1_depth_branch::fingerprint(base_fingerprint,
            branch_config.origin_session_id,
            branch_config.origin_profile_fingerprint, identity.part,
            live.module_id, branch_config.depth, branch_config.prefix,
            choice.shuffle) : base_fingerprint;
    if (!fingerprint) {
        set_fault("p1_depth_profile_invalid", true); return;
    }
    portENTER_CRITICAL(&mux);
    live.part = identity.part;
    live.shuffle = choice.shuffle;
    live.profile_fingerprint = fingerprint;
    std::snprintf(live.profile_id, sizeof(live.profile_id), "%s",
                  branch_mode_active ? BranchProfileId : ProfileId);
    std::snprintf(live.shuffle_source, sizeof(live.shuffle_source), "%s",
        choice.overridden ? "manual" :
        choice.known_part ? "table" : "default");
    if (!live.module_id[0] &&
        !cem_generated_module::make_p1(identity.part, live.session_id,
                                       live.module_id)) {
        portEXIT_CRITICAL(&mux);
        set_fault("p1_depth_live_part_invalid", true); return;
    }
    portEXIT_CRITICAL(&mux);
    if (resuming) {
        if (resume_record.part != identity.part ||
            resume_record.shuffle != choice.shuffle ||
            resume_record.profile_fingerprint != fingerprint ||
            required_fingerprint != fingerprint ||
            std::strcmp(resume_record.module_id, live.module_id) ||
            std::strcmp(resume_record.profile_id,
                branch_mode_active ? BranchProfileId : ProfileId) ||
            (branch_mode_active &&
             !p1_depth_branch::resume_matches(resume_record,
                live.session_id, fingerprint,
                branch_config.origin_session_id,
                branch_config.origin_profile_fingerprint,
                identity.part, live.module_id, branch_config.depth,
                branch_config.prefix, choice.shuffle))) {
            set_fault("p1_depth_resume_identity_mismatch", true); return;
        }
        elapsed_base_seconds = resume_record.elapsed_seconds;
    } else elapsed_base_seconds = 0;
    p1_depth_journal::Record record{};
    if (resuming) record = resume_record;
    else {
        if (branch_mode_active) {
            p1_depth_journal::Record previous{};
            if (journal.load(previous) !=
                    p1_depth_journal::LoadStatus::Loaded ||
                !p1_depth_branch::origin_matches(previous,
                    branch_config.origin_session_id,
                    branch_config.origin_profile_fingerprint,
                    identity.part, live.module_id, choice.shuffle,
                    branch_config.origin_profile_id)) {
                set_fault("p1_branch_origin_checkpoint_mismatch", true);
                return;
            }
        }
        record.session_id = live.session_id;
        record.part = identity.part;
        record.profile_fingerprint = fingerprint;
        record.requested_depth = static_cast<uint8_t>(
            selected.requested_depth |
            (static_cast<uint8_t>(selected.rank_pacing) << 5) |
            (branch_mode_active ? p1_depth_journal::BranchModeBit : 0));
        record.shuffle = choice.shuffle;
        std::memcpy(record.module_id, live.module_id, sizeof(record.module_id));
        std::snprintf(record.profile_id, sizeof(record.profile_id), "%s",
            branch_mode_active ? BranchProfileId : ProfileId);
        if (branch_mode_active) {
            record.phase = p1_depth_journal::Phase::Sweep;
            record.active_depth = branch_config.depth;
            record.prefix[0] = branch_config.prefix[0];
            record.prefix[1] = branch_config.prefix[1];
            record.rank_position = branch_config.depth == 3 ?
                branch_config.prefix[2] : 0;
            record.rank_seed = branch_config.origin_session_id;
            record.score_crc = branch_config.origin_profile_fingerprint;
        } else record.rank_seed = esp_random() | 1u;
        // A positive reply can occur during the random timing preflight.
        // Commit this new session before sending any preflight trials so the
        // worker can store its verified PIN after checked CAN/RMT release.
        // The previous session was archived or explicitly discarded before
        // Start was accepted; it must never receive the new Found marker.
        const auto init_fault = p1_depth_fresh_init::begin(record,
            beam_store, tree_store, journal, [] { vTaskDelay(1); });
        if (init_fault != p1_depth_fresh_init::Fault::None) {
            set_fault(p1_depth_fresh_init::fault_name(init_fault)); return;
        }
        record = journal.current();
    }
    bool fast_rank_clean = false;
    if (!preflight(identity.part, choice.shuffle,
                   &fast_rank_clean)) return;
    if (!resuming && fast_rank_clean && !branch_mode_active) {
        for (unsigned pos = 0; pos < 3; ++pos)
            record.requested_depth = p1_depth_journal::with_rank_fast(
                record.requested_depth, pos, true);
        record.elapsed_seconds = elapsed_now();
        if (!journal.update(record)) {
            set_fault("p1_rank_pacing_checkpoint_failed"); return;
        }
        record = journal.current();
    }
    if (resuming && !branch_mode_active &&
        record.phase == p1_depth_journal::Phase::Rank &&
        p1_depth_journal::rank_fast(record.requested_depth,
                                    record.rank_position) &&
        !fast_rank_clean) {
        record.requested_depth = p1_depth_journal::with_rank_fast(
            record.requested_depth, record.rank_position, false);
        record.completed_cells = 0;
        record.score_crc = 0;
        record.rank_seed = esp_random() | 1u;
        if (record.rank_seed == journal.current().rank_seed)
            record.rank_seed ^= 2u;
        record.elapsed_seconds = elapsed_now();
        if (!journal.update(record)) {
            set_fault("p1_rank_resume_safe_restart_failed"); return;
        }
        record = journal.current();
        portENTER_CRITICAL(&mux);
        ++live.pacing_fallbacks;
        portEXIT_CRITICAL(&mux);
    }
    portENTER_CRITICAL(&mux);
    live.checkpoint_generation = journal.generation();
    live.checkpoint_resumable = true;
    live.rank_position = branch_mode_active ?
        static_cast<uint8_t>(record.active_depth - 1u) :
        p1_depth_journal::rank_position_value(record.rank_position);
    live.rank_completed_cells = record.completed_cells;
    live.active_depth = record.active_depth ==
        p1_depth_journal::BeamRankDepthMarker ? 0 : record.active_depth;
    live.suffix_index = record.next_suffix;
    live.suffix_total = p1_depth::suffixSpace(record.active_depth);
    // After reboot the earlier score pages are no longer in the current
    // FRAM cell log, but their chosen B0/B1 prefix bytes remain bound to the
    // journal. Reconstruct only the proven lock mask for the HUD.
    for (unsigned pos = 0; pos < 2 && !branch_mode_active; ++pos) {
        const bool finished = pos <
            p1_depth_journal::rank_position_value(record.rank_position) ||
            (pos == 1 && record.active_depth != 0 &&
             record.active_depth !=
                 p1_depth_journal::BeamRankDepthMarker &&
             p1_depth_journal::rank_position_value(
                 record.rank_position) == 1 &&
             record.completed_cells == 400);
        if (finished) {
            live.rank[pos] = restored_rank_selection(
                static_cast<uint8_t>(p1_depth::ordinal(record.prefix[pos])));
        }
    }
    live.saved_attempts_minimum = durable_attempts_minimum(record);
    // This excludes preflight, replayed Fast cells, retries, and verification.
    // authorization_calls is exact for the current boot; FRAM holds a lower
    // bound on durable completed work, not exact cumulative CAN requests.
    live.attempts_exact = false;
    portEXIT_CRITICAL(&mux);
    if (branch_mode_active) {
        if (record.phase != p1_depth_journal::Phase::Sweep &&
            record.phase != p1_depth_journal::Phase::Incomplete) {
            set_fault("p1_branch_resume_phase_invalid"); return;
        }
        const auto outer = p1_depth::identityOrder();
        const uint8_t b2 = record.active_depth == 3 ?
            record.rank_position : 0;
        sweep(record, identity.part, choice.shuffle, outer, b2);
        return;
    }
    p1_tree::Plan tree_plan{};
    const auto tree_load = tree_store.load(record, tree_plan);
    if (tree_load == p1_tree::Load::Unavailable ||
        tree_load == p1_tree::Load::Corrupt) {
        set_fault("p1_tree_plan_unavailable_or_corrupt", true);
        return;
    }
    if (tree_load == p1_tree::Load::Loaded) {
        if (!p1_tree::bound(tree_plan, record) ||
            (record.phase == p1_depth_journal::Phase::Rank &&
             record.rank_position == 0 &&
             record.completed_cells != p1_depth_journal::ScoreCells) ||
            (record.phase == p1_depth_journal::Phase::Rank &&
             record.rank_position > 0 &&
             record.active_depth !=
                 p1_depth_journal::BeamRankDepthMarker)) {
            set_fault("p1_tree_plan_checkpoint_mismatch", true);
            return;
        }
        run_tree(record, tree_plan, identity.part, choice.shuffle);
        return;
    }
    p1_beam::Plan beam_plan{};
    const auto beam_load = beam_store.load(record, beam_plan);
    if (beam_load == p1_beam::Load::Unavailable ||
        beam_load == p1_beam::Load::Corrupt) {
        set_fault("p1_beam_plan_unavailable_or_corrupt", true);
        return;
    }
    if (beam_load == p1_beam::Load::Loaded) {
        if (!p1_beam::bound(beam_plan, record) ||
            (record.phase == p1_depth_journal::Phase::Rank &&
             record.rank_position == 0 &&
             record.completed_cells != p1_depth_journal::ScoreCells) ||
            (record.phase == p1_depth_journal::Phase::Rank &&
             record.rank_position > 0 &&
             record.active_depth !=
                 p1_depth_journal::BeamRankDepthMarker)) {
            set_fault("p1_beam_plan_checkpoint_mismatch", true);
            return;
        }
        run_beam(record, beam_plan, identity.part, choice.shuffle);
        return;
    }
    if (record.active_depth == p1_depth_journal::BeamRankDepthMarker ||
        p1_depth_journal::beam_sweep_position(record.rank_position)) {
        set_fault("p1_beam_plan_missing_for_checkpoint", true);
        return;
    }
    if (record.phase == p1_depth_journal::Phase::Rank) {
        for (unsigned pos = record.rank_position; pos < 3; ++pos) {
            if (cancel.load()) return;
            portENTER_CRITICAL(&mux);
            live.state = State::Ranking;
            live.rank_position = static_cast<uint8_t>(pos);
            live.rank_completed_cells = record.completed_cells;
            portEXIT_CRITICAL(&mux);
            pending = State::Ranking;
            p1_depth::Decision decision{};
            p1_depth::Order order{};
            const bool rank_fast = p1_depth_journal::rank_fast(
                record.requested_depth, pos);
            portENTER_CRITICAL(&mux);
            live.rank_spacing_us = rank_fast ?
                calibrated_fast_rank_spacing_us() : safe_rank_spacing_us();
            portEXIT_CRITICAL(&mux);
            if (!rank_with_safe_fallback(record, identity.part,
                                         choice.shuffle, &decision, &order))
                return;
            if (!p1_depth::canExploreTopK(decision)) {
                set_fault("p1_depth_rank_evidence_invalid"); return;
            }
            if (pos < 2 && !decision.confident) {
                // Keep the combined leaders as provisional branches. A
                // weak correlation cannot certify a byte, but it should not
                // strand every suffix candidate behind a manual restart.
                portENTER_CRITICAL(&mux);
                std::snprintf(live.fallback_reason,
                    sizeof(live.fallback_reason), "%s",
                    pos == 0 ? "B0_two_pass_low_confidence_topK" :
                               "B1_two_pass_low_confidence_topK");
                portEXIT_CRITICAL(&mux);
            }
            if (pos == 0) {
                if (!selected.legacy_profile &&
                    !selected.legacy_beam_profile) {
                    auto initial = initial_tree_plan(record, decision);
                    tree_store.bind(record);
                    if (!p1_tree::valid(initial) ||
                        !tree_store.save(initial)) {
                        set_fault("p1_tree_initial_plan_write_failed");
                        return;
                    }
                    run_tree(record, initial, identity.part,
                             choice.shuffle);
                } else {
                    auto initial = initial_beam_plan(record, decision);
                    if (!p1_beam::valid(initial) ||
                        !beam_store.save(initial)) {
                        set_fault("p1_beam_initial_plan_write_failed");
                        return;
                    }
                    if (!prepare_beam_rank(record, initial, 1u)) return;
                    run_beam(record, initial, identity.part, choice.shuffle);
                }
                return;
            }
            if (pos < 2) record.prefix[pos] = p1_alt::bcd(decision.leader);
            if (pos == 1 && selected.requested_depth == 2) {
                record.phase = p1_depth_journal::Phase::Sweep;
                record.active_depth = 2;
                if (!journal.update(record)) {
                    set_fault("p1_depth_checkpoint_transition_failed");
                    return;
                }
                record = journal.current();
                break;
            }
            if (pos == 2) {
                record.phase = p1_depth_journal::Phase::Sweep;
                record.active_depth = sweep_depth_after_b2(decision);
                if (record.active_depth == 2) {
                    portENTER_CRITICAL(&mux);
                    std::snprintf(live.fallback_reason,
                        sizeof(live.fallback_reason), "%s",
                        b2_fallback_reason(decision));
                    portEXIT_CRITICAL(&mux);
                }
                if (!journal.update(record)) {
                    set_fault("p1_depth_checkpoint_transition_failed");
                    return;
                }
                record = journal.current();
                break;
            }
            record.rank_position = static_cast<uint8_t>(pos + 1u);
            record.completed_cells = 0;
            record.score_crc = 0;
            record.rank_seed = esp_random() | 1u;
            if (record.rank_seed == journal.current().rank_seed)
                record.rank_seed ^= 2u;
            record.elapsed_seconds = elapsed_now();
            if (!journal.update(record)) {
                set_fault("p1_depth_checkpoint_transition_failed"); return;
            }
            record = journal.current();
            portENTER_CRITICAL(&mux);
            live.saved_attempts_minimum =
                durable_attempts_minimum(record);
            live.checkpoint_generation = journal.generation();
            portEXIT_CRITICAL(&mux);
        }
    }
    if (pending == State::Found || cancel.load()) return;
    if (record.phase != p1_depth_journal::Phase::Sweep &&
        record.phase != p1_depth_journal::Phase::Incomplete) {
        set_fault("p1_depth_resume_phase_invalid"); return;
    }
    p1_depth::Order outer = p1_depth::identityOrder();
    uint8_t b2 = 0;
    if (record.rank_position == 2) {
        p1_depth::Decision decision{};
        if (!rank_position(record, identity.part, choice.shuffle,
                           &decision, &outer)) return;
        b2 = p1_alt::bcd(decision.leader);
    }
    if (record.active_depth == 3)
        outer = p1_depth::identityOrder(); // B3 outer, full coverage.
    sweep(record, identity.part, choice.shuffle, outer, b2);
}

void worker(void *) {
    run();
    if (cancel.load() &&
        journal.current().session_id == live.session_id &&
        journal.current().phase == p1_depth_journal::Phase::Rank) {
        auto paused = journal.current();
        paused.elapsed_seconds = elapsed_now();
        if (journal.update(paused)) {
            portENTER_CRITICAL(&mux);
            live.checkpoint_generation = journal.generation();
            portEXIT_CRITICAL(&mux);
        } else set_fault("p1_rank_stop_checkpoint_failed");
    }
    // FF C8 has no CEM exit ACK. Queueing it and releasing ESP TWAI/RMT are
    // separately observed; neither claims the ECU resumed normal firmware.
    const auto stopped = p1_bench::stop_checked();
    const auto transport = p2_bench::snapshot();
    const bool released = pending == State::Found ?
        p1_bench::clean_exit(stopped, transport) :
        p1_bench::clean_failed_start(stopped, transport);
    bool checkpoint_close_failed = false;
    bool found_pin_persist_failed = false;
    bool found_session_mismatch = false;
    bool found_header_committed = false;
    uint32_t closed_generation = 0;
    if (released && pending == State::Found && live.pin_verified) {
        found_session_mismatch =
            journal.current().session_id != live.session_id;
        if (!found_session_mismatch) {
            auto closed = journal.current();
            closed.phase = p1_depth_journal::Phase::Found;
            closed.elapsed_seconds = elapsed_now();
            // The PIN sidecar is written and read back first. Found is the
            // final atomic commit marker; a power cut before it leaves a
            // resumable search.
            found_pin_persist_failed = !found_store.save(closed, verified_wire);
            if (!found_pin_persist_failed)
                found_header_committed = journal.update(closed);
            checkpoint_close_failed = found_pin_persist_failed ||
                                      !found_header_committed;
            if (found_header_committed)
                closed_generation = journal.generation();
        }
    }
    const bool publish_found = terminal_found_publishable(released,
        live.pin_verified, !found_pin_persist_failed &&
        !found_session_mismatch, found_header_committed);
    portENTER_CRITICAL(&mux);
    live.can_released = released;
    live.release_fault = !released;
    live.exit_tx_fault = stopped.exit_tx_fault();
    live.exit_frames_queued = stopped.exit_frames_queued;
    live.exit_tx_errors = stopped.exit_tx_errors;
    if (!released) {
        live.state = State::Error;
        live.pin_verified = false;
        verified_wire.fill(0);
        std::snprintf(live.fault, sizeof(live.fault), "%s",
                      "p1_depth_esp_can_release_failed");
    } else if (pending == State::Found && publish_found) {
        live.state = State::Found;
        live.current_authorization_verified = true;
        live.wire_pin = verified_wire;
        const auto logical = p1_alt::toLogical(verified_wire,
                                              live.shuffle);
        for (unsigned i = 0; i < 6; ++i)
            live.logical_pin[i] = logical[i];
        // A verified PIN is terminal; leave a closed journal record so a
        // reconnect never offers a redundant search resume prompt.
        if (closed_generation)
            live.checkpoint_generation = closed_generation;
        live.checkpoint_resumable = false;
    } else if (pending == State::Found) {
        // Keep the incomplete journal resumable and never expose a PIN that
        // would disappear on restart or be detached from this session.
        live.state = State::Error;
        live.pin_verified = false;
        verified_wire.fill(0);
        live.wire_pin.fill(0);
        live.logical_pin.fill(0);
        live.checkpoint_resumable =
            journal.current().session_id == live.session_id &&
            journal.current().phase != p1_depth_journal::Phase::Found;
        std::snprintf(live.fault, sizeof(live.fault), "%s",
                      found_session_mismatch ?
                      "p1_depth_found_session_mismatch" :
                      found_pin_persist_failed ?
                      "p1_depth_found_pin_persist_failed" :
                      checkpoint_close_failed ?
                      "p1_depth_checkpoint_close_failed" :
                      "p1_depth_found_without_verification");
    } else if (pending == State::Error) {
        live.state = State::Error;
    } else if (cancel.load() && pending != State::Found) {
        live.state = State::Cancelled;
    } else if (pending == State::Starting ||
               pending == State::Ranking ||
               pending == State::Sweeping) {
        live.state = State::Error;
        if (!live.fault[0])
            std::snprintf(live.fault, sizeof(live.fault), "%s",
                          "p1_depth_worker_ended_without_terminal_state");
    } else live.state = pending;
    live.elapsed_seconds = elapsed_now();
    portEXIT_CRITICAL(&mux);
    active.store(false);
    vTaskDelete(nullptr);
}

bool launch(const Config &requested, bool is_resume,
            const p1_depth_journal::Record *saved,
            uint32_t fingerprint, uint32_t *session_id,
            const BranchConfig *branch = nullptr) {
    if (!session_id || active.load() || archive_import.active ||
        (requested.requested_depth != 0 &&
         requested.requested_depth != 2 &&
         requested.requested_depth != 3) ||
        (requested.rank_pacing != RankPacing::Auto &&
         requested.rank_pacing != RankPacing::Safe &&
         requested.rank_pacing != RankPacing::Fast &&
         requested.rank_pacing != RankPacing::Turbo) ||
        requested.max_suffix_requests == 0 ||
        requested.max_suffix_requests > MaxSuffixSlice ||
        (requested.manual_shuffle &&
         !p1_shuffle::valid(requested.shuffle)) ||
        !std::memchr(requested.module_id, 0,
                     sizeof(requested.module_id)) ||
        (!is_resume && !branch &&
         (cem_fingerprint::token_namespace(requested.module_id) ||
          cem_physical_binding::serial_namespace(requested.module_id))) ||
        (requested.module_id[0] &&
         !p1_depth_journal::valid_token(requested.module_id,
                                        sizeof(requested.module_id))))
        return false;
    config = requested;
    branch_mode_active = branch != nullptr;
    branch_config = branch ? *branch : BranchConfig{};
    resuming = is_resume;
    if (is_resume) {
        if (!saved) return false;
        resume_record = *saved;
        required_fingerprint = fingerprint;
    } else {
        resume_record = {};
        required_fingerprint = 0;
    }
    cancel.store(false);
    pending = State::Starting;
    began_us = esp_timer_get_time();
    elapsed_base_seconds = 0;
    rolling = RollingRate3s{};
    portENTER_CRITICAL(&mux);
    live = Status{};
    all_evidence = {};
    verified_wire.fill(0);
    live.session_id = is_resume ? saved->session_id : (esp_random() | 1u);
    if (branch && !is_resume)
        for (unsigned i = 0; i < 3 &&
             (live.session_id == branch->origin_session_id ||
              live.session_id == journal.current().session_id); ++i)
            live.session_id = live.session_id == UINT32_MAX ? 1u :
                              live.session_id + 1u;
    live.state = State::Starting;
    live.requested_depth = requested.requested_depth;
    live.rank_pacing_requested = requested.rank_pacing;
    live.rank_calls_per_position = active_rank_calls_per_position();
    live.suffix_budget = requested.max_suffix_requests;
    std::snprintf(live.conn_mode, sizeof(live.conn_mode), "%s",
                  requested.obd2 ? "obd2" : "bench");
    std::memcpy(live.module_id, requested.module_id,
                sizeof(live.module_id));
    std::snprintf(live.profile_id, sizeof(live.profile_id), "%s",
        branch ? BranchProfileId : ProfileId);
    if (branch) {
        live.branch_mode = true;
        live.origin_session_id = branch->origin_session_id;
        std::snprintf(live.origin_profile_id,
                      sizeof(live.origin_profile_id), "%s",
                      branch->origin_profile_id);
        live.origin_profile_fingerprint =
            branch->origin_profile_fingerprint;
        live.branch_prefix = branch->prefix;
    }
    *session_id = live.session_id;
    portEXIT_CRITICAL(&mux);
    active.store(true);
    // The 40,000-trial live A/B identified CPU1-pinned frame association
    // faults and a clean unpinned worker. Keep the timing worker unpinned.
    if (xTaskCreate(worker, "p1_depth", 24576, nullptr, 6,
                    nullptr) != pdPASS) {
        active.store(false);
        set_fault("p1_depth_worker_create_failed");
        portENTER_CRITICAL(&mux);
        live.state = State::Error;
        portEXIT_CRITICAL(&mux);
        return false;
    }
    return true;
}

} // namespace

bool start(const Config &requested, uint32_t *session_id) {
    if (!archive_replacement_allowed(requested.discard_unarchived))
        return false;
    return launch(requested, false, nullptr, 0, session_id);
}

bool resume(const Config &requested, uint32_t session_id,
            uint32_t profile_fingerprint) {
    if (!session_id || !profile_fingerprint || active.load() ||
        !requested.module_id[0] ||
        cem_generated_module::p1(requested.module_id)) return false;
    p1_depth_journal::Record saved{};
    if (journal.load(saved) != p1_depth_journal::LoadStatus::Loaded ||
        !p1_depth_profile::checkpoint_resumable(saved) ||
        p1_depth_journal::branch_mode(saved.requested_depth) ||
        saved.session_id != session_id ||
        saved.profile_fingerprint != profile_fingerprint ||
        std::strcmp(saved.module_id, requested.module_id) ||
        (requested.expected_part &&
         requested.expected_part != saved.part) ||
        (saved.phase != p1_depth_journal::Phase::Rank &&
         saved.phase != p1_depth_journal::Phase::Sweep &&
         saved.phase != p1_depth_journal::Phase::Incomplete))
        return false;
    // Rank-tier flags are persisted in the same byte as the requested
    // depth. They must never be mistaken for a different requested depth.
    // Resume uses the saved choice, not a newly changed UI selector.
    Config restored = requested;
    restored.requested_depth =
        p1_depth_journal::depth_value(saved.requested_depth);
    restored.rank_pacing = static_cast<RankPacing>(
        p1_depth_journal::pacing_value(saved.requested_depth));
    if (restored.manual_shuffle && restored.shuffle != saved.shuffle)
        return false;
    // The journal binds the exact active byte order. A reconnecting host
    // need not remember whether that order came from the table or override.
    const auto table_choice = p1_shuffle::select(saved.part);
    restored.manual_shuffle = !table_choice.valid ||
        table_choice.shuffle != saved.shuffle;
    restored.shuffle = saved.shuffle;
    Config old_profile = restored;
    old_profile.legacy_profile = true;
    restored.legacy_profile = saved.profile_fingerprint ==
        cem_session::profile_fingerprint(make_profile(
            old_profile, saved.shuffle));
    old_profile = restored;
    old_profile.legacy_profile = false;
    old_profile.legacy_beam_profile = true;
    restored.legacy_beam_profile = !restored.legacy_profile &&
        saved.profile_fingerprint ==
            cem_session::profile_fingerprint(make_profile(
                old_profile, saved.shuffle));
    old_profile = restored;
    old_profile.legacy_profile = false;
    old_profile.legacy_beam_profile = false;
    old_profile.legacy_v7_tree_profile = true;
    restored.legacy_v7_tree_profile = !restored.legacy_profile &&
        !restored.legacy_beam_profile &&
        saved.profile_fingerprint ==
            cem_session::profile_fingerprint(make_profile(
                old_profile, saved.shuffle));
    old_profile = restored;
    old_profile.legacy_v7_tree_profile = false;
    old_profile.legacy_v8_tree_profile = true;
    restored.legacy_v8_tree_profile = !restored.legacy_profile &&
        !restored.legacy_beam_profile &&
        !restored.legacy_v7_tree_profile &&
        saved.profile_fingerprint ==
            cem_session::profile_fingerprint(make_profile(
                old_profile, saved.shuffle));
    uint32_t launched = 0;
    return launch(restored, true, &saved, profile_fingerprint,
                  &launched) && launched == session_id;
}

bool start_branch(const BranchConfig &requested, uint32_t *session_id) {
    const Config &search = requested.search;
    if (!session_id || active.load() || !search.expected_part ||
        !search.module_id[0] ||
        cem_generated_module::p1(search.module_id) ||
        !search.manual_shuffle ||
        !p1_shuffle::valid(search.shuffle) ||
        (requested.depth != 2 && requested.depth != 3) ||
        search.requested_depth != requested.depth ||
        !requested.origin_session_id ||
        !requested.origin_profile_fingerprint ||
        !p1_depth_journal::valid_token(requested.origin_profile_id,
            sizeof(requested.origin_profile_id)) ||
        std::strcmp(requested.origin_profile_id, ProfileId) ||
        !p1_depth_journal::valid_bcd(requested.prefix[0]) ||
        !p1_depth_journal::valid_bcd(requested.prefix[1]) ||
        (requested.depth == 2 && requested.prefix[2] != 0) ||
        (requested.depth == 3 &&
         !p1_depth_journal::valid_bcd(requested.prefix[2]))) return false;
    p1_depth_journal::Record previous{};
    if (journal.load(previous) != p1_depth_journal::LoadStatus::Loaded ||
        !p1_depth_branch::origin_matches(previous,
            requested.origin_session_id,
            requested.origin_profile_fingerprint,
            search.expected_part, search.module_id, search.shuffle,
            requested.origin_profile_id)) return false;
    return launch(search, false, nullptr, 0, session_id, &requested);
}

bool resume_branch(const BranchConfig &requested, uint32_t session_id,
                   uint32_t profile_fingerprint) {
    const Config &search = requested.search;
    if (!session_id || !profile_fingerprint || active.load() ||
        !search.expected_part || !search.module_id[0] ||
        cem_generated_module::p1(search.module_id) ||
        !search.manual_shuffle || !p1_shuffle::valid(search.shuffle) ||
        !requested.origin_session_id ||
        !requested.origin_profile_fingerprint ||
        !p1_depth_journal::valid_token(requested.origin_profile_id,
            sizeof(requested.origin_profile_id)) ||
        std::strcmp(requested.origin_profile_id, ProfileId) ||
        search.requested_depth != requested.depth) return false;
    p1_depth_journal::Record saved{};
    if (journal.load(saved) != p1_depth_journal::LoadStatus::Loaded ||
        !p1_depth_branch::resume_matches(saved, session_id,
            profile_fingerprint, requested.origin_session_id,
            requested.origin_profile_fingerprint, search.expected_part,
            search.module_id, requested.depth, requested.prefix,
            search.shuffle)) return false;
    BranchConfig restored = requested;
    restored.search.rank_pacing = static_cast<RankPacing>(
        p1_depth_journal::pacing_value(saved.requested_depth));
    uint32_t launched = 0;
    return launch(restored.search, true, &saved, profile_fingerprint,
                  &launched, &restored) && launched == session_id;
}

bool request_cancel(uint32_t session_id) {
    portENTER_CRITICAL(&mux);
    const bool match = active.load() && session_id &&
                       live.session_id == session_id;
    if (match) live.state = State::Stopping;
    portEXIT_CRITICAL(&mux);
    if (match) {
        cancel.store(true);
        p1_bench::request_catch_cancel();
    }
    return match;
}

bool running() { return active.load(); }
void set_led_tick(void (*tick)()) { led_tick = tick; }
bool archive_import_pending() { return archive_import.active; }

Status snapshot() {
    bool cold_idle = false;
    portENTER_CRITICAL(&mux);
    cold_idle = live.state == State::Idle && live.session_id == 0;
    portEXIT_CRITICAL(&mux);
    if (cold_idle && !active.load() && !archive_import.active) {
        p1_depth_journal::Record found{};
        if (journal.load(found) == p1_depth_journal::LoadStatus::Loaded &&
            found.phase == p1_depth_journal::Phase::Found) {
            // Hydrate only a double-positive, release-closed Found record with
            // its bound PIN sidecar. The status serializer never sends PIN
            // bytes; p1depthreveal still requires the physical BOOT button.
            p1_wire::Pin ignored{};
            reveal_verified(found.session_id, &ignored);
            ignored.fill(0);
        }
    }
    portENTER_CRITICAL(&mux);
    Status copy = live;
    portEXIT_CRITICAL(&mux);
    if (active.load()) copy.elapsed_seconds = elapsed_now();
    return copy;
}

void clear_current_authorization() {
    portENTER_CRITICAL(&mux);
    live.current_authorization_verified = false;
    portEXIT_CRITICAL(&mux);
}

RankPageCode rank_page(uint32_t session_id, uint8_t position, uint8_t page,
                       uint32_t expected_run_generation,
                       uint32_t expected_run_seed,
                       std::array<p1_depth::CandidateEvidence, 5> *out) {
    if (!out || !session_id || position > 2 || page >= 20 ||
        (expected_run_generation == 0) != (expected_run_seed == 0))
        return RankPageCode::Unavailable;
    std::array<p1_depth::CandidateEvidence, 5> rows{};
    portENTER_CRITICAL(&mux);
    const bool context_changed = expected_run_generation &&
        (live.session_id != session_id ||
         live.rank_run_generation[position] != expected_run_generation ||
         live.rank_run_seed[position] != expected_run_seed);
    const bool valid = live.session_id == session_id &&
                       live.rank[position].complete &&
                       (live.rank_evidence_mask & (1u << position)) != 0;
    if (valid && !context_changed)
        for (unsigned i = 0; i < 5; ++i)
            rows[i] = all_evidence[position][page * 5u + i];
    portEXIT_CRITICAL(&mux);
    if (context_changed) return RankPageCode::ContextChanged;
    if (!valid || !p1_depth::completeEvidence(rows))
        return RankPageCode::Unavailable;
    *out = rows;
    return RankPageCode::Available;
}

bool checkpoint_info(p1_depth_journal::Record *out,
                     uint32_t *generation) {
    if (!out || !generation || active.load()) return false;
    p1_depth_journal::Record saved{};
    if (journal.load(saved) != p1_depth_journal::LoadStatus::Loaded)
        return false;
    *out = saved;
    *generation = journal.generation();
    return true;
}

p1_depth_reset::Code reset_checkpoint(uint32_t part, const char *module_id,
        uint32_t session_id, const char *profile_id,
        uint32_t profile_fingerprint) {
    const auto code = p1_depth_reset::clear(fram, journal, beam_store,
            tree_store, part, module_id, session_id, profile_id,
            profile_fingerprint, !active.load() && !archive_import.active);
    if (code != p1_depth_reset::Code::Ok) return code;
    portENTER_CRITICAL(&mux);
    live = Status{};
    portEXIT_CRITICAL(&mux);
    all_evidence = {};
    verified_wire = {};
    config = Config{};
    resume_record = {};
    resuming = false;
    branch_mode_active = false;
    branch_config = BranchConfig{};
    required_fingerprint = 0;
    archived_generation = 0;
    archived_crc = 0;
    return code;
}

ArchiveCode archive_page(uint16_t page, ArchivePage &out) {
    if (active.load()) return ArchiveCode::Busy;
    std::size_t length = 0;
    uint32_t generation = 0;
    p1_depth_journal::Record record{};
    const auto loaded = journal.export_archive(archive_record,
            sizeof(archive_record), length, record, generation);
    if (loaded == p1_depth_journal::LoadStatus::Empty)
        return ArchiveCode::NoCheckpoint;
    if (loaded == p1_depth_journal::LoadStatus::Unavailable)
        return ArchiveCode::StorageUnavailable;
    if (loaded != p1_depth_journal::LoadStatus::Loaded)
        return ArchiveCode::Mismatch;
    if (!p1_depth_journal::branch_mode(record.requested_depth)) {
        p1_tree::Plan tree{};
        const auto tree_load = tree_store.load(record, tree);
        if (tree_load == p1_tree::Load::Unavailable)
            return ArchiveCode::StorageUnavailable;
        if (tree_load == p1_tree::Load::Corrupt)
            return ArchiveCode::Mismatch;
        p1_beam::Plan plan{};
        const auto beam = tree_load == p1_tree::Load::Loaded ?
            p1_beam::Load::Empty : beam_store.load(record, plan);
        if (beam == p1_beam::Load::Unavailable)
            return ArchiveCode::StorageUnavailable;
        if (beam == p1_beam::Load::Corrupt)
            return ArchiveCode::Mismatch;
        if (tree_load == p1_tree::Load::Empty &&
            beam == p1_beam::Load::Empty &&
            (record.active_depth ==
                 p1_depth_journal::BeamRankDepthMarker ||
             p1_depth_journal::beam_sweep_position(
                 record.rank_position)))
            return ArchiveCode::Mismatch;
        if (tree_load == p1_tree::Load::Loaded ||
            beam == p1_beam::Load::Loaded) {
            if (length + p1_beam::SlotBytes > sizeof(archive_record) ||
                !(tree_load == p1_tree::Load::Loaded ?
                    tree_store.export_slot(record,
                        archive_record + length) :
                    beam_store.export_slot(record,
                        archive_record + length)))
                return ArchiveCode::Mismatch;
            length += p1_beam::SlotBytes;
        }
    }
    if (record.phase == p1_depth_journal::Phase::Found) {
        if (length + p1_found_pin::Bytes > sizeof(archive_record) ||
            !found_store.export_raw(record, archive_record + length))
            return ArchiveCode::Mismatch;
        length += p1_found_pin::Bytes;
    }
    const std::size_t offset = std::size_t(page) * ArchivePageBytes;
    if (offset >= length) return ArchiveCode::InvalidRequest;
    out = ArchivePage{};
    out.part = record.part;
    out.session_id = record.session_id;
    out.fingerprint = record.profile_fingerprint;
    out.generation = generation;
    out.record_crc = p1_depth_journal::detail::crc(archive_record, length);
    out.total_bytes = static_cast<uint16_t>(length);
    out.offset = static_cast<uint16_t>(offset);
    out.page_bytes = static_cast<uint8_t>(std::min<std::size_t>(
            ArchivePageBytes, length - offset));
    std::memcpy(out.module_id, record.module_id, sizeof(out.module_id));
    std::memcpy(out.profile_id, record.profile_id, sizeof(out.profile_id));
    std::snprintf(out.conn_mode, sizeof(out.conn_mode), "%s",
        p1_depth_profile::mode_name(
            p1_depth_profile::checkpoint_mode(record)));
    out.shuffle = record.shuffle;
    out.contains_verified_pin = record.phase == p1_depth_journal::Phase::Found;
    out.resumable = p1_depth_profile::checkpoint_resumable(record) &&
        !cem_generated_module::p1(record.module_id);
    constexpr char digits[] = "0123456789abcdef";
    for (uint8_t i = 0; i < out.page_bytes; ++i) {
        const uint8_t value = archive_record[offset + i];
        out.hex[i * 2] = digits[value >> 4];
        out.hex[i * 2 + 1] = digits[value & 0xf];
    }
    return ArchiveCode::Ok;
}

ArchiveCode archive_ack(uint32_t generation, uint32_t crc) {
    ArchivePage first{};
    const ArchiveCode code = archive_page(0, first);
    if (code != ArchiveCode::Ok) return code;
    if (!generation || generation != first.generation ||
        crc != first.record_crc) return ArchiveCode::Mismatch;
    archived_generation = generation;
    archived_crc = crc;
    return ArchiveCode::Ok;
}

bool archive_replacement_allowed(bool discard_unarchived) {
    if (active.load() || archive_import.active) return false;
    const auto owner = p1_fram_owner::inspect(fram);
    if (!p1_fram_owner::can_replace_s5(owner, discard_unarchived))
        return false;
    if (owner != p1_fram_owner::Kind::Empty &&
        owner != p1_fram_owner::Kind::S5)
        return true; // Only an explicit discard may replace other P1 storage.
    p1_depth_journal::Record current{};
    const auto loaded = journal.load(current);
    if (loaded == p1_depth_journal::LoadStatus::Empty) return true;
    if (discard_unarchived) return loaded !=
            p1_depth_journal::LoadStatus::Unavailable;
    if (loaded != p1_depth_journal::LoadStatus::Loaded) return false;
    ArchivePage first{};
    return archive_page(0, first) == ArchiveCode::Ok &&
           first.generation == archived_generation &&
           first.record_crc == archived_crc;
}

ArchiveCode archive_begin(uint32_t part, const char *module_id,
        uint32_t session_id, const char *profile_id, uint32_t fingerprint,
        const p1_shuffle::Shuffle &shuffle, uint16_t total_bytes,
        uint32_t crc, bool same_cem, bool discard_unarchived) {
    if (active.load() || archive_import.active) return ArchiveCode::Busy;
    const auto owner = p1_fram_owner::inspect(fram);
    if (owner == p1_fram_owner::Kind::Unavailable)
        return ArchiveCode::StorageUnavailable;
    if (!p1_fram_owner::can_replace_s5(owner, discard_unarchived))
        return ArchiveCode::Mismatch;
    if (!part || !session_id || !fingerprint || !crc || !same_cem ||
        !p1_depth_journal::valid_token(module_id, 18) ||
        !p1_depth_journal::valid_token(profile_id, 17) ||
        !p1_shuffle::valid(shuffle) ||
        (std::strcmp(profile_id, ProfileId) &&
         std::strcmp(profile_id, BranchProfileId)) ||
        total_bytes < p1_depth_journal::HeaderBytes ||
        total_bytes > p1_depth_journal::ArchiveMaxBytes)
        return ArchiveCode::InvalidRequest;
    p1_depth_journal::Record current{};
    const auto loaded = journal.load(current);
    if (loaded == p1_depth_journal::LoadStatus::Unavailable)
        return ArchiveCode::StorageUnavailable;
    if ((loaded == p1_depth_journal::LoadStatus::Legacy ||
         loaded == p1_depth_journal::LoadStatus::Corrupt) &&
        !discard_unarchived) return ArchiveCode::Mismatch;
    if (loaded == p1_depth_journal::LoadStatus::Loaded &&
        !discard_unarchived) {
        ArchivePage first{};
        if (archive_page(0, first) != ArchiveCode::Ok ||
            first.generation != archived_generation ||
            first.record_crc != archived_crc)
            return ArchiveCode::Mismatch;
    }
    archive_import = ArchiveImport{};
    archive_import.expected.part = part;
    archive_import.expected.session_id = session_id;
    archive_import.expected.profile_fingerprint = fingerprint;
    std::snprintf(archive_import.expected.module_id,
                  sizeof(archive_import.expected.module_id), "%s", module_id);
    std::snprintf(archive_import.expected.profile_id,
                  sizeof(archive_import.expected.profile_id), "%s", profile_id);
    archive_import.expected.shuffle = shuffle;
    archive_import.size = total_bytes;
    archive_import.crc = crc;
    archive_import.discard_unarchived = discard_unarchived;
    archive_import.active = true;
    return ArchiveCode::Ok;
}

ArchiveCode archive_chunk(uint16_t offset, const char *hex) {
    if (active.load()) return ArchiveCode::Busy;
    if (!archive_import.active || !hex || offset != archive_import.next)
        return ArchiveCode::InvalidRequest;
    const std::size_t length = std::strlen(hex);
    if (!length || length > ArchivePageBytes * 2 || (length & 1) ||
        std::size_t(offset) + length / 2 > archive_import.size)
        return ArchiveCode::InvalidRequest;
    auto nibble = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < length; i += 2) {
        const int high = nibble(hex[i]), low = nibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            archive_import = ArchiveImport{};
            return ArchiveCode::InvalidRequest;
        }
        archive_import.bytes[offset + i / 2] =
                static_cast<uint8_t>((high << 4) | low);
    }
    archive_import.next += static_cast<uint16_t>(length / 2);
    return ArchiveCode::Ok;
}

ArchiveCode archive_commit(p1_depth_journal::Record *out) {
    if (active.load()) return ArchiveCode::Busy;
    if (!archive_import.active || archive_import.next != archive_import.size)
        return ArchiveCode::Incomplete;
    const auto owner = p1_fram_owner::inspect(fram);
    if (owner == p1_fram_owner::Kind::Unavailable)
        return ArchiveCode::StorageUnavailable;
    if (!p1_fram_owner::can_replace_s5(
            owner, archive_import.discard_unarchived))
        return ArchiveCode::Mismatch;
    if (p1_depth_journal::detail::crc(archive_import.bytes,
            archive_import.size) != archive_import.crc)
        return ArchiveCode::Mismatch;
    const uint8_t *bytes = archive_import.bytes;
    const std::size_t size = archive_import.size;
    if (size < p1_depth_journal::HeaderBytes) return ArchiveCode::Mismatch;
    const std::size_t score_bytes =
        std::size_t(p1_depth_journal::detail::get16(bytes + 14)) *
        p1_depth_journal::ScoreCellBytes;
    const std::size_t base = p1_depth_journal::HeaderBytes + score_bytes;
    if (score_bytes > p1_depth_journal::ScoreCells *
            p1_depth_journal::ScoreCellBytes ||
        (size != base && size != base + p1_beam::SlotBytes))
        return ArchiveCode::Mismatch;
    p1_depth_journal::detail::Bytes header{};
    std::memcpy(header.data(), bytes, header.size());
    p1_depth_journal::Record imported_record{};
    uint32_t source_generation = 0;
    if (!p1_depth_journal::detail::decode(header, imported_record,
            source_generation) ||
        (imported_record.phase != p1_depth_journal::Phase::Rank &&
         imported_record.phase != p1_depth_journal::Phase::Sweep &&
         imported_record.phase != p1_depth_journal::Phase::Incomplete) ||
        imported_record.part != archive_import.expected.part ||
        imported_record.session_id != archive_import.expected.session_id ||
        imported_record.profile_fingerprint !=
            archive_import.expected.profile_fingerprint ||
        std::memcmp(imported_record.module_id,
            archive_import.expected.module_id, 18) != 0 ||
        std::memcmp(imported_record.profile_id,
            archive_import.expected.profile_id, 17) != 0 ||
        imported_record.shuffle != archive_import.expected.shuffle)
        return ArchiveCode::Mismatch;
    if (p1_depth_journal::branch_mode(imported_record.requested_depth) &&
        size != base) return ArchiveCode::Mismatch;
    if (p1_depth_journal::branch_mode(imported_record.requested_depth)) {
        if (score_bytes != 0 || !imported_record.score_crc)
            return ArchiveCode::Mismatch;
    } else {
        uint32_t cells_crc = 0;
        const uint16_t tag = p1_depth_journal::detail::cell_tag(
            imported_record.session_id, imported_record.rank_seed);
        for (uint16_t cell = 0; cell < imported_record.completed_cells;
             ++cell) {
            const uint8_t *at = bytes + p1_depth_journal::HeaderBytes +
                std::size_t(cell) * p1_depth_journal::ScoreCellBytes;
            if (p1_depth_journal::detail::get16(at + 2) != tag)
                return ArchiveCode::Mismatch;
            cells_crc = p1_depth_journal::detail::append_crc(
                cells_crc, at, p1_depth_journal::ScoreCellBytes);
        }
        if (cells_crc != imported_record.score_crc)
            return ArchiveCode::Mismatch;
    }
    const bool has_beam = size == base + p1_beam::SlotBytes;
    const bool marked_beam =
        !p1_depth_journal::branch_mode(imported_record.requested_depth) &&
        (imported_record.active_depth ==
             p1_depth_journal::BeamRankDepthMarker ||
         p1_depth_journal::beam_sweep_position(
             imported_record.rank_position));
    if (marked_beam && !has_beam) return ArchiveCode::Mismatch;
    if (has_beam) {
        p1_beam::Plan plan{};
        p1_tree::Plan tree{};
        uint32_t beam_generation = 0;
        const bool valid_legacy = p1_beam::decode(bytes + base, plan,
            beam_generation) && p1_beam::bound(plan, imported_record);
        const bool valid_tree = p1_tree::decode(bytes + base, tree,
            beam_generation) && p1_tree::bound(tree, imported_record);
        if (!valid_legacy && !valid_tree)
            return ArchiveCode::Mismatch;
    }
    const auto saved_mode =
        p1_depth_profile::checkpoint_mode(imported_record);
    const auto selected_mode =
        p2_bench::connection_mode() == p2_bench::ConnectionMode::Obd2 ?
        p1_depth_profile::Mode::Obd2 : p1_depth_profile::Mode::Bench;
    if (saved_mode == p1_depth_profile::Mode::Unknown ||
        saved_mode != selected_mode)
        return ArchiveCode::ModeMismatch;
    // Existing version-6 records remain exportable/readable, but importing
    // one would install rank evidence that version 7 must not resume.
    if (p1_depth_profile::previous_tree_profile(imported_record))
        return ArchiveCode::Mismatch;
    const auto identified = p1_bench::identify();
    const auto stopped = p1_bench::stop_checked();
    const auto bus = p2_bench::snapshot();
    const bool release_ok = identified.code == p1_bench::IdentifyCode::Ok ?
            p1_bench::clean_exit(stopped, bus) :
            p1_bench::clean_failed_start(stopped, bus);
    if (!release_ok)
        return ArchiveCode::ReleaseFailed;
    if (identified.code != p1_bench::IdentifyCode::Ok ||
        identified.part != archive_import.expected.part ||
        (cem_fingerprint::token_namespace(
                archive_import.expected.module_id) &&
         (!identified.identity_repeat_confirmed ||
          std::strcmp(identified.identity_fingerprint,
                      archive_import.expected.module_id))))
        return ArchiveCode::IdentityFailed;
    // Stage the beam before the P1S5 header, protected by the persistent
    // import marker. A power cut at either write leaves the journal Corrupt
    // until this same host archive is explicitly retried.
    if (!journal.mark_archive_import_active()) {
        archive_import = ArchiveImport{};
        return ArchiveCode::WriteFailed;
    }
    const bool tree_footer = has_beam &&
        p1_depth_journal::detail::get32(bytes + base + 1) ==
            p1_tree::Magic;
    const bool beam_imported = has_beam ?
        (tree_footer ?
            tree_store.import_slot(imported_record, bytes + base) :
            beam_store.import_slot(imported_record, bytes + base)) :
        beam_store.clear() && tree_store.clear();
    if (!beam_imported) {
        archive_import = ArchiveImport{};
        return ArchiveCode::WriteFailed;
    }
    const bool imported = journal.import_archive(bytes, base,
            archive_import.expected);
    archive_import = ArchiveImport{};
    if (!imported) return ArchiveCode::WriteFailed;
    archived_generation = 0;
    archived_crc = 0;
    p1_depth_journal::Record checked{};
    if (journal.load(checked) != p1_depth_journal::LoadStatus::Loaded)
        return ArchiveCode::WriteFailed;
    if (out) *out = checked;
    return ArchiveCode::Ok;
}

void archive_cancel() {
    if (!active.load()) archive_import = ArchiveImport{};
}

const char *archive_code_name(ArchiveCode code) {
    switch (code) {
        case ArchiveCode::Ok: return "";
        case ArchiveCode::Busy: return "busy";
        case ArchiveCode::StorageUnavailable: return "storage_unavailable";
        case ArchiveCode::NoCheckpoint: return "no_checkpoint";
        case ArchiveCode::InvalidRequest: return "invalid_archive_request";
        case ArchiveCode::Mismatch: return "p1_depth_archive_mismatch";
        case ArchiveCode::Incomplete: return "p1_depth_archive_incomplete";
        case ArchiveCode::IdentityFailed: return "p1_depth_live_part_mismatch";
        case ArchiveCode::ModeMismatch:
            return "p1_depth_archive_mode_mismatch";
        case ArchiveCode::ReleaseFailed: return "p1_depth_release_failed";
        case ArchiveCode::WriteFailed: return "p1_depth_archive_write_failed";
    }
    return "p1_depth_archive_unknown_error";
}

bool reveal_verified(uint32_t session_id, p1_wire::Pin *out_wire) {
    if (!out_wire || !session_id || active.load() ||
        archive_import.active) return false;
    char live_module[18]{};
    uint32_t live_part = 0;
    portENTER_CRITICAL(&mux);
    const bool valid = session_id == live.session_id &&
        live.state == State::Found && live.pin_verified &&
        live.can_released && !live.release_fault &&
        p1_wire::valid_pin(verified_wire);
    if (valid) {
        *out_wire = verified_wire;
        std::memcpy(live_module, live.module_id, sizeof(live_module));
        live_part = live.part;
    }
    portEXIT_CRITICAL(&mux);
    const auto live_fingerprint_matches = [](const char *module,
                                             uint32_t part) {
        if (!cem_fingerprint::token_namespace(module)) return true;
        const p2_bench::Status bench = p2_bench::snapshot();
        return !bench.identified ||
            (bench.identity_repeat_confirmed && bench.part == part &&
             std::strcmp(bench.identity_fingerprint, module) == 0);
    };
    if (valid) return live_fingerprint_matches(live_module, live_part);

    // After a USB/ESP restart the RAM status is empty. A committed Found
    // header exists only after the double positive, checked FF C8/CAN/RMT
    // release, and a read-back verified PIN sidecar. Hydrate the same status
    // tuple that the BOOT-gated USB reply will echo; never infer identity
    // from a part number alone.
    p1_depth_journal::Record saved{};
    if (journal.load(saved) != p1_depth_journal::LoadStatus::Loaded ||
        saved.phase != p1_depth_journal::Phase::Found ||
        saved.session_id != session_id) return false;
    if (!live_fingerprint_matches(saved.module_id, saved.part)) return false;
    p1_wire::Pin recovered{};
    if (!found_store.load(saved, recovered)) return false;
    Status restored{};
    restored.state = State::Found;
    restored.session_id = saved.session_id;
    restored.part = saved.part;
    std::memcpy(restored.module_id, saved.module_id,
                sizeof(restored.module_id));
    std::memcpy(restored.profile_id, saved.profile_id,
                sizeof(restored.profile_id));
    restored.profile_fingerprint = saved.profile_fingerprint;
    restored.shuffle = saved.shuffle;
    restored.branch_mode = p1_depth_journal::branch_mode(
        saved.requested_depth);
    restored.requested_depth = p1_depth_journal::depth_value(
        saved.requested_depth);
    restored.active_depth = saved.active_depth;
    restored.rank_position = p1_depth_journal::rank_position_value(
        saved.rank_position);
    restored.rank_completed_cells = saved.completed_cells;
    restored.rank_pacing_requested = static_cast<RankPacing>(
        p1_depth_journal::pacing_value(saved.requested_depth));
    restored.suffix_index = saved.next_suffix;
    restored.suffix_total = p1_depth::suffixSpace(saved.active_depth);
    p1_tree::Plan restored_tree{};
    const auto restored_tree_load = restored.branch_mode ?
        p1_tree::Load::Empty : tree_store.load(saved, restored_tree);
    restored.saved_attempts_minimum = durable_attempts_minimum(saved);
    if (restored.branch_mode) {
        restored.origin_session_id = saved.rank_seed;
        restored.origin_profile_fingerprint = saved.score_crc;
        std::snprintf(restored.origin_profile_id,
            sizeof(restored.origin_profile_id), "%s", ProfileId);
        restored.branch_prefix[0] = saved.prefix[0];
        restored.branch_prefix[1] = saved.prefix[1];
        restored.branch_prefix[2] = saved.active_depth == 3 ?
            saved.rank_position : 0;
    } else {
        p1_beam::Plan plan{};
        if (restored_tree_load == p1_tree::Load::Loaded) {
            restored.beam_active = true;
            restored.beam_stage = static_cast<uint8_t>(restored_tree.stage);
            restored.beam_cursor = restored_tree.stage ==
                    p1_tree::Stage::RankB1 ? restored_tree.root :
                restored_tree.stage == p1_tree::Stage::RankB2 ||
                restored_tree.stage == p1_tree::Stage::SweepDepth2 ?
                    restored_tree.root * 3u + restored_tree.b1_cursor :
                    restored_tree.root * 9u +
                    restored_tree.b1_cursor * 3u +
                    restored_tree.b2_cursor;
            restored.beam_count = restored_tree.stage ==
                p1_tree::Stage::RankB1 ? 3u :
                restored_tree.stage == p1_tree::Stage::RankB2 ||
                restored_tree.stage == p1_tree::Stage::SweepDepth2 ?
                    9u : 27u;
        } else if (beam_store.load(saved, plan) ==
                   p1_beam::Load::Loaded) {
            restored.beam_active = true;
            restored.beam_stage = static_cast<uint8_t>(plan.stage);
            restored.beam_cursor = plan.cursor;
            restored.beam_count = plan.beam_count;
        }
    }
    restored.pin_verified = true;
    restored.found_hydrated = true;
    restored.current_authorization_verified = false;
    restored.positive_observed = true;
    restored.wire_pin = recovered;
    restored.logical_pin = p1_alt::toLogical(recovered, saved.shuffle);
    restored.checkpoint_generation = journal.generation();
    restored.checkpoint_resumable = false;
    restored.can_released = true;
    restored.elapsed_seconds = saved.elapsed_seconds;
    portENTER_CRITICAL(&mux);
    const bool still_idle = !active.load() && !archive_import.active;
    if (still_idle) {
        live = restored;
        verified_wire = recovered;
        *out_wire = recovered;
    }
    portEXIT_CRITICAL(&mux);
    return still_idle;
}

const char *state_name(State state) {
    switch (state) {
        case State::Idle: return "idle";
        case State::Starting: return "starting";
        case State::Ranking: return "ranking";
        case State::Sweeping: return "sweeping";
        case State::Incomplete: return "incomplete";
        case State::Found: return "found";
        case State::PrefixExhausted: return "prefix_exhausted";
        case State::Exhausted: return "exhausted";
        case State::Inconclusive: return "inconclusive";
        case State::Stopping: return "stopping";
        case State::Cancelled: return "cancelled";
        case State::Error: return "error";
    }
    return "error";
}

const char *rank_reason_name(p1_depth::RankReason reason) {
    switch (reason) {
        case p1_depth::RankReason::Stable: return "stable";
        case p1_depth::RankReason::CombinedTop3:
            return "combined_top3_rank_unverified";
        case p1_depth::RankReason::RestoredSelection:
            return "selection_restored";
        case p1_depth::RankReason::InvalidEvidence:
            return "invalid_evidence";
        case p1_depth::RankReason::PassLeadersDisagree:
            return "pass_leaders_disagree";
        case p1_depth::RankReason::PassMarginWeak:
            return "pass_margin_weak";
        case p1_depth::RankReason::BlockDispersionWeak:
            return "block_dispersion_weak";
    }
    return "invalid_evidence";
}

} // namespace p1_depth_app
