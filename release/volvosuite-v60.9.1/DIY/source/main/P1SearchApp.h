// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1Pacing.h"
#include "protocol.hpp"

#include <cstdint>

namespace p1_app {

enum class StartCode : uint8_t {
    Started, FoundDuringPreflight, Busy, StorageUnavailable, InvalidModule,
    CheckpointExists, NoCheckpoint, CorruptCheckpoint, ConfirmationRequired,
    ModuleMismatch, PartMismatch, ConfigMismatch, AlreadyComplete,
    ProtectedCheckpoint, IdentityFailed, P3ModuleDetected, Obd2BusNotQuiet,
    TimingFailed, UnexpectedReply, CheckpointFailed, TaskCreateFailed,
    MemoryUnavailable, PulseAuditFailed,
};

struct Status {
    bool running = false;
    bool stopping = false;
    bool checkpoint = false;
    bool has_pin = false;
    bool storage_ready = false;
    bool elapsed_known = false;
    bool pacing_calibrated = false;
    bool experimental = true; // Native P1 ESP timing needs physical validation.
    uint8_t phase = 0; // 1 Rank, 2 Validate, 3 Sweep, 4 Found.
    uint8_t position = 0;
    uint8_t rank_round = 0;
    uint8_t locked_mask = 0;
    uint8_t active_mask = 0;
    uint8_t signal_lock_pct = 0;
    uint8_t display_pin[6] = {};
    uint32_t part = 0;
    uint32_t sweep_index = 0;
    uint32_t sweep_total = 10000;
    uint32_t rate_per_sec = 0;
    uint64_t rank_remaining_probes = 0;
    uint32_t expected_sweep_rate = 0; // 0 until a live sweep rate is observed.
    uint32_t pacing_fallbacks = 0;
    uint64_t attempts = 0;
    uint64_t saved_attempts = 0;
    uint64_t total_elapsed_sec = 0;
    char module[18] = {};
    char pacing_requested[8] = "auto";
    char pacing_active[8] = "safe";
    char result[32] = {};
    char error[48] = {};
};

struct B0Candidate {
    uint8_t bcd = 0;
    uint16_t paired = 0;
    int32_t median_delta_ns = 0;
    uint32_t mad_ns = 0;
};

struct B0Round {
    uint8_t leader_bcd = 0;
    uint8_t runner_bcd = 0;
    uint32_t separation_x100 = 0;
};

struct B0Diagnostic {
    bool completed = false;
    bool clean = false;
    bool signal_detected = false;
    bool unexpected_acceptance = false;
    uint32_t part = 0;
    uint32_t attempted = 0;
    uint32_t captured = 0;
    uint32_t paired = 0;
    uint32_t capture_errors = 0;
    uint32_t can_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
    uint32_t bus_errors = 0;
    uint32_t elapsed_ms = 0;
    uint32_t separation_x100 = 0; // Robust leader gap in sigma x 100.
    uint8_t round_count = 0;
    B0Round rounds[4]{};
    uint8_t top_count = 0;
    B0Candidate top[10]{};
    char error[48] = {};
};

struct PulseAuditSample {
    uint8_t pair = 0;
    uint8_t b0 = 0; // BCD value actually sent on the wire.
    bool reference = false;
    bool valid = false;
    uint32_t gap_ns = 0;
    uint16_t ack_to_sof_ticks = 0;
    uint16_t ack_low_ticks = 0;
    uint16_t sof_low_ticks = 0;
    uint32_t rmt_hz = 0;
    uint16_t symbols = 0;
    uint16_t pulses = 0;
    uint16_t gap_pulse_index = 0;
    uint32_t reply_low_to_low_ns = 0;
    uint16_t reply_low_to_low_first = 0;
    uint16_t reply_low_to_low_next = 0;
    uint16_t reply_low_to_low_pairs = 0;
    uint16_t dominant_before_gap = 0;
    uint16_t dominant_after_gap = 0;
    uint32_t capture_span_ns = 0;
    uint32_t gap_start_ns = 0;
    uint32_t gap_end_ns = 0;
    int64_t rmt_done_minus_reply_us = 0;
    bool rmt_reply_delta_valid = false;
    uint32_t reply_wait_us = 0;
    bool two_frame_gap = false;
};

struct PulseAudit {
    static constexpr unsigned kTrials = 32;
    static constexpr unsigned kRawWindow = 16;
    bool completed = false;
    bool clean = false; // Transport only; never proves frame association.
    bool frame_association_verified = false;
    bool unexpected_acceptance = false;
    uint32_t part = 0;
    uint32_t attempted = 0;
    uint32_t captured = 0;
    uint32_t early_rmt = 0;
    uint32_t short_gap = 0;
    uint32_t capture_errors = 0;
    uint32_t can_errors = 0;
    uint32_t bus_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
    uint32_t min_gap_ns = 0;
    uint32_t median_gap_ns = 0;
    uint32_t max_gap_ns = 0;
    uint32_t min_reply_low_to_low_ns = 0;
    uint32_t median_reply_low_to_low_ns = 0;
    uint32_t max_reply_low_to_low_ns = 0;
    uint8_t raw_sample_index = 0;
    bool raw_available = false;
    uint16_t raw_gap_start = 0;
    uint16_t raw_gap_count = 0;
    uint16_t raw_reply_start = 0;
    uint16_t raw_reply_count = 0;
    p2::Pulse raw_gap[kRawWindow]{};
    p2::Pulse raw_reply[kRawWindow]{};
    uint32_t elapsed_ms = 0;
    PulseAuditSample samples[kTrials]{};
    char audit_reason[48] = {};
    char error[48] = {};
};

// Diagnostic only: one complete 100x100 logical B0/B1 grid, followed by an
// independent 100-B1 holdout of the eight strongest gap-SD candidates and
// eight spread-out controls. No search checkpoint is created or changed.
struct GridCandidate {
    uint8_t b0 = 0; // BCD logical byte, prior to the P1 shuffle.
    uint16_t samples = 0;
    uint32_t median_gap_ns = 0;
    uint32_t mad_gap_ns = 0; // 2-us histogram resolution.
    uint32_t mean_gap_ns = 0;
    uint32_t sd_gap_ns = 0;
    uint32_t mean_reply_high_ns = 0;
    uint32_t sd_reply_high_ns = 0;
    uint32_t mean_reply_wait_us = 0;
    uint32_t sd_reply_wait_us = 0;
    uint32_t mean_gap_start_ns = 0;
    uint32_t sd_gap_start_ns = 0;
    uint16_t mean_gap_pulse_index = 0;
};

struct GridDiagnostic {
    static constexpr unsigned kCandidates = 100;
    static constexpr unsigned kAdjacent = 100;
    static constexpr unsigned kDiscoveryRepeats = 2;
    static constexpr unsigned kHoldoutRepeats = 4;
    static constexpr unsigned kHoldout = 16;
    static constexpr unsigned kMaxProbes =
        (kCandidates * kDiscoveryRepeats +
         kHoldout * kHoldoutRepeats) * kAdjacent;
    bool completed = false;
    bool clean = false;
    bool unexpected_acceptance = false;
    uint32_t part = 0;
    uint32_t attempted = 0;
    uint32_t captured = 0;
    uint32_t capture_errors = 0;
    uint32_t can_errors = 0;
    uint32_t bus_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
    uint32_t elapsed_ms = 0;
    uint8_t discovery_count = 0;
    uint8_t holdout_count = 0;
    uint8_t discovery_top[8]{};
    uint8_t holdout_leader = 0;
    bool leader_repeated = false;
    GridCandidate discovery[kCandidates]{};
    GridCandidate holdout[kHoldout]{};
    char error[48] = {};
};

// Search-disabled, RAM-only holdout of two prior leaders and two controls.
// Every block independently balances all 100 adjacent B1 values and uses
// fresh randomized B2..B5 fillers. Histograms cover 0..256 us in 500-ns bins.
struct HoldoutCandidate {
    uint8_t block = 0;
    uint8_t b0 = 0; // BCD logical byte before {2,4,5,0,3,1} shuffle.
    uint8_t rank = 0; // 1 is the highest mean inter-frame gap in this block.
    uint16_t samples = 0;
    uint32_t min_gap_ns = 0;
    uint32_t max_gap_ns = 0;
    uint32_t median_gap_ns = 0; // 500-ns histogram resolution.
    uint32_t mad_gap_ns = 0; // 500-ns histogram resolution.
    uint32_t mean_gap_ns = 0;
    uint32_t sd_gap_ns = 0;
    uint32_t mean_reply_high_ns = 0;
    uint32_t sd_reply_high_ns = 0;
    uint32_t min_reply_high_ns = 0;
    uint32_t max_reply_high_ns = 0;
    uint32_t mean_reply_wait_us = 0;
    uint32_t sd_reply_wait_us = 0;
    uint16_t gap_bins[512]{};
};

struct HoldoutDiagnostic {
    static constexpr unsigned kBlocks = 4;
    static constexpr unsigned kCandidates = 4;
    static constexpr unsigned kAdjacent = 100;
    static constexpr unsigned kRepeats = 10;
    static constexpr unsigned kMaxProbes =
        kBlocks * kCandidates * kAdjacent * kRepeats;
    bool completed = false;
    bool clean = false;
    bool unexpected_acceptance = false;
    bool winner_repeated = false;
    bool pair_order_repeated = false;
    uint32_t part = 0;
    uint32_t attempted = 0;
    uint32_t captured = 0;
    uint32_t capture_errors = 0;
    uint32_t can_errors = 0;
    uint32_t bus_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
    uint32_t elapsed_ms = 0;
    uint8_t blocks_completed = 0;
    uint8_t block_winners[kBlocks]{}; // BCD values.
    uint32_t block_lead_margin_ns[kBlocks]{};
    uint8_t pair_winners[kBlocks]{}; // 97 or 64, BCD values.
    int32_t pair_mean_delta_ns[kBlocks]{}; // Paired 97-64 gap, same filler.
    uint32_t pair_sd_delta_ns[kBlocks]{};
    uint16_t pair_positive[kBlocks]{};
    HoldoutCandidate rows[kBlocks * kCandidates]{};
    char error[48] = {};
};

// Isolated, search-disabled P1 timing screen. Each independent pass measures
// all 100 logical B0 bytes against each B1 value twice. The edge metric is
// the verified ACK-slot-end -> reply-SOF RMT pulse minus the fixed ACK
// delimiter and EOF (8 CAN bits). No sample is a PIN validation.
struct TwoPassCandidate {
    uint8_t pass = 0;
    uint8_t b0 = 0; // BCD logical byte before {2,4,5,0,3,1} shuffle.
    uint8_t rank = 0;
    uint16_t samples = 0;
    uint16_t min_ticks = 0;
    uint16_t max_ticks = 0;
    uint16_t p10_ticks = 0;
    uint16_t p90_ticks = 0;
    uint16_t median_times2_ticks = 0;
    uint32_t sum_ticks = 0;
    uint16_t sd_ticks = 0;
    uint32_t trimmed_sum_ticks = 0;
    uint16_t trimmed_count = 0;
};

struct TwoPassDiagnostic {
    static constexpr unsigned kPasses = 2;
    static constexpr unsigned kCandidates = 100;
    static constexpr unsigned kAdjacent = 100;
    static constexpr unsigned kRepeats = 2;
    static constexpr unsigned kSamplesPerCandidate = kAdjacent * kRepeats;
    static constexpr unsigned kMaxProbes =
        kPasses * kCandidates * kSamplesPerCandidate;
    static constexpr unsigned kTrimPerTail = kSamplesPerCandidate / 10;
    static constexpr uint16_t kEofOffsetTicks = 8 * 160;
    static constexpr uint32_t kDeadlineMs = 600000;
    bool completed = false;
    bool clean = false;
    bool unexpected_acceptance = false;
    bool top_repeated = false;
    uint32_t part = 0;
    uint32_t rmt_hz = 0;
    uint32_t attempted = 0;
    uint32_t captured = 0;
    uint32_t edge_errors = 0;
    uint32_t capture_errors = 0;
    uint32_t can_errors = 0;
    uint32_t bus_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
    uint32_t elapsed_ms = 0;
    uint8_t passes_completed = 0;
    uint8_t pass_winners[kPasses]{}; // BCD; 0x00 is a valid winner.
    bool pass_tied[kPasses]{};
    TwoPassCandidate rows[kPasses * kCandidates]{};
    char error[48] = {};
};

struct FramDiagnostic {
    bool completed = false;
    bool clean = false;
    bool checkpoint_present = false;
    uint32_t guard_before_crc32 = 0;
    uint32_t guard_after_crc32 = 0;
    char error[48] = {};
};

void set_storage_ready(bool ready);
bool worker_idle();
bool request_stop();
// Read-only hardware diagnostic; no PIN search and no FRAM/NVS mutation.
B0Diagnostic b0_diagnostic(uint32_t expected_part = 0);
// Search-disabled, read-only capture audit. Emits 32 rejected trial records
// so the host can inspect whether the selected RMT pulse spans two frames.
PulseAudit pulse_audit(uint32_t expected_part = 0,
                       bool keep_session_on_success = false,
                       bool teensy_shuffle_diagnostic = false);
// Safe-spacing timing characterization only. Requires explicit live expected
// part; returns aggregate measurements, never a PIN ranking certification.
using GridProgressCallback = void (*)(uint32_t attempted,
                                      uint32_t elapsed_ms,
                                      const void *context);
void grid_diagnostic(uint32_t expected_part, GridDiagnostic &out,
                     GridProgressCallback progress = nullptr,
                     const void *progress_context = nullptr);
void holdout_diagnostic(uint32_t expected_part, HoldoutDiagnostic &out,
                        GridProgressCallback progress = nullptr,
                        const void *progress_context = nullptr);
void twopass_diagnostic(uint32_t expected_part, TwoPassDiagnostic &out,
                        GridProgressCallback progress = nullptr,
                        const void *progress_context = nullptr);
void request_b0_diagnostic_cancel();
// Runs only with an empty/Idle P1 journal. Writes and verifies an Idle test
// record, then another Idle record; P2/P3/E2 bytes are read-only guards.
FramDiagnostic fram_diagnostic();
// A fresh start never overwrites an existing checkpoint unless replace=true;
// a verified result also requires force_verified_overwrite=true. Resume
// requires same live part, identical label, and explicit operator confirmation.
StartCode start(const char *module, bool resume, bool replace,
                bool confirm_same_cem, uint32_t expected_part = 0,
                bool force_verified_overwrite = false);
bool reset_checkpoint(bool force_verified_overwrite = false);
void clear_speed_state();
bool select_pacing(p1_pacing::Mode mode);
Status snapshot();
// Only a terminal, CRC-valid, positive-status checkpoint can reveal a PIN.
bool reveal(char out_pin[13], uint32_t *out_part, char out_module[18]);
const char *start_code_name(StartCode code);

} // namespace p1_app
