// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1DepthPolicy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// Host-testable 4-stage 144,000-call direct equal-stuffing round-centered
// tournament ranking and adaptive spike/mean residual estimator.
//
// Why this replaces v56's 54,400-call 2-step ABBA ranker:
//   1. Eliminates copied screening scores: candidates pruned before finalist
//      stages receive an explicit unmeasured sentinel (`EliminatedScoreRaw` =
//      `-32000`, `-500.0` us) in FRAM cells 100..399 rather than copying their
//      noisy screening scores forward as fake later-pass measurements.
//   2. 4x higher Fisher information per CAN frame: every round permutes the K
//      active candidates with matched full-frame CAN bit-stuffing and subtracts
//      the round baseline instead of spending 50% of frames on a 2-sample
//      `0x00` reference pair.
//   3. Dual-regime spike + broadband estimator: rejects periodic 9S12/HC12
//      timer-interrupt spikes (`mad_sd < 8.0` us) while preserving 100%-efficient
//      round-mean centering on broadband polling/Gaussian noise (`mad_sd >= 8` us).
//   4. 4-stage progressive halving mapped 1-to-1 onto P1S5's 400 FRAM cells:
//      - Group 0 (`cells 0..99`, `block_mean_us[0]`): 100 candidates x 640 frames (64,000)
//      - Group 1 (`cells 100..199`, `block_mean_us[2]`): Top 56 survivors x 640 frames (35,840)
//      - Group 2 (`cells 200..299`, `block_mean_us[1]`): Top 22 finalists x 480 + Top 8 x 1,440 (22,080, Pass A)
//      - Group 3 (`cells 300..399`, `block_mean_us[3]`): Top 22 finalists x 480 + Top 8 x 1,440 (22,080, Pass B)
//      Total = 144,000 timed frames/byte (~3.1-3.4 min/byte at 250 us Fast).
namespace p1_depth_progressive {

// Retained solely for bit-exact version-8 FNV-1a TreeProfileFingerprint parity
// with Windows host `P1CheckpointArchive.cs`.
constexpr uint32_t ProfileFingerprintCallsPerPosition = 54400u;

constexpr unsigned Stage1Candidates = 100u;
constexpr unsigned Stage1Rounds = 640u;
constexpr unsigned Stage1FastRounds = 160u;
constexpr unsigned Stage2Survivors = 56u;
constexpr unsigned Stage2Rounds = 640u;
constexpr unsigned Stage2FastRounds = 160u;
constexpr unsigned FinalistCount = 22u;
constexpr unsigned FinalistTierARounds = 480u;
constexpr unsigned FinalistFastTierARounds = 140u;
constexpr unsigned FinalistTierBSurvivors = 8u;
constexpr unsigned FinalistTierBRounds = 1440u;
constexpr unsigned FinalistFastTierBRounds = 380u;

// Adaptive early-dominance noise & margin gates:
// On clean bench CEMs (se <= 0.78 us at 160 rounds) with dual-pass independent
// finalist agreement, each byte finishes in 37,200 frames (~60s at 613/s ->
// ~3.5-5.2 min total to verified 6-byte PIN). On broadband/noisy buses or
// ambiguous finalists, each stage seamlessly extends to the full 144,000-frame
// Deep tournament ceiling without losing prior samples.
constexpr double FastNoiseFloorSeThresholdUs = 0.78;
constexpr double FastPassMinElevationUs = 0.55;
constexpr double FastPassMinElevationSigma = 2.60;
constexpr double FastPassMinLeadUs = 0.30;
constexpr double FastPassMinLeadPairSigma = 1.15;

constexpr uint32_t FastProgressiveRankCallsPerPosition =
    Stage1Candidates * Stage1FastRounds +
    Stage2Survivors * Stage2FastRounds +
    2u * (FinalistCount * FinalistFastTierARounds +
          FinalistTierBSurvivors * FinalistFastTierBRounds);
static_assert(FastProgressiveRankCallsPerPosition == 37200u);

// Legacy v7/v8 constants retained for legacy 400k fallback & unit tests.
constexpr unsigned LegacyDuosPerBlock = 250u;
constexpr unsigned LegacyTrim = LegacyDuosPerBlock / 10u;
constexpr unsigned LegacyV8FinalistCount = 20u;

// Adaptive 2-stage B3 Top-11 pre-order schedule (11,260 fast / 19,920 deep).
constexpr unsigned B3Stage1Rounds = 120u;
constexpr unsigned B3FastStage1Rounds = 64u;
constexpr unsigned B3Stage2Survivors = 36u;
constexpr unsigned B3Stage2Rounds = 220u;
constexpr unsigned B3FastStage2Rounds = 135u;
constexpr double B3FastNoiseFloorSeThresholdUs = 0.98;
constexpr uint32_t B3FastPreorderNominalFrames =
    100u * B3FastStage1Rounds + B3Stage2Survivors * B3FastStage2Rounds;
static_assert(B3FastPreorderNominalFrames == 11260u);
constexpr uint32_t B3PreorderNominalFrames =
    100u * B3Stage1Rounds + B3Stage2Survivors * B3Stage2Rounds;
static_assert(B3PreorderNominalFrames == 19920u);
constexpr unsigned B3StoredTopCount = 11u;

// Explicit FRAM sentinel (`-500.0` us at `ScoreScale = 64.0`) marking a
// candidate eliminated in an earlier stage so unregressed screening noise
// can never overtake measured finalists.
constexpr int16_t EliminatedScoreRaw = -32000;
constexpr double EliminatedScoreUs = -500.0;

constexpr uint32_t ProgressiveRankCallsPerPosition =
    Stage1Candidates * Stage1Rounds +
    Stage2Survivors * Stage2Rounds +
    2u * (FinalistCount * FinalistTierARounds +
          FinalistTierBSurvivors * FinalistTierBRounds);
static_assert(ProgressiveRankCallsPerPosition == 144000u);

// Insertion-sort helper avoiding GCC -O2 std::sort small-array false positives
// and guaranteeing deterministic tie-breaking by ascending candidate ordinal.
template <typename ScoreFn>
inline void sort_ordinals_desc(uint8_t *indices, unsigned count,
                               ScoreFn &&score_of) {
    for (unsigned i = 1; i < count; ++i) {
        const uint8_t cur = indices[i];
        const double cur_score = score_of(cur);
        unsigned j = i;
        while (j > 0) {
            const uint8_t prev = indices[j - 1u];
            const double prev_score = score_of(prev);
            if (prev_score > cur_score ||
                (prev_score == cur_score && prev < cur))
                break;
            indices[j] = prev;
            --j;
        }
        indices[j] = cur;
    }
}

inline void sort_doubles_asc(double *values, unsigned count) {
    for (unsigned i = 1; i < count; ++i) {
        const double cur = values[i];
        unsigned j = i;
        while (j > 0 && values[j - 1u] > cur) {
            values[j] = values[j - 1u];
            --j;
        }
        values[j] = cur;
    }
}

// Robust standard-error estimator across N candidate means using the lower-bulk
// [20th, 75th] inter-quantile span so 1..3 elevated signal bytes in the upper
// tail never inflate the estimated noise floor.
// Phi^-1(0.75) - Phi^-1(0.20) = 0.6745 - (-0.8416) = 1.5161.
inline double bulk_se_iqr(const double *means, unsigned count) {
    if (!means || count < 6u || count > p1_depth::Candidates) return 99.0;
    std::array<double, p1_depth::Candidates> sorted{};
    for (unsigned i = 0; i < count; ++i) sorted[i] = means[i];
    sort_doubles_asc(sorted.data(), count);
    const double q20 = sorted[(count * 20u) / 100u];
    const double q75 = sorted[(count * 75u) / 100u];
    return std::max(0.06, (q75 - q20) / 1.5161);
}

struct FastPassDominance {
    bool dominant = false;
    uint8_t leader = 0;
    double lead_us = 0.0;
    double elevation_us = 0.0;
};

inline FastPassDominance evaluate_fast_pass_dominance(
        const uint8_t *tier_b_candidates,
        unsigned tier_b_count,
        const double *pass_means_us,
        double stage1_se_us) {
    FastPassDominance out{};
    if (!tier_b_candidates || !pass_means_us || tier_b_count < 4u ||
        tier_b_count > p1_depth::Candidates)
        return out;
    std::array<uint8_t, p1_depth::Candidates> ranked{};
    for (unsigned i = 0; i < tier_b_count; ++i)
        ranked[i] = tier_b_candidates[i];
    sort_ordinals_desc(ranked.data(), tier_b_count,
        [&](uint8_t c) { return pass_means_us[c]; });

    out.leader = ranked[0];
    const double top1 = pass_means_us[ranked[0]];
    const double top2 = pass_means_us[ranked[1]];
    double rest_sum = 0.0;
    const unsigned rest_n = tier_b_count - 2u;
    for (unsigned i = 2u; i < tier_b_count; ++i)
        rest_sum += pass_means_us[ranked[i]];
    const double rest_mean = rest_sum / static_cast<double>(rest_n);
    out.lead_us = top1 - top2;
    out.elevation_us = top1 - rest_mean;

    const double fast_total_rounds = static_cast<double>(
        FinalistFastTierARounds + FinalistFastTierBRounds);
    const double se_top = std::max(0.06, stage1_se_us * std::sqrt(
        static_cast<double>(Stage1FastRounds) / fast_total_rounds));
    out.dominant =
        (out.elevation_us >= FastPassMinElevationUs) &&
        (out.elevation_us >= FastPassMinElevationSigma * se_top) &&
        (out.lead_us >= FastPassMinLeadUs) &&
        (out.lead_us >= FastPassMinLeadPairSigma * (1.41421356 * se_top));
    return out;
}

// Deterministically select Stage-2 survivors (`Top 56`) from saved Group-0
// (`cells 0..99`, `block_mean_us[0]`) alone. Safe across mid-Group-1 power cuts.
inline std::array<bool, p1_depth::Candidates> select_stage2_survivors(
        const std::array<p1_depth::CandidateEvidence, p1_depth::Candidates>
            &evidence) {
    std::array<uint8_t, p1_depth::Candidates> indices{};
    for (unsigned i = 0; i < p1_depth::Candidates; ++i)
        indices[i] = static_cast<uint8_t>(i);
    sort_ordinals_desc(indices.data(), p1_depth::Candidates,
        [&](uint8_t c) { return evidence[c].block_mean_us[0]; });
    std::array<bool, p1_depth::Candidates> mask{};
    for (unsigned i = 0; i < Stage2Survivors; ++i)
        mask[indices[i]] = true;
    return mask;
}

// Deterministically select `FinalistCount` (`Top 22`) finalists from saved
// FRAM `cells 0..199` (`block_mean_us[0]` and `block_mean_us[2]`). Candidates
// eliminated in Stage 1 carry `block_mean_us[2] <= EliminatedThresholdUs` and
// cannot enter the finalist pool. Safe across mid-Group-2/3 power cuts.
inline std::array<bool, p1_depth::Candidates> select_tournament_finalists(
        const std::array<p1_depth::CandidateEvidence, p1_depth::Candidates>
            &evidence,
        unsigned target_count = FinalistCount) {
    std::array<uint8_t, p1_depth::Candidates> eligible{};
    unsigned eligible_count = 0;
    for (unsigned i = 0; i < p1_depth::Candidates; ++i) {
        if (!p1_depth::isEliminatedBlock(evidence[i].block_mean_us[2]))
            eligible[eligible_count++] = static_cast<uint8_t>(i);
    }
    // Fallback if fewer than target_count were marked eligible (e.g. corrupt/test).
    if (eligible_count < target_count) {
        eligible_count = p1_depth::Candidates;
        for (unsigned i = 0; i < p1_depth::Candidates; ++i)
            eligible[i] = static_cast<uint8_t>(i);
    }
    sort_ordinals_desc(eligible.data(), eligible_count, [&](uint8_t c) {
        return evidence[c].block_mean_us[0] + evidence[c].block_mean_us[2];
    });
    std::array<bool, p1_depth::Candidates> mask{};
    const unsigned keep = target_count <= eligible_count ?
        target_count : eligible_count;
    for (unsigned i = 0; i < keep; ++i)
        mask[eligible[i]] = true;
    return mask;
}

// Legacy 20-finalist selector retained for backward compatibility with existing
// unit tests and any mid-Group-2/3 v56 record without eliminated sentinels.
inline std::array<bool, p1_depth::Candidates> select_finalists(
        const std::array<p1_depth::CandidateEvidence, p1_depth::Candidates>
            &evidence) {
    return select_tournament_finalists(evidence, LegacyV8FinalistCount);
}

// Accumulate one shuffled round of K active candidates (`count` in `1..100`)
// into per-candidate running sums and counts with zero heap allocations:
//   - Direct single-frame candidates (`is_paired_delta[idx] == false`) share
//     identical CAN bit-stuffing and are centered against the round baseline:
//       * When `mad_sd < 8.0` us (tight core jitter + periodic CEM timer ISR
//         spikes), frames deviating by > `max(6.0, 2.8 * mad_sd)` from the
//         round median are dropped so +25..+95 us ISR spikes never skew means.
//       * When `mad_sd >= 8.0` us (broadband main-loop polling or Gaussian
//         noise), values are soft-Winsorized at `3.8 * mad_sd` and centered on
//         the full-efficiency round mean.
//   - Rare boundary paired-fallback candidates (`is_paired_delta[idx] == true`)
//     already hold `cand_us - ref_us` from an exact-stuff-matched pair and are
//     filtered with the same spike/Winsorization threshold.
inline void accumulate_round_residuals(
        const uint8_t *candidates,
        const double *values_us,
        const bool *is_paired_delta,
        unsigned count,
        std::array<double, p1_depth::Candidates> &sum_us,
        std::array<uint32_t, p1_depth::Candidates> &sample_count) {
    if (!candidates || !values_us || !is_paired_delta ||
        count == 0 || count > p1_depth::Candidates) return;

    std::array<double, p1_depth::Candidates> direct_vals{};
    unsigned direct_n = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (!is_paired_delta[i])
            direct_vals[direct_n++] = values_us[i];
    }

    double med = 0.0;
    double mad_sd = 12.0;
    if (direct_n >= 4u) {
        std::array<double, p1_depth::Candidates> sorted = direct_vals;
        sort_doubles_asc(sorted.data(), direct_n);
        med = (direct_n & 1u) ? sorted[direct_n / 2u] :
            0.5 * (sorted[direct_n / 2u - 1u] + sorted[direct_n / 2u]);

        std::array<double, p1_depth::Candidates> abs_dev{};
        for (unsigned i = 0; i < direct_n; ++i)
            abs_dev[i] = std::abs(direct_vals[i] - med);
        sort_doubles_asc(abs_dev.data(), direct_n);
        const double raw_mad = (direct_n & 1u) ? abs_dev[direct_n / 2u] :
            0.5 * (abs_dev[direct_n / 2u - 1u] + abs_dev[direct_n / 2u]);
        mad_sd = std::max(0.5, 1.4826 * raw_mad);
    }

    if (direct_n >= 4u && mad_sd < 8.0) {
        const double cut = std::max(6.0, 2.8 * mad_sd);
        double clean_sum = 0.0;
        unsigned clean_n = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (!is_paired_delta[i] &&
                std::abs(values_us[i] - med) <= cut) {
                clean_sum += values_us[i];
                ++clean_n;
            }
        }
        const double base = clean_n >= 2u ? (clean_sum / clean_n) : med;
        for (unsigned i = 0; i < count; ++i) {
            const uint8_t c = candidates[i];
            if (c >= p1_depth::Candidates) continue;
            if (!is_paired_delta[i]) {
                if (clean_n >= (direct_n / 2u) &&
                    std::abs(values_us[i] - med) > cut)
                    continue;
                double res = values_us[i] - base;
                if (res > cut) res = cut;
                else if (res < -cut) res = -cut;
                sum_us[c] += res;
                ++sample_count[c];
            } else {
                const double pair_cut = std::max(8.5, 3.8 * mad_sd);
                if (std::abs(values_us[i]) > pair_cut) continue;
                sum_us[c] += values_us[i];
                ++sample_count[c];
            }
        }
    } else {
        const double cut = std::max(10.0, 3.8 * mad_sd);
        double wsum = 0.0;
        std::array<double, p1_depth::Candidates> clipped{};
        for (unsigned i = 0; i < count; ++i) {
            if (!is_paired_delta[i]) {
                double d = direct_n >= 4u ? (values_us[i] - med) : values_us[i];
                if (d > cut) d = cut;
                else if (d < -cut) d = -cut;
                clipped[i] = direct_n >= 4u ? (med + d) : d;
                wsum += clipped[i];
            }
        }
        const double rmean = direct_n > 0 ? (wsum / direct_n) : 0.0;
        for (unsigned i = 0; i < count; ++i) {
            const uint8_t c = candidates[i];
            if (c >= p1_depth::Candidates) continue;
            if (!is_paired_delta[i]) {
                sum_us[c] += (clipped[i] - rmean);
                ++sample_count[c];
            } else {
                const double pair_cut = 1.4142 * cut;
                double d = values_us[i];
                if (d > pair_cut) d = pair_cut;
                else if (d < -pair_cut) d = -pair_cut;
                sum_us[c] += d;
                ++sample_count[c];
            }
        }
    }
}

// Build a deterministic 100-candidate outer sweep order placing up to N
// prioritized packed-BCD bytes first, followed by all remaining ordinals 0..99
// in ascending order. Every ordinal 0..99 appears once (`p1_depth::validOrder`).
template <std::size_t N>
inline p1_depth::Order prioritized_outer_order(
        const std::array<uint8_t, N> &priority_bcd,
        unsigned priority_count) {
    p1_depth::Order out{};
    std::array<bool, p1_depth::Candidates> seen{};
    unsigned cursor = 0;
    const unsigned limit = priority_count <= N ? priority_count : N;
    for (unsigned i = 0; i < limit; ++i) {
        const uint8_t bcd = priority_bcd[i];
        if (!p1_depth::validBcd(bcd)) continue;
        const uint8_t ord = static_cast<uint8_t>(p1_depth::ordinal(bcd));
        if (ord < p1_depth::Candidates && !seen[ord]) {
            seen[ord] = true;
            out[cursor++] = bcd;
        }
    }
    for (unsigned ord = 0; ord < p1_depth::Candidates; ++ord) {
        if (!seen[ord])
            out[cursor++] = p1_depth::bcd(ord);
    }
    return out;
}

} // namespace p1_depth_progressive
