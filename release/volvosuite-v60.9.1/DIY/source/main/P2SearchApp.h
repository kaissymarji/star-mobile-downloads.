// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p2_search.h"
#include <cstdint>

namespace p2_app {

enum class StartCode : uint8_t {
    Started, VerifiedDuringPreflight, FeatureDisabled, Busy,
    StorageUnavailable, InvalidModule,
    CheckpointExists, NoCheckpoint, CorruptCheckpoint, ModuleMismatch,
    ConfirmationRequired, AlreadyComplete, IdentityFailed, TimingFailed,
    VerifiedCheckpointProtected, CheckpointClearFailed, TaskCreateFailed,
    LivePartMismatch, ExpectedPartMismatch, CheckpointProfileMismatch,
    CemTypeMismatch, TurboRequiresReset,
    TurboNotEnabled, SearchPacingMismatch, P3ModuleDetected,
    Obd2BusNotQuiet, ArchiveRequired, InvalidShuffle,
    CheckpointShuffleMismatch, ReleaseFailed,
    ConnectionModeMismatch, RankProfileMismatch,
    PreflightPositiveUnconfirmed, PreflightVerifiedSaveFailed,
    FingerprintUnavailable, FingerprintMismatch,
    GeneratedModuleResumeBlocked,
};

enum class CemTypeSelection : uint8_t { Auto, H, L };
enum class SearchPacingSelection : uint8_t { Auto, Safe, Fast, Turbo };
enum class RankProfileSelection : uint8_t { Auto, Standard, Robust };
enum class PacingMode : uint8_t { Auto, Turbo, Fast, Safe };

// A modern Verified journal is not a publishable terminal result until the
// checked FF C8/CAN/RMT release marker has also committed. Legacy records
// without a session ID predate that marker.
constexpr bool checkpoint_release_unconfirmed(const p2::Checkpoint &saved) {
    return saved.stage == p2::CheckpointStage::Complete &&
           saved.terminalStatus == p2::ResultStatus::Verified &&
           saved.sessionId != 0 && !saved.releaseVerified;
}

// The terminal elapsed-time update may only amend the journal produced by
// this exact run. A matching part and session are insufficient if a different
// byte order, pacing profile, or connection mode owns the current FRAM slot.
inline bool checkpoint_matches_elapsed_binding(
        const p2::Checkpoint &saved, const p2::ModuleBinding &binding,
        uint32_t magic, uint32_t fingerprint,
        const p2::Shuffle &shuffle) {
    return saved.magic == magic &&
           saved.configFingerprint == fingerprint &&
           saved.moduleIdentity == binding.identity &&
           saved.livePart == binding.livePart &&
           saved.sessionId == binding.sessionId &&
           saved.profileId == binding.profileId &&
           saved.manualCemType == binding.manualCemType &&
           saved.shuffle == shuffle &&
           saved.manualShuffle == binding.manualShuffle &&
           saved.connectionMode == binding.connectionMode;
}

// One-time migration of operator-observed elapsed time for a stopped rank
// checkpoint that predates elapsed tracking. This sends no CAN request.
enum class ElapsedSeedCode : uint8_t {
    Seeded, Busy, StorageUnavailable, CheckpointMismatch, AlreadyKnown,
    WriteFailed, VerifyFailed,
};

struct Fault {
    bool recorded = false;
    bool twai_ok = false;
    bool tx_ok = false;
    bool paired = false;
    bool captured = false;
    bool rmt_done = false;
    bool gap_valid = false;
    uint8_t capture_retries = 0;
    uint8_t reply_status = 0xFF;
    uint8_t first_reply_status = 0xFF;
    uint16_t symbols = 0;
    uint32_t twai_state = 0;
    uint32_t bus_errors = 0;
    uint32_t tx_errors = 0;
    uint32_t rx_errors = 0;
    uint32_t rx_missed = 0;
    uint32_t arb_lost = 0;
    char trial_error[24] = {};
    char capture_fault[24] = {};
    char first_capture_fault[24] = {};
};

struct Status {
    bool running = false;
    bool stopping = false;
    bool checkpoint = false;
    bool has_pin = false;
    bool current_session_verified = false;
    uint8_t phase = 0;
    uint8_t position = 0;
    uint8_t round = 0;
    uint8_t rank_depth = 0;
    uint8_t beam_count = 0;
    char fallback_reason[40] = {};
    uint8_t locked_mask = 0;
    uint8_t active_mask = 0;
    uint8_t rank_conf_pct = 0;
    uint8_t display_pin[6] = {};
    uint64_t attempts = 0;
    uint64_t saved_attempts = 0;
    uint64_t brute_index = 0;
    uint64_t brute_total = 0;
    uint64_t rank_remaining_samples = 0;
    uint64_t rank_total_samples = 0;
    uint32_t rate_per_sec = 0;
    uint32_t rank_rate_per_sec = 0;
    uint32_t brute_rate_per_sec = 0;
    uint32_t expected_rank_rate_per_sec = 0;
    uint32_t expected_brute_rate_per_sec = 0;
    uint32_t elapsed_sec = 0;
    uint64_t total_elapsed_sec = 0;
    bool elapsed_known = false;
    bool turbo_profile = false;
    uint32_t rank_spacing_us = 2500;
    uint32_t rank_rmt_idle_ns = 2000000;
    uint32_t brute_spacing_us = 2500;
    uint32_t brute_rmt_idle_ns = 2000000;
    uint32_t pacing_fallbacks = 0;
    bool pacing_calibrated = false;
    char pacing_requested[8] = "auto";
    uint32_t part = 0;
    uint32_t session_id = 0;
    uint32_t profile_fingerprint = 0;
    char profile_id[17] = {};
    char rank_profile[10] = "standard";
    char checkpoint_conn_mode[8] = {};
    bool release_verified = false;
    bool release_fault = false;
    bool exit_tx_fault = false;
    bool transport_release_checked = false;
    bool transport_released = false;
    char cem_type[8] = {};
    char cem_type_source[16] = {};
    uint8_t shuffle[6] = {3, 1, 5, 0, 2, 4};
    bool manual_shuffle = false;
    uint8_t checkpoint_shuffle[6] = {3, 1, 5, 0, 2, 4};
    bool checkpoint_manual_shuffle = false;
    char module[18] = {};
    char result[32] = {};
    char error[48] = {};
    Fault fault{};
};

// RTC-only crash trace. This never writes NVS or the FRAM checkpoint.
struct WorkerTrace {
    uint32_t boot_count = 0;
    uint32_t reset_reason = 0;
    uint32_t last_non_usb_reset = 0;
    uint32_t stage = 0;
    uint32_t exchanges = 0;
    uint32_t stack_min_bytes = 0;
};
void trace_boot();
WorkerTrace worker_trace();

void set_storage_ready(bool ready);
// Re-read both P2 FRAM slots. False means an I2C read failed; callers may
// retry without clearing the saved auto-resume choice or checkpoint.
bool refresh_checkpoint();
ElapsedSeedCode seed_legacy_elapsed(uint32_t expected_part,
        const char *module, uint32_t expected_attempts,
        uint32_t elapsed_seconds);
const char *elapsed_seed_code_name(ElapsedSeedCode code);
// module is a caller-chosen 17-character uppercase/digit/hyphen/underscore
// label, or empty for a fresh start to derive one from the live part number.
// It is not a device-unique VIN or serial. A resume always requires a label
// and confirm_same_cem=true after the operator checks the physical CEM.
StartCode start(const char *module, bool resume, bool replace,
                bool confirm_same_cem,
                bool force_verified_overwrite = false,
                uint32_t expected_part = 0,
                CemTypeSelection cem_type = CemTypeSelection::Auto,
                SearchPacingSelection search_pacing = SearchPacingSelection::Auto,
                bool discard_unarchived = false,
                const p2::Shuffle *requested_shuffle = nullptr,
                RankProfileSelection rank_profile = RankProfileSelection::Auto);
bool reset_checkpoint(bool force_verified_overwrite = true,
                      bool discard_unarchived = false);

// The complete CRC-protected P2 FRAM record is transferred in 128-byte pages
// only while idle. A host must verify all pages share one generation before
// acknowledging a durable encrypted archive. A restore requires fresh live
// identification and an explicit same-physical-module confirmation.
constexpr uint16_t ArchivePageBytes = 128;
struct ArchivePage {
    uint32_t part = 0, session_id = 0, fingerprint = 0, record_crc = 0;
    uint64_t generation = 0;
    uint16_t total_bytes = 0, offset = 0;
    uint8_t page_bytes = 0;
    bool contains_verified_pin = false;
    bool resumable = false;
    uint8_t shuffle[6] = {3, 1, 5, 0, 2, 4};
    bool manual_shuffle = false;
    char module[18] = {}, profile_id[17] = {}, hex[ArchivePageBytes * 2 + 1] = {};
    char conn_mode[8] = {};
};
enum class ArchiveCode : uint8_t {
    Ok, Busy, StorageUnavailable, NoCheckpoint, InvalidRequest,
    Mismatch, Incomplete, ConnectionModeMismatch, IdentityFailed,
    ReleaseFailed, WriteFailed,
};
ArchiveCode archive_page(uint16_t page, ArchivePage &out);
ArchiveCode archive_ack(uint64_t generation, uint32_t record_crc);
ArchiveCode archive_begin(uint32_t part, const char *module,
        uint32_t session_id, const char *profile_id, uint32_t fingerprint,
        uint16_t total_bytes, uint32_t record_crc, bool same_cem,
        bool discard_unarchived);
ArchiveCode archive_chunk(uint16_t offset, const char *hex);
ArchiveCode archive_commit();
void archive_cancel();
const char *archive_code_name(ArchiveCode code);
bool request_stop();
Status snapshot();
void clear_current_authorization();
// RAM-only operator preference. Each start/resume calibrates the connected
// CEM before activating a faster brute pace; idle requests do not bypass it.
enum class PacingCode : uint8_t {
    Set, Busy, DiagnosticRequired, BruteCheckpointRequired,
    StorageUnavailable,
};
void set_fast_diagnostic_passed(bool passed);
void clear_speed_state();
bool worker_idle();
PacingCode select_pacing(bool fast);
// Live RAM-only choice. Rank retains its checkpoint timing profile; the
// requested, calibrated tier applies immediately in Brute or at its boundary.
PacingCode select_pacing_mode(PacingMode mode);
bool fast_pacing_selected();
bool fast_diagnostic_passed();
const char *pacing_code_name(PacingCode code);
// Reads only a terminal, CRC-valid Verified P2 checkpoint; never transmits CAN.
// Output is 12 hexadecimal BCD characters in the CEM's wire byte order.
struct RevealIdentity {
    uint32_t part = 0;
    uint32_t session_id = 0;
    uint32_t profile_fingerprint = 0;
    char module[18] = {};
    char profile_id[17] = {};
    uint8_t shuffle[6] = {3, 1, 5, 0, 2, 4};
    bool manual_shuffle = false;
};
inline RevealIdentity reveal_identity_from_checkpoint(
        const p2::Checkpoint &checkpoint) {
    RevealIdentity identity{};
    identity.part = checkpoint.livePart;
    identity.session_id = checkpoint.sessionId;
    identity.profile_fingerprint = checkpoint.configFingerprint;
    for (unsigned i = 0; i < 17; ++i)
        identity.module[i] = static_cast<char>(checkpoint.moduleIdentity[i]);
    for (unsigned i = 0; i < 17; ++i)
        identity.profile_id[i] = checkpoint.profileId[i];
    for (unsigned i = 0; i < 6; ++i)
        identity.shuffle[i] = checkpoint.shuffle[i];
    identity.manual_shuffle = checkpoint.manualShuffle;
    return identity;
}
bool reveal(char out_pin[13], char out_module[18],
            RevealIdentity *out_identity = nullptr);
const char *start_code_name(StartCode code);

} // namespace p2_app
