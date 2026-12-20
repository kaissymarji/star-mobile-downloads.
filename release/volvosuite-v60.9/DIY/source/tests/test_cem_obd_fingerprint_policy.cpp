#include "CemObdFingerprintPolicy.h"

#include <cassert>
#include <cstring>

using cem_obd_fingerprint::Decision;
using cem_obd_fingerprint::Evidence;
using cem_obd_fingerprint::Reason;

int main() {
    constexpr p2::Frame reply{p2::kRxId, true, 8,
                              {0x50, 0x96, 0x12, 0x34, 0x56, 0x78,
                               0x90, 0x12}};
    constexpr p2::Frame changed{p2::kRxId, true, 8,
                                {0x50, 0x96, 0x12, 0x34, 0x56, 0x78,
                                 0x90, 0x13}};
    constexpr auto valid = cem_serial_probe::parse(reply);
    constexpr auto other = cem_serial_probe::parse(changed);
    static_assert(valid.format_valid() && other.format_valid());

    Evidence e{};
    assert(cem_obd_fingerprint::reason(e) == Reason::PartRecheckMissing);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.part_replied = true;
    e.same_part = true;
    assert(cem_obd_fingerprint::decide(e) == Decision::ManualFallback);
    assert(cem_obd_fingerprint::reason(e) == Reason::CleanUnsupported);

    e.first = valid;
    e.second = valid;
    assert(cem_obd_fingerprint::decide(e) == Decision::Accept);
    assert(std::strcmp(cem_obd_fingerprint::reason_name(
                           cem_obd_fingerprint::reason(e)),
                       "repeated_token") == 0);

    e.part_replied = false;
    assert(cem_obd_fingerprint::reason(e) == Reason::PartRecheckMissing);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.part_replied = true;
    e.same_part = false;
    assert(cem_obd_fingerprint::reason(e) == Reason::PartMismatch);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.same_part = true;
    e.second = other;
    assert(cem_obd_fingerprint::reason(e) == Reason::InconsistentToken);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);

    // One clean unsupported reply (or timeout) leaves manual binding
    // available, even if the other observation was valid.
    e.second = {};
    assert(cem_obd_fingerprint::decide(e) == Decision::ManualFallback);
    e.first.state = cem_serial_probe::State::InvalidBcd;
    e.second.state = cem_serial_probe::State::WrongEnvelope;
    assert(cem_obd_fingerprint::decide(e) == Decision::ManualFallback);
    e.first.state = cem_serial_probe::State::Zero;
    e.second.state = cem_serial_probe::State::Missing;
    assert(cem_obd_fingerprint::decide(e) == Decision::ManualFallback);
    // One well-formed CEM reply with an unsupported response opcode is a
    // clean fallback only if the ordinary live part request still succeeds.
    p2::Frame unsupported = reply;
    unsupported.data[1] = 0x97;
    e.first = cem_serial_probe::parse(unsupported);
    e.second = {};
    assert(e.first.state == cem_serial_probe::State::WrongEnvelope);
    assert(cem_obd_fingerprint::decide(e) == Decision::ManualFallback);
    e.part_replied = false;
    assert(cem_obd_fingerprint::reason(e) == Reason::PartRecheckMissing);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.part_replied = true;
    e.same_part = false;
    assert(cem_obd_fingerprint::reason(e) == Reason::PartMismatch);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.same_part = true;

    e.tx_ok = false;
    assert(cem_obd_fingerprint::reason(e) == Reason::TransmitFailed);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.tx_ok = true;
    e.bus_fault = true;
    assert(cem_obd_fingerprint::reason(e) == Reason::BusFault);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.bus_fault = false;
    e.error_counters_moved = true;
    assert(cem_obd_fingerprint::reason(e) == Reason::ErrorCountersMoved);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.error_counters_moved = false;
    e.stray_frames = 1;
    assert(cem_obd_fingerprint::reason(e) == Reason::StrayFrame);
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.stray_frames = 0;
    e.first.state = cem_serial_probe::State::Duplicate;
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
    e.first.state = cem_serial_probe::State::Missing;
    e.second.state = cem_serial_probe::State::UnexpectedFrame;
    assert(cem_obd_fingerprint::decide(e) == Decision::Abort);
}
