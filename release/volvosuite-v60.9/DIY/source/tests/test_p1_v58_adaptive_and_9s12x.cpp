// SPDX-License-Identifier: GPL-3.0-only
#include "P1B3PreorderPolicy.h"
#include "P1DepthProgressive.h"
#include "p1_protocol.hpp"

#include <cassert>
#include <cstdio>
#include <random>

int main() {
    using namespace p1_depth_progressive;

    // 1. Verify 9S12X & 9S12 protocol layout helpers
    assert(p1_wire::preferred_loader_family(31327215u) == p1_wire::LoaderFamily::Hcs12X);
    assert(p1_wire::preferred_loader_family(31254749u) == p1_wire::LoaderFamily::Hcs12X);
    assert(p1_wire::preferred_loader_family(31296881u) == p1_wire::LoaderFamily::Hcs12X);
    assert(p1_wire::preferred_loader_family(8690720u) == p1_wire::LoaderFamily::Hc12S);
    assert(p1_wire::live_eeprom_bytes_for_mcu(0xC411) == 4096u);
    assert(p1_wire::flash_image_bytes_for_mcu(0xC411) == 393216u);
    assert(p1_wire::flash_image_bytes_for_mcu(0xC001) == 262144u);
    assert(p1_wire::live_eeprom_bytes_for_mcu(0x0011) == 3072u);

    uint8_t page = 0;
    uint16_t addr = 0;
    assert(p1_wire::eeprom_window_for_offset(0xC411, 0u, &page, &addr) &&
           page == 0xFC && addr == 0x0800);
    assert(p1_wire::eeprom_window_for_offset(0xC411, 1024u, &page, &addr) &&
           page == 0xFD && addr == 0x0800);
    assert(p1_wire::eeprom_window_for_offset(0xC411, 2048u, &page, &addr) &&
           page == 0xFE && addr == 0x0800);
    assert(p1_wire::eeprom_window_for_offset(0xC411, 3072u, &page, &addr) &&
           page == 0xFF && addr == 0x0C00);
    assert(!p1_wire::eeprom_window_for_offset(0xC411, 4096u, &page, &addr));

    assert(p1_wire::flash_window_for_offset(0xC411, 0u, &page, &addr) &&
           page == 0xE0 && addr == 0x8000);
    assert(p1_wire::flash_window_for_offset(0xC411, 8u * 0x4000u, &page, &addr) &&
           page == 0xF0 && addr == 0x8000);
    assert(p1_wire::flash_window_for_offset(0xC001, 8u * 0x4000u, &page, &addr) &&
           page == 0xF8 && addr == 0x8000);

    // 2. Verify 8 MHz even-divider SBL config frame (31327215 FCLKDIV=0x84, ECLKDIV=0x84)
    const p1_wire::Frame cfg_8mhz{p1_wire::kReplyId, true, 8,
                                  {0x50, 0xAF, 0x02, 0x0C, 0x84, 0x84, 0x00, 0x00}};
    assert(p1_wire::parse_secondary_loader_config(cfg_8mhz));
    const p1_wire::Frame cfg_unlatched{p1_wire::kReplyId, true, 8,
                                       {0x50, 0xAF, 0x02, 0x0C, 0x04, 0x84, 0x00, 0x00}};
    assert(!p1_wire::parse_secondary_loader_config(cfg_unlatched));

    // 3. Verify adaptive early-dominance locks in 37,200 frames on live bench
    //    spike profile (31327215 / 8690720, +1.70 us lead, 15% +30..+90 us ISR spikes)
    std::mt19937 rng(31327215u);
    std::normal_distribution<double> core_norm(0.0, 4.2);
    std::normal_distribution<double> broad_norm(0.0, 22.0);
    std::uniform_real_distribution<double> uni(0.0, 1.0);
    std::uniform_real_distribution<double> spike(28.0, 88.0);

    auto run_sim_byte = [&](bool noisy, double effect_us, uint8_t target,
                            uint32_t *frames_out) -> p1_depth::Decision {
        uint32_t frames = 0;
        std::array<p1_depth::CandidateEvidence, 100> ev{};
        auto sim_rounds = [&](const uint8_t *cands, unsigned k, unsigned rds,
                              std::array<double, 100> &su,
                              std::array<uint32_t, 100> &sc) {
            std::array<uint8_t, 100> perm{};
            std::array<double, 100> rv{};
            std::array<bool, 100> pr{};
            for (unsigned i = 0; i < k; ++i) perm[i] = cands[i];
            for (unsigned r = 0; r < rds; ++r) {
                for (unsigned i = k; i > 1u; --i)
                    std::swap(perm[i - 1u], perm[rng() % i]);
                for (unsigned i = 0; i < k; ++i) {
                    double v = 120.0 + (perm[i] == target ? effect_us : 0.0);
                    if (!noisy) {
                        v += core_norm(rng);
                        if (uni(rng) < 0.15) v += spike(rng);
                    } else {
                        v += broad_norm(rng);
                    }
                    rv[i] = v;
                    pr[i] = false;
                }
                accumulate_round_residuals(perm.data(), rv.data(), pr.data(), k, su, sc);
                frames += k;
            }
        };

        std::array<uint8_t, 100> all100{};
        for (unsigned i = 0; i < 100; ++i) all100[i] = static_cast<uint8_t>(i);
        std::array<double, 100> s0{}, m0{};
        std::array<uint32_t, 100> c0{};
        sim_rounds(all100.data(), 100, Stage1FastRounds, s0, c0);
        for (unsigned c = 0; c < 100; ++c) m0[c] = s0[c] / c0[c];
        const double se0 = bulk_se_iqr(m0.data(), 100);
        const bool g0_fast = (se0 <= FastNoiseFloorSeThresholdUs);
        if (!g0_fast) {
            sim_rounds(all100.data(), 100, Stage1Rounds - Stage1FastRounds, s0, c0);
            for (unsigned c = 0; c < 100; ++c) m0[c] = s0[c] / c0[c];
        }
        for (unsigned c = 0; c < 100; ++c) {
            ev[c].block_mean_us[0] = m0[c];
            ev[c].completed_blocks = 1;
        }

        const auto s2_mask = select_stage2_survivors(ev);
        std::array<uint8_t, 100> s2_list{};
        unsigned s2_n = 0;
        for (unsigned c = 0; c < 100; ++c)
            if (s2_mask[c]) s2_list[s2_n++] = static_cast<uint8_t>(c);
        std::array<double, 100> s1{}, surv_m{};
        std::array<uint32_t, 100> c1{};
        sim_rounds(s2_list.data(), s2_n,
                   g0_fast ? Stage2FastRounds : Stage2Rounds, s1, c1);
        for (unsigned i = 0; i < s2_n; ++i)
            surv_m[i] = s1[s2_list[i]] / c1[s2_list[i]];
        const bool g1_fast = g0_fast &&
            (bulk_se_iqr(surv_m.data(), s2_n) <= FastNoiseFloorSeThresholdUs);
        if (g0_fast && !g1_fast)
            sim_rounds(s2_list.data(), s2_n, Stage2Rounds - Stage2FastRounds, s1, c1);
        for (unsigned c = 0; c < 100; ++c) {
            ev[c].block_mean_us[2] = s2_mask[c] ? (s1[c] / c1[c]) : EliminatedScoreUs;
            ev[c].completed_blocks = 2;
        }

        const auto fin_mask = select_tournament_finalists(ev);
        std::array<uint8_t, 100> fin_list{};
        unsigned fin_n = 0;
        for (unsigned c = 0; c < 100; ++c)
            if (fin_mask[c]) fin_list[fin_n++] = static_cast<uint8_t>(c);
        bool pa_ok = false;
        uint8_t pa_leader = 255;
        for (unsigned grp = 2; grp <= 3; ++grp) {
            std::array<double, 100> sp{}, pm{};
            std::array<uint32_t, 100> cp{};
            const bool try_fast = g1_fast && (grp == 2 || pa_ok);
            sim_rounds(fin_list.data(), fin_n,
                       try_fast ? FinalistFastTierARounds : FinalistTierARounds, sp, cp);
            const double wp = g1_fast ? 320.0 : 1280.0;
            std::array<uint8_t, 100> tb = fin_list;
            sort_ordinals_desc(tb.data(), fin_n, [&](uint8_t c) {
                const double pr = 0.5 * (ev[c].block_mean_us[0] + ev[c].block_mean_us[2]);
                return (pr * wp + sp[c]) / (wp + cp[c]);
            });
            sim_rounds(tb.data(), 8,
                       try_fast ? FinalistFastTierBRounds : FinalistTierBRounds, sp, cp);
            if (try_fast) {
                for (unsigned c = 0; c < 100; ++c) pm[c] = cp[c] ? sp[c] / cp[c] : -1e9;
                const auto dom = evaluate_fast_pass_dominance(tb.data(), 8, pm.data(), se0);
                const bool lock = grp == 2 ? dom.dominant : (dom.dominant && dom.leader == pa_leader);
                if (lock) {
                    if (grp == 2) { pa_ok = true; pa_leader = dom.leader; }
                } else {
                    if (grp == 2) pa_ok = false;
                    sim_rounds(fin_list.data(), fin_n,
                               FinalistTierARounds - FinalistFastTierARounds, sp, cp);
                    sort_ordinals_desc(tb.data(), fin_n, [&](uint8_t c) {
                        const double pr = 0.5 * (ev[c].block_mean_us[0] + ev[c].block_mean_us[2]);
                        return (pr * wp + sp[c]) / (wp + cp[c]);
                    });
                    sim_rounds(tb.data(), 8,
                               FinalistTierBRounds - FinalistFastTierBRounds, sp, cp);
                }
            }
            const unsigned pblk = grp == 2 ? 1u : 3u;
            std::array<bool, 100> in_tb{};
            double min_tb = 1e9;
            for (unsigned i = 0; i < 8; ++i) {
                in_tb[tb[i]] = true;
                min_tb = std::min(min_tb, sp[tb[i]] / cp[tb[i]]);
            }
            for (unsigned c = 0; c < 100; ++c) {
                if (!fin_mask[c]) ev[c].block_mean_us[pblk] = EliminatedScoreUs;
                else {
                    double m = sp[c] / cp[c];
                    if (!in_tb[c] && m >= min_tb) m = min_tb - (1.0 / 64.0);
                    ev[c].block_mean_us[pblk] = m;
                }
                ++ev[c].completed_blocks;
            }
        }
        *frames_out = frames;
        return p1_depth::decide_tournament(ev);
    };

    uint32_t clean_frames = 0;
    const auto clean_dec = run_sim_byte(false, 1.72, 91u, &clean_frames);
    assert(clean_frames == FastProgressiveRankCallsPerPosition);
    assert(clean_dec.leader == 91u);
    assert(p1_depth::sweepDepthAfterB2Tournament(clean_dec) == 3u);

    uint32_t noisy_frames = 0;
    const auto noisy_dec = run_sim_byte(true, 1.35, 58u, &noisy_frames);
    assert(noisy_frames == ProgressiveRankCallsPerPosition);
    assert(noisy_dec.top_candidates[0] == 58u ||
           noisy_dec.top_candidates[1] == 58u ||
           noisy_dec.top_candidates[2] == 58u);

    // 4. Verify adaptive B3 pre-order locks in 11,260 frames on clean bench signal
    uint32_t b3_calls = 0;
    std::array<uint8_t, B3StoredTopCount> b3_top{};
    const std::array<uint8_t, 3> p3{{0x91, 0x44, 0x81}};
    const bool b3_ok = p1_b3_preorder::measure_top_candidates(
        p3, p1_shuffle::Shuffled245031, 0x31327215u, 250u, &b3_top,
        [] { return false; },
        [] { return true; },
        [&](const p1_alt::Pin &pin, uint32_t, uint16_t *ticks_out) {
            ++b3_calls;
            double us = 120.0 + (pin[3] == 0x58 ? 1.70 : 0.0) + core_norm(rng);
            if (uni(rng) < 0.15) us += spike(rng);
            *ticks_out = static_cast<uint16_t>(us * 80.0);
            return p1_b3_preorder::TrialOutcome::Negative;
        },
        [] { assert(false); },
        [](unsigned) {});
    assert(b3_ok);
    assert(b3_calls >= B3FastPreorderNominalFrames && b3_calls < 13800u);
    assert(b3_top[0] == 0x58);

    std::puts("v58 9S12X memory layout + sub-6-minute adaptive tournament: OK");
    return 0;
}
