// SPDX-License-Identifier: GPL-3.0-only
#include "P1BeamPlan.h"
#include "P1DepthProfile.h"
#include "P1DepthProgressive.h"
#include "P1DepthUsbStatus.h"
#include "P1Search.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <vector>

namespace p1_depth_app {
const char *state_name(State state) {
    return state == State::Ranking ? "ranking" : "sweeping";
}
const char *rank_reason_name(p1_depth::RankReason) {
    return "stable";
}
} // namespace p1_depth_app

namespace {

int reference_stuff_count_bit_by_bit(uint32_t canId, const uint8_t *payload,
                                     std::size_t length) {
    if (canId >= (1u << 29) || payload == nullptr || length > 8) return -1;
    uint8_t bits[128] = {};
    std::size_t count = 0;
    auto append = [&](uint32_t value, unsigned width) {
        for (unsigned bit = width; bit != 0; --bit)
            bits[count++] = static_cast<uint8_t>((value >> (bit - 1)) & 1u);
    };
    append(0, 1);
    append(canId >> 18, 11);
    append(3, 2);
    append(canId & 0x3ffffu, 18);
    append(0, 3);
    append(static_cast<uint32_t>(length), 4);
    for (std::size_t i = 0; i < length; ++i) append(payload[i], 8);
    uint16_t crc = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const bool fb = (((crc >> 14) & 1u) ^ bits[i]) != 0;
        crc = static_cast<uint16_t>((crc << 1) & 0x7fffu);
        if (fb) crc = static_cast<uint16_t>(crc ^ 0x4599u);
    }
    append(crc, 15);
    int last = -1, run = 0, inserted = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const int bit = bits[i];
        if (bit == last) ++run;
        else { last = bit; run = 1; }
        if (run == 5) { ++inserted; last = 1 - bit; run = 1; }
    }
    return inserted;
}

// Mirror of C# P1CheckpointArchive.TreeProfileFingerprint to prove 1-to-1
// bit-exact hash parity between ESP32 C++ and Windows C#.
uint32_t csharp_tree_fingerprint(int version, int depth, int pacing,
                                 bool obd2, const p1_shuffle::Shuffle &shuffle) {
    uint32_t hash = 2166136261u;
    auto hb = [&](uint8_t v) { hash = (hash ^ v) * 16777619u; };
    auto hw = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) hb(static_cast<uint8_t>(v >> (8 * i)));
    };
    uint8_t id[17] = {};
    std::memcpy(id, "P1-DEPTH-S2", 11);
    for (uint8_t b : id) hb(b);
    hb(1);
    hb(obd2 ? 2 : 1);
    hw(static_cast<uint32_t>(version));
    hw(500000u);
    hw(0xffffeu);
    hw(3u);
    hw(80000000u);
    if (version >= 8) {
        hw(pacing == 0 ? 0u : pacing == 3 ? 80u : pacing == 2 ? 250u : 2500u);
        hw(pacing == 1 ? 2500u : pacing == 2 ? 250u : 0u);
        hw(26u * (version >= 9 ? 144000u : 54400u) + 65u);
    } else {
        hw(pacing == 0 ? 0u : pacing == 2 ? 1000u : 5000u);
        hw(pacing == 1 ? 5000u : 1000u);
        hw(26u * 400000u + 65u);
    }
    hw(9u * 100000000u + 66u);
    hb(obd2 ? 1 : 3);
    hb(static_cast<uint8_t>(40 + depth + 4 * pacing));
    for (uint8_t b : shuffle) hb(b);
    return hash == 0 ? 1u : hash;
}

class MemFram final : public p2::FramBytes {
public:
    std::array<uint8_t, 0x8000> data{};
    bool read(uint16_t at, uint8_t *out, std::size_t n) override {
        if (at + n > data.size()) return false;
        std::memcpy(out, data.data() + at, n);
        return true;
    }
    bool write(uint16_t at, const uint8_t *in, std::size_t n) override {
        if (at + n > data.size()) return false;
        std::memcpy(data.data() + at, in, n);
        return true;
    }
};

// Reconstructs the exact outer sweep order used by run_tree from FRAM plan alone.
p1_depth::Order tree_sweep_outer_from_plan(const p1_tree::Plan &plan) {
    return plan.b3_top_count > 0 ?
        p1_depth_progressive::prioritized_outer_order(
            plan.b3_top, plan.b3_top_count) :
        p1_depth::identityOrder();
}

} // namespace

int main() {
    // 1. Verify table-driven CRC-15 stuffCount matches bit-by-bit reference across 25,000 frames.
    uint64_t rng = 0x123456789abcdef1ull;
    auto next_u32 = [&]() -> uint32_t {
        rng ^= rng >> 12;
        rng ^= rng << 25;
        rng ^= rng >> 27;
        return static_cast<uint32_t>((rng * 2685821657736338717ull) >> 32);
    };
    for (unsigned trial = 0; trial < 25000; ++trial) {
        const uint32_t id = (next_u32() & 0x1fffffffu);
        const std::size_t len = (next_u32() % 9u);
        uint8_t buf[8] = {};
        for (std::size_t i = 0; i < len; ++i)
            buf[i] = static_cast<uint8_t>(next_u32() & 0xffu);
        const int fast = p1::Search::stuffCount(id, buf, len);
        const int ref = reference_stuff_count_bit_by_bit(id, buf, len);
        assert(fast == ref);
    }

    // 2. Verify progressive 54,400-call finalist selection and two-pass decision on 0.60 us signal.
    static_assert(p1_depth_app::RankCallsPerPosition == 144000u);
    static_assert(p1_depth_progressive::ProfileFingerprintCallsPerPosition == 54400u);
    std::array<p1_depth::CandidateEvidence, 100> ev{};
    const unsigned true_cand = 74;
    for (unsigned c = 0; c < 100; ++c) {
        const double noise0 = (int(c * 17u % 11u) - 5) * 0.03;
        const double noise2 = (int(c * 31u % 11u) - 5) * 0.03;
        ev[c].block_mean_us[0] = (c == true_cand ? 0.62 : 0.0) + noise0;
        ev[c].block_mean_us[2] = (c == true_cand ? 0.59 : 0.0) + noise2;
        ev[c].completed_blocks = 2;
    }
    const auto mask_before = p1_depth_progressive::select_finalists(ev);
    unsigned fcount = 0;
    for (bool f : mask_before) if (f) ++fcount;
    assert(fcount == 20 && mask_before[true_cand]);

    // Simulate power-cut resume mid-group-2: partial group-2 writes do not alter finalists.
    auto resumed_ev = ev;
    resumed_ev[3].block_mean_us[1] = 0.05;
    resumed_ev[3].completed_blocks = 3;
    assert(p1_depth_progressive::select_finalists(resumed_ev) == mask_before);

    for (unsigned c = 0; c < 100; ++c) {
        if (mask_before[c]) {
            ev[c].block_mean_us[1] = (c == true_cand ? 0.61 : 0.01);
            ev[c].block_mean_us[3] = (c == true_cand ? 0.60 : -0.01);
        } else {
            ev[c].block_mean_us[1] = ev[c].block_mean_us[0];
            ev[c].block_mean_us[3] = ev[c].block_mean_us[2];
        }
        ev[c].completed_blocks = 4;
    }
    const auto decision = p1_depth::decide(ev);
    assert(decision.confident && decision.leader == true_cand);
    const auto pooled_b2_order = p1_depth::pooledOrder(ev);

    // 3. Verify B2 fallback outer order & B3 Top-11 persistence in P1B7 slot bytes 48..59,
    //    AND verify multi-slice / power-cycle / archive resume NEVER changes sweep order!
    MemFram fram{};
    p1_depth_journal::Record rec{};
    rec.part = 30765432u;
    rec.session_id = 999u;
    rec.requested_depth = 0u | (3u << 5); // Auto depth + Turbo pacing!
    rec.rank_seed = 1u;
    std::snprintf(rec.module_id, sizeof(rec.module_id), "%s", "ID1000005524163");
    std::snprintf(rec.profile_id, sizeof(rec.profile_id), "%s", p1_depth_app::ProfileId);
    rec.shuffle = p1_shuffle::Shuffled245031;

    p1_depth_app::Config cfg{};
    cfg.requested_depth = 0;
    cfg.rank_pacing = p1_depth_app::RankPacing::Turbo;
    rec.profile_fingerprint = cem_session::profile_fingerprint(
        p1_depth_profile::make_profile(cfg, rec.shuffle));
    assert(p1_depth_journal::valid(rec));
    assert(p1_depth_profile::checkpoint_mode(rec) == p1_depth_profile::Mode::Bench);
    assert(p1_depth_profile::checkpoint_resumable(rec));

    p1_tree::Store store(fram);
    store.bind(rec);
    p1_tree::Plan plan{};
    plan.part = rec.part;
    plan.session = rec.session_id;
    plan.fingerprint = rec.profile_fingerprint;
    plan.identity_hash = p1_beam::identity_hash(rec);
    plan.b0 = {0x12, 0x34, 0x56};
    plan.completed_calls = 54400u;
    assert(store.save(plan));

    // Rank stages MUST reject nonzero b3_top_count.
    auto bad_rank_plan = plan;
    bad_rank_plan.b3_top_count = 1;
    bad_rank_plan.b3_top[0] = 0x12;
    assert(!p1_tree::valid(bad_rank_plan));

    p1_depth::Decision b1_dec{};
    b1_dec.reason = p1_depth::RankReason::Stable;
    b1_dec.confident = true;
    b1_dec.near_tie_count = 1;
    b1_dec.runner_up_lower_margin_us = 0.25;
    b1_dec.top_candidates = {41, 52, 63};
    assert(p1_tree::after_rank(plan, 1, b1_dec, false, 54400u));

    // Weak B2 rank triggers SweepDepth2 fallback AND freezes Top-11 B2 bytes in FRAM BEFORE Phase::Sweep!
    p1_depth::Decision weak_b2 = b1_dec;
    weak_b2.confident = false;
    weak_b2.near_tie_count = 2;
    weak_b2.top_candidates = {74, 79, 18};
    assert(p1_tree::after_rank(plan, 2, weak_b2, false, 54400u));
    assert(plan.stage == p1_tree::Stage::SweepDepth2);
    plan.b3_top_count = static_cast<uint8_t>(plan.b3_top.size());
    for (unsigned i = 0; i < plan.b3_top.size(); ++i)
        plan.b3_top[i] = pooled_b2_order[i];
    assert(p1_tree::valid(plan) && store.save(plan));

    // Simulate interrupted SweepDepth2 across 4 power-cycled / exported-imported slices:
    // [0..3500000), [3500000..15000000), [15000000..55000000), [55000000..100000000)
    // Verify outer order is byte-identical across every resume and covers all 100 outer bytes!
    const auto initial_d2_outer = tree_sweep_outer_from_plan(plan);
    assert(p1_depth::validOrder(initial_d2_outer));
    std::array<bool, 100> seen_d2_outer{};
    const std::array<uint32_t, 5> d2_boundaries{{0u, 3500000u, 15000000u, 55000000u, 100000000u}};
    for (std::size_t seg = 0; seg + 1 < d2_boundaries.size(); ++seg) {
        uint8_t exported[p1_beam::SlotBytes]{};
        assert(store.export_slot(rec, exported));
        MemFram fresh_fram{};
        p1_tree::Store restored_store(fresh_fram);
        assert(restored_store.import_slot(rec, exported));
        p1_tree::Plan resumed_plan{};
        assert(restored_store.load(rec, resumed_plan) == p1_tree::Load::Loaded);
        const auto resumed_outer = tree_sweep_outer_from_plan(resumed_plan);
        assert(resumed_outer == initial_d2_outer);
        for (uint32_t block = 0; block < 100u; ++block) {
            const uint32_t probe_idx = block * 1000000u + 500000u;
            if (probe_idx < d2_boundaries[seg] || probe_idx >= d2_boundaries[seg + 1])
                continue;
            p1_depth::Pin candidate{};
            p1_depth::Pin pfx2{{rec.prefix[0], rec.prefix[1], 0, 0, 0, 0}};
            assert(p1_depth::suffixLogical(pfx2, 2, probe_idx, resumed_outer, &candidate));
            uint32_t inverted = 0;
            assert(p1_depth::suffixIndex(pfx2, 2, candidate, initial_d2_outer, &inverted) &&
                   inverted == probe_idx);
            const unsigned ord = p1_depth::ordinal(candidate[2]);
            assert(ord < 100u && !seen_d2_outer[ord]);
            seen_d2_outer[ord] = true;
        }
    }
    for (bool visited : seen_d2_outer) assert(visited);

    // Advance to next B1 parent (clears b3_top_count to 0) and test SweepDepth3 full 1,000,000-PIN bijection
    // across 5 interrupted power-cycle resumes!
    assert(p1_tree::after_sweep(plan, p1_depth::suffixSpace(2), false));
    assert(plan.stage == p1_tree::Stage::RankB2 && plan.b3_top_count == 0);
    p1_depth::Decision strong_b2 = b1_dec;
    strong_b2.top_candidates = {88, 25, 0};
    assert(p1_tree::after_rank(plan, 2, strong_b2, false, 54400u));
    assert(plan.stage == p1_tree::Stage::SweepDepth3);
    plan.b3_top_count = 11;
    plan.b3_top = {0x91, 0x00, 0x45, 0x33, 0x72, 0x18, 0x64, 0x09, 0x57, 0x80, 0x26};
    assert(p1_tree::valid(plan) && store.save(plan));

    // Duplicate entry in b3_top MUST fail closed.
    auto dup_b3_plan = plan;
    dup_b3_plan.b3_top[4] = 0x91;
    assert(!p1_tree::valid(dup_b3_plan));

    std::vector<bool> visited_d3(1000000u, false);
    const std::array<uint32_t, 6> d3_slices{{0u, 17u, 4096u, 30000u, 543210u, 1000000u}};
    for (std::size_t seg = 0; seg + 1 < d3_slices.size(); ++seg) {
        p1_tree::Store rebooted(fram);
        p1_tree::Plan reloaded{};
        assert(rebooted.load(rec, reloaded) == p1_tree::Load::Loaded);
        const auto outer = tree_sweep_outer_from_plan(reloaded);
        assert(p1_depth::validOrder(outer));
        assert(outer[0] == 0x91 && outer[1] == 0x00 && outer[2] == 0x45);
        for (uint32_t idx = d3_slices[seg]; idx < d3_slices[seg + 1]; ++idx) {
            p1_depth::Pin candidate{};
            p1_depth::Pin pfx3{{reloaded.b0[0], reloaded.b1[1], reloaded.b2[0], 0, 0, 0}};
            assert(p1_depth::suffixLogical(pfx3, 3, idx, outer, &candidate));
            const uint32_t flat_suffix =
                p1_depth::ordinal(candidate[3]) * 10000u +
                p1_depth::ordinal(candidate[4]) * 100u +
                p1_depth::ordinal(candidate[5]);
            assert(flat_suffix < 1000000u && !visited_d3[flat_suffix]);
            visited_d3[flat_suffix] = true;
        }
    }
    for (uint32_t s = 0; s < 1000000u; ++s) assert(visited_d3[s]);

    // Legacy v7 checkpoint (b3_top_count == 0) keeps identityOrder() across resume.
    auto v7_plan = plan;
    v7_plan.b3_top_count = 0;
    v7_plan.b3_top = {};
    assert(p1_tree::valid(v7_plan));
    assert(tree_sweep_outer_from_plan(v7_plan) == p1_depth::identityOrder());

    // 4. Verify C++ / C# profile fingerprint parity for full v9 and adaptive v10.
    for (int ver : {6, 7, 8, 9, 10}) {
        for (int depth : {0, 2, 3}) {
            for (int pacing = 0; pacing <= (ver >= 8 ? 3 : 2); ++pacing) {
                for (bool obd2 : {false, true}) {
                    for (const auto &shuf : {p1_shuffle::Identity, p1_shuffle::Shuffled245031}) {
                        p1_depth_app::Config c{};
                        c.obd2 = obd2;
                        c.requested_depth = static_cast<uint8_t>(depth);
                        c.rank_pacing = static_cast<p1_depth_app::RankPacing>(pacing);
                        c.legacy_v7_tree_profile = (ver <= 7);
                        c.legacy_v8_tree_profile = (ver == 8);
                        auto prof = p1_depth_profile::make_profile(c, shuf);
                        if (ver == 6) prof.version = 6;
                        if (ver == 9) prof.version = 9;
                        const uint32_t cpp_fp = cem_session::profile_fingerprint(prof);
                        const uint32_t cs_fp = csharp_tree_fingerprint(ver, depth, pacing, obd2, shuf);
                        assert(cpp_fp == cs_fp);
                    }
                }
            }
        }
    }

    // 5. Verify USB status JSON reports "turbo" and "rankCallsPerPosition" cleanly.
    p1_depth_app::Status st{};
    st.state = p1_depth_app::State::Sweeping;
    st.part = 30765432u;
    st.session_id = 999u;
    st.rank_pacing_requested = p1_depth_app::RankPacing::Turbo;
    st.sweep_spacing_us = p1_depth_app::TurboSweepSpacingUs;
    std::snprintf(st.module_id, sizeof(st.module_id), "%s", "ID1000005524163");
    std::snprintf(st.profile_id, sizeof(st.profile_id), "%s", p1_depth_app::ProfileId);
    std::snprintf(st.conn_mode, sizeof(st.conn_mode), "%s", "bench");
    std::snprintf(st.shuffle_source, sizeof(st.shuffle_source), "%s", "auto_245");
    char json[4096] = {};
    assert(p1_depth_usb::status_json(json, sizeof(json), "p1depthstatus", st,
                                     true, true, true, true));
    assert(std::strstr(json, "\"pacingRequested\":\"turbo\"") != nullptr);
    assert(std::strstr(json, "\"pacingActive\":\"turbo\"") != nullptr);
    assert(std::strstr(json, "\"shuffleSource\":\"auto_245\"") != nullptr);
    assert(std::strstr(json, "\"rankCallsPerPosition\":144000") != nullptr);

    std::puts("P1 progressive 54.4k ranking, resume-invariant B2/B3 sweep bijection, Turbo pacing, and C#/C++ fingerprint parity: OK");
    return 0;
}
