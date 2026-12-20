// SPDX-License-Identifier: GPL-3.0-only
#pragma once

namespace p2_worker_teardown {

struct Observation {
    bool exit_attempted = false;
    bool exit_tx_fault = false;
    bool local_release_fault = false;
    bool can_ready = false;
    bool rmt_ready = false;
    bool programming_mode = false;
};

struct Result {
    bool transport_released = false;
    bool exit_tx_confirmed = false;
    bool released = false;
};

constexpr Result assess(const Observation &observed) {
    const bool transport_released = !observed.local_release_fault &&
        !observed.can_ready && !observed.rmt_ready &&
        !observed.programming_mode;
    const bool exit_tx_confirmed = observed.exit_attempted &&
        !observed.exit_tx_fault;
    return {transport_released, exit_tx_confirmed,
            transport_released && exit_tx_confirmed};
}

// Preserve the first fault. A failed re-identify can already have released
// CAN/RMT before the final Stop, so a second, unattempted exit must not hide
// the more useful verify_identity_failed diagnostic.
constexpr const char *diagnostic(const char *existing, const Result &result) {
    return existing && existing[0] ? existing :
           !result.transport_released ? "p2_transport_release_failed" :
           !result.exit_tx_confirmed ? "p2_exit_tx_unconfirmed" : "";
}

} // namespace p2_worker_teardown
