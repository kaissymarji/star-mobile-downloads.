// SPDX-License-Identifier: GPL-3.0-only
#include "P1B3PreorderPolicy.h"
#include "P1BeamPlan.h"
#include "P1DepthPolicy.h"
#include "P1DepthProfile.h"
#include "P1DepthProgressive.h"
#include "P1MatchedFiller.h"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <random>

namespace {

// Simulate P1 CEM 8690720 response ticks at 80 MHz RMT (12.5 ns/tick):
//   - Core jitter: 2.5 us Gaussian (200 ticks)
//   - 15% periodic timer-interrupt spikes: +25..+85 us (+2000..+6800 ticks)
//   - Overall single-pair A-B SD ~ 30 us, true matched byte step = +0.85 us (+68 ticks)
struct Cem8690720Sim {
    std::mt19937 rng;
    std::normal_distribution<double> core_us{0.0, 2.5};
    std::uniform_real_distribution<double> uni{0.0, 1.0};
    std::uniform_real_distribution<double> spike_us{25.0, 85.0};
    double drift_us = 200.0;

    explicit Cem8690720Sim(uint32_t seed) : rng(seed) {}

    uint16_t measure_ticks(bool matched_byte, double effect_us = 0.85) {
        drift_us += 0.0002;
        double us = drift_us + (matched_byte ? effect_us : 0.0) + core_us(rng);
        if (uni(rng) < 0.15) us += spike_us(rng);
        if (us < 20.0) us = 20.0;
        const long ticks = std::lround(us * 80.0);
        return static_cast<uint16_t>(ticks > 65000 ? 65000 : ticks);
    }
};

// Run the exact 4-group 144,000-call tournament + 1/64 us P1S5 quantization
// for one logical position (0..2) on simulated P1 CEM 8690720.
p1_depth::Decision run_full_v57_byte_tournament(
        uint8_t position,
        const std::array<uint8_t, 2> &prefix,
        uint8_t true_bcd,
        const p1_shuffle::Shuffle &shuffle,
        uint32_t seed,
        Cem8690720Sim &cem,
        std::array<p1_depth::CandidateEvidence, 100> *evidence_out) {
    constexpr double ScoreScale = 64.0;
    std::array<p1_depth::CandidateEvidence, 100> evidence{};
    uint32_t rng = seed | 1u;

    auto run_rounds = [&](const uint8_t *cands, unsigned count, unsigned rounds,
                          std::array<double, 100> &sum_us,
                          std::array<uint32_t, 100> &cnt) {
        std::array<uint8_t, 100> perm{};
        std::array<double, 100> vals{};
        std::array<bool, 100> paired{};
        for (unsigned i = 0; i < count; ++i) perm[i] = cands[i];
        for (unsigned r = 0; r < rounds; ++r) {
            for (unsigned i = count; i > 1u; --i) {
                const unsigned j = p1_matched_filler::next_xorshift32(rng) % i;
                std::swap(perm[i - 1u], perm[j]);
            }
            std::array<uint8_t, 6> base_tail{};
            for (unsigned k = 0; k < 6u; ++k)
                base_tail[k] = p1_alt::bcd(
                    p1_matched_filler::next_xorshift32(rng) % 100u);
            p1_alt::Pin ref_pin{};
            for (unsigned k = 0; k < position; ++k) ref_pin[k] = prefix[k];
            ref_pin[position] = 0x55u;
            for (unsigned k = position + 1u; k < 6u; ++k)
                ref_pin[k] = base_tail[k];
            const int target_stuff =
                p1_matched_filler::frame_stuff_count(ref_pin, shuffle);

            for (unsigned idx = 0; idx < count; ++idx) {
                const uint8_t cbcd = p1_alt::bcd(perm[idx]);
                p1_alt::Pin p{};
                if (p1_matched_filler::try_match_round_stuff(
                        position, position ? prefix.data() : nullptr,
                        cbcd, base_tail, target_stuff, shuffle, p, 128u)) {
                    assert(p1_matched_filler::frame_stuff_count(p, shuffle) ==
                           target_stuff);
                    const uint16_t t = cem.measure_ticks(p[position] == true_bcd);
                    vals[idx] = static_cast<double>(t) / 80.0;
                    paired[idx] = false;
                } else {
                    p1_alt::Pin a{}, b{};
                    const bool ok = p1_matched_filler::find_shared_bcd_tail(
                        position, position ? prefix.data() : nullptr,
                        cbcd, cbcd == 0x55u ? 0x25u : 0x55u,
                        rng, shuffle, a, b, true);
                    assert(ok);
                    assert(p1_matched_filler::equal_stuff_pair(a, b, shuffle));
                    const uint16_t ta = cem.measure_ticks(a[position] == true_bcd);
                    const uint16_t tb = cem.measure_ticks(b[position] == true_bcd);
                    vals[idx] = (static_cast<double>(ta) -
                                 static_cast<double>(tb)) / 80.0;
                    paired[idx] = true;
                }
            }
            p1_depth_progressive::accumulate_round_residuals(
                perm.data(), vals.data(), paired.data(), count, sum_us, cnt);
        }
    };

    auto quantize_cell = [&](double m) -> double {
        if (p1_depth::isEliminatedBlock(m))
            return p1_depth_progressive::EliminatedScoreRaw / ScoreScale;
        const long q = std::lround(std::max(-399.0, std::min(511.0, m)) * ScoreScale);
        return static_cast<int16_t>(q) / ScoreScale;
    };

    // Group 0: all 100 x 640
    {
        std::array<uint8_t, 100> all100{};
        for (unsigned i = 0; i < 100u; ++i) all100[i] = static_cast<uint8_t>(i);
        std::array<double, 100> s{};
        std::array<uint32_t, 100> n{};
        run_rounds(all100.data(), 100u, p1_depth_progressive::Stage1Rounds, s, n);
        for (unsigned c = 0; c < 100u; ++c) {
            evidence[c].block_mean_us[0] = quantize_cell(n[c] ? s[c] / n[c] : 0.0);
            ++evidence[c].completed_blocks;
        }
    }
    // Group 1: Top 56 x 640
    {
        const auto s2_mask = p1_depth_progressive::select_stage2_survivors(evidence);
        std::array<uint8_t, 100> s2{};
        unsigned s2_n = 0;
        for (unsigned c = 0; c < 100u; ++c)
            if (s2_mask[c]) s2[s2_n++] = static_cast<uint8_t>(c);
        assert(s2_n == p1_depth_progressive::Stage2Survivors);
        std::array<double, 100> s{};
        std::array<uint32_t, 100> n{};
        run_rounds(s2.data(), s2_n, p1_depth_progressive::Stage2Rounds, s, n);
        for (unsigned c = 0; c < 100u; ++c) {
            evidence[c].block_mean_us[2] = quantize_cell(
                s2_mask[c] ? (n[c] ? s[c] / n[c] : 0.0) :
                             p1_depth_progressive::EliminatedScoreUs);
            ++evidence[c].completed_blocks;
        }
    }
    // Groups 2 & 3: Top 22 -> Top 8 independently in Pass A and Pass B
    const auto fin_mask = p1_depth_progressive::select_tournament_finalists(evidence);
    for (unsigned g = 2u; g < 4u; ++g) {
        std::array<uint8_t, 100> fin{};
        unsigned fin_n = 0;
        for (unsigned c = 0; c < 100u; ++c)
            if (fin_mask[c]) fin[fin_n++] = static_cast<uint8_t>(c);
        assert(fin_n == p1_depth_progressive::FinalistCount);
        std::array<double, 100> s{};
        std::array<uint32_t, 100> n{};
        run_rounds(fin.data(), fin_n,
                   p1_depth_progressive::FinalistTierARounds, s, n);

        const double w_prior = p1_depth_progressive::Stage1Rounds +
                               p1_depth_progressive::Stage2Rounds;
        std::array<uint8_t, 100> tb = fin;
        p1_depth_progressive::sort_ordinals_desc(tb.data(), fin_n, [&](uint8_t c) {
            const double pr = 0.5 * (evidence[c].block_mean_us[0] +
                                     evidence[c].block_mean_us[2]);
            return (pr * w_prior + s[c]) / (w_prior + std::max<uint32_t>(1u, n[c]));
        });
        run_rounds(tb.data(), p1_depth_progressive::FinalistTierBSurvivors,
                   p1_depth_progressive::FinalistTierBRounds, s, n);

        std::array<bool, 100> in_b{};
        double min_b = 1e9;
        for (unsigned i = 0; i < p1_depth_progressive::FinalistTierBSurvivors; ++i) {
            in_b[tb[i]] = true;
            min_b = std::min(min_b, s[tb[i]] / std::max<uint32_t>(1u, n[tb[i]]));
        }
        const unsigned blk = (g == 2u) ? 1u : 3u;
        for (unsigned c = 0; c < 100u; ++c) {
            if (!fin_mask[c]) {
                evidence[c].block_mean_us[blk] =
                    quantize_cell(p1_depth_progressive::EliminatedScoreUs);
            } else {
                double m = n[c] ? s[c] / n[c] : 0.0;
                if (!in_b[c] && m >= min_b) m = min_b - (1.0 / ScoreScale);
                evidence[c].block_mean_us[blk] = quantize_cell(m);
            }
            ++evidence[c].completed_blocks;
        }
    }
    if (evidence_out) *evidence_out = evidence;
    return p1_depth::decide_tournament(evidence);
}

} // namespace

int main() {
    // 1. Regression test for Codex's copied-screening-score selection-bias bug:
    //    Suppose eliminated candidate #23 had +4.5 us screening noise while the
    //    true finalist #61 regressed to +0.95 us in 1,920-frame finalist passes.
    //    With EliminatedScoreUs (-500 us) in blocks 1 & 3, #23 CANNOT enter
    //    Top-3 or block SweepDepth3!
    {
        std::array<p1_depth::CandidateEvidence, 100> ev{};
        for (unsigned c = 0; c < 100u; ++c) {
            ev[c].completed_blocks = 4;
            if (c < 22u) {
                ev[c].block_mean_us = {0.30, 0.02, 0.25, -0.02};
            } else {
                ev[c].block_mean_us = {
                    4.50,
                    p1_depth_progressive::EliminatedScoreUs,
                    4.40,
                    p1_depth_progressive::EliminatedScoreUs
                };
            }
        }
        // Make #19 (a measured finalist) the true byte at +0.95 us:
        ev[19].block_mean_us = {1.10, 0.94, 0.90, 0.96};
        // Even if runner-up finalist #5 is close (+0.89 us, within 0.06 us < 0.50 us):
        ev[5].block_mean_us = {1.05, 0.87, 0.85, 0.90};

        const auto dec = p1_depth::decide_tournament(ev);
        assert(dec.confident);
        assert(dec.leader == 19u);
        assert(dec.top_candidates[0] == 19u);
        assert(dec.top_candidates[1] == 5u);
        for (uint8_t tc : dec.top_candidates) assert(tc < 22u);

        // Verify P1B7 tree enters SweepDepth3 (retaining both #19 and #5 in b2[0..2])
        // instead of falling back to a 100M-trial (23-hour) SweepDepth2!
        p1_tree::Plan plan{};
        plan.part = 8690720u;
        plan.session = 101u;
        plan.fingerprint = 202u;
        plan.identity_hash = 303u;
        plan.b0 = {0x02, 0x14, 0x35};
        plan.completed_calls = 144000u;
        assert(p1_tree::after_rank(plan, 1u, dec, false, 144000u, true));
        assert(plan.stage == p1_tree::Stage::RankB2);
        assert(p1_tree::after_rank(plan, 2u, dec, false, 144000u, true));
        assert(plan.stage == p1_tree::Stage::SweepDepth3);
        assert(plan.b2[0] == p1_depth::bcd(19u));
        assert(plan.b2[1] == p1_depth::bcd(5u));
    }

    // 2. Full simulated P1 CEM 8690720 4-byte recovery (`02 04 61 73 48 95`,
    //    the adversarial low-density prefix + 0.85 us effect inside 30 us ISR
    //    spike jitter): B0, B1, B2 must all rank #1 and lock SweepDepth3, and
    //    B3 pre-ordering must put 0x73 at b3_top[0]!
    {
        Cem8690720Sim cem(8690720u);
        std::array<p1_depth::CandidateEvidence, 100> ev{};
        const auto d0 = run_full_v57_byte_tournament(
            0u, {0x00, 0x00}, 0x02u, p1_shuffle::Identity, 0x1111u, cem, &ev);
        assert(d0.confident && p1_depth::bcd(d0.leader) == 0x02u);

        const auto d1 = run_full_v57_byte_tournament(
            1u, {0x02u, 0x00}, 0x04u, p1_shuffle::Identity, 0x2222u, cem, &ev);
        assert(d1.confident && p1_depth::bcd(d1.leader) == 0x04u);

        const auto d2 = run_full_v57_byte_tournament(
            2u, {0x02u, 0x04u}, 0x61u, p1_shuffle::Identity, 0x3333u, cem, &ev);
        assert(d2.confident && p1_depth::bcd(d2.leader) == 0x61u);
        assert(p1_depth::sweepDepthAfterB2Tournament(d2) == 3u);

        std::array<uint8_t, p1_depth_progressive::B3StoredTopCount> b3_top{};
        unsigned same_part_checks = 0;
        const bool b3_ok = p1_b3_preorder::measure_top_candidates(
            {0x02u, 0x04u, 0x61u}, p1_shuffle::Identity, 0x4444u, 250u, &b3_top,
            [] { return false; },
            [&] { ++same_part_checks; return true; },
            [&](const p1_alt::Pin &pin, uint32_t, uint16_t *ticks_out) {
                *ticks_out = cem.measure_ticks(pin[3] == 0x73u, 0.85);
                return p1_b3_preorder::TrialOutcome::Negative;
            },
            [] { assert(false && "unexpected filler fault"); },
            [](unsigned) {});
        assert(b3_ok);
        assert(same_part_checks == 4u);
        assert(b3_top[0] == 0x73u);
    }

    std::puts("test_p1_v57_tournament_8690720 passed");
    return 0;
}
