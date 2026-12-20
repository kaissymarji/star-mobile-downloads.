// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

// A start acknowledgement is formatted after the worker has been created so
// it can include the actual session ID. If formatting fails, cancel only that
// session and wait for its transport cleanup before reporting the failure.
namespace p1_start_ack {

enum class AbortResult : uint8_t {
    Released,
    CancelFailed,
    Timeout,
    TransportFault,
};

template <typename Cancel, typename Running, typename Delay,
          typename Released>
AbortResult abort(uint32_t session_id, Cancel cancel, Running running,
                  Delay delay, Released released,
                  unsigned max_wait_polls = 600) {
    if (!session_id) return AbortResult::CancelFailed;
    // Completion can race the first active check. A failed cancel is harmless
    // if the worker has already reached its terminal state.
    if (running() && !cancel(session_id) && running())
        return AbortResult::CancelFailed;
    for (unsigned poll = 0; poll < max_wait_polls && running(); ++poll)
        delay();
    if (running()) return AbortResult::Timeout;
    return released() ? AbortResult::Released : AbortResult::TransportFault;
}

} // namespace p1_start_ack
