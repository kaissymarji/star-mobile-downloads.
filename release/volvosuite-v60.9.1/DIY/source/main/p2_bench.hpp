// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include "CemIdentityProbePolicy.h"
#include "protocol.hpp"

// Reusable bench diagnostic module. The production P3 application can call
// these functions only after selecting the P2 profile and releasing its own
// TWAI driver. stop() returns TWAI/RMT to an uninstalled state for P3 reuse.
// None starts on boot.
namespace p2_bench {
enum class ConnectionMode : uint8_t { Bench = 0, Obd2 = 1 };
using CatchProgressCallback = void (*)(const char *state,
                                       uint32_t remaining_ms, uint32_t part);
enum class IdentifyCode : uint8_t {
    Ok, AlreadyIdentified, CanInitFailed, CanTransmitFailed, NoValidReply,
    LivePartMismatch, LiveFingerprintUnavailable, LiveFingerprintMismatch,
    P3ModuleDetected, Obd2BusNotQuiet, CatchCancelled, TransportReleaseFailed
};
// An unacknowledged FF C8 during failed Identify is reported separately from
// local TWAI/RMT teardown. Do not mask the original CAN/identity failure when
// the ESP peripherals were successfully released.
constexpr IdentifyCode identify_failure_after_cleanup(
        IdentifyCode primary, bool transport_release_fault) {
    return transport_release_fault ? IdentifyCode::TransportReleaseFailed :
           primary;
}
// The 0x8E reply supplies a part number but no CEM-L/H marker. An explicit
// operator choice selects L/H; Auto keeps the shared P2 wire order.
struct IdentifyResult {
    IdentifyCode code = IdentifyCode::NoValidReply;
    uint32_t part = 0;
    // A two-read 50 96 fingerprint is useful for same-session comparison,
    // but has not been proven globally unique or equal to housing serials.
    char serial_candidate[13]{};
    char identity_fingerprint[16]{}; // ID1 + 12 digits, when repeat-confirmed.
    bool identity_repeat_confirmed = false;
    bool cleanup_exit_tx_fault = false;
    bool cleanup_transport_release_fault = false;
};
struct TimingSample {
    bool paired_reply = false;
    bool capture_complete = false;
    bool gap_valid = false;
    uint8_t reply_status = 0xFF;
    uint16_t symbols = 0;
    uint32_t gap_ns = 0;
};
enum class TrialError : uint8_t {
    None, InvalidRequest, IdentityRequired, CanUnavailable, ReplyTimeout,
    CaptureUnavailable, BusChatter
};
// The CAN reply and the RXD timing sample are separate observations. Preserve
// the precise RMT failure so a paired reply cannot be mistaken for a bad PIN.
enum class CaptureFault : uint8_t {
    None, Init, Start, Timeout, Incomplete, InvalidGap, Reset,
    AcceptanceAmbiguous,
};
struct TrialExchange {
    static constexpr unsigned kRawWindow = 16;
    TrialError error = TrialError::InvalidRequest;
    CaptureFault capture_fault = CaptureFault::None;
    CaptureFault first_capture_fault = CaptureFault::None;
    uint8_t capture_retries = 0;
    uint8_t first_reply_status = 0xFF;
    bool tx_ok = false;
    bool paired_reply = false;
    bool rmt_done = false;
    bool capture_complete = false;
    bool gap_valid = false;
    uint8_t reply_status = 0xFF;
    uint16_t symbols = 0;
    uint16_t pulse_count = 0;
    uint16_t gap_pulse_index = 0;
    uint16_t gap_ticks = 0;
    uint16_t request_ack_low_ticks = 0;
    uint16_t reply_sof_low_ticks = 0;
    // First request dominant (SOF) to first reply dominant (SOF) from one
    // complete RXD capture. This diagnostic measure is separate from gap_ticks.
    uint32_t request_sof_to_reply_sof_ticks = 0;
    uint32_t rmt_resolution_hz = 0;
    uint16_t reply_low_to_low_first = 0;
    uint16_t reply_low_to_low_next = 0;
    uint16_t reply_low_to_low_pairs = 0;
    uint16_t raw_gap_start = 0;
    uint16_t raw_gap_count = 0;
    uint16_t raw_reply_start = 0;
    uint16_t raw_reply_count = 0;
    p2::Pulse raw_gap[kRawWindow]{};
    p2::Pulse raw_reply[kRawWindow]{};
    uint16_t dominant_before_gap = 0;
    uint16_t dominant_after_gap = 0;
    uint32_t reply_wait_us = 0;
    uint32_t rmt_wait_us = 0;
    uint32_t capture_span_ns = 0;
    uint32_t gap_start_ns = 0;
    uint32_t gap_end_ns = 0;
    int32_t rmt_start_error = 0;
    int64_t rmt_done_minus_reply_us = 0;
    bool rmt_reply_delta_valid = false;
    uint8_t unexpected_frames = 0;
    uint32_t gap_us = 0;
    uint32_t gap_ns = 0;
    uint32_t reply_low_to_low_ns = 0;
    p2::Frame reply{};
    // Raw ID 0x03 frame seen during a strict P1 trial but not accepted by
    // the shared 50 B9 transport envelope. Never treat it as authorization.
    bool nonstandard_reply_seen = false;
    uint8_t nonstandard_reply_count = 0;
    p2::Frame first_nonstandard_reply{};
    static constexpr unsigned kLoggedNonstandardReplies = 4;
    uint8_t logged_nonstandard_replies = 0;
    p2::Frame nonstandard_replies[kLoggedNonstandardReplies]{};
};
// P2 CEM variants can reject with 50 B9 02 or an exact paired zero-tail 50 B9 FF.
// 50 B9 00 remains the only accepted authorization status.
constexpr bool is_known_p2_reject_status(uint8_t status) {
    return status == 0x02u || status == 0xFFu;
}
constexpr bool is_canonical_p2_reject(const TrialExchange &trial) {
    if (!trial.paired_reply || !is_known_p2_reject_status(trial.reply_status))
        return false;
    for (unsigned i = 3; i < 8; ++i) {
        if (trial.reply.data[i] != 0x00u) return false;
    }
    return true;
}
constexpr bool unexpected_unlock_status(const TrialExchange &trial) {
    return trial.paired_reply && trial.reply_status != 0x00 &&
           !is_canonical_p2_reject(trial);
}
enum class TimingError : uint8_t {
    None, IdentifyFirst, LiveIdentityLost, CanUnavailable, CaptureUnavailable
};
struct TimingSummary {
    static constexpr unsigned kMaxSamples = 16;
    TimingError error = TimingError::None;
    IdentifyResult preflight{}; // Fresh CAN part query before any timing trial.
    bool identified = false;
    bool trial_accepted = false;
    uint8_t accepted_wire_pin[6] = {};
    unsigned attempted = 0;
    unsigned paired = 0;
    unsigned captured = 0;
    unsigned valid = 0;
    uint32_t min_ns = 0;
    uint32_t median_ns = 0;
    uint32_t max_ns = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
    uint32_t bus_errors = 0;
    uint32_t rx_missed = 0;
    uint32_t arbitration_lost = 0;
    TimingSample samples[kMaxSamples]{};
};
struct SpeedCohort {
    static constexpr unsigned kTrials = 1000;
    uint32_t spacing_us = 0;
    unsigned attempted = 0;
    unsigned paired = 0;
    unsigned captured = 0;
    unsigned valid = 0;
    uint32_t mean_gap_ns = 0;
    uint32_t bus_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
};
struct SpeedSummary {
    IdentifyResult preflight{};
    SpeedCohort safe{};
    SpeedCohort fast{};
    bool passed = false;
    bool trial_accepted = false;
    TimingError error = TimingError::None;
};
// A short live transport check before starting or resuming a search. Each
// cohort uses varied BCD trial PINs and checks every CAN/RMT observation.
// Passing 64 trials establishes transport health only; it cannot establish
// whether a faster pace preserves PIN-ranking accuracy.
struct AutoPacingCohort {
    static constexpr unsigned kTrials = 64;
    uint32_t spacing_us = 0;
    uint32_t rmt_idle_ns = 0;
    unsigned attempted = 0;
    unsigned paired = 0;
    unsigned captured = 0;
    unsigned valid = 0;
    uint64_t elapsed_us = 0;
    uint32_t attempts_per_second = 0;
    uint32_t jitter_ns = 0;
    uint32_t bus_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
    uint32_t tx_failed = 0;
    uint32_t rx_missed = 0;
    uint32_t rx_overrun = 0;
    uint32_t arbitration_lost = 0;
    TrialError error = TrialError::None;
    CaptureFault capture_fault = CaptureFault::None;
    bool unexpected_status = false; // Abort calibration, never select Safe.
    bool passed = false;
};
struct AutoPacingSummary {
    IdentifyResult preflight{};
    AutoPacingCohort safe{};
    AutoPacingCohort fast{};
    AutoPacingCohort turbo{};
    AutoPacingCohort ultra{};
    AutoPacingCohort rank_fast{};
    AutoPacingCohort rank_medium{};
    AutoPacingCohort rank_turbo{};
    uint32_t selected_spacing_us = 2500;
    uint32_t selected_rmt_idle_ns = 2000000;
    uint32_t selected_rank_spacing_us = 2500;
    uint32_t selected_rank_rmt_idle_ns = 2000000;
    bool ready = false;
    bool trial_accepted = false;
    uint8_t accepted_wire_pin[6] = {};
    bool recovered_after_failure = false;
    TimingError error = TimingError::None;
};
enum class AutoPacingLimit : uint8_t { Safe, Fast, Turbo };
enum class PaceProbePattern : uint8_t { Fixed, Varied };
// Bounded, diagnostic-only timing probe. It never selects search pacing and
// never accesses the FRAM journal or NVS. The caller must stop/disarm search.
struct PaceProbeSummary {
    static constexpr unsigned kTrials = 1000;
    IdentifyResult preflight{};
    uint32_t spacing_us = 0;
    uint32_t rmt_idle_ns = 2000000;
    PaceProbePattern pattern = PaceProbePattern::Fixed;
    uint32_t reply_timeout_ms = 0;
    unsigned attempted = 0;
    unsigned paired = 0;
    unsigned captured = 0;
    unsigned valid = 0;
    unsigned reply_timeouts = 0;
    uint64_t elapsed_us = 0;
    uint32_t attempts_per_second = 0;
    uint32_t gap_min_ns = 0;
    uint32_t gap_median_ns = 0;
    uint32_t gap_max_ns = 0;
    uint16_t symbols_min = 0;
    uint16_t symbols_median = 0;
    uint16_t symbols_max = 0;
    uint32_t reply_wait_min_us = 0;
    uint32_t reply_wait_median_us = 0;
    uint32_t reply_wait_max_us = 0;
    uint32_t bus_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
    bool accepted = false;
    TrialError error = TrialError::None;
    CaptureFault capture_fault = CaptureFault::None;
    CaptureFault first_capture_fault = CaptureFault::None;
    bool rmt_done = false;
    uint16_t symbols = 0;
    uint8_t capture_retries = 0;
    uint8_t reply_status = 0xFF;
    uint32_t reply_wait_us = 0;
    uint32_t rmt_wait_us = 0;
    int32_t rmt_start_error = 0;
    int64_t rmt_done_minus_reply_us = 0;
    bool rmt_reply_delta_valid = false;
};
struct Status {
    uint32_t part = 0;
    bool identified = false;
    bool can_ready = false;
    bool rmt_ready = false;
    bool programming_mode = false;
    char serial_candidate[13]{};
    char identity_fingerprint[16]{};
    bool identity_repeat_confirmed = false;
    bool identify_exit_tx_fault = false;
    bool identify_transport_release_fault = false;
};

// emit_text=false returns structured data without printing P2 lines. Calls
// must be serialized by the owning app task; this module owns legacy TWAI.
IdentifyResult identify(bool emit_text = true);
// The owner changes this only while no P2 worker or E2 task is active.
void set_connection_mode(ConnectionMode mode);
ConnectionMode connection_mode();
// Optional synchronous USB progress while identify/start/resume performs the
// 30-second OBD2 cold-boot catch. No callback is retained after the command.
void set_catch_progress_callback(CatchProgressCallback callback);
// USB/FTDI reader tasks can cancel an active catch while the main command
// task is waiting inside identify(). The queued p2stop then disarms normally.
void request_catch_cancel();
// Always sends a fresh part-number request. On timeout, rebuilds TWAI,
// re-enters programming mode and retries; never trusts cached identity.
IdentifyResult revalidate_identity(bool emit_text = false);
TimingSummary timing_diagnostic(bool emit_text = true);
// Optional extended comparison of 1,000 trials at each pace. Automatic
// startup calibration below is the normal path; neither touches FRAM/NVS.
SpeedSummary speed_diagnostic(bool emit_text = true);
// Freshly rechecks expected_part, then probes Safe, Fast, and Turbo in order.
// A faster cohort failure selects the fastest clean slower cohort only after
// re-identifying the physical CEM and rechecking transport at that pace.
// No FRAM or NVS changes occur here; the caller owns the pacing selection.
AutoPacingSummary auto_calibrate_pacing(
        uint32_t expected_part, bool emit_text = false,
        AutoPacingLimit limit = AutoPacingLimit::Turbo);
// Runs at most 1,000 unlock trials using either the existing fixed PIN or a
// deterministic range of valid BCD PINs. Acceptance aborts immediately.
// This checks transport throughput and capture, not PIN-ranking accuracy.
PaceProbeSummary pace_probe(uint32_t expected_part, uint32_t spacing_us,
                            uint32_t rmt_idle_ns = 2000000,
                            PaceProbePattern pattern = PaceProbePattern::Fixed,
                            bool emit_text = false);
// The caller must first identify this exact CEM. This supplies the raw
// timing/CAN exchange for a separately validated search engine; it does not
// classify or accept a PIN by itself. Request ID must be extended 0xFFFFE.
TrialExchange exchange_trial(const p2::Frame &request,
                             uint32_t reply_timeout_ms = 1000,
                             bool emit_text = false,
                             bool retry_capture_once = false,
                             uint32_t rmt_idle_ns = 2000000,
                             bool capture_timing = true,
                             bool strict_frames = false);
// Re-arm only the RMT receiver/queue between two identical, clean-CAN timing
// trials. This does not transmit, change identity, or release the TWAI bus.
bool reset_capture();
Status snapshot();
void status();
// FF C8 has no application-level acknowledgement. These fields describe only
// local TWAI queueing and ESP transport release, never CEM normal-boot proof.
struct StopResult {
    bool exit_attempted = false;
    uint8_t exit_frames_queued = 0;
    uint8_t exit_tx_errors = 0;
    bool exit_bus_healthy = false; // CAN TX-success for this FF C8, not ECU boot.
    bool transport_release_ok = false;
    bool can_released = false;
    bool rmt_released = false;
    bool programming_mode_cleared = false;
    constexpr bool exit_tx_fault() const {
        return exit_attempted &&
               (!exit_frames_queued || !exit_bus_healthy);
    }
    constexpr bool release_fault() const {
        return !transport_release_ok || !can_released || !rmt_released ||
               !programming_mode_cleared;
    }
    constexpr bool exited_and_released() const {
        return exit_attempted && !exit_tx_fault() && !release_fault();
    }
};
StopResult stop_checked(bool emit_text = true);
void stop(bool emit_text = true);
#if CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE
enum class RawIdentityProbeError : uint8_t {
    None, WrongMode, IdentifyFailed, CanTransmitFailed, NoReply,
    UnexpectedFrame, LivePartMismatch, TransportReleaseFailed
};
struct RawIdentityProbeResult {
    IdentifyResult identify{};
    RawIdentityProbeError error = RawIdentityProbeError::IdentifyFailed;
    bool request_queued = false;
    bool raw_reply_seen = false;
    bool part_rechecked = false;
    p2::Frame raw_reply{}; // 50 96 payload is opaque and NOT a verified ID.
    uint8_t unexpected_frames = 0;
    p2::Frame first_unexpected{};
    StopResult release{};
};
// Explicit native-USB bench diagnostic only. This never writes FRAM/NVS or
// affects a search checkpoint, and always checks FF C8/CAN/RMT teardown.
RawIdentityProbeResult probe_unverified_5090();
#endif
void command(char *line);
}
