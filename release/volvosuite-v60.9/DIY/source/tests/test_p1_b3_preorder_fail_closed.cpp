// SPDX-License-Identifier: GPL-3.0-only
#include "P1B3PreorderPolicy.h"
#include "P1DepthProfile.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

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

enum class SimState : uint8_t { Ranking, Sweeping, Incomplete, Found, Cancelled, Error };

struct SimHarness {
    SimState pending = SimState::Ranking;
    bool cancelled = false;
    std::string fault{};
    std::string lockout{};
    uint32_t active_spacing_us = 80;
    uint32_t safe_spacing_us = 2500;
    uint32_t pacing_fallbacks = 0;
    uint32_t timed_trials_sent = 0;
    uint32_t sweep_trials_sent = 0;
    uint32_t same_part_checks = 0;
    uint32_t recover_calls = 0;

    // Fault injection knobs
    uint8_t true_b3_bcd = 0x73;
    int fail_trial_at_call = -1;       // 1-based timed_trial call to fail
    std::string fail_trial_fault = "p1_rank_rmt_capture_fault";
    bool fail_trial_only_when_fast = false;
    bool silent_trial_fault = false;   // simulate callback forgetting set_fault
    int found_at_call = -1;            // 1-based timed_trial call to find PIN
    int cancel_at_cand = -1;           // 0-based candidate index to cancel
    int fail_same_part_at_check = -1;  // 1-based check_same_part call to fail
    std::string same_part_lockout = "p1_depth_live_part_changed";
    bool recover_same_part_ok = true;

    void set_fault(const char *msg, bool is_lockout = false) {
        pending = SimState::Error;
        if (is_lockout) lockout = msg;
        else fault = msg;
    }

    // Mirrors run_tree's RankB2 -> SweepDepth3 AND after_sweep -> SweepDepth3
    // transition followed by tree_store.save(next) and sweep().
    bool transition_and_maybe_sweep(p1_tree::Store &tree_store,
                                    p1_tree::Plan &plan,
                                    const p1_tree::Plan &candidate_next,
                                    const p1_shuffle::Shuffle &shuffle) {
        p1_tree::Plan next = candidate_next;
        pending = SimState::Ranking;
        unsigned current_cand = 0;
        const bool ok = p1_b3_preorder::populate_tree_leaf_or_fail(
            next, shuffle, active_spacing_us, safe_spacing_us,
            0x13579bdfu, 0x2468ace1u,
            [&] { return pending == SimState::Found; },
            [&] {
                if (cancel_at_cand >= 0 &&
                    static_cast<int>(current_cand) >= cancel_at_cand)
                    cancelled = true;
                return cancelled;
            },
            [&] {
                return lockout.empty() &&
                    (fault == "p1_rank_rmt_capture_fault" ||
                     fault == "p1_rank_can_reply_fault");
            },
            [&] {
                ++recover_calls;
                if (!recover_same_part_ok) {
                    set_fault("p1_depth_fast_reidentify_failed", true);
                    return false;
                }
                return true;
            },
            [&](uint32_t retry_us) {
                fault.clear();
                active_spacing_us = retry_us;
                ++pacing_fallbacks;
                pending = SimState::Ranking;
            },
            [&] {
                if (fault.empty() && lockout.empty())
                    set_fault("p1_b3_preorder_failed");
                else
                    pending = SimState::Error;
            },
            [&] {
                ++same_part_checks;
                if (fail_same_part_at_check > 0 &&
                    static_cast<int>(same_part_checks) == fail_same_part_at_check) {
                    set_fault(same_part_lockout.c_str(), true);
                    return false;
                }
                return true;
            },
            [&](const p1_alt::Pin &pin, uint32_t spacing_us, uint16_t *ticks_out) {
                ++timed_trials_sent;
                if (found_at_call > 0 &&
                    static_cast<int>(timed_trials_sent) == found_at_call) {
                    pending = SimState::Found;
                    return p1_b3_preorder::TrialOutcome::Found;
                }
                const bool inject_fail = fail_trial_at_call > 0 &&
                    static_cast<int>(timed_trials_sent) == fail_trial_at_call &&
                    (!fail_trial_only_when_fast || spacing_us < safe_spacing_us);
                if (inject_fail) {
                    if (!silent_trial_fault && !fail_trial_fault.empty())
                        set_fault(fail_trial_fault.c_str(), false);
                    return p1_b3_preorder::TrialOutcome::Fault;
                }
                // 80 ticks = 1.0 us at 80 MHz RMT clock; add +68 ticks (+0.85 us) on true B3
                *ticks_out = static_cast<uint16_t>(
                    16000u + (pin[3] == true_b3_bcd ? 68u : 0u));
                return p1_b3_preorder::TrialOutcome::Negative;
            },
            [&] { set_fault("p1_rank_matched_filler_unavailable"); },
            [&](unsigned cand) { current_cand = cand + 1u; });

        if (!ok) return false;
        if (!p1_tree::valid(next) || !tree_store.save(next)) {
            set_fault("p1_tree_plan_write_failed");
            return false;
        }
        plan = next;
        // Simulate entering sweep() and transmitting CAN trials
        pending = SimState::Sweeping;
        sweep_trials_sent += 64;
        return true;
    }
};

p1_depth_journal::Record make_test_record() {
    p1_depth_journal::Record rec{};
    rec.part = 30765432u;
    rec.session_id = 4242u;
    rec.requested_depth = 0u | (3u << 5);
    rec.rank_seed = 7u;
    std::snprintf(rec.module_id, sizeof(rec.module_id), "%s", "ID1000005524163");
    std::snprintf(rec.profile_id, sizeof(rec.profile_id), "%s", p1_depth_app::ProfileId);
    rec.shuffle = p1_shuffle::Identity;
    p1_depth_app::Config cfg{};
    cfg.requested_depth = 0;
    cfg.rank_pacing = p1_depth_app::RankPacing::Turbo;
    rec.profile_fingerprint = cem_session::profile_fingerprint(
        p1_depth_profile::make_profile(cfg, rec.shuffle));
    return rec;
}

// Helper creating both transition scenarios:
//   mode == 0: Call site 1 (`RankB2 -> SweepDepth3`, FRAM holds Stage::RankB2)
//   mode == 1: Call site 2 (`after_sweep -> SweepDepth3` at former line 1478,
//              FRAM holds Stage::SweepDepth3 with b2_cursor == 0, after_sweep advances to b2_cursor == 1)
void setup_scenario(int mode, const p1_depth_journal::Record &rec,
                    MemFram &fram, p1_tree::Store &store,
                    p1_tree::Plan &committed_plan,
                    p1_tree::Plan &candidate_next) {
    fram.data.fill(0);
    store.bind(rec);

    p1_tree::Plan p{};
    p.part = rec.part;
    p.session = rec.session_id;
    p.fingerprint = rec.profile_fingerprint;
    p.identity_hash = p1_beam::identity_hash(rec);
    p.b0 = {0x12, 0x34, 0x56};
    p.completed_calls = 54400u;

    p1_depth::Decision dec{};
    dec.reason = p1_depth::RankReason::Stable;
    dec.confident = true;
    dec.near_tie_count = 1;
    dec.runner_up_lower_margin_us = 0.30;
    dec.top_candidates = {41, 52, 63};
    assert(p1_tree::after_rank(p, 1, dec, false, 54400u));
    assert(p.stage == p1_tree::Stage::RankB2);

    if (mode == 0) {
        assert(store.save(p));
        committed_plan = p;
        candidate_next = p;
        dec.top_candidates = {88, 25, 0};
        assert(p1_tree::after_rank(candidate_next, 2, dec, false, 54400u));
        assert(candidate_next.stage == p1_tree::Stage::SweepDepth3);
        assert(candidate_next.b2_cursor == 0 && candidate_next.b3_top_count == 0);
    } else {
        dec.top_candidates = {88, 25, 0};
        assert(p1_tree::after_rank(p, 2, dec, false, 54400u));
        p.b3_top_count = 11;
        p.b3_top = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00, 0x10};
        assert(p1_tree::valid(p) && store.save(p));
        committed_plan = p;
        candidate_next = p;
        assert(p1_tree::after_sweep(candidate_next, p1_depth::suffixSpace(3), false));
        assert(candidate_next.stage == p1_tree::Stage::SweepDepth3);
        assert(candidate_next.b2_cursor == 1 && candidate_next.b3_top_count == 0);
    }
}

void assert_fram_unchanged(p1_tree::Store &store,
                           const p1_depth_journal::Record &rec,
                           const p1_tree::Plan &committed_before) {
    p1_tree::Plan loaded{};
    assert(store.load(rec, loaded) == p1_tree::Load::Loaded);
    assert(loaded.stage == committed_before.stage);
    assert(loaded.b2_cursor == committed_before.b2_cursor);
    assert(loaded.b3_top_count == committed_before.b3_top_count);
    assert(loaded.b3_top == committed_before.b3_top);
}

} // namespace

int main() {
    const auto rec = make_test_record();

    // Test every failure and recovery mode across BOTH call sites:
    //   mode 0 = RankB2 -> SweepDepth3
    //   mode 1 = after_sweep -> SweepDepth3 (former line 1478)
    for (int mode : {0, 1}) {
        // 1. Happy path: clean timing + 4 live module checks (cand 25, 50, 75, final)
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            SimHarness sim{};
            sim.true_b3_bcd = 0x73;
            assert(sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.timed_trials_sent >= p1_depth_progressive::B3FastPreorderNominalFrames);
            assert(sim.same_part_checks == 4u);
            assert(sim.sweep_trials_sent == 64u);
            assert(plan.stage == p1_tree::Stage::SweepDepth3);
            assert(plan.b2_cursor == (mode == 0 ? 0u : 1u));
            assert(plan.b3_top_count == 11u);
            assert(plan.b3_top[0] == 0x73);
        }

        // 2. B3 RMT timing fault at Safe spacing -> MUST fail closed, 0 sweep trials, FRAM untouched
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            const auto committed_before = plan;
            SimHarness sim{};
            sim.active_spacing_us = 2500;
            sim.fail_trial_at_call = 125;
            sim.fail_trial_fault = "p1_rank_rmt_capture_fault";
            assert(!sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.pending == SimState::Error);
            assert(sim.fault == "p1_rank_rmt_capture_fault");
            assert(sim.recover_calls == 0u);
            assert(sim.sweep_trials_sent == 0u);
            assert_fram_unchanged(store, rec, committed_before);
        }

        // 3. B3 bus chatter at Turbo spacing -> non-retryable, MUST fail closed, 0 sweep trials
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            const auto committed_before = plan;
            SimHarness sim{};
            sim.active_spacing_us = 80;
            sim.fail_trial_at_call = 40;
            sim.fail_trial_fault = "p1_rank_bus_chatter";
            assert(!sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.pending == SimState::Error);
            assert(sim.fault == "p1_rank_bus_chatter");
            assert(sim.recover_calls == 0u);
            assert(sim.pacing_fallbacks == 0u);
            assert(sim.sweep_trials_sent == 0u);
            assert_fram_unchanged(store, rec, committed_before);
        }

        // 4. B3 Fast/Turbo RMT fault where recover_same_part FAILS -> MUST fail closed, 0 sweep trials
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            const auto committed_before = plan;
            SimHarness sim{};
            sim.active_spacing_us = 80;
            sim.fail_trial_at_call = 77;
            sim.fail_trial_fault = "p1_rank_rmt_capture_fault";
            sim.recover_same_part_ok = false;
            assert(!sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.pending == SimState::Error);
            assert(sim.recover_calls == 1u);
            assert(sim.lockout == "p1_depth_fast_reidentify_failed");
            assert(sim.pacing_fallbacks == 0u);
            assert(sim.sweep_trials_sent == 0u);
            assert_fram_unchanged(store, rec, committed_before);
        }

        // 5. B3 Fast/Turbo CAN fault, recover_same_part OK, then Safe retry ALSO faults -> 0 sweep trials
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            const auto committed_before = plan;
            SimHarness sim{};
            sim.active_spacing_us = 80;
            sim.fail_trial_at_call = 100; // fails fast, then call count continues past 100 so set second fault:
            sim.fail_trial_fault = "p1_rank_can_reply_fault";
            // Let's make Safe retry fail via final same_part check on retry!
            sim.fail_same_part_at_check = 4; // check 4 is during Safe retry!
            assert(!sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.pending == SimState::Error);
            assert(sim.recover_calls == 1u);
            assert(sim.pacing_fallbacks == 1u);
            assert(sim.lockout == "p1_depth_live_part_changed");
            assert(sim.sweep_trials_sent == 0u);
            assert_fram_unchanged(store, rec, committed_before);
        }

        // 6. B3 Fast/Turbo RMT fault, recover_same_part OK, Safe retry SUCCEEDS -> sweeps cleanly
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            SimHarness sim{};
            sim.active_spacing_us = 80;
            sim.fail_trial_at_call = 60;
            sim.fail_trial_only_when_fast = true;
            sim.fail_trial_fault = "p1_rank_rmt_capture_fault";
            sim.true_b3_bcd = 0x48;
            assert(sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.recover_calls == 1u);
            assert(sim.pacing_fallbacks == 1u);
            assert(sim.active_spacing_us == 2500u);
            assert(sim.fault.empty() && sim.lockout.empty());
            assert(plan.b3_top_count == 11u && plan.b3_top[0] == 0x48);
            assert(sim.sweep_trials_sent == 64u);
        }

        // 7. Mid-preorder same_part module check failure (cand == 25 -> check #1) even at Turbo spacing
        //    -> MUST NOT retry at Safe, MUST preserve lockout, 0 sweep trials, FRAM untouched
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            const auto committed_before = plan;
            SimHarness sim{};
            sim.active_spacing_us = 80;
            sim.fail_same_part_at_check = 1;
            sim.same_part_lockout = "p1_depth_live_part_changed";
            assert(!sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.pending == SimState::Error);
            assert(sim.timed_trials_sent >= 4800u && sim.timed_trials_sent < p1_depth_progressive::B3FastPreorderNominalFrames);
            assert(sim.recover_calls == 0u);
            assert(sim.pacing_fallbacks == 0u);
            assert(sim.lockout == "p1_depth_live_part_changed");
            assert(sim.sweep_trials_sent == 0u);
            assert_fram_unchanged(store, rec, committed_before);
        }

        // 8. Post-preorder final same_part fingerprint failure (after all 2,400 timing trials pass -> check #4)
        //    -> MUST fail closed before saving P1B7 or sending any sweep trial!
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            const auto committed_before = plan;
            SimHarness sim{};
            sim.active_spacing_us = 80;
            sim.fail_same_part_at_check = 4;
            sim.same_part_lockout = "p1_depth_live_fingerprint_changed_or_unavailable";
            assert(!sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.pending == SimState::Error);
            assert(sim.timed_trials_sent >= p1_depth_progressive::B3FastPreorderNominalFrames);
            assert(sim.recover_calls == 0u);
            assert(sim.lockout == "p1_depth_live_fingerprint_changed_or_unavailable");
            assert(sim.sweep_trials_sent == 0u);
            assert_fram_unchanged(store, rec, committed_before);
        }

        // 9. Defensive silent-fault fallback: even if a callback returned Fault without setting fault/lockout,
        //    ensure_fault_set forces "p1_b3_preorder_failed" and State::Error with 0 sweep trials.
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            const auto committed_before = plan;
            SimHarness sim{};
            sim.active_spacing_us = 80;
            sim.fail_trial_at_call = 15;
            sim.silent_trial_fault = true;
            assert(!sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.pending == SimState::Error);
            assert(sim.fault == "p1_b3_preorder_failed");
            assert(sim.sweep_trials_sent == 0u);
            assert_fram_unchanged(store, rec, committed_before);
        }

        // 10. Verified Found and operator Cancel during B3 pre-order exit cleanly with 0 sweep trials.
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            const auto committed_before = plan;
            SimHarness sim{};
            sim.found_at_call = 33;
            assert(!sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.pending == SimState::Found);
            assert(sim.fault.empty() && sim.lockout.empty());
            assert(sim.sweep_trials_sent == 0u);
            assert_fram_unchanged(store, rec, committed_before);
        }
        {
            MemFram fram{};
            p1_tree::Store store(fram);
            p1_tree::Plan plan{}, next{};
            setup_scenario(mode, rec, fram, store, plan, next);
            const auto committed_before = plan;
            SimHarness sim{};
            sim.cancel_at_cand = 10;
            assert(!sim.transition_and_maybe_sweep(store, plan, next, rec.shuffle));
            assert(sim.cancelled);
            assert(sim.fault.empty() && sim.lockout.empty());
            assert(sim.sweep_trials_sent == 0u);
            assert_fram_unchanged(store, rec, committed_before);
        }
    }

    std::puts("P1 B3 pre-order fail-closed timing & module-check transition tests (RankB2 & after_sweep): OK");
    return 0;
}
