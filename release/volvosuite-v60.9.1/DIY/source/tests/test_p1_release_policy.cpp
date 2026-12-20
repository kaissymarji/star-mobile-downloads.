// SPDX-License-Identifier: GPL-3.0-only
#include "P1Bench.h"
#include "P1DepthSearch.h"

#include <cstdio>

static_assert(p1_depth_app::sweep_terminal_state(true, false, true, 3) ==
              p1_depth_app::State::Exhausted,
              "final Top-K depth-three leaf exhausts the selected plan");
static_assert(p1_depth_app::sweep_terminal_state(true, false, true, 2) ==
              p1_depth_app::State::Exhausted,
              "final Top-K depth-two leaf exhausts the selected plan");
static_assert(p1_depth_app::sweep_terminal_state(true, false, false, 3) ==
              p1_depth_app::State::PrefixExhausted,
              "legacy single-prefix depth-three result stays prefix-only");
static_assert(p1_depth_app::sweep_terminal_state(true, true, true, 3) ==
              p1_depth_app::State::Incomplete,
              "a Top-K plan with another prefix remains incomplete");
static_assert(p1_depth_app::sweep_terminal_state(false, false, true, 3) ==
              p1_depth_app::State::Incomplete,
              "a partial suffix slice remains resumable");

int main() {
    p1_bench::StopResult stop{};
    stop.exit_attempted = true;
    stop.exit_frames_queued = 1;
    stop.exit_bus_healthy = true;
    stop.transport_release_ok = true;
    stop.can_released = true;
    stop.rmt_released = true;
    stop.programming_mode_cleared = true;
    p2_bench::Status bus{};
    if (!p1_bench::clean_exit(stop, bus)) return 1;

    stop.exit_tx_errors = 1;
    if (!p1_bench::clean_exit(stop, bus)) return 2;
    stop.exit_tx_errors = 0;
    stop.rmt_released = false;
    if (p1_bench::clean_exit(stop, bus)) return 3;
    stop.rmt_released = true;
    bus.can_ready = true;
    if (p1_bench::clean_exit(stop, bus)) return 4;
    bus.can_ready = false;
    bus.programming_mode = true;
    if (p1_bench::clean_exit(stop, bus)) return 5;
    bus.programming_mode = false;
    stop.exit_attempted = false;
    if (p1_bench::clean_exit(stop, bus)) return 6;
    if (!p1_bench::clean_failed_start(stop, bus)) return 7;
    bus.rmt_ready = true;
    if (p1_bench::clean_failed_start(stop, bus)) return 8;
    bus.rmt_ready = false;
    stop.exit_attempted = true;
    stop.exit_bus_healthy = false;
    if (p1_bench::clean_failed_start(stop, bus)) return 9;
    // A positive bus reply and clean FF C8 do not make a PIN publishable if
    // either durable Found write failed. The incomplete journal can resume.
    if (!p1_depth_app::terminal_found_publishable(true, true, true, true))
        return 10;
    if (p1_depth_app::terminal_found_publishable(true, true, false, false))
        return 11;
    if (p1_depth_app::terminal_found_publishable(true, true, true, false))
        return 12;
    if (p1_depth_app::terminal_found_publishable(false, true, true, true))
        return 13;
    if (p1_depth_app::terminal_found_publishable(true, false, true, true))
        return 14;
    const auto restored = p1_depth_app::restored_rank_selection(15);
    if (!restored.complete || restored.confident || restored.leader != 15 ||
        restored.top_candidates_count != 1 ||
        restored.top_candidates[0] != 15 ||
        restored.reason != p1_depth::RankReason::RestoredSelection)
        return 15;
    std::puts("P1 clean exit policy passed");
    return 0;
}
