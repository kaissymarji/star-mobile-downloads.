// SPDX-License-Identifier: GPL-3.0-only
#pragma once

namespace p2_exit {

// Preserve the old bounded retry budget, but stop as soon as one FF C8 frame
// receives a CAN TX-success alert. Further frames may lose ACK after the CEM
// leaves bootloader mode; they cannot improve proof of the first delivery.
constexpr unsigned MaxAttempts = 50;

enum class Decision { Delivered, Retry, Fault };

struct Observation {
    bool frame_queued = false;
    bool tx_success = false;
    bool tx_failed = false;
    bool bus_off = false;
    bool controller_running = false;
    bool tx_queue_idle = false;
};

constexpr Decision decide(const Observation &seen, unsigned attempt) {
    if (seen.bus_off || !seen.controller_running || !seen.tx_queue_idle ||
        (seen.tx_success && seen.tx_failed)) return Decision::Fault;
    if (seen.frame_queued && seen.tx_success) return Decision::Delivered;
    return attempt + 1u < MaxAttempts ? Decision::Retry : Decision::Fault;
}

} // namespace p2_exit
