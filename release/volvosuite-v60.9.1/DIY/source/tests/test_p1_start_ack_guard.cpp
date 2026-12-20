// SPDX-License-Identifier: GPL-3.0-only
#include "../main/P1StartAckGuard.h"

#include <cassert>
#include <cstdint>

int main() {
    using p1_start_ack::AbortResult;
    constexpr uint32_t session = 0xFFFFFFFDu;

    // A lost start acknowledgement must cancel only its own worker and wait
    // until that worker has completed its checked transport teardown.
    bool running = true;
    bool released = false;
    unsigned waits = 0;
    const auto stopped = p1_start_ack::abort(session,
        [&](uint32_t id) { assert(id == session); return true; },
        [&] { return running; },
        [&] { ++waits; running = false; released = true; },
        [&] { return released; });
    assert(stopped == AbortResult::Released && waits == 1);

    // A stale session may not stop another worker.
    running = true;
    waits = 0;
    const auto mismatch = p1_start_ack::abort(session,
        [&](uint32_t id) { assert(id == session); return false; },
        [&] { return running; },
        [&] { ++waits; },
        [] { return false; }, 3);
    assert(mismatch == AbortResult::CancelFailed && waits == 0 && running);

    // Completion racing a failed cancel is still safe if teardown finished.
    running = true;
    const auto raced = p1_start_ack::abort(session,
        [&](uint32_t) { running = false; return false; },
        [&] { return running; }, [] {}, [] { return true; });
    assert(raced == AbortResult::Released);

    running = true;
    waits = 0;
    const auto timeout = p1_start_ack::abort(session,
        [](uint32_t) { return true; }, [&] { return true; },
        [&] { ++waits; }, [] { assert(false); return false; }, 3);
    assert(timeout == AbortResult::Timeout && waits == 3);

    running = false;
    const auto transport_fault = p1_start_ack::abort(session,
        [](uint32_t) { assert(false); return false; },
        [&] { return running; }, [] {}, [] { return false; });
    assert(transport_fault == AbortResult::TransportFault);
    assert(p1_start_ack::abort(0, [](uint32_t) { return true; },
        [] { return false; }, [] {}, [] { return true; }) ==
        AbortResult::CancelFailed);
}
