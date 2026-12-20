// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

#include "CemSerialProbePolicy.h"

// A 50 90 -> 50 96 observation is optional in a quiet OBD2 bootloader
// session. A clean unsupported response can use a user-supplied physical
// label; transport faults and unexpected traffic must never be disguised as
// an unsupported command. ID1 is an observed fingerprint, not a proven
// globally unique hardware serial.
namespace cem_obd_fingerprint {

struct Evidence {
    bool tx_ok = true;
    bool bus_fault = false;
    bool error_counters_moved = false;
    uint32_t stray_frames = 0;
    cem_serial_probe::Assessment first{};
    cem_serial_probe::Assessment second{};
    bool part_replied = false;
    bool same_part = false;
};

enum class Decision : uint8_t { Accept, ManualFallback, Abort };

enum class Reason : uint8_t {
    RepeatedToken,
    CleanUnsupported,
    TransmitFailed,
    BusFault,
    ErrorCountersMoved,
    StrayFrame,
    InconsistentToken,
    PartRecheckMissing,
    PartMismatch
};

constexpr bool same_digits(const cem_serial_probe::Assessment &a,
                           const cem_serial_probe::Assessment &b) {
    for (unsigned i = 0; i < 12; ++i)
        if (a.digits[i] != b.digits[i]) return false;
    return true;
}

constexpr Reason reason(const Evidence &e) {
    if (!e.tx_ok) return Reason::TransmitFailed;
    if (e.bus_fault) return Reason::BusFault;
    if (e.error_counters_moved) return Reason::ErrorCountersMoved;
    if (e.stray_frames ||
        e.first.state == cem_serial_probe::State::UnexpectedFrame ||
        e.first.state == cem_serial_probe::State::Duplicate ||
        e.second.state == cem_serial_probe::State::UnexpectedFrame ||
        e.second.state == cem_serial_probe::State::Duplicate)
        return Reason::StrayFrame;
    // The optional 50 90 observation may time out cleanly, but the ordinary
    // 50 88 live part recheck must still succeed on the same CEM before
    // either an ID1 token or a manual-label fallback can be used.
    if (!e.part_replied) return Reason::PartRecheckMissing;
    if (!e.same_part) return Reason::PartMismatch;
    if (e.first.format_valid() && e.second.format_valid()) {
        if (!same_digits(e.first, e.second)) return Reason::InconsistentToken;
        return Reason::RepeatedToken;
    }
    // Missing, malformed, or unsupported 50 96 replies do not establish
    // identity. The caller may use a physical module label instead.
    return Reason::CleanUnsupported;
}

constexpr Decision decide(const Evidence &e) {
    switch (reason(e)) {
        case Reason::RepeatedToken: return Decision::Accept;
        case Reason::CleanUnsupported: return Decision::ManualFallback;
        default: return Decision::Abort;
    }
}

constexpr const char *reason_name(Reason value) {
    switch (value) {
        case Reason::RepeatedToken: return "repeated_token";
        case Reason::CleanUnsupported: return "clean_unsupported";
        case Reason::TransmitFailed: return "transmit_failed";
        case Reason::BusFault: return "bus_fault";
        case Reason::ErrorCountersMoved: return "error_counters_moved";
        case Reason::StrayFrame: return "stray_frame";
        case Reason::InconsistentToken: return "inconsistent_token";
        case Reason::PartRecheckMissing: return "part_recheck_missing";
        case Reason::PartMismatch: return "part_mismatch";
    }
    return "unknown";
}

} // namespace cem_obd_fingerprint
