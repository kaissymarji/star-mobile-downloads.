// SPDX-License-Identifier: GPL-3.0-only
// Synthetic transport oracle for the pure P1 rank, beam, and suffix policy.
// The identities and PINs below are invented test values, never eligibility
// rules or claimed observations from a physical CEM.
#include "../main/P1BeamPlan.h"
#include "../main/CemSessionProfile.hpp"
#include "../main/P1DepthPolicy.h"
#include "../main/P1Shuffle.h"
#include "../main/p1_alt_profile.hpp"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>

class RamFram final : public p2::FramBytes {
public:
    std::array<uint8_t, 0x8000> bytes{};
    bool read(uint16_t at, uint8_t *out, std::size_t size) override {
        if (at + size > bytes.size()) return false;
        std::memcpy(out, bytes.data() + at, size);
        return true;
    }
    bool write(uint16_t at, const uint8_t *in, std::size_t size) override {
        if (at + size > bytes.size()) return false;
        std::memcpy(bytes.data() + at, in, size);
        return true;
    }
};

using Evidence = std::array<p1_depth::CandidateEvidence,
                            p1_depth::Candidates>;

// A causal timing signal plus a competing byte whose second pass briefly
// leads. The combined rank must retain the true byte; a close B2 requires
// covering all B2 values in the suffix rather than trusting that rank.
static Evidence synthetic_timing(unsigned true_byte, unsigned competitor,
                                 bool close) {
    Evidence evidence{};
    for (unsigned c = 0; c < evidence.size(); ++c) {
        evidence[c].completed_blocks = p1_depth::Blocks;
        evidence[c].block_mean_us = {{-0.2 - c * 0.001,
                                      -0.2 - c * 0.001,
                                      -0.2 - c * 0.001,
                                      -0.2 - c * 0.001}};
    }
    if (close) {
        evidence[true_byte].block_mean_us = {{1.15, 1.10, 0.90, 0.95}};
        evidence[competitor].block_mean_us = {{0.80, 0.90, 1.00, 1.05}};
    } else {
        evidence[true_byte].block_mean_us = {{2.10, 2.00, 2.00, 2.10}};
        evidence[competitor].block_mean_us = {{0.50, 0.50, 0.50, 0.50}};
    }
    return evidence;
}

static Evidence no_prefix_signal() {
    Evidence evidence{};
    for (auto &row : evidence) {
        row.completed_blocks = p1_depth::Blocks;
        row.block_mean_us = {{0, 0, 0, 0}};
    }
    return evidence;
}

static p1_depth_journal::Record identity(uint32_t part, uint32_t session,
                                         const char *label,
                                         const p1_shuffle::Shuffle &shuffle) {
    p1_depth_journal::Record result{};
    result.part = part;
    result.session_id = session;
    result.profile_fingerprint = 0x1a2b3c4du;
    std::snprintf(result.module_id, sizeof(result.module_id), "%s", label);
    std::snprintf(result.profile_id, sizeof(result.profile_id), "%s",
                  "P1-DEPTH-S2");
    result.shuffle = shuffle;
    assert(p1_depth_journal::valid(result));
    return result;
}

static void run_module(RamFram &fram, uint32_t part, uint32_t session,
                       const char *label,
                       const p1_shuffle::Shuffle &selected_order,
                       const p1_depth::Pin &true_logical,
                       bool weak_third_byte,
                       bool true_b0_is_alternate = false) {
    const auto choice = p1_shuffle::select(part, &selected_order);
    assert(choice.valid && choice.overridden &&
           choice.shuffle == selected_order);
    const auto record = identity(part, session, label, choice.shuffle);
    auto b0_evidence = synthetic_timing(
        p1_depth::ordinal(true_logical[0]), 64, true);
    if (true_b0_is_alternate)
        b0_evidence[64].block_mean_us = {{1.30, 1.30, 1.25, 1.25}};
    const auto b0 = p1_depth::decide(b0_evidence);
    const auto b1 = p1_depth::decide(synthetic_timing(
        p1_depth::ordinal(true_logical[1]), 72, false));
    const auto b2 = p1_depth::decide(synthetic_timing(
        p1_depth::ordinal(true_logical[2]), 1, weak_third_byte));
    assert(b0.confident);
    if (true_b0_is_alternate) {
        assert(b0.top_candidates[1] ==
               p1_depth::ordinal(true_logical[0]));
    } else {
        assert(b0.reason == p1_depth::RankReason::CombinedTop3);
        assert(b0.leader == p1_depth::ordinal(true_logical[0]));
        assert(b0.leader_pass_rank[0] == 1 &&
               b0.leader_pass_rank[1] == 2);
    }
    assert(b1.confident && b1.leader ==
           p1_depth::ordinal(true_logical[1]));
    assert(b2.confident && b2.leader ==
           p1_depth::ordinal(true_logical[2]));
    const uint8_t depth = p1_depth::sweepDepthAfterB2(b2);
    assert(depth == (weak_third_byte ? 2 : 3));

    p1_beam::Plan plan{};
    plan.part = part;
    plan.session = session;
    plan.fingerprint = record.profile_fingerprint;
    plan.identity_hash = p1_beam::identity_hash(record);
    plan.stage = depth == 2 ? p1_beam::Stage::SweepDepth2 :
                              p1_beam::Stage::SweepDepth3;
    plan.beam_count = 3;
    for (unsigned i = 0; i < plan.beam_count; ++i) {
        plan.beam[i].prefix[0] = p1_depth::bcd(b0.top_candidates[i]);
        plan.beam[i].prefix[1] = p1_depth::bcd(b1.leader);
        plan.beam[i].prefix[2] = depth == 3 ?
            p1_depth::bcd(b2.leader) : 0;
        plan.beam[i].cost = static_cast<uint16_t>(i);
    }
    assert(p1_beam::valid(plan));
    p1_beam::Store writer(fram);
    p1_beam::Plan saved{};
    assert(writer.load(record, saved) == p1_beam::Load::Empty);
    assert(writer.save(plan));
    p1_beam::Store rebooted(fram);
    assert(rebooted.load(record, saved) == p1_beam::Load::Loaded);
    unsigned true_branch = 0;
    while (true_branch < saved.beam_count &&
           saved.beam[true_branch].prefix[0] != true_logical[0])
        ++true_branch;
    assert(true_branch < saved.beam_count);
    assert(true_branch == (true_b0_is_alternate ? 1u : 0u));
    assert(saved.beam[true_branch].prefix[1] == true_logical[1]);
    if (depth == 3)
        assert(saved.beam[true_branch].prefix[2] == true_logical[2]);

    // The same electronic part is insufficient for checkpoint reuse.
    auto different = record;
    ++different.session_id;
    assert(rebooted.load(different, saved) == p1_beam::Load::Empty);
    different = record;
    std::snprintf(different.module_id, sizeof(different.module_id),
                  "%s", "OTHER-PHYSICAL");
    assert(rebooted.load(different, saved) == p1_beam::Load::Empty);
    different = record;
    different.shuffle = p1_shuffle::Identity == selected_order ?
        p1_shuffle::Shuffled245031 : p1_shuffle::Identity;
    assert(rebooted.load(different, saved) == p1_beam::Load::Empty);
    assert(rebooted.load(record, saved) == p1_beam::Load::Loaded);

    const p1_depth::Order outer = p1_depth::identityOrder();
    p1_depth::Pin prefix{};
    for (unsigned i = 0; i < depth; ++i)
        prefix[i] = saved.beam[true_branch].prefix[i];
    uint32_t expected_index = 0;
    assert(p1_depth::suffixIndex(prefix, depth, true_logical,
                                 outer, &expected_index));
    const auto true_wire = p1_alt::toWire(true_logical, selected_order);
    assert(p1_alt::toLogical(true_wire, selected_order) == true_logical);
    bool found = false;
    for (uint32_t index = 0; index <= expected_index; ++index) {
        p1_depth::Pin candidate{};
        assert(p1_depth::suffixLogical(prefix, depth, index,
                                       outer, &candidate));
        const auto frame = p1_alt::request(candidate, selected_order);
        p1_alt::Pin sent{};
        for (unsigned i = 0; i < 6; ++i) sent[i] = frame[i + 2];
        const bool physical_positive = sent == true_wire;
        // A spurious first positive on a wrong byte cannot certify a PIN.
        if (index == 0 && !physical_positive)
            assert(!p1_depth::verifiedPositive(true, false, true, true));
        if (physical_positive) {
            assert(index == expected_index);
            assert(p1_depth::verifiedPositive(true, true, true, true));
            assert(!p1_depth::verifiedPositive(true, true, false, true));
            assert(!p1_depth::verifiedPositive(true, true, true, false));
            found = true;
        }
    }
    assert(found);
}

static void test_conditional_beam_keeps_runner_up_parent() {
    // The correct B0 is #2 overall. Wrong B0 parents produce no B1/B2
    // signal, so their three locally cheap children must not evict the
    // correct parent's route before the on-chip sweep can try it.
    auto b0_rows = synthetic_timing(15, 64, true);
    b0_rows[64].block_mean_us = {{1.30, 1.30, 1.25, 1.25}};
    const auto b0 = p1_depth::decide(b0_rows);
    assert(b0.confident && b0.top_candidates[1] == 15);
    p1_beam::Plan plan{};
    plan.part = 0x112233u;
    plan.session = 404u;
    plan.fingerprint = 0x1a2b3c4du;
    const auto record = identity(plan.part, plan.session,
                                 "SYNTH-RUNNER", p1_shuffle::Identity);
    plan.identity_hash = p1_beam::identity_hash(record);
    plan.stage = p1_beam::Stage::RankB1;
    plan.beam_count = p1_beam::Width;
    const double b0_leader = p1_beam::pooled_score(b0_rows[b0.leader]);
    for (unsigned i = 0; i < plan.beam_count; ++i) {
        const uint8_t candidate = b0.top_candidates[i];
        plan.beam[i].prefix[0] = p1_depth::bcd(candidate);
        plan.beam[i].cost = p1_beam::beam_cost(0, b0_leader,
            p1_beam::pooled_score(b0_rows[candidate]));
    }
    assert(p1_beam::valid(plan));
    for (unsigned i = 0; i < plan.beam_count; ++i) {
        plan.cursor = static_cast<uint8_t>(i);
        const bool true_parent = plan.beam[i].prefix[0] == 0x15;
        const auto rows = true_parent ?
            synthetic_timing(26, 72, false) : no_prefix_signal();
        const auto decision = p1_depth::decide(rows);
        assert(decision.reason != p1_depth::RankReason::InvalidEvidence);
        assert(p1_beam::append_conditional_top(plan, decision, rows, 1));
        assert(p1_beam::valid(plan));
    }
    assert(plan.next_count == p1_beam::Width);
    bool kept_true_b0 = false;
    for (const auto &child : plan.next)
        kept_true_b0 |= child.prefix[0] == 0x15 &&
                        child.prefix[1] == 0x26;
    assert(kept_true_b0);
    plan.beam = plan.next;
    plan.beam_count = plan.next_count;
    plan.next = {};
    plan.next_count = 0;
    plan.cursor = 0;
    plan.stage = p1_beam::Stage::RankB2;
    assert(p1_beam::valid(plan));
    for (unsigned i = 0; i < plan.beam_count; ++i) {
        plan.cursor = static_cast<uint8_t>(i);
        const bool true_parent = plan.beam[i].prefix[0] == 0x15 &&
                                 plan.beam[i].prefix[1] == 0x26;
        const auto rows = true_parent ?
            synthetic_timing(37, 84, false) : no_prefix_signal();
        const auto decision = p1_depth::decide(rows);
        assert(decision.reason != p1_depth::RankReason::InvalidEvidence);
        assert(p1_beam::append_conditional_top(plan, decision, rows, 2));
        assert(p1_beam::valid(plan));
    }
    bool kept_true_prefix = false;
    for (const auto &child : plan.next)
        kept_true_prefix |= child.prefix ==
                            (std::array<uint8_t, 3>{{0x15, 0x26, 0x37}});
    assert(kept_true_prefix);
}

static void test_weak_b0_continues_with_provisional_beam() {
    auto rows = no_prefix_signal();
    for (auto &row : rows)
        row.block_mean_us = {{-2, -2, -2, -2}};
    rows[15].block_mean_us = {{10, 10, 0, 0}};
    rows[64].block_mean_us = {{0, 0, 10, 10}};
    const auto decision = p1_depth::decide(rows);
    assert(!decision.confident &&
           decision.reason == p1_depth::RankReason::PassMarginWeak);
    assert(p1_depth::canExploreTopK(decision));
    assert(decision.top_candidates[0] == 15 &&
           decision.top_candidates[1] == 64);
    p1_beam::Plan provisional{};
    const auto record = identity(0x112233u, 505u, "SYNTH-WEAK",
                                 p1_shuffle::Identity);
    provisional.part = record.part;
    provisional.session = record.session_id;
    provisional.fingerprint = record.profile_fingerprint;
    provisional.identity_hash = p1_beam::identity_hash(record);
    provisional.stage = p1_beam::Stage::RankB1;
    provisional.beam_count = p1_beam::Width;
    const double leader = p1_beam::pooled_score(rows[decision.leader]);
    for (unsigned i = 0; i < provisional.beam_count; ++i) {
        const uint8_t candidate = decision.top_candidates[i];
        provisional.beam[i].prefix[0] = p1_depth::bcd(candidate);
        provisional.beam[i].cost = p1_beam::beam_cost(0, leader,
            p1_beam::pooled_score(rows[candidate]));
    }
    assert(p1_beam::valid(provisional));
    bool kept_other_pass_leader = false;
    for (const auto &entry : provisional.beam)
        kept_other_pass_leader |= entry.prefix[0] == 0x64;
    assert(kept_other_pass_leader);
}

static void test_connection_mode_is_part_of_resume_profile() {
    cem_session::Profile bench{};
    std::snprintf(bench.id, sizeof(bench.id), "%s", "P1-DEPTH-S2");
    bench.platform = cem_session::Platform::P1;
    bench.connection = cem_session::Connection::Bench;
    bench.version = 5;
    bench.shuffle = p1_shuffle::Identity;
    assert(cem_session::valid_profile(bench));
    cem_session::Key saved{};
    saved.platform = cem_session::Platform::P1;
    saved.part = 0x112233u;
    std::snprintf(saved.module, sizeof(saved.module), "%s", "SYNTH-A");
    saved.session_id = 101u;
    std::snprintf(saved.profile_id, sizeof(saved.profile_id), "%s",
                  bench.id);
    saved.profile_fingerprint = cem_session::profile_fingerprint(bench);
    assert(cem_session::resume_match(saved, saved, bench) ==
           cem_session::Match::Ok);
    auto obd2 = bench;
    obd2.connection = cem_session::Connection::Obd2;
    assert(cem_session::profile_fingerprint(obd2) !=
           saved.profile_fingerprint);
    assert(cem_session::resume_match(saved, saved, obd2) ==
           cem_session::Match::ProfileChanged);
}

int main() {
    RamFram fram{};
    run_module(fram, 0x112233u, 101u, "SYNTH-A",
               p1_shuffle::Identity,
               {{0x15, 0x26, 0x37, 0x00, 0x00, 0x03}}, false);
    run_module(fram, 0x445566u, 202u, "SYNTH-B",
               {{5, 0, 2, 4, 1, 3}},
               {{0x15, 0x26, 0x00, 0x00, 0x00, 0x03}}, true);
    // A second physical unit may share A's electronic part while carrying
    // a distinct label/session and a different operator-confirmed order.
    run_module(fram, 0x112233u, 303u, "SYNTH-C",
               p1_shuffle::Shuffled245031,
               {{0x15, 0x26, 0x37, 0x00, 0x00, 0x03}}, false, true);
    test_conditional_beam_keeps_runner_up_parent();
    test_weak_b0_continues_with_provisional_beam();
    test_connection_mode_is_part_of_resume_profile();
    std::puts("P1 synthetic multi-module rank/sweep tests passed");
}
