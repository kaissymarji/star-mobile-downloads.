// SPDX-License-Identifier: GPL-3.0-only
#include "../main/p2_bench.hpp"

int main() {
    using p2_bench::StopResult;
    const StopResult idle{};
    if (idle.exit_tx_fault() || !idle.release_fault() ||
        idle.exited_and_released()) return 1;

    StopResult good{};
    good.exit_attempted = true;
    good.exit_frames_queued = 1;
    good.exit_bus_healthy = true;
    good.transport_release_ok = true;
    good.can_released = true;
    good.rmt_released = true;
    good.programming_mode_cleared = true;
    if (good.exit_tx_fault() || good.release_fault() ||
        !good.exited_and_released()) return 2;

    StopResult failed_exit = good;
    failed_exit.exit_frames_queued = 2;
    failed_exit.exit_tx_errors = 1;
    if (failed_exit.exit_tx_fault() || failed_exit.release_fault() ||
        !failed_exit.exited_and_released()) return 3;

    StopResult failed_release = good;
    failed_release.rmt_released = false;
    if (failed_release.exit_tx_fault() || !failed_release.release_fault() ||
        failed_release.exited_and_released())
        return 4;

    StopResult no_exit = good;
    no_exit.exit_attempted = false;
    if (no_exit.exited_and_released()) return 5;

    StopResult unhealthy_exit = good;
    unhealthy_exit.exit_bus_healthy = false;
    if (unhealthy_exit.exited_and_released()) return 6;
    StopResult none_queued = good;
    none_queued.exit_frames_queued = 0;
    if (none_queued.exited_and_released()) return 7;
}
