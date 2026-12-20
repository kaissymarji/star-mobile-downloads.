// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p1_protocol.hpp"
#include "p2_bench.hpp"
#include "P1Memory.h"

#include <atomic>
#include <cstdint>

// P1 and P2 use the same bootloader entry, identity, and authorization CAN
// envelopes. The selected platform owns this adapter exclusively; the reply
// bytes cannot determine whether a P1 or P2 CEM is attached. The P3 VIN guard
// and 30-second OBD2 catch live in the shared transport.
namespace p1_bench {

// Stop cancellation is intended to halt reads, never the exact FF C8 cleanup
// request. Keep this transport policy pure so the cancellation edge is tested.
constexpr bool memory_send_allowed(const p1_wire::Frame &frame,
                                   bool cancelled, bool identified,
                                   bool can_ready, bool programming_mode) {
    if (!identified || !can_ready || !programming_mode ||
        !frame.extended || frame.id != p1_wire::kRequestId ||
        frame.length != 8) return false;
    if (!cancelled) return true;
    const p1_wire::Frame exit = p1_wire::mode_exit();
    for (unsigned i = 0; i < 8; ++i)
        if (frame.data[i] != exit.data[i]) return false;
    return true;
}

using ConnectionMode = p2_bench::ConnectionMode;
using IdentifyResult = p2_bench::IdentifyResult;
using IdentifyCode = p2_bench::IdentifyCode;
using CatchProgressCallback = p2_bench::CatchProgressCallback;

enum class ProbeError : uint8_t {
    None, InvalidPin, NoIdentity, CanFault, MissingReply, CaptureFault,
    BusChatter, UnexpectedReply
};

struct Probe {
    ProbeError error = ProbeError::InvalidPin;
    bool authorized = false;
    bool reply_valid = false;
    bool paired_reply = false;
    p1_wire::Frame raw_can_reply{};
    bool nonstandard_reply_seen = false;
    uint8_t nonstandard_reply_count = 0;
    p1_wire::Frame first_nonstandard_reply{};
    bool timing_valid = false;
    bool frame_association_valid = false;
    p2_bench::CaptureFault capture_fault = p2_bench::CaptureFault::None;
    // Longest internal recessive RXD pulse. The two-pass diagnostic verifies
    // the dominant request ACK pulse before it and reply SOF after it.
    uint32_t interframe_gap_ns = 0;
    uint16_t ack_end_to_sof_ticks = 0;
    uint16_t request_ack_low_ticks = 0;
    uint16_t reply_sof_low_ticks = 0;
    uint32_t request_sof_to_reply_sof_ticks = 0;
    uint32_t rmt_resolution_hz = 0;
    uint32_t reply_wait_us = 0;
    uint16_t rmt_symbols = 0;
    uint16_t rmt_pulses = 0;
    uint16_t gap_pulse_index = 0;
    uint32_t reply_low_to_low_ns = 0;
    uint16_t reply_low_to_low_first = 0;
    uint16_t reply_low_to_low_next = 0;
    uint16_t reply_low_to_low_pairs = 0;
    uint16_t raw_gap_start = 0;
    uint16_t raw_gap_count = 0;
    uint16_t raw_reply_start = 0;
    uint16_t raw_reply_count = 0;
    p2::Pulse raw_gap[p2_bench::TrialExchange::kRawWindow]{};
    p2::Pulse raw_reply[p2_bench::TrialExchange::kRawWindow]{};
    uint16_t dominant_before_gap = 0;
    uint16_t dominant_after_gap = 0;
    uint32_t capture_span_ns = 0;
    uint32_t gap_start_ns = 0;
    uint32_t gap_end_ns = 0;
    int64_t rmt_done_minus_reply_us = 0;
    bool rmt_reply_delta_valid = false;
    uint8_t unexpected_frames = 0;
};

void set_connection_mode(ConnectionMode mode);
void set_catch_progress_callback(CatchProgressCallback callback);
void request_catch_cancel();
IdentifyResult identify();
IdentifyResult revalidate_identity();
Probe authorization_trial(const p1_wire::Pin &pin, bool capture_timing,
                          uint32_t reply_timeout_ms = 1000,
                          bool retry_capture_once = true,
                          bool allow_raw_rank_filler = false);
bool reset_capture();
using StopResult = p2_bench::StopResult;
StopResult stop_checked();
void stop();

// A terminal PIN result is publishable only after the exit frame was queued
// and both ESP peripherals were released. FF C8 has no ECU-level ACK, so this
// deliberately describes local transport health rather than normal ECU boot.
constexpr bool clean_exit(const StopResult &stop,
                          const p2_bench::Status &bus) {
    return stop.exit_attempted && !stop.exit_tx_fault() &&
           !stop.release_fault() && !bus.can_ready && !bus.rmt_ready &&
           !bus.programming_mode;
}

// Identify can fail before programming mode is entered. In that case there is
// no FF C8 to send, but an installed CAN/RMT driver must still be released.
constexpr bool clean_failed_start(const StopResult &stop,
                                  const p2_bench::Status &bus) {
    return !stop.release_fault() && !bus.can_ready && !bus.rmt_ready &&
           !bus.programming_mode &&
           (!stop.exit_attempted || !stop.exit_tx_fault());
}

// Raw CAN transport for the source-verified HC12 read-only loader. It may be
// used only after identify() on the exclusively selected P1 platform.
class MemoryCanLink final : public p1_memory::CanLink {
public:
    explicit MemoryCanLink(const std::atomic<bool> &cancel) : cancel_(cancel) {}
    bool send(const p1_wire::Frame &frame) override;
    bool receive(p1_wire::Frame *frame, uint32_t timeout_ms) override;
    bool cancelled() const override;
    void delay_ms(uint32_t milliseconds) override;
    bool bus_chatter() const { return bus_chatter_; }
    void reset_fault() { bus_chatter_ = false; }

private:
    const std::atomic<bool> &cancel_;
    bool bus_chatter_ = false;
};

} // namespace p1_bench
