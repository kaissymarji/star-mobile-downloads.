// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1Bench.h"

namespace p1_capture_recovery {

// A failed timing sample is disposable only when the CEM supplied a paired,
// canonical negative CAN reply and the bus stayed quiet. Never retransmit an
// accepted, unknown-status, missing, or stray reply as a capture retry.
constexpr bool retryable(const p1_bench::Probe &probe, bool timing_ok) {
    return probe.paired_reply && probe.reply_valid && !probe.authorized &&
           !probe.unexpected_frames && !probe.nonstandard_reply_count &&
           (probe.error == p1_bench::ProbeError::CaptureFault ||
            (probe.error == p1_bench::ProbeError::None && !timing_ok));
}

inline const char *fault_name(const p1_bench::Probe &probe) {
    if (probe.error == p1_bench::ProbeError::CaptureFault) {
        using p2_bench::CaptureFault;
        switch (probe.capture_fault) {
            case CaptureFault::Init: return "rmt_init";
            case CaptureFault::Start: return "rmt_start";
            case CaptureFault::Timeout: return "rmt_timeout";
            case CaptureFault::Incomplete: return "rmt_incomplete";
            case CaptureFault::InvalidGap: return "rmt_invalid_gap";
            case CaptureFault::Reset: return "rmt_reset";
            case CaptureFault::AcceptanceAmbiguous:
                return "acceptance_ambiguous";
            case CaptureFault::None: return "rmt_unknown";
        }
    }
    if (probe.error != p1_bench::ProbeError::None) return "not_capture";
    if (probe.rmt_resolution_hz != 80000000) return "rmt_resolution";
    if (!probe.timing_valid) return "timing_incomplete";
    if (probe.request_ack_low_ticks < 80) return "request_ack_edge";
    if (probe.ack_end_to_sof_ticks <= 1280) return "interframe_gap";
    if (probe.request_sof_to_reply_sof_ticks <=
        probe.ack_end_to_sof_ticks) return "frame_order";
    if (!probe.reply_low_to_low_ns) return "reply_waveform";
    if (!probe.frame_association_valid) return "frame_association";
    return "none";
}

} // namespace p1_capture_recovery
