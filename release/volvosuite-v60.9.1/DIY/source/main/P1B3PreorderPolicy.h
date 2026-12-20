// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1AdaptiveMath.h"
#include "P1BeamPlan.h"
#include "P1DepthProgressive.h"
#include "P1MatchedFiller.h"
#include "P1Search.h"
#include "p1_alt_profile.hpp"

#include <array>
#include <cmath>
#include <cstdint>

// Fail-closed adaptive 2-stage B3 timing pre-order policy for P1 SweepDepth3
// leaf transitions (shared by RankB2 -> SweepDepth3 and after_sweep -> SweepDepth3).
//
// Runs an adaptive equal-stuffing shuffled round-centered tournament:
//   - Clean bench bus (`se <= 0.98` us at 64 rounds & clear Top-11 signal):
//     `100 x 64` Stage-1 + `36 x 135` Stage-2 = 11,260 frames (~18s at 613/s).
//   - Noisy / broadband bus or weak Stage-2 separation:
//     auto-extends seamlessly to `100 x 120` + `36 x 220` = 19,920 frames.
// All round fillers are pre-built before the first timed CAN request of each
// round with a rotating reference byte so inter-frame CPU cadence has zero
// candidate-dependent bias.
namespace p1_b3_preorder {

enum class TrialOutcome : uint8_t { Negative, Found, Fault };

inline uint32_t next_rng(uint32_t &state) {
    if (state == 0) state = 0x9e3779b9u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

template <typename IsCancelledFn, typename CheckSamePartFn,
          typename TimedTrialFn, typename OnFillerFaultFn,
          typename OnCandidateTickFn>
inline bool measure_top_candidates(
        const std::array<uint8_t, 3> &prefix3,
        const p1_shuffle::Shuffle &shuffle,
        uint32_t rng_seed,
        uint32_t spacing_us,
        std::array<uint8_t, p1_depth_progressive::B3StoredTopCount> *top_bcd_out,
        IsCancelledFn &&is_cancelled,
        CheckSamePartFn &&check_same_part,
        TimedTrialFn &&run_timed_trial,
        OnFillerFaultFn &&on_filler_fault,
        OnCandidateTickFn &&on_candidate_tick) {
    if (!top_bcd_out) return false;
    uint32_t rng = rng_seed | 1u;

    std::array<double, p1_depth::Candidates> sum_us{};
    std::array<uint32_t, p1_depth::Candidates> sample_cnt{};
    std::array<uint8_t, p1_depth::Candidates> active{};
    for (unsigned i = 0; i < p1_depth::Candidates; ++i)
        active[i] = static_cast<uint8_t>(i);

    unsigned planned_total_rounds =
        p1_depth_progressive::B3FastStage1Rounds +
        p1_depth_progressive::B3FastStage2Rounds;
    unsigned completed_rounds = 0;
    unsigned published_ticks = 0;

    auto run_stage = [&](const uint8_t *stage_candidates,
                         unsigned active_count,
                         unsigned stage_rounds) -> bool {
        std::array<uint8_t, p1_depth::Candidates> perm{};
        std::array<double, p1_depth::Candidates> round_vals{};
        std::array<bool, p1_depth::Candidates> is_paired{};
        std::array<bool, p1_depth::Candidates> first_is_candidate{};
        std::array<p1_alt::Pin, p1_depth::Candidates> first_frame{};
        std::array<p1_alt::Pin, p1_depth::Candidates> second_frame{};
        for (unsigned i = 0; i < active_count; ++i)
            perm[i] = stage_candidates[i];

        for (unsigned rnd = 0; rnd < stage_rounds; ++rnd) {
            if (is_cancelled()) return false;
            for (unsigned i = active_count; i > 1u; --i) {
                const unsigned j = next_rng(rng) % i;
                const uint8_t tmp = perm[i - 1u];
                perm[i - 1u] = perm[j];
                perm[j] = tmp;
            }

            std::array<uint8_t, 6> base_tail{};
            for (unsigned k = 0; k < 6u; ++k)
                base_tail[k] = p1_alt::bcd(next_rng(rng) % 100u);
            p1_alt::Pin ref_probe{};
            ref_probe[0] = prefix3[0];
            ref_probe[1] = prefix3[1];
            ref_probe[2] = prefix3[2];
            ref_probe[3] = p1_alt::bcd(next_rng(rng) % 100u);
            ref_probe[4] = base_tail[4];
            ref_probe[5] = base_tail[5];
            const int target_stuff =
                p1_matched_filler::frame_stuff_count(ref_probe, shuffle);

            for (unsigned idx = 0; idx < active_count; ++idx) {
                const uint8_t cand_ord = perm[idx];
                const uint8_t cand_bcd = p1_alt::bcd(cand_ord);
                p1_alt::Pin single_pin{};
                if (p1_matched_filler::try_match_round_stuff(
                        3u, prefix3.data(), cand_bcd, base_tail,
                        target_stuff, shuffle, single_pin, 128u)) {
                    first_frame[idx] = single_pin;
                    is_paired[idx] = false;
                } else {
                    p1_alt::Pin a{}, b{};
                    if (!p1_matched_filler::find_shared_bcd_tail(
                            3u, prefix3.data(), cand_bcd,
                            cand_bcd == 0x55u ? 0x25u : 0x55u,
                            rng, shuffle, a, b, true)) {
                        on_filler_fault();
                        return false;
                    }
                    const bool a_first = (next_rng(rng) & 1u) != 0;
                    first_frame[idx] = a_first ? a : b;
                    second_frame[idx] = a_first ? b : a;
                    first_is_candidate[idx] = a_first;
                    is_paired[idx] = true;
                }
            }

            for (unsigned idx = 0; idx < active_count; ++idx) {
                uint16_t t0 = 0;
                const TrialOutcome r0 =
                    run_timed_trial(first_frame[idx], spacing_us, &t0);
                if (r0 != TrialOutcome::Negative) return false;
                if (is_paired[idx]) {
                    uint16_t t1 = 0;
                    const TrialOutcome r1 =
                        run_timed_trial(second_frame[idx], spacing_us, &t1);
                    if (r1 != TrialOutcome::Negative) return false;
                    round_vals[idx] = first_is_candidate[idx] ?
                        (static_cast<double>(t0) - static_cast<double>(t1)) / 80.0 :
                        (static_cast<double>(t1) - static_cast<double>(t0)) / 80.0;
                } else {
                    round_vals[idx] = static_cast<double>(t0) / 80.0;
                }
            }

            p1_depth_progressive::accumulate_round_residuals(
                perm.data(), round_vals.data(), is_paired.data(),
                active_count, sum_us, sample_cnt);

            ++completed_rounds;
            const unsigned target_ticks =
                (completed_rounds * p1_depth::Candidates) /
                std::max<unsigned>(1u, planned_total_rounds);
            while (published_ticks < target_ticks &&
                   published_ticks < p1_depth::Candidates) {
                if (published_ticks > 0u &&
                    (published_ticks % 25u) == 0u) {
                    if (is_cancelled()) return false;
                    if (!check_same_part()) return false;
                }
                on_candidate_tick(published_ticks);
                ++published_ticks;
            }
        }
        return true;
    };

    if (!run_stage(active.data(), p1_depth::Candidates,
                   p1_depth_progressive::B3FastStage1Rounds))
        return false;

    std::array<double, p1_depth::Candidates> m0{};
    for (unsigned c = 0; c < p1_depth::Candidates; ++c)
        m0[c] = sample_cnt[c] ? (sum_us[c] / sample_cnt[c]) : 0.0;
    const double se0 =
        p1_depth_progressive::bulk_se_iqr(m0.data(), p1_depth::Candidates);
    const bool b3_fast_clean =
        (se0 <= p1_depth_progressive::B3FastNoiseFloorSeThresholdUs);

    if (!b3_fast_clean) {
        planned_total_rounds =
            p1_depth_progressive::B3Stage1Rounds +
            p1_depth_progressive::B3Stage2Rounds;
        if (!run_stage(active.data(), p1_depth::Candidates,
                       p1_depth_progressive::B3Stage1Rounds -
                           p1_depth_progressive::B3FastStage1Rounds))
            return false;
    }

    p1_depth_progressive::sort_ordinals_desc(
        active.data(), p1_depth::Candidates, [&](uint8_t c) {
            return sample_cnt[c] ? (sum_us[c] / sample_cnt[c]) : -1e9;
        });

    if (b3_fast_clean) {
        if (!run_stage(active.data(),
                       p1_depth_progressive::B3Stage2Survivors,
                       p1_depth_progressive::B3FastStage2Rounds))
            return false;

        // Check whether the leading B3 candidate shows healthy elevation above
        // the bottom half of the 36 survivors; if weak, finish the full 220
        // Stage-2 rounds so Top-11 recall matches the 19,920-frame schedule.
        std::array<double, p1_depth_progressive::B3Stage2Survivors> surv_means{};
        for (unsigned i = 0; i < p1_depth_progressive::B3Stage2Survivors; ++i) {
            const uint8_t c = active[i];
            surv_means[i] = sample_cnt[c] ? (sum_us[c] / sample_cnt[c]) : 0.0;
        }
        p1_depth_progressive::sort_doubles_asc(
            surv_means.data(), p1_depth_progressive::B3Stage2Survivors);
        const double top_mean =
            surv_means[p1_depth_progressive::B3Stage2Survivors - 1u];
        const double med_mean =
            surv_means[p1_depth_progressive::B3Stage2Survivors / 2u];
        const double se_s2 = std::max(0.06, se0 * std::sqrt(
            static_cast<double>(p1_depth_progressive::B3FastStage1Rounds) /
            static_cast<double>(p1_depth_progressive::B3FastStage1Rounds +
                                p1_depth_progressive::B3FastStage2Rounds)));
        if ((top_mean - med_mean) < std::max(0.45, 1.85 * se_s2)) {
            planned_total_rounds =
                p1_depth_progressive::B3FastStage1Rounds +
                p1_depth_progressive::B3Stage2Rounds;
            if (!run_stage(active.data(),
                           p1_depth_progressive::B3Stage2Survivors,
                           p1_depth_progressive::B3Stage2Rounds -
                               p1_depth_progressive::B3FastStage2Rounds))
                return false;
        }
    } else {
        if (!run_stage(active.data(),
                       p1_depth_progressive::B3Stage2Survivors,
                       p1_depth_progressive::B3Stage2Rounds))
            return false;
    }

    while (published_ticks < p1_depth::Candidates) {
        on_candidate_tick(published_ticks);
        ++published_ticks;
    }

    if (is_cancelled()) return false;
    if (!check_same_part()) return false;

    std::array<bool, p1_depth::Candidates> is_stage2{};
    double min_stage2 = 1e9;
    for (unsigned i = 0; i < p1_depth_progressive::B3Stage2Survivors; ++i) {
        const uint8_t c = active[i];
        is_stage2[c] = true;
        const double m = sample_cnt[c] ? (sum_us[c] / sample_cnt[c]) : 0.0;
        if (m < min_stage2) min_stage2 = m;
    }

    std::array<double, p1_depth::Candidates> final_means{};
    for (unsigned c = 0; c < p1_depth::Candidates; ++c) {
        double m = sample_cnt[c] ? (sum_us[c] / sample_cnt[c]) : -1e9;
        if (!is_stage2[c] && m >= min_stage2)
            m = min_stage2 - 0.015625;
        final_means[c] = m;
    }

    std::array<uint8_t, p1_depth::Candidates> idx{};
    for (unsigned i = 0; i < p1_depth::Candidates; ++i)
        idx[i] = static_cast<uint8_t>(i);
    p1_depth_progressive::sort_ordinals_desc(
        idx.data(), p1_depth::Candidates,
        [&](uint8_t c) { return final_means[c]; });

    for (unsigned i = 0; i < top_bcd_out->size(); ++i)
        (*top_bcd_out)[i] = p1_alt::bcd(idx[i]);
    return true;
}

template <typename IsFoundFn, typename IsCancelledFn,
          typename CanRetryAtSafeFn, typename RecoverSamePartFn,
          typename BeginSafeRetryFn, typename EnsureFaultSetFn,
          typename CheckSamePartFn, typename TimedTrialFn,
          typename OnFillerFaultFn, typename OnCandidateTickFn>
inline bool populate_tree_leaf_or_fail(
        p1_tree::Plan &next_plan,
        const p1_shuffle::Shuffle &shuffle,
        uint32_t initial_spacing_us,
        uint32_t safe_spacing_us,
        uint32_t rng_seed,
        uint32_t retry_rng_seed,
        IsFoundFn &&is_found,
        IsCancelledFn &&is_cancelled,
        CanRetryAtSafeFn &&can_retry_at_safe,
        RecoverSamePartFn &&recover_same_part,
        BeginSafeRetryFn &&begin_safe_retry,
        EnsureFaultSetFn &&ensure_fault_set,
        CheckSamePartFn &&check_same_part,
        TimedTrialFn &&run_timed_trial,
        OnFillerFaultFn &&on_filler_fault,
        OnCandidateTickFn &&on_candidate_tick) {
    if (next_plan.stage != p1_tree::Stage::SweepDepth3) return false;
    const std::array<uint8_t, 3> p3{{
        next_plan.b0[next_plan.root],
        next_plan.b1[next_plan.b1_cursor],
        next_plan.b2[next_plan.b2_cursor]}};
    std::array<uint8_t, p1_depth_progressive::B3StoredTopCount> b3_top{};
    if (measure_top_candidates(
            p3, shuffle, rng_seed, initial_spacing_us, &b3_top,
            is_cancelled, check_same_part, run_timed_trial,
            on_filler_fault, on_candidate_tick)) {
        next_plan.b3_top_count = static_cast<uint8_t>(b3_top.size());
        next_plan.b3_top = b3_top;
        return true;
    }
    if (is_found() || is_cancelled()) return false;
    if (initial_spacing_us < safe_spacing_us &&
        can_retry_at_safe() &&
        recover_same_part()) {
        begin_safe_retry(safe_spacing_us);
        b3_top = {};
        if (measure_top_candidates(
                p3, shuffle, retry_rng_seed, safe_spacing_us, &b3_top,
                is_cancelled, check_same_part, run_timed_trial,
                on_filler_fault, on_candidate_tick)) {
            next_plan.b3_top_count = static_cast<uint8_t>(b3_top.size());
            next_plan.b3_top = b3_top;
            return true;
        }
        if (is_found() || is_cancelled()) return false;
    }
    ensure_fault_set();
    return false;
}

} // namespace p1_b3_preorder
