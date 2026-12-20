// SPDX-License-Identifier: GPL-3.0-only
#include "P1DepthPolicy.h"
#include "P1Shuffle.h"
#include "p1_alt_profile.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <set>

using namespace p1_depth;

constexpr bool compile_time_suffix_checks() {
    const Order order = identityOrder();
    Pin prefix{0x15, 0x54, 0x01, 0, 0, 0};
    Pin value{};
    if (!suffixLogical(prefix, 3, 999999u, order, &value)) return false;
    const Pin expected_depth3{0x15, 0x54, 0x01, 0x99, 0x99, 0x99};
    for (unsigned i = 0; i < 6; ++i)
        if (value[i] != expected_depth3[i]) return false;
    uint32_t inverse = 0;
    if (!suffixIndex(prefix, 3, value, order, &inverse) ||
        inverse != 999999u) return false;
    if (!suffixLogical(prefix, 2, 1000000u, order, &value)) return false;
    const Pin expected_depth2{0x15, 0x54, 0x01, 0x00, 0x00, 0x00};
    for (unsigned i = 0; i < 6; ++i)
        if (value[i] != expected_depth2[i]) return false;
    return suffixIndex(prefix, 2, value, order, &inverse) &&
           inverse == 1000000u;
}
static_assert(compile_time_suffix_checks(), "P1 suffix decode boundary");
static_assert(slice(2, 0).after_completion == Coverage::Incomplete,
              "depth-2 first chunk must remain incomplete");
static_assert(slice(2, 99000000u).after_completion == Coverage::Exhausted,
              "only the final depth-2 chunk exhausts the space");
static_assert(slice(3, 0).after_completion == Coverage::Exhausted,
              "one million depth-3 suffixes cover that branch");

constexpr bool compile_time_rank_checks() {
    std::array<CandidateEvidence, Candidates> rows{};
    for (auto &row : rows) {
        row.block_mean_us = {-2, -2, -2, -2};
        row.completed_blocks = Blocks;
    }
    rows[42].block_mean_us = {10, 10, 10, 10};
    if (!decide(rows).confident || decide(rows).leader != 42) return false;
    rows[17].block_mean_us = {11, 11, -2, -2};
    if (!decide(rows).confident ||
        decide(rows).reason != RankReason::CombinedTop3 ||
        decide(rows).leader_pass_rank[0] != 2 ||
        decide(rows).leader_pass_rank[1] != 1) return false;
    rows[17].block_mean_us = {-2, -2, -2, -2};
    rows[42].block_mean_us = {30, -10, 30, -10};
    rows[0].block_mean_us = {0, 0, 0, 0};
    return decide_legacy(rows).confident &&
           decide_legacy(rows).reason == RankReason::CombinedTop3 &&
           !decide(rows).confident &&
           decide(rows).reason == RankReason::BlockDispersionWeak &&
           sweepDepthAfterB2(decide(rows)) == 2 &&
           sweepDepthAfterB2Legacy(decide_legacy(rows)) == 3;
}
static_assert(compile_time_rank_checks(),
              "P1 rank decision must retain pooled top-three overlap");

static std::array<CandidateEvidence, Candidates> baseline(double score) {
    std::array<CandidateEvidence, Candidates> rows{};
    for (auto &row : rows) {
        row.block_mean_us = {score, score, score, score};
        row.completed_blocks = Blocks;
    }
    return rows;
}

static void test_rank_decision() {
    {
        auto rows = baseline(-2.0);
        rows[42].block_mean_us = {10.0, 10.0, 10.0, 10.0};
        const Decision d = decide(rows);
        assert(d.confident && d.reason == RankReason::Stable);
        assert(d.leader == 42 && d.pass_leader[0] == 42 &&
               d.pass_leader[1] == 42);
        assert(sweepDepthAfterB2(d) == 3);
        assert(std::fabs(d.min_lower_margin_us - 12.0) < 1e-9);
        assert(std::fabs(d.runner_up_lower_margin_us - 12.0) < 1e-9);
    }
    {
        auto rows = baseline(-2.0);
        rows[42].block_mean_us = {10, 10, 0, 0};
        rows[17].block_mean_us = {0, 0, 10, 10};
        const Decision d = decide(rows);
        assert(!d.confident && d.reason == RankReason::PassMarginWeak);
        assert(d.pass_leader[0] == 42 && d.pass_leader[1] == 17);
        assert(d.pooled_margin_us == 0);
        assert(d.top_candidates[0] == 17 && d.top_candidates[1] == 42);
        assert(canExploreTopK(d));
        assert(needsSafeRankRetry(d));
    }
    {
        auto rows = baseline(-2.0);
        rows[0].block_mean_us = {10, 10, 10, 10};
        rows[1].block_mean_us = {10, 10, 9, 9};
        const Decision d = decide(rows);
        assert(d.confident && d.reason == RankReason::CombinedTop3);
        assert(!needsSafeRankRetry(d));
        assert(d.leader == 0);
        assert(d.top_candidates[0] == 0 && d.top_candidates[1] == 1);
        assert(d.near_tie_count == 2);
        assert(sweepDepthAfterB2(d) == 2);
        assert(d.leader_pass_rank[0] == 1 && d.leader_pass_rank[1] == 1);
    }
    {
        auto rows = baseline(-20.0);
        rows[0].block_mean_us = {30, -10, 30, -10};
        rows[1].block_mean_us = {0, 0, 0, 0};
        const Decision d = decide(rows);
        assert(!d.confident && d.reason == RankReason::BlockDispersionWeak);
        assert(d.pass_leader[0] == 0 && d.pass_leader[1] == 0);
        assert(d.min_lower_margin_us < 0);
        assert(canExploreTopK(d) && needsSafeRankRetry(d));
        assert(sweepDepthAfterB2(d) == 2);
        const Decision legacy = decide_legacy(rows);
        assert(legacy.confident &&
               legacy.reason == RankReason::CombinedTop3 &&
               sweepDepthAfterB2Legacy(legacy) == 3);
    }
    {
        auto rows = baseline(-20.0);
        rows[42].block_mean_us = {13, 13, 9, 9};
        rows[17].block_mean_us = {10, 10, 10, 10};
        const Decision d = decide(rows);
        assert(d.confident && d.reason == RankReason::CombinedTop3);
        assert(d.leader == 42 && d.leader_pass_rank[0] == 1 &&
               d.leader_pass_rank[1] == 2);
        // A #1/#2 split remains acceptable for B0/B1 Top-K, but B2
        // conservatively visits every third-byte value.
        assert(!needsSafeRankRetry(d) && sweepDepthAfterB2(d) == 2);
        assert(d.runner_up_lower_margin_us < 0);
        assert(sweepDepthAfterB2Legacy(decide_legacy(rows)) == 3);
    }
    {
        auto rows = baseline(-20.0);
        rows[42].block_mean_us = {10.1, 11.5, 10.1, 11.5};
        rows[17].block_mean_us = {10.0, 10.0, 10.0, 10.0};
        const Decision d = decide(rows);
        assert(d.confident && d.leader == 42 &&
               d.pass_leader[0] == 42 && d.pass_leader[1] == 42);
        assert(d.near_tie_count == 1 && d.pooled_margin_us > 0.5);
        assert(d.runner_up_lower_margin_us < 0);
        assert(!needsSafeRankRetry(d) && sweepDepthAfterB2(d) == 2);
        assert(sweepDepthAfterB2Legacy(decide_legacy(rows)) == 3);
    }
    {
        auto rows = baseline(-2);
        rows[42].block_mean_us = {10, 10, 0, 0};
        for (unsigned c = 0; c < 5; ++c)
            rows[c].block_mean_us = {-1, -1, 6, 6};
        const Decision d = decide(rows);
        assert(!d.confident &&
               d.reason == RankReason::PassLeadersDisagree);
        assert(canExploreTopK(d));
        assert(sweepDepthAfterB2(d) == 2);
        assert(d.leader == 42 && d.leader_pass_rank[1] == 6);
    }
    {
        auto rows = baseline(0);
        rows[3].completed_blocks = 3;
        assert(decide(rows).reason == RankReason::InvalidEvidence);
        assert(!canExploreTopK(decide(rows)));
        assert(!needsSafeRankRetry(decide(rows)));
        rows[3].completed_blocks = 4;
        rows[3].block_mean_us[2] =
            std::numeric_limits<double>::quiet_NaN();
        assert(decide(rows).reason == RankReason::InvalidEvidence);
    }
}

static void test_near_tie_b2_resume_order() {
    auto rows = baseline(-2.0);
    rows[42].block_mean_us = {10.0, 10.0, 10.0, 10.0};
    rows[17].block_mean_us = {9.75, 9.75, 9.75, 9.75};
    const Decision d = decide(rows);
    const Order order = pooledOrder(rows);
    assert(d.confident && d.near_tie_count == 2);
    assert(sweepDepthAfterB2(d) == 2);
    assert(validOrder(order));
    assert(order[0] == bcd(d.top_candidates[0]) &&
           order[1] == bcd(d.top_candidates[1]));

    const Pin prefix{0x15, 0x54, 0, 0, 0, 0};
    Pin first{}, first_last{}, second{};
    const SliceResult initial = slice(2, 0);
    assert(initial.after_completion == Coverage::Incomplete);
    assert(initial.end_exclusive == MaxUniquePerSession);
    assert(suffixLogical(prefix, 2, 0, order, &first));
    assert(suffixLogical(prefix, 2, initial.end_exclusive - 1u,
                         order, &first_last));
    assert(suffixLogical(prefix, 2, initial.end_exclusive,
                         order, &second));
    assert(first[0] == prefix[0] && first[1] == prefix[1]);
    assert(second[0] == prefix[0] && second[1] == prefix[1]);
    assert(first[2] == 0x42 && first_last[2] == 0x42);
    assert(second[2] == 0x17);
    assert(slice(2, initial.end_exclusive).start ==
           initial.end_exclusive);
}

static void test_suffix_bijection() {
    constexpr Order identity = identityOrder();
    Pin prefix{0x15, 0x54, 0x01, 0, 0, 0};
    Pin value{};
    static_assert(suffixSpace(2) == 100000000u);
    static_assert(suffixSpace(3) == 1000000u);
    static_assert(suffixSpace(1) == 0);
    assert(suffixLogical(prefix, 3, 0, identity, &value));
    assert(value == (Pin{0x15, 0x54, 0x01, 0x00, 0x00, 0x00}));
    assert(suffixLogical(prefix, 3, 999999, identity, &value));
    assert(value == (Pin{0x15, 0x54, 0x01, 0x99, 0x99, 0x99}));
    assert(!suffixLogical(prefix, 3, 1000000, identity, &value));
    assert(suffixLogical(prefix, 2, 0, identity, &value));
    assert(value == (Pin{0x15, 0x54, 0x00, 0x00, 0x00, 0x00}));
    assert(suffixLogical(prefix, 2, 1000000, identity, &value));
    assert(value == (Pin{0x15, 0x54, 0x01, 0x00, 0x00, 0x00}));
    assert(suffixLogical(prefix, 2, 99999999, identity, &value));
    assert(value == (Pin{0x15, 0x54, 0x99, 0x99, 0x99, 0x99}));
    assert(!suffixLogical(prefix, 2, 100000000, identity, &value));
    Order reversed{};
    for (unsigned i = 0; i < Candidates; ++i)
        reversed[i] = bcd(99u - i);
    assert(validOrder(reversed));
    assert(suffixLogical(prefix, 2, 0, reversed, &value));
    assert(value[2] == 0x99);
    assert(suffixLogical(prefix, 2, 99999999, reversed, &value));
    assert(value[2] == 0x00);
    reversed[1] = reversed[0];
    assert(!validOrder(reversed));
    assert(!suffixLogical(prefix, 2, 0, reversed, &value));

    // Spot-check injectivity across every outer byte and many inner values.
    // The positional decode also checks the decimal / packed-BCD mapping.
    std::set<Pin> seen;
    for (unsigned outer = 0; outer < Candidates; ++outer) {
        for (unsigned inner = 0; inner < 100; ++inner) {
            const uint32_t index = outer * 1000000u + inner * 7919u;
            assert(suffixLogical(prefix, 2, index, identity, &value));
            assert(value[2] == bcd(outer));
            uint32_t decoded = 0;
            assert(suffixIndex(prefix, 2, value, identity, &decoded));
            assert(decoded == index);
            assert(seen.insert(value).second);
        }
    }
    assert(seen.size() == 10000u);
}

static void test_bounded_coverage_and_positive_proof() {
    static_assert(MaxSuffixAuthorizationCallsPerSlice == 1000001u);
    const SliceResult depth2_first = slice(2, 0);
    assert(depth2_first.after_completion == Coverage::Incomplete);
    assert(depth2_first.end_exclusive == 1000000u);
    const SliceResult depth2_last = slice(2, 99000000u);
    assert(depth2_last.after_completion == Coverage::Exhausted);
    assert(depth2_last.end_exclusive == 100000000u);
    const SliceResult depth3_all = slice(3, 0);
    assert(depth3_all.after_completion == Coverage::Exhausted);
    assert(depth3_all.end_exclusive == 1000000u);
    assert(slice(2, 100000001u).after_completion == Coverage::Invalid);
    assert(slice(2, 0, MaxUniquePerSession + 1u).after_completion ==
           Coverage::Invalid);
    assert(!verifiedPositive(true, false, true, true));
    assert(!verifiedPositive(true, true, false, true));
    assert(!verifiedPositive(true, true, true, false));
    assert(verifiedPositive(true, true, true, true));
}

static void test_nonidentity_wire_pin() {
    const auto choice = p1_shuffle::select(
        1u, &p1_shuffle::Shuffled245031);
    assert(choice.valid && !choice.known_part && choice.overridden &&
           choice.shuffle == p1_shuffle::Shuffled245031);
    const p1_alt::Pin logical{0x15, 0x54, 0x01, 0x03, 0x30, 0x39};
    const auto wire = p1_alt::toWire(logical, choice.shuffle);
    assert(wire != logical);
    assert(p1_alt::toLogical(wire, choice.shuffle) == logical);
    // The user-facing PIN is the six bytes sent to 50 BE; internal rank
    // order is diagnostic and may differ on a shuffled part.
    const auto frame = p1_alt::request(logical, choice.shuffle);
    for (unsigned i = 0; i < 6; ++i)
        assert(frame[i + 2] == wire[i]);
    const auto unknown = p1_shuffle::select(2u);
    assert(unknown.valid && !unknown.known_part &&
           unknown.shuffle == p1_shuffle::Identity);
}

int main() {
    test_rank_decision();
    test_near_tie_b2_resume_order();
    test_suffix_bijection();
    test_bounded_coverage_and_positive_proof();
    test_nonidentity_wire_pin();
    std::cout << "P1 depth policy tests passed\n";
}
