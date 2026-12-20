// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p2_bench.hpp"

namespace p2_capture {

// Retry only an RMT capture fault, never a missing CAN reply or a CAN error.
// Both invocations use the caller's identical request. A failed capture is
// never returned as a rejected PIN; a persistent fault is returned to the
// search engine, which leaves its saved checkpoint at the same candidate.
template <typename TrialFn, typename ResetFn>
p2_bench::TrialExchange with_one_retry(TrialFn &&trial, ResetFn &&reset) {
    p2_bench::TrialExchange first = trial();
    // An unrecognized paired status may be a lockout or ECU fault. Never
    // retransmit it as though it were an ordinary negative capture miss.
    if (p2_bench::unexpected_unlock_status(first)) return first;
    if (first.error != p2_bench::TrialError::CaptureUnavailable) return first;
    const p2_bench::CaptureFault first_fault = first.capture_fault;
    if (!reset()) {
        first.first_capture_fault = first_fault;
        first.capture_fault = p2_bench::CaptureFault::Reset;
        return first;
    }
    p2_bench::TrialExchange second = trial();
    second.capture_retries = 1;
    second.first_capture_fault = first_fault;
    second.first_reply_status = first.paired_reply ? first.reply_status : 0xFF;
    // If the first paired CAN reply said accepted, a later refusal cannot
    // safely classify this candidate as rejected. Require human inspection.
    if (first.paired_reply && first.reply_status == 0 &&
        (second.error != p2_bench::TrialError::None ||
         !second.paired_reply || second.reply_status != 0)) {
        second.error = p2_bench::TrialError::CaptureUnavailable;
        second.capture_fault = p2_bench::CaptureFault::AcceptanceAmbiguous;
    }
    return second;
}

} // namespace p2_capture
