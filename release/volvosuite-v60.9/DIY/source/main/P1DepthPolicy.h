// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

// Pure P1 rank/sweep policy. No CAN, USB, checkpoint, or part-number access.
// A stable rank is evidence for selecting a prefix, never proof of a PIN;
// only a paired positive authorization followed by a fresh positive check is.
namespace p1_depth {

constexpr unsigned Candidates = 100;
constexpr unsigned Blocks = 4; // Two chronological blocks in each pass.
constexpr unsigned RankedAlternates = 3;
constexpr double NearTieWindowUs = 0.5;
constexpr double TournamentNearTieWindowUs = 0.08;
constexpr double EliminatedBlockThresholdUs = -400.0;
constexpr bool isEliminatedBlock(double value) {
    return value <= EliminatedBlockThresholdUs;
}
constexpr uint32_t MaxUniquePerSession = 1000000;
// Suffix only. Rank preflight and B0/B1/B2 measurement add their own bounded
// authorization calls before a suffix slice begins.
constexpr uint32_t MaxSuffixAuthorizationCallsPerSlice =
    MaxUniquePerSession + 1; // Reserve one independent positive verification.
using Pin = std::array<uint8_t, 6>;
using Order = std::array<uint8_t, Candidates>; // Packed-BCD outer-byte order.

constexpr uint8_t bcd(unsigned value) {
    return static_cast<uint8_t>(((value / 10u) << 4u) | (value % 10u));
}
constexpr bool validBcd(uint8_t value) {
    return (value >> 4u) <= 9u && (value & 15u) <= 9u;
}
constexpr unsigned ordinal(uint8_t value) {
    return (value >> 4u) * 10u + (value & 15u);
}
constexpr Order identityOrder() {
    Order result{};
    for (unsigned i = 0; i < Candidates; ++i) result[i] = bcd(i);
    return result;
}
constexpr bool validOrder(const Order &order) {
    std::array<bool, Candidates> seen{};
    for (uint8_t value : order) {
        if (!validBcd(value) || seen[ordinal(value)]) return false;
        seen[ordinal(value)] = true;
    }
    return true;
}

struct CandidateEvidence {
    std::array<double, Blocks> block_mean_us{};
    uint8_t completed_blocks = 0;
};

enum class RankReason : uint8_t {
    Stable, CombinedTop3, RestoredSelection, InvalidEvidence, PassLeadersDisagree,
    PassMarginWeak, BlockDispersionWeak
};

struct Decision {
    bool confident = false;
    uint8_t leader = 0;
    std::array<uint8_t, 2> pass_leader{};
    // Ordered by the equal-weight, two-pass trimmed score. The beam worker
    // ranks B1/B2 separately under each retained parent. A weak B2 rank
    // selects a depth-2 sweep that visits all 100 B2 values.
    std::array<uint8_t, RankedAlternates> top_candidates{};
    std::array<std::array<uint8_t, RankedAlternates>, 2>
        pass_top_candidates{};
    std::array<uint8_t, 2> leader_pass_rank{};
    std::array<uint8_t, 2> pass_near_tie_count{};
    uint8_t top3_overlap_count = 0;
    uint8_t near_tie_count = 0;
    RankReason reason = RankReason::InvalidEvidence;
    double pooled_margin_us = 0;
    double min_pass_margin_us = 0;
    double min_lower_margin_us = 0;
    // Block-drift lower margin against the closest pooled rival. B0/B1 may
    // retain a provisional Top-K beam even when this is nonpositive, but B2
    // must sweep all B2 values instead of fixing one uncertain byte.
    double runner_up_lower_margin_us = 0;
};

constexpr bool finiteScore(double value) {
    return value == value &&
           value <= std::numeric_limits<double>::max() &&
           value >= -std::numeric_limits<double>::max();
}
template <std::size_t N>
constexpr bool completeEvidence(const std::array<CandidateEvidence, N> &rows) {
    for (const auto &row : rows) {
        if (row.completed_blocks != Blocks) return false;
        for (double score : row.block_mean_us)
            if (!finiteScore(score)) return false;
    }
    return true;
}
constexpr double absScore(double value) {
    return value < 0 ? -value : value;
}

constexpr bool scoreBefore(double left, unsigned left_index,
                           double right, unsigned right_index) {
    return left > right || (left == right && left_index < right_index);
}

constexpr std::array<uint8_t, RankedAlternates> topThree(
        const std::array<double, Candidates> &scores) {
    std::array<uint8_t, RankedAlternates> ordered{};
    unsigned count = 0;
    for (unsigned candidate = 0; candidate < Candidates; ++candidate) {
        unsigned at = 0;
        while (at < count &&
               !scoreBefore(scores[candidate], candidate,
                            scores[ordered[at]], ordered[at])) ++at;
        if (at >= RankedAlternates) continue;
        if (count < RankedAlternates) ++count;
        for (unsigned move = count - 1u; move > at; --move)
            ordered[move] = ordered[move - 1u];
        ordered[at] = static_cast<uint8_t>(candidate);
    }
    return ordered;
}

constexpr Decision decide_with_policy(
        const std::array<CandidateEvidence, Candidates> &evidence,
        bool guard_block_reversal) {
    Decision result{};
    std::array<double, Candidates> pass0{};
    std::array<double, Candidates> pass1{};
    std::array<double, Candidates> pooled{};
    for (unsigned c = 0; c < Candidates; ++c) {
        if (evidence[c].completed_blocks != Blocks) return result;
        for (double value : evidence[c].block_mean_us)
            if (!finiteScore(value)) return result;
        pass0[c] = (evidence[c].block_mean_us[0] +
                    evidence[c].block_mean_us[1]) / 2.0;
        pass1[c] = (evidence[c].block_mean_us[2] +
                    evidence[c].block_mean_us[3]) / 2.0;
        pooled[c] = (pass0[c] + pass1[c]) / 2.0;
        if (!finiteScore(pass0[c]) || !finiteScore(pass1[c]) ||
            !finiteScore(pooled[c])) return result;
    }
    const auto pass0_top = topThree(pass0);
    const auto pass1_top = topThree(pass1);
    result.pass_top_candidates = {pass0_top, pass1_top};
    result.top_candidates = topThree(pooled);
    result.leader = result.top_candidates[0];
    result.pass_leader = {pass0_top[0], pass1_top[0]};
    result.pooled_margin_us = pooled[result.leader] -
                              pooled[result.top_candidates[1]];
    for (unsigned c : pass0_top)
        for (unsigned other : pass1_top)
            if (c == other) ++result.top3_overlap_count;
    for (unsigned p = 0; p < 2; ++p) {
        const auto &scores = p == 0 ? pass0 : pass1;
        uint8_t rank = 1;
        for (unsigned c = 0; c < Candidates; ++c)
            if (scoreBefore(scores[c], c, scores[result.leader],
                            result.leader)) ++rank;
        result.leader_pass_rank[p] = rank;
    }
    for (unsigned c : result.top_candidates)
        if (pooled[result.leader] - pooled[c] <= NearTieWindowUs)
            ++result.near_tie_count;
    for (unsigned c : pass0_top)
        if (pass0[pass0_top[0]] - pass0[c] <= NearTieWindowUs)
            ++result.pass_near_tie_count[0];
    for (unsigned c : pass1_top)
        if (pass1[pass1_top[0]] - pass1[c] <= NearTieWindowUs)
            ++result.pass_near_tie_count[1];
    if (result.leader_pass_rank[0] > RankedAlternates ||
        result.leader_pass_rank[1] > RankedAlternates) {
        result.reason = RankReason::PassLeadersDisagree;
        return result;
    }
    if (result.pooled_margin_us <= 0) {
        result.reason = RankReason::PassMarginWeak;
        return result;
    }
    double min_pass = std::numeric_limits<double>::infinity();
    double min_lower = std::numeric_limits<double>::infinity();
    bool pass_weak = false;
    bool dispersion_weak = false;
    bool runner_up_block_reversal = false;
    for (unsigned c = 0; c < Candidates; ++c) {
        if (c == result.leader) continue;
        const double margin0 = pass0[result.leader] - pass0[c];
        const double margin1 = pass1[result.leader] - pass1[c];
        if (!finiteScore(margin0) || !finiteScore(margin1)) return Decision{};
        min_pass = std::min(min_pass, std::min(margin0, margin1));
        if (margin0 <= 0 || margin1 <= 0) pass_weak = true;
        std::array<double, Blocks> differences{};
        double mean = 0;
        for (unsigned block = 0; block < Blocks; ++block) {
            differences[block] = evidence[result.leader].block_mean_us[block] -
                                 evidence[c].block_mean_us[block];
            if (!finiteScore(differences[block])) return Decision{};
            mean += differences[block] / Blocks;
        }
        double max_deviation = 0;
        for (double value : differences)
            max_deviation = std::max(max_deviation, absScore(value - mean));
        if (c == result.top_candidates[1]) {
            // A #1/#2 split between passes is legitimate, but opposing
            // block signs *inside* one pass mean that pass did not reproduce
            // the leader's advantage over its closest pooled rival. Keep
            // the Top-K alternatives, then retry Fast at Safe or sweep B2
            // at depth two instead of locking a noisy third byte.
            const auto reverses = [](double a, double b) {
                return (a < 0 && b > 0) || (a > 0 && b < 0);
            };
            runner_up_block_reversal =
                reverses(differences[0], differences[1]) ||
                reverses(differences[2], differences[3]);
        }
        // A conservative, unit-free stability rule. It compares the signal
        // against this ESP/module's observed block drift, without a fixed
        // microsecond threshold or a claim of a formal confidence interval.
        const double lower = mean - 2.0 * max_deviation;
        if (!finiteScore(lower)) return Decision{};
        min_lower = std::min(min_lower, lower);
        if (lower <= 0) dispersion_weak = true;
        if (c == result.top_candidates[1])
            result.runner_up_lower_margin_us = lower;
    }
    result.min_pass_margin_us = min_pass;
    result.min_lower_margin_us = min_lower;
    if (guard_block_reversal && runner_up_block_reversal) {
        result.reason = RankReason::BlockDispersionWeak;
        return result;
    }
    // The old all-rivals lower-bound gate discarded a pooled #1 that was
    // #1/#2 in independent passes. Keep its margins as diagnostics; direct
    // positive authorization, never rank evidence, proves the PIN.
    result.confident = true;
    result.reason = !pass_weak && !dispersion_weak &&
        result.pass_leader[0] == result.pass_leader[1] &&
        result.pass_leader[0] == result.leader ?
            RankReason::Stable : RankReason::CombinedTop3;
    return result;
}

constexpr Decision decide(
        const std::array<CandidateEvidence, Candidates> &evidence) {
    return decide_with_policy(evidence, true);
}

// Version-3 and version-5 journals retain the original confidence rule under
// their existing profile fingerprints. Their partially completed rank cells
// must not be reinterpreted by the version-7 block-reversal guard on resume.
constexpr Decision decide_legacy(
        const std::array<CandidateEvidence, Candidates> &evidence) {
    return decide_with_policy(evidence, false);
}

// A weak two-pass correlation is still usable for an explicitly provisional
// Top-K beam. It must never be presented as a locked byte or a verified PIN.
// Only malformed/incomplete evidence prevents conditional exploration.
constexpr bool canExploreTopK(const Decision &decision) {
    if (decision.reason == RankReason::InvalidEvidence) return false;
    std::array<bool, Candidates> seen{};
    for (uint8_t candidate : decision.top_candidates) {
        if (candidate >= Candidates || seen[candidate]) return false;
        seen[candidate] = true;
    }
    return true;
}

// A completed Fast rank can be transport-clean yet too noisy to choose a
// prefix. Replay only this position at Safe before committing its beam. The
// Safe result may still be provisional; a timing rank never proves a PIN.
constexpr bool needsSafeRankRetry(const Decision &decision) {
    return canExploreTopK(decision) && !decision.confident;
}

// A near tie at B2 must not lock the sweep to a single uncertain byte.
// Depth 2 retains the selected B0/B1 parent and visits every B2 value.
// Production continues across durable slices on chip; an explicit budget
// still bounds a diagnostic invocation.
constexpr uint8_t sweepDepthAfterB2(const Decision &decision) {
    return decision.confident && decision.near_tie_count == 1u &&
           decision.runner_up_lower_margin_us > 0 ? 3u : 2u;
}

// Version-3/version-5 resumes retain their original near-tie depth rule.
constexpr uint8_t sweepDepthAfterB2Legacy(const Decision &decision) {
    return decision.confident && decision.near_tie_count == 1u ? 3u : 2u;
}

// Precision-weighted decision rule for the 4-stage 144,000-call tournament:
//   - Any candidate carrying an explicit `EliminatedScoreRaw` (`<= -400.0` us)
//     in finalist blocks 1 or 3 was eliminated before finalist sampling and
//     cannot enter Top-3, overtake measured finalists, or distort margins
//     (eliminating copied-screening-score selection bias).
//   - Independent Pass A (`0.25 * block[0] + 0.75 * block[1]`, 2,560 frames)
//     and independent Pass B (`0.25 * block[2] + 0.75 * block[3]`, 2,560 frames)
//     cross-validate each other; `confident` holds when the pooled leader has
//     strictly positive pooled margin and finishes in the Top 5 of both
//     independent passes.
constexpr Decision decide_tournament(
        const std::array<CandidateEvidence, Candidates> &evidence) {
    Decision result{};
    std::array<double, Candidates> pass0{};
    std::array<double, Candidates> pass1{};
    std::array<double, Candidates> pooled{};
    std::array<bool, Candidates> finalist{};
    unsigned finalist_count = 0;

    for (unsigned c = 0; c < Candidates; ++c) {
        if (evidence[c].completed_blocks != Blocks) return result;
        for (double value : evidence[c].block_mean_us)
            if (!finiteScore(value)) return result;
        const bool elim_s2 = isEliminatedBlock(evidence[c].block_mean_us[2]);
        const bool elim_fin = elim_s2 ||
            isEliminatedBlock(evidence[c].block_mean_us[1]) ||
            isEliminatedBlock(evidence[c].block_mean_us[3]);
        if (!elim_fin) {
            finalist[c] = true;
            ++finalist_count;
            pass0[c] = 0.25 * evidence[c].block_mean_us[0] +
                       0.75 * evidence[c].block_mean_us[1];
            pass1[c] = 0.25 * evidence[c].block_mean_us[2] +
                       0.75 * evidence[c].block_mean_us[3];
            pooled[c] = 0.5 * (pass0[c] + pass1[c]);
        } else if (!elim_s2) {
            const double s12 = 0.5 * (evidence[c].block_mean_us[0] +
                                      evidence[c].block_mean_us[2]);
            pass0[c] = -1000.0 + evidence[c].block_mean_us[0];
            pass1[c] = -1000.0 + evidence[c].block_mean_us[2];
            pooled[c] = -1000.0 + s12;
        } else {
            pass0[c] = -2000.0 + evidence[c].block_mean_us[0];
            pass1[c] = -2000.0 + evidence[c].block_mean_us[0];
            pooled[c] = -2000.0 + evidence[c].block_mean_us[0];
        }
        if (!finiteScore(pass0[c]) || !finiteScore(pass1[c]) ||
            !finiteScore(pooled[c])) return result;
    }
    if (finalist_count < RankedAlternates) return result;

    const auto pass0_top = topThree(pass0);
    const auto pass1_top = topThree(pass1);
    result.pass_top_candidates = {pass0_top, pass1_top};
    result.top_candidates = topThree(pooled);
    for (uint8_t top_c : result.top_candidates)
        if (!finalist[top_c]) return Decision{};

    result.leader = result.top_candidates[0];
    result.pass_leader = {pass0_top[0], pass1_top[0]};
    result.pooled_margin_us = pooled[result.leader] -
                              pooled[result.top_candidates[1]];

    for (unsigned c : pass0_top)
        for (unsigned other : pass1_top)
            if (c == other) ++result.top3_overlap_count;

    for (unsigned p = 0; p < 2; ++p) {
        const auto &scores = p == 0 ? pass0 : pass1;
        uint8_t rank = 1;
        for (unsigned c = 0; c < Candidates; ++c) {
            if (!finalist[c]) continue;
            if (scoreBefore(scores[c], c, scores[result.leader],
                            result.leader)) ++rank;
        }
        result.leader_pass_rank[p] = rank;
    }

    for (unsigned c : result.top_candidates)
        if (pooled[result.leader] - pooled[c] <= TournamentNearTieWindowUs)
            ++result.near_tie_count;
    for (unsigned c : pass0_top)
        if (pass0[pass0_top[0]] - pass0[c] <= TournamentNearTieWindowUs)
            ++result.pass_near_tie_count[0];
    for (unsigned c : pass1_top)
        if (pass1[pass1_top[0]] - pass1[c] <= TournamentNearTieWindowUs)
            ++result.pass_near_tie_count[1];

    constexpr uint8_t MaxTournamentLeaderPassRank = 5u;
    if (result.leader_pass_rank[0] > MaxTournamentLeaderPassRank ||
        result.leader_pass_rank[1] > MaxTournamentLeaderPassRank) {
        result.reason = RankReason::PassLeadersDisagree;
        return result;
    }
    if (result.pooled_margin_us <= 0.0) {
        result.reason = RankReason::PassMarginWeak;
        return result;
    }

    double min_pass = std::numeric_limits<double>::infinity();
    double min_lower = std::numeric_limits<double>::infinity();
    bool pass_weak = false;
    for (unsigned c = 0; c < Candidates; ++c) {
        if (c == result.leader || !finalist[c]) continue;
        const double margin0 = pass0[result.leader] - pass0[c];
        const double margin1 = pass1[result.leader] - pass1[c];
        if (!finiteScore(margin0) || !finiteScore(margin1)) return Decision{};
        min_pass = std::min(min_pass, std::min(margin0, margin1));
        if (margin0 <= 0.0 || margin1 <= 0.0) pass_weak = true;
        const double mean_m = 0.5 * (margin0 + margin1);
        const double half_diff = 0.5 * absScore(margin0 - margin1);
        const double lower = mean_m - half_diff;
        min_lower = std::min(min_lower, lower);
        if (c == result.top_candidates[1])
            result.runner_up_lower_margin_us = lower;
    }
    result.min_pass_margin_us = min_pass;
    result.min_lower_margin_us = min_lower;
    result.confident = true;
    result.reason = !pass_weak &&
        result.pass_leader[0] == result.pass_leader[1] &&
        result.pass_leader[0] == result.leader ?
            RankReason::Stable : RankReason::CombinedTop3;
    return result;
}

// In P1B7 Top-3 tree mode, all three B2 `top_candidates` (`3 x 1M` trials) are
// swept sequentially before advancing B1, so a close #1/#2 B2 race among
// confident two-pass finalists must enter `SweepDepth3` rather than discarding
// B2 and falling back to a 100M-trial (`~23-hour`) `SweepDepth2` sweep.
constexpr uint8_t sweepDepthAfterB2Tournament(const Decision &decision) {
    return decision.confident ? 3u : 2u;
}

inline Order pooledOrder_tournament(
        const std::array<CandidateEvidence, Candidates> &evidence) {
    auto score_of = [&](unsigned c) -> double {
        const auto &b = evidence[c].block_mean_us;
        const bool elim_s2 = isEliminatedBlock(b[2]);
        const bool elim_fin = elim_s2 || isEliminatedBlock(b[1]) ||
                              isEliminatedBlock(b[3]);
        if (!elim_fin)
            return 0.5 * ((0.25 * b[0] + 0.75 * b[1]) +
                          (0.25 * b[2] + 0.75 * b[3]));
        if (!elim_s2)
            return -1000.0 + 0.5 * (b[0] + b[2]);
        return -2000.0 + b[0];
    };
    Order order = identityOrder();
    std::sort(order.begin(), order.end(), [&](uint8_t a, uint8_t b) {
        const double left = score_of(ordinal(a));
        const double right = score_of(ordinal(b));
        return left == right ? a < b : left > right;
    });
    return order;
}

inline Order pooledOrder(
        const std::array<CandidateEvidence, Candidates> &evidence) {
    Order order = identityOrder();
    std::sort(order.begin(), order.end(), [&](uint8_t a, uint8_t b) {
        const auto &left_blocks = evidence[ordinal(a)].block_mean_us;
        const auto &right_blocks = evidence[ordinal(b)].block_mean_us;
        double left = 0, right = 0;
        for (unsigned i = 0; i < Blocks; ++i) {
            left += left_blocks[i];
            right += right_blocks[i];
        }
        return left == right ? a < b : left > right;
    });
    return order;
}

constexpr uint32_t suffixSpace(uint8_t depth) {
    return depth == 2 ? 100000000u : depth == 3 ? 1000000u : 0u;
}

// Hot-loop form. The caller must validate the complete outer order and
// ranked prefix once before its first trial, then keep both immutable for the
// entire checkpointed session. Avoid scanning 100 order entries per trial.
constexpr bool suffixLogicalFromValidatedOrder(
        const Pin &prefix, uint8_t depth, uint32_t index,
        const Order &outer_order, Pin *out) {
    if (!out || index >= suffixSpace(depth)) return false;
    Pin candidate = prefix;
    if (depth == 2) {
        candidate[2] = outer_order[index / 1000000u];
        const uint32_t rest = index % 1000000u;
        candidate[3] = bcd(rest / 10000u);
        candidate[4] = bcd((rest / 100u) % 100u);
        candidate[5] = bcd(rest % 100u);
    } else if (depth == 3) {
        candidate[3] = outer_order[index / 10000u];
        const uint32_t rest = index % 10000u;
        candidate[4] = bcd(rest / 100u);
        candidate[5] = bcd(rest % 100u);
    } else return false;
    *out = candidate;
    return true;
}

// The unranked outer byte is B2 for depth 2, B3 for depth 3. The order may
// improve expected time to discovery, but must always contain all 100 values.
constexpr bool suffixLogical(const Pin &prefix, uint8_t depth, uint32_t index,
                             const Order &outer_order, Pin *out) {
    if (!suffixSpace(depth) || !validOrder(outer_order)) return false;
    for (unsigned i = 0; i < depth; ++i)
        if (!validBcd(prefix[i])) return false;
    return suffixLogicalFromValidatedOrder(prefix, depth, index,
                                           outer_order, out);
}

// Checked inverse for checkpoint auditing and test vectors. The production
// hot loop only needs the forward mapping above.
constexpr bool suffixIndex(const Pin &prefix, uint8_t depth,
                           const Pin &candidate, const Order &outer_order,
                           uint32_t *out) {
    if (!out || !suffixSpace(depth) || !validOrder(outer_order)) return false;
    for (unsigned i = 0; i < 6; ++i) {
        if (!validBcd(candidate[i])) return false;
        if (i < depth && (candidate[i] != prefix[i] ||
                          !validBcd(prefix[i]))) return false;
    }
    unsigned outer = Candidates;
    for (unsigned i = 0; i < Candidates; ++i)
        if (outer_order[i] == candidate[depth]) {
            outer = i;
            break;
        }
    if (outer == Candidates) return false;
    if (depth == 2) {
        *out = static_cast<uint32_t>(outer) * 1000000u +
               ordinal(candidate[3]) * 10000u +
               ordinal(candidate[4]) * 100u + ordinal(candidate[5]);
    } else {
        *out = static_cast<uint32_t>(outer) * 10000u +
               ordinal(candidate[4]) * 100u + ordinal(candidate[5]);
    }
    return *out < suffixSpace(depth);
}

enum class Coverage : uint8_t { Invalid, Incomplete, Exhausted };

struct SliceResult {
    Coverage after_completion = Coverage::Invalid;
    uint32_t start = 0;
    uint32_t end_exclusive = 0;
    uint32_t total = 0;
};

// A slice covers at most one million unique suffixes plus at most one
// confirmation call. A production beam run may commit and continue through
// multiple slices. On a non-positive terminal response, persist
// end_exclusive as the next offset. A matched candidate that cannot be
// positively reverified is a fault, not Found or Exhausted.
constexpr SliceResult slice(uint8_t depth, uint32_t start,
                            uint32_t max_unique = MaxUniquePerSession) {
    const uint32_t total = suffixSpace(depth);
    if (!total || start > total || !max_unique ||
        max_unique > MaxUniquePerSession) return {};
    const uint32_t remaining = total - start;
    const uint32_t count = remaining < max_unique ? remaining : max_unique;
    const uint32_t end = start + count;
    return {end == total ? Coverage::Exhausted : Coverage::Incomplete,
            start, end, total};
}

constexpr bool verifiedPositive(bool first_paired_positive,
                                bool second_paired_positive,
                                bool same_live_part, bool same_shuffle) {
    return first_paired_positive && second_paired_positive &&
           same_live_part && same_shuffle;
}

} // namespace p1_depth
