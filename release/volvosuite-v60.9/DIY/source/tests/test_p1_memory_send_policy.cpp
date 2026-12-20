// SPDX-License-Identifier: GPL-3.0-only
#include "P1Bench.h"

using p1_bench::memory_send_allowed;

constexpr p1_wire::Frame kExit = p1_wire::mode_exit();
constexpr p1_wire::Frame kRead = p1_wire::hardware_info();

static_assert(memory_send_allowed(kExit, true, true, true, true),
              "Stop cancellation must permit FF C8 cleanup");
static_assert(!memory_send_allowed(kRead, true, true, true, true),
              "Stop cancellation must inhibit ordinary requests");
static_assert(!memory_send_allowed(kExit, true, true, false, true),
              "No CAN controller means cleanup cannot be queued");
static_assert(!memory_send_allowed(kExit, true, false, true, true),
              "Unidentified sessions cannot transmit through memory link");

int main() {
    p1_wire::Frame altered = kExit;
    altered.data[2] = 1;
    return !memory_send_allowed(altered, true, true, true, true) &&
                   memory_send_allowed(kRead, false, true, true, true) ?
            0 : 1;
}
