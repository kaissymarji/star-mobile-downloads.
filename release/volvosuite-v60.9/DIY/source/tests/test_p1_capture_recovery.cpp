// SPDX-License-Identifier: GPL-3.0-only
#include "P1CaptureRecovery.h"

#include <cassert>
#include <cstring>

int main() {
    p1_bench::Probe rejected{};
    rejected.error = p1_bench::ProbeError::CaptureFault;
    rejected.capture_fault = p2_bench::CaptureFault::Timeout;
    rejected.paired_reply = true;
    rejected.reply_valid = true;
    rejected.authorized = false;
    assert(p1_capture_recovery::retryable(rejected, false));
    assert(std::strcmp(p1_capture_recovery::fault_name(rejected),
                       "rmt_timeout") == 0);

    // A clean CAN rejection with a bad edge association is also one
    // disposable timing sample; the same candidate may be measured once more.
    rejected.error = p1_bench::ProbeError::None;
    rejected.rmt_resolution_hz = 80000000;
    rejected.timing_valid = true;
    rejected.request_ack_low_ticks = 160;
    rejected.ack_end_to_sof_ticks = 2400;
    rejected.request_sof_to_reply_sof_ticks = 12000;
    rejected.reply_low_to_low_ns = 2000;
    rejected.frame_association_valid = false;
    assert(p1_capture_recovery::retryable(rejected, false));
    assert(std::strcmp(p1_capture_recovery::fault_name(rejected),
                       "frame_association") == 0);
    rejected.frame_association_valid = true;
    assert(!p1_capture_recovery::retryable(rejected, true));
    assert(std::strcmp(p1_capture_recovery::fault_name(rejected),
                       "none") == 0);

    rejected.error = p1_bench::ProbeError::CaptureFault;
    rejected.capture_fault = p2_bench::CaptureFault::InvalidGap;
    rejected.authorized = true;
    assert(!p1_capture_recovery::retryable(rejected, false));
    rejected.authorized = false;
    rejected.nonstandard_reply_count = 1;
    assert(!p1_capture_recovery::retryable(rejected, false));
    rejected.nonstandard_reply_count = 0;
    rejected.unexpected_frames = 1;
    assert(!p1_capture_recovery::retryable(rejected, false));
    rejected.unexpected_frames = 0;
    rejected.paired_reply = false;
    assert(!p1_capture_recovery::retryable(rejected, false));
    rejected.paired_reply = true;
    rejected.reply_valid = false;
    assert(!p1_capture_recovery::retryable(rejected, false));
    rejected.reply_valid = true;
    rejected.error = p1_bench::ProbeError::CanFault;
    assert(!p1_capture_recovery::retryable(rejected, false));
}
