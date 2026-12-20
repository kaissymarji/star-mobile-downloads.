// SPDX-License-Identifier: GPL-3.0-only
// P2 CEM search worker with an explicit fresh start and guarded auto-resume.
#include "P2SearchApp.h"
#include "P2Pacing.h"
#include "P2WorkerTeardownPolicy.h"
#include "CemFingerprintPolicy.h"
#include "CemPhysicalBindingPolicy.h"
#include "CemGeneratedModulePolicy.h"
#include "CemFoundResultPolicy.h"

#include "E2Store.h"
#include "Journal.h"
#include "p2_bench.hpp"
#include "p2_fram_journal.h"
#include "p2_search.h"
#include "RollingRate.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "esp_random.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "driver/twai.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Turbo is offered only after a live CAN-only cohort passes on this module.
#ifndef P2_TURBO_EXPERIMENTAL_ENABLE
#define P2_TURBO_EXPERIMENTAL_ENABLE 1
#endif
static_assert(P2_TURBO_EXPERIMENTAL_ENABLE == 0 ||
              P2_TURBO_EXPERIMENTAL_ENABLE == 1);

static_assert(p2::kP2JournalSlot0 >= e2::Store::MetaB + 128,
              "P2 checkpoint overlaps P3 E2 metadata");
static_assert(p2::kP2JournalEndExclusive <= 0x8000,
              "P2 checkpoint exceeds MB85RC256V");
static_assert(cem::Journal::UsedBytes <= p2::kP2JournalSlot0,
              "P2 checkpoint overlaps P3 journal");

namespace p2_app {
namespace {

constexpr uint32_t WorkerTraceMagic = 0x50325452u;
struct RetainedWorkerTrace {
    uint32_t magic;
    WorkerTrace data;
};
RTC_NOINIT_ATTR RetainedWorkerTrace retained_worker_trace;

void trace_stage(uint32_t stage) {
    retained_worker_trace.data.stage = stage;
    // uxTaskGetStackHighWaterMark scans the 24 KiB task stack byte-by-byte.
    // Sample at lifecycle boundaries and every 256th exchange rather than
    // three times per CAN trial.
    if (stage <= 2u || stage >= 6u ||
        (retained_worker_trace.data.exchanges & 255u) == 0u) {
        const uint32_t remaining = uxTaskGetStackHighWaterMark(nullptr);
        uint32_t &minimum = retained_worker_trace.data.stack_min_bytes;
        if (!minimum || remaining < minimum) minimum = remaining;
    }
}

p2::IdfFramBytes fram_bytes(I2C_NUM_0);
p2::P2FramJournal p2_store(fram_bytes);
uint8_t archive_record[p2::kP2JournalSlotBytes] = {};
uint64_t archived_generation = 0;
uint32_t archived_crc = 0;
struct ImportState {
    uint32_t part = 0, session = 0, fingerprint = 0, crc = 0;
    uint16_t size = 0, next = 0;
    char module[18] = {}, profile[17] = {};
    bool active = false;
    uint8_t record[p2::kP2JournalSlotBytes] = {};
};
ImportState import_state{};
std::atomic<bool> storage_ready{false};
std::atomic<bool> stop_requested{false};
std::atomic<bool> worker_running{false};
std::atomic<bool> fast_pacing{false};
std::atomic<bool> fast_diagnostic_passed_flag{false};
std::atomic<bool> fast_can_cohort_passed{false};
std::atomic<bool> turbo_can_cohort_passed{false};
std::atomic<bool> ultra_can_cohort_passed{false};
std::atomic<bool> fast_rank_cohort_passed{false};
std::atomic<bool> medium_rank_cohort_passed{false};
std::atomic<uint32_t> rank_spacing_us{p2_pacing::SafeSpacingUs};
std::atomic<uint32_t> rank_rmt_idle_ns{p2_pacing::SafeRmtIdleNs};
std::atomic<uint32_t> brute_spacing_us{p2_pacing::SafeSpacingUs};
std::atomic<uint32_t> brute_rmt_idle_ns{p2_pacing::SafeRmtIdleNs};
// -1 selects the best clean live calibration, 0 Safe, 1 Fast, 2 Turbo.
std::atomic<int8_t> manual_pacing_preference{-1};
// A fallback retires the faster tier for the remainder of this live run.
std::atomic<int8_t> healthy_rank_pacing_tier{0};
std::atomic<int8_t> auto_rank_pacing_tier{0};
std::atomic<int8_t> healthy_pacing_tier{0};
std::atomic<uint32_t> pacing_fallbacks{0};
std::atomic<uint32_t> safe_probe_rate{0};
std::atomic<uint32_t> rank_fast_probe_rate{0};
std::atomic<uint32_t> rank_medium_probe_rate{0};
std::atomic<uint32_t> rank_turbo_probe_rate{0};
std::atomic<uint32_t> fast_probe_rate{0};
std::atomic<uint32_t> turbo_probe_rate{0};
std::atomic<uint32_t> ultra_probe_rate{0};
std::atomic<uint8_t> current_phase{0};
portMUX_TYPE status_mux = portMUX_INITIALIZER_UNLOCKED;
portMUX_TYPE pacing_mux = portMUX_INITIALIZER_UNLOCKED;
Status live_status{};
char worker_module[18] = {};
uint32_t worker_part = 0;
uint32_t worker_session_id = 0;
bool worker_manual_cem_type = false;
p2::Shuffle worker_shuffle = p2::kP2HShuffle;
bool worker_manual_shuffle = false;
uint32_t worker_checkpoint_magic = p2::kP2HCheckpointMagic;
p2::PacingProfile worker_pacing_profile = p2::PacingProfile::Safe10ms;
p2::Config worker_config{};
p2::RankProfile worker_rank_profile = p2::RankProfile::Standard;
p2::ConnectionMode worker_connection_mode = p2::ConnectionMode::Bench;
bool worker_confirmed = false;
uint64_t worker_elapsed_base_us = 0;
bool worker_elapsed_known = false;

p2::ConnectionMode current_connection_mode() {
    return p2_bench::connection_mode() == p2_bench::ConnectionMode::Obd2 ?
            p2::ConnectionMode::Obd2 : p2::ConnectionMode::Bench;
}

const char *connection_mode_name(p2::ConnectionMode mode) {
    return mode == p2::ConnectionMode::Obd2 ? "obd2" :
           mode == p2::ConnectionMode::Bench ? "bench" : "unknown";
}

const char *rank_profile_name(p2::RankProfile profile) {
    return p2::rank_profile_robust(profile) ? "robust" : "standard";
}

p2::Config checkpoint_config(const p2::Checkpoint &checkpoint) {
    p2::RankProfile profile{};
    return p2::rank_profile_config(
            p2::rank_profile_from_id(checkpoint.profileId.data(), &profile) ?
            profile : p2::RankProfile::Standard);
}

uint64_t active_elapsed_us(uint64_t base, int64_t started_us,
                           int64_t now_us) {
    const uint64_t delta = now_us > started_us ?
            static_cast<uint64_t>(now_us - started_us) : 0;
    return UINT64_MAX - base < delta ? UINT64_MAX : base + delta;
}

uint32_t effective_spacing_us(uint8_t phase) {
    if (phase == p2_pacing::BrutePhase) return brute_spacing_us.load();
    if (phase < p2_pacing::BrutePhase) return rank_spacing_us.load();
    return p2_pacing::SafeSpacingUs;
}

uint32_t effective_rmt_idle_ns(uint8_t phase) {
    if (phase == p2_pacing::BrutePhase) return brute_rmt_idle_ns.load();
    if (phase < p2_pacing::BrutePhase) return rank_rmt_idle_ns.load();
    return p2_pacing::SafeRmtIdleNs;
}

void activate_rank_pace(uint32_t spacing_us, uint32_t rmt_idle_ns) {
    rank_spacing_us.store(spacing_us);
    rank_rmt_idle_ns.store(rmt_idle_ns);
}

void activate_brute_pace(uint32_t spacing_us, uint32_t rmt_idle_ns) {
    brute_spacing_us.store(spacing_us);
    brute_rmt_idle_ns.store(rmt_idle_ns);
    fast_pacing.store(spacing_us != p2_pacing::SafeSpacingUs);
}

void activate_requested_paces() {
    const int8_t requested = manual_pacing_preference.load();
    const int8_t healthy_rank = healthy_rank_pacing_tier.load();
    const int8_t auto_rank = std::min(auto_rank_pacing_tier.load(), healthy_rank);
    const int8_t selected_rank = requested < 0 ? auto_rank :
            (requested < healthy_rank ? requested : healthy_rank);
    const bool legacy_turbo =
            worker_pacing_profile == p2::PacingProfile::Turbo0us500usIdle &&
            requested != 0 && healthy_rank >= 2;
    if (legacy_turbo || selected_rank >= 2) {
        activate_rank_pace(p2_pacing::TurboSpacingUs,
                           p2_pacing::TurboRmtIdleNs);
    } else if (selected_rank == 1) {
        if (requested < 0 && medium_rank_cohort_passed.load()) {
            activate_rank_pace(p2_pacing::MediumRankSpacingUs,
                               p2_pacing::MediumRmtIdleNs);
        } else {
            activate_rank_pace(p2_pacing::FastRankSpacingUs,
                               p2_pacing::FastRmtIdleNs);
        }
    } else {
        activate_rank_pace(p2_pacing::SafeSpacingUs,
                           p2_pacing::SafeRmtIdleNs);
    }

    const int8_t healthy_brute = healthy_pacing_tier.load();
    const int8_t selected_brute = requested < 0 ? healthy_brute :
            (requested < healthy_brute ? requested : healthy_brute);
    if (selected_brute >= 2) {
        const uint32_t turbo_spacing = ultra_can_cohort_passed.load() ?
                p2_pacing::UltraCanOnlySpacingUs :
                p2_pacing::TurboCanOnlySpacingUs;
        activate_brute_pace(turbo_spacing, p2_pacing::SafeRmtIdleNs);
    } else if (selected_brute == 1) {
        activate_brute_pace(p2_pacing::FastCanOnlySpacingUs,
                            p2_pacing::SafeRmtIdleNs);
    } else {
        activate_brute_pace(p2_pacing::SafeSpacingUs,
                            p2_pacing::SafeRmtIdleNs);
    }
}

void downgrade_rank_pace() {
    portENTER_CRITICAL(&pacing_mux);
    if (rank_rmt_idle_ns.load() == p2_pacing::TurboRmtIdleNs &&
        medium_rank_cohort_passed.load()) {
        healthy_rank_pacing_tier.store(1);
        auto_rank_pacing_tier.store(std::min<int8_t>(auto_rank_pacing_tier.load(), 1));
        activate_rank_pace(p2_pacing::MediumRankSpacingUs,
                           p2_pacing::MediumRmtIdleNs);
    } else if ((rank_rmt_idle_ns.load() == p2_pacing::TurboRmtIdleNs ||
                rank_rmt_idle_ns.load() == p2_pacing::MediumRmtIdleNs) &&
               fast_rank_cohort_passed.load()) {
        medium_rank_cohort_passed.store(false);
        healthy_rank_pacing_tier.store(1);
        auto_rank_pacing_tier.store(std::min<int8_t>(auto_rank_pacing_tier.load(), 1));
        activate_rank_pace(p2_pacing::FastRankSpacingUs,
                           p2_pacing::FastRmtIdleNs);
    } else {
        medium_rank_cohort_passed.store(false);
        healthy_rank_pacing_tier.store(0);
        auto_rank_pacing_tier.store(0);
        activate_rank_pace(p2_pacing::SafeSpacingUs,
                           p2_pacing::SafeRmtIdleNs);
    }
    pacing_fallbacks.fetch_add(1);
    portEXIT_CRITICAL(&pacing_mux);
}

void downgrade_brute_pace() {
    portENTER_CRITICAL(&pacing_mux);
    if (brute_spacing_us.load() == p2_pacing::UltraCanOnlySpacingUs &&
        turbo_can_cohort_passed.load()) {
        ultra_can_cohort_passed.store(false);
        healthy_pacing_tier.store(2);
        activate_brute_pace(p2_pacing::TurboCanOnlySpacingUs,
                            p2_pacing::SafeRmtIdleNs);
    } else if ((brute_spacing_us.load() == p2_pacing::UltraCanOnlySpacingUs ||
                brute_spacing_us.load() == p2_pacing::TurboCanOnlySpacingUs) &&
               fast_can_cohort_passed.load()) {
        ultra_can_cohort_passed.store(false);
        turbo_can_cohort_passed.store(false);
        healthy_pacing_tier.store(1);
        activate_brute_pace(p2_pacing::FastCanOnlySpacingUs,
                            p2_pacing::SafeRmtIdleNs);
    } else {
        ultra_can_cohort_passed.store(false);
        turbo_can_cohort_passed.store(false);
        healthy_pacing_tier.store(0);
        activate_brute_pace(p2_pacing::SafeSpacingUs,
                            p2_pacing::SafeRmtIdleNs);
        fast_diagnostic_passed_flag.store(false);
    }
    pacing_fallbacks.fetch_add(1);
    portEXIT_CRITICAL(&pacing_mux);
}

bool valid_module(const char *module) {
    if (!module) return false;
    const size_t length = strlen(module);
    if (cem_fingerprint::token_namespace(module))
        return cem_fingerprint::token_valid(module);
    if (length != 17) return false;
    for (size_t i = 0; i < length; ++i) {
        const char c = module[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) return false;
    }
    return true;
}

bool valid_profile(const char *profile) {
    if (!profile || !profile[0] || strlen(profile) >= 17) return false;
    for (const char *p = profile; *p; ++p)
        if (!((*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '-' || *p == '_'))
            return false;
    return true;
}

uint32_t record_crc(const uint8_t *record) {
    return uint32_t(record[16]) | uint32_t(record[17]) << 8 |
           uint32_t(record[18]) << 16 | uint32_t(record[19]) << 24;
}

void write_base36(uint32_t value, char *out, unsigned width) {
    constexpr char digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    for (unsigned at = width; at > 0; --at) {
        out[at - 1u] = digits[value % 36u];
        value /= 36u;
    }
}

void generated_module(uint32_t part, uint32_t session, char out[18]) {
    memcpy(out, "P2-", 3);
    write_base36(part, out + 3, 7);
    out[10] = '-';
    write_base36(session, out + 11, 6);
    out[17] = 0;
}

void copy_module(const p2::ModuleIdentity &source, char target[18]) {
    for (int i = 0; i < 17; ++i) target[i] = static_cast<char>(source[i]);
    target[17] = 0;
    if (!valid_module(target)) target[0] = 0;
}

p2::ModuleIdentity identity_from(const char *module) {
    p2::ModuleIdentity identity{};
    if (module) {
        const size_t length = std::min(strlen(module), identity.size());
        memcpy(identity.data(), module, length);
    }
    return identity;
}

const char *result_name(p2::ResultStatus result) {
    switch (result) {
        case p2::ResultStatus::Verified: return "verified";
        case p2::ResultStatus::Exhausted: return "exhausted";
        case p2::ResultStatus::VerificationFailed: return "verification_failed";
        case p2::ResultStatus::Stopped: return "stopped";
        case p2::ResultStatus::TransportError: return "transport_error";
        case p2::ResultStatus::CheckpointError: return "checkpoint_error";
        case p2::ResultStatus::ResumeConfirmationRequired: return "resume_confirmation_required";
        case p2::ResultStatus::InvalidConfig: return "invalid_config";
    }
    return "unknown";
}

uint64_t brute_total(uint8_t position) {
    uint64_t total = 1;
    for (uint8_t i = position; i < p2::kPinLength; ++i) total *= 100;
    return total;
}

bool selected_brute_plan(const p2::Checkpoint &checkpoint) {
    return checkpoint.stage == p2::CheckpointStage::BruteForce ||
            ((checkpoint.stage == p2::CheckpointStage::Verify ||
              checkpoint.stage == p2::CheckpointStage::Complete) &&
             checkpoint.verifyOrigin == p2::CheckpointStage::BruteForce);
}

const char *fallback_reason(bool third_byte_fallback) {
    return third_byte_fallback ? "third_byte_topk_then_exhaustive" : "";
}

uint64_t checkpoint_brute_total(const p2::Checkpoint &checkpoint) {
    if (!selected_brute_plan(checkpoint) ||
        (checkpoint.rankDepth != 2 && checkpoint.rankDepth != 3) ||
        checkpoint.rankBeamCount == 0 || checkpoint.rankBeamCount > 3)
        return 0;
    return brute_total(checkpoint.rankDepth) * checkpoint.rankBeamCount;
}

void set_error(const char *error) {
    portENTER_CRITICAL(&status_mux);
    snprintf(live_status.error, sizeof(live_status.error), "%s", error);
    portEXIT_CRITICAL(&status_mux);
}

void set_error_if_empty(const char *error) {
    portENTER_CRITICAL(&status_mux);
    if (!live_status.error[0])
        snprintf(live_status.error, sizeof(live_status.error), "%s", error);
    portEXIT_CRITICAL(&status_mux);
}

const char *trial_error_name(p2_bench::TrialError error) {
    switch (error) {
        case p2_bench::TrialError::None: return "none";
        case p2_bench::TrialError::InvalidRequest: return "invalid_request";
        case p2_bench::TrialError::IdentityRequired: return "identity_required";
        case p2_bench::TrialError::CanUnavailable: return "can_unavailable";
        case p2_bench::TrialError::ReplyTimeout: return "reply_timeout";
        case p2_bench::TrialError::CaptureUnavailable: return "capture_unavailable";
        case p2_bench::TrialError::BusChatter: return "bus_chatter";
    }
    return "unknown";
}

const char *capture_fault_name(p2_bench::CaptureFault fault) {
    using p2_bench::CaptureFault;
    switch (fault) {
        case CaptureFault::None: return "none";
        case CaptureFault::Init: return "init";
        case CaptureFault::Start: return "start";
        case CaptureFault::Timeout: return "timeout";
        case CaptureFault::Incomplete: return "incomplete";
        case CaptureFault::InvalidGap: return "invalid_gap";
        case CaptureFault::Reset: return "reset";
        case CaptureFault::AcceptanceAmbiguous: return "acceptance_ambiguous";
    }
    return "unknown";
}

void record_trial_fault(const p2_bench::TrialExchange &trial,
                        const char *reason) {
    // Capture the bus state while TWAI is still installed. Search stops at
    // its first failed exchange, so this is one diagnostic record per run.
    twai_status_info_t bus{};
    const bool bus_ok = twai_get_status_info(&bus) == ESP_OK;
    portENTER_CRITICAL(&status_mux);
    if (!live_status.fault.recorded) {
        Fault &fault = live_status.fault;
        fault.recorded = true;
        fault.twai_ok = bus_ok;
        fault.tx_ok = trial.tx_ok;
        fault.paired = trial.paired_reply;
        fault.captured = trial.capture_complete;
        fault.rmt_done = trial.rmt_done;
        fault.gap_valid = trial.gap_valid;
        fault.capture_retries = trial.capture_retries;
        fault.reply_status = trial.reply_status;
        fault.first_reply_status = trial.first_reply_status;
        fault.symbols = trial.symbols;
        if (bus_ok) {
            fault.twai_state = static_cast<uint32_t>(bus.state);
            fault.bus_errors = bus.bus_error_count;
            fault.tx_errors = bus.tx_error_counter;
            fault.rx_errors = bus.rx_error_counter;
            fault.rx_missed = bus.rx_missed_count;
            fault.arb_lost = bus.arb_lost_count;
        }
        snprintf(fault.trial_error, sizeof(fault.trial_error), "%s",
                 trial_error_name(trial.error));
        snprintf(fault.capture_fault, sizeof(fault.capture_fault), "%s",
                 capture_fault_name(trial.capture_fault));
        snprintf(fault.first_capture_fault, sizeof(fault.first_capture_fault), "%s",
                 capture_fault_name(trial.first_capture_fault));
        snprintf(live_status.error, sizeof(live_status.error), "%s", reason);
    }
    portEXIT_CRITICAL(&status_mux);
}

void update_from_checkpoint(const p2::Checkpoint &checkpoint) {
    bool pin_bcd = true;
    for (uint8_t byte : checkpoint.pin)
        if (!p2::isBcd(byte)) pin_bcd = false;
    portENTER_CRITICAL(&status_mux);
    live_status.checkpoint = true;
    live_status.part = checkpoint.livePart;
    live_status.session_id = checkpoint.sessionId;
    live_status.profile_fingerprint = checkpoint.configFingerprint;
    snprintf(live_status.profile_id, sizeof(live_status.profile_id),
             "%s", checkpoint.profileId.data());
    p2::RankProfile rank_profile{};
    snprintf(live_status.rank_profile, sizeof(live_status.rank_profile), "%s",
             p2::rank_profile_from_id(checkpoint.profileId.data(),
                                      &rank_profile) ?
             rank_profile_name(rank_profile) : "unknown");
    snprintf(live_status.checkpoint_conn_mode,
             sizeof(live_status.checkpoint_conn_mode), "%s",
             connection_mode_name(checkpoint.connectionMode));
    live_status.release_verified = checkpoint.releaseVerified;
    memcpy(live_status.shuffle, checkpoint.shuffle.data(),
           checkpoint.shuffle.size());
    live_status.manual_shuffle = checkpoint.manualShuffle;
    memcpy(live_status.checkpoint_shuffle, checkpoint.shuffle.data(),
           checkpoint.shuffle.size());
    live_status.checkpoint_manual_shuffle = checkpoint.manualShuffle;
    live_status.has_pin = checkpoint.stage == p2::CheckpointStage::Complete &&
            checkpoint.terminalStatus == p2::ResultStatus::Verified &&
            (checkpoint.releaseVerified || checkpoint.sessionId == 0) &&
            pin_bcd; // Historical verified records predate the release flag.
    live_status.phase = static_cast<uint8_t>(checkpoint.stage);
    live_status.position = checkpoint.position;
    live_status.round = checkpoint.round;
    const bool selected_sweep = checkpoint_brute_total(checkpoint) != 0;
    live_status.rank_depth = selected_sweep ? checkpoint.rankDepth : 0;
    live_status.beam_count = selected_sweep ? checkpoint.rankBeamCount : 0;
    snprintf(live_status.fallback_reason,
             sizeof(live_status.fallback_reason), "%s",
             fallback_reason(selected_sweep && checkpoint.rankThirdWeak));
    live_status.attempts = checkpoint.attempts;
    live_status.saved_attempts = checkpoint.attempts;
    live_status.brute_index = checkpoint.bruteIndex;
    live_status.brute_total = checkpoint_brute_total(checkpoint);
    live_status.rank_remaining_samples =
            p2::remainingRankTrials(checkpoint_config(checkpoint), checkpoint);
    live_status.rank_total_samples = live_status.rank_remaining_samples;
    live_status.total_elapsed_sec = checkpoint.activeElapsedUs / 1000000u;
    live_status.elapsed_known = checkpoint.elapsedKnown;
    live_status.turbo_profile =
            checkpoint.magic == p2::kP2HTurboCheckpointMagic ||
            checkpoint.magic == p2::kP2LTurboCheckpointMagic;
    copy_module(checkpoint.moduleIdentity, live_status.module);
    const char *saved_type = !checkpoint.manualCemType ? "CEM-P2" :
            checkpoint.magic == p2::kP2LCheckpointMagic ||
            checkpoint.magic == p2::kP2LTurboCheckpointMagic ?
            "CEM-L" : checkpoint.magic == p2::kP2HCheckpointMagic ||
            checkpoint.magic == p2::kP2HTurboCheckpointMagic ||
            checkpoint.magic == p2::kLegacyCheckpointMagic ? "CEM-H" : "";
    snprintf(live_status.cem_type, sizeof(live_status.cem_type), "%s", saved_type);
    snprintf(live_status.cem_type_source,
             sizeof(live_status.cem_type_source), "%s",
             checkpoint.manualCemType ? "manual" : "auto");
    if (checkpoint.stage == p2::CheckpointStage::Complete)
        snprintf(live_status.result, sizeof(live_status.result), "%s",
                  checkpoint_release_unconfirmed(checkpoint) ?
                  "release_unconfirmed" :
                  result_name(checkpoint.terminalStatus));
    portEXIT_CRITICAL(&status_mux);
}

bool same_search_checkpoint(const p2::Checkpoint &a,
                            const p2::Checkpoint &b) {
    return a.magic == b.magic &&
           a.configFingerprint == b.configFingerprint &&
           a.moduleIdentity == b.moduleIdentity &&
           a.livePart == b.livePart &&
           a.sessionId == b.sessionId &&
           a.profileId == b.profileId &&
           a.releaseVerified == b.releaseVerified &&
           a.manualCemType == b.manualCemType &&
           a.shuffle == b.shuffle &&
           a.manualShuffle == b.manualShuffle &&
           a.connectionMode == b.connectionMode &&
           a.stage == b.stage && a.position == b.position &&
           a.round == b.round && a.nextCandidate == b.nextCandidate &&
           a.attempts == b.attempts && a.bruteIndex == b.bruteIndex &&
           a.activeElapsedUs == b.activeElapsedUs &&
           a.elapsedKnown == b.elapsedKnown &&
           a.profileAverageUs == b.profileAverageUs &&
           a.histogramMinUs == b.histogramMinUs &&
           a.histogramMaxUs == b.histogramMaxUs && a.pin == b.pin &&
           a.terminalStatus == b.terminalStatus &&
           a.rankPass == b.rankPass &&
           a.rankParent == b.rankParent &&
           a.rankBeamCount == b.rankBeamCount &&
           a.nextBeamCount == b.nextBeamCount &&
           a.rankDepth == b.rankDepth &&
           a.verifyAcceptCount == b.verifyAcceptCount &&
           a.verifyOrigin == b.verifyOrigin &&
           a.rankThirdWeak == b.rankThirdWeak &&
           a.firstPassScores == b.firstPassScores &&
           a.rankBeam == b.rankBeam &&
           a.nextBeam == b.nextBeam &&
           a.rankBeamScores == b.rankBeamScores &&
           a.nextBeamScores == b.nextBeamScores &&
           a.candidateOrder == b.candidateOrder &&
           a.weightedGapScores == b.weightedGapScores;
}

// Keep a failed I2C read distinct from a CRC-invalid or empty checkpoint.
// The former can recover after power settles and must not disarm auto-resume.
p2::LoadStatus refresh_checkpoint_status() {
    if (!storage_ready.load()) return p2::LoadStatus::Unavailable;
    p2::Checkpoint checkpoint;
    const p2::LoadStatus loaded = p2_store.load(checkpoint);
    if (loaded == p2::LoadStatus::Unavailable) {
        portENTER_CRITICAL(&status_mux);
        snprintf(live_status.error, sizeof(live_status.error), "p2_fram_read_failed");
        portEXIT_CRITICAL(&status_mux);
        return loaded;
    }
    if (loaded == p2::LoadStatus::Loaded) {
        update_from_checkpoint(checkpoint);
        portENTER_CRITICAL(&status_mux);
        if (strcmp(live_status.error, "p2_fram_read_failed") == 0)
            live_status.error[0] = 0;
        portEXIT_CRITICAL(&status_mux);
        return loaded;
    }
    portENTER_CRITICAL(&status_mux);
    live_status.checkpoint = false;
    live_status.has_pin = false;
    live_status.attempts = 0;
    live_status.saved_attempts = 0;
    live_status.brute_index = 0;
    live_status.brute_total = 0;
    live_status.rank_remaining_samples = 0;
    live_status.rank_total_samples = 0;
    live_status.rate_per_sec = 0;
    live_status.rank_rate_per_sec = 0;
    live_status.brute_rate_per_sec = 0;
    live_status.total_elapsed_sec = 0;
    live_status.elapsed_known = false;
    live_status.turbo_profile = false;
    live_status.phase = 0;
    live_status.position = 0;
    live_status.round = 0;
    live_status.rank_depth = 0;
    live_status.beam_count = 0;
    live_status.fallback_reason[0] = 0;
    live_status.module[0] = 0;
    live_status.part = 0;
    live_status.session_id = 0;
    live_status.profile_fingerprint = 0;
    live_status.profile_id[0] = 0;
    snprintf(live_status.rank_profile, sizeof(live_status.rank_profile),
             "standard");
    live_status.checkpoint_conn_mode[0] = 0;
    live_status.release_verified = false;
    live_status.release_fault = false;
    live_status.exit_tx_fault = false;
    live_status.transport_release_checked = false;
    live_status.transport_released = false;
    live_status.cem_type[0] = 0;
    live_status.cem_type_source[0] = 0;
    memcpy(live_status.shuffle, p2::kP2HShuffle.data(),
           p2::kP2HShuffle.size());
    live_status.manual_shuffle = false;
    memcpy(live_status.checkpoint_shuffle, p2::kP2HShuffle.data(),
           p2::kP2HShuffle.size());
    live_status.checkpoint_manual_shuffle = false;
    live_status.result[0] = 0;
    snprintf(live_status.error, sizeof(live_status.error), "%s",
             loaded == p2::LoadStatus::Corrupt ? "p2_checkpoint_corrupt" : "");
    portEXIT_CRITICAL(&status_mux);
    return loaded;
}

class BenchPort final : public p2::TimingCanPort {
public:
    p2::Exchange exchange(const p2::CanFrame &request,
                          uint32_t timing_window_us,
                          uint32_t timeout_ms) override {
        trace_stage(4);
        ++retained_worker_trace.data.exchanges;
        p2::Exchange out;
        if (timing_window_us != p2::kTimingWindowUs ||
            request.id != p2::kUnlockRequestId || !request.extended ||
            request.data[0] != p2::kCemHighSpeedId ||
            request.data[1] != 0xBE) {
            p2_bench::TrialExchange invalid{};
            record_trial_fault(invalid, "p2_invalid_unlock_request");
            return out;
        }
        p2::Frame frame{};
        frame.id = request.id;
        frame.extended = true;
        frame.length = 8;
        memcpy(frame.data, request.data.data(), 8);
        const uint8_t phase = current_phase.load();
        const uint32_t spacing_us = effective_spacing_us(phase);
        const uint32_t rmt_idle_ns = effective_rmt_idle_ns(phase);
        const bool capture_timing = phase ==
                static_cast<uint8_t>(p2::Phase::Profile) ||
                phase == static_cast<uint8_t>(p2::Phase::Rank);
        const bool fast_brute = phase == p2_pacing::BrutePhase &&
                spacing_us != p2_pacing::SafeSpacingUs;
        const bool fast_rank = capture_timing &&
                (spacing_us != p2_pacing::SafeSpacingUs ||
                 rmt_idle_ns != p2_pacing::SafeRmtIdleNs);
        const bool monitor_fast_bus = fast_brute || fast_rank;
        twai_status_info_t before_bus{}, after_bus{};
        const bool before_bus_ok = !monitor_fast_bus ||
                twai_get_status_info(&before_bus) == ESP_OK;
        p2_bench::TrialExchange trial =
                p2_bench::exchange_trial(frame, timeout_ms, false, true,
                                         rmt_idle_ns, capture_timing, true);
        trace_stage(5);
        // A rejected paired reply cannot have accepted the PIN. A stray frame
        // on either bench or OBD2 invalidates its timing sample; repeat
        // this same candidate at most twice. Never repeat an ambiguous or
        // positive reply.
        for (unsigned retry = 0;
             retry < 2 && trial.error == p2_bench::TrialError::BusChatter &&
             p2_bench::is_canonical_p2_reject(trial); ++retry) {
            vTaskDelay(pdMS_TO_TICKS(10));
            trial = p2_bench::exchange_trial(frame, timeout_ms, false, true,
                    effective_rmt_idle_ns(phase), capture_timing, true);
        }
        const bool after_bus_ok = !monitor_fast_bus ||
                twai_get_status_info(&after_bus) == ESP_OK;
        const bool bus_degraded = monitor_fast_bus &&
                (!before_bus_ok || !after_bus_ok ||
                 after_bus.bus_error_count != before_bus.bus_error_count ||
                 after_bus.tx_failed_count != before_bus.tx_failed_count ||
                 after_bus.rx_missed_count != before_bus.rx_missed_count ||
                 after_bus.rx_overrun_count != before_bus.rx_overrun_count);
        const bool trial_valid = trial.error == p2_bench::TrialError::None &&
                trial.tx_ok && trial.paired_reply &&
                (!capture_timing ||
                 (trial.capture_complete && trial.gap_valid && trial.gap_ns));
        if ((++retry_window_trials_ & 1023u) == 0u) retry_window_count_ = 0;
        if (trial.capture_retries) ++retry_window_count_;
        const bool excessive_retries =
                trial.capture_retries && retry_window_count_ >= 4u;
        if (fast_rank && (bus_degraded || excessive_retries ||
                          !trial_valid)) {
            retry_window_count_ = 0;
            downgrade_rank_pace();
            if (!trial_valid && trial.tx_ok && trial.paired_reply &&
                p2_bench::is_canonical_p2_reject(trial) &&
                trial.error != p2_bench::TrialError::BusChatter) {
                const uint32_t slower_spacing = rank_spacing_us.load();
                const uint32_t slower_idle = rank_rmt_idle_ns.load();
                if (slower_spacing) esp_rom_delay_us(slower_spacing);
                (void)p2_bench::reset_capture();
                trial = p2_bench::exchange_trial(frame, timeout_ms, false,
                        true, slower_idle, true, true);
            }
        } else if (fast_brute && (bus_degraded || !trial_valid)) {
            // Retire the faster pace for this run on the first transport
            // fault. The checkpoint remains on this candidate if its reply
            // cannot be classified safely.
            downgrade_brute_pace();
            if (!trial_valid && trial.tx_ok && trial.paired_reply &&
                p2_bench::is_canonical_p2_reject(trial) &&
                trial.error != p2_bench::TrialError::BusChatter) {
                // This reply explicitly rejected the PIN, so repeating the
                // candidate at the slower proven pace cannot replay an
                // accepted key.
                const uint32_t slower_spacing = brute_spacing_us.load();
                if (slower_spacing) esp_rom_delay_us(slower_spacing);
                trial = p2_bench::exchange_trial(frame, timeout_ms, false,
                        false, p2_pacing::SafeRmtIdleNs, false, true);
            }
        }
        if (p2_bench::unexpected_unlock_status(trial)) {
            // Keep the entire unexpected CAN reply in the serial diagnostic
            // log, and its status in p2status.fault. Search must halt before
            // treating this response as a wrong PIN or saving a new offset.
            printf("# P2 AUTH CAN kind=unexpected_status id=0x%08lx ext=%u "
                   "dlc=%u status=0x%02x data="
                   "%02x %02x %02x %02x %02x %02x %02x %02x\n",
                   static_cast<unsigned long>(trial.reply.id),
                   trial.reply.extended ? 1u : 0u,
                   static_cast<unsigned>(trial.reply.length),
                   static_cast<unsigned>(trial.reply_status),
                   static_cast<unsigned>(trial.reply.data[0]),
                   static_cast<unsigned>(trial.reply.data[1]),
                   static_cast<unsigned>(trial.reply.data[2]),
                   static_cast<unsigned>(trial.reply.data[3]),
                   static_cast<unsigned>(trial.reply.data[4]),
                   static_cast<unsigned>(trial.reply.data[5]),
                   static_cast<unsigned>(trial.reply.data[6]),
                   static_cast<unsigned>(trial.reply.data[7]));
            record_trial_fault(trial, "p2_unexpected_unlock_status");
            return out;
        }
        if (trial.tx_ok && trial.paired_reply && trial.reply_status == 0) {
            // A positive 50 B9 reply is a CAN fact, not an RMT measurement.
            // Preserve it for the search engine's fresh-session verification
            // even if a stray frame or capture fault also occurred.
            out.status = p2::ExchangeStatus::Ok;
            out.timingCaptured = false;
            out.reply.id = trial.reply.id;
            out.reply.extended = trial.reply.extended;
            memcpy(out.reply.data.data(), trial.reply.data, 8);
            return out;
        }
        const char *failure = nullptr;
        switch (trial.error) {
            case p2_bench::TrialError::None: break;
            case p2_bench::TrialError::InvalidRequest:
                failure = "p2_invalid_unlock_request"; break;
            case p2_bench::TrialError::IdentityRequired:
                failure = "p2_identity_lost"; break;
            case p2_bench::TrialError::CanUnavailable:
                failure = "p2_can_unavailable"; break;
            case p2_bench::TrialError::ReplyTimeout:
                failure = "p2_reply_timeout"; break;
            case p2_bench::TrialError::CaptureUnavailable:
                failure = "p2_capture_unavailable"; break;
            case p2_bench::TrialError::BusChatter:
                failure = "obd2_bus_woke_close_doors_and_resume"; break;
        }
        if (failure) record_trial_fault(trial, failure);
        if (!trial.tx_ok || !trial.paired_reply) {
            if (!failure) record_trial_fault(
                    trial, !trial.tx_ok ? "p2_tx_unconfirmed" : "p2_unpaired_reply");
            out.status = p2::ExchangeStatus::CanUnavailable;
            return out;
        }
        if (capture_timing &&
            (!trial.capture_complete || !trial.gap_valid || !trial.gap_ns)) {
            if (!failure) record_trial_fault(trial,
                    !trial.capture_complete ? "p2_capture_incomplete" :
                    !trial.gap_valid ? "p2_gap_invalid" : "p2_gap_zero");
            out.status = p2::ExchangeStatus::TimingUnavailable;
            return out;
        }
        if (failure) {
            out.status = p2::ExchangeStatus::CanUnavailable;
            return out;
        }
        out.status = p2::ExchangeStatus::Ok;
        out.timingCaptured = capture_timing;
        out.maxGapUs = trial.gap_us;
        out.gapNs = trial.gap_ns;
        out.reply.id = trial.reply.id;
        out.reply.extended = trial.reply.extended;
        memcpy(out.reply.data.data(), trial.reply.data, 8);
        // A fallback takes effect before spacing the next exchange.
        const uint32_t next_spacing_us = effective_spacing_us(phase);
        if (next_spacing_us >= p2_pacing::LegacySafeSpacingUs) {
            vTaskDelay(pdMS_TO_TICKS(next_spacing_us / 1000));
        } else {
            // Add 0..31 us random micro-dither during timed captures so fixed
            // spacing can never phase-lock to a CEM background timer harmonic.
            const uint32_t dither_us = capture_timing ? (esp_random() & 31u) : 0u;
            if (next_spacing_us + dither_us)
                esp_rom_delay_us(next_spacing_us + dither_us);
            const uint32_t yield_mask = capture_timing ? 255u : 511u;
            if ((++fast_exchange_count_ & yield_mask) == 0u) vTaskDelay(1);
        }
        return out;
    }
private:
    uint32_t fast_exchange_count_ = 0;
    uint32_t retry_window_trials_ = 0;
    uint32_t retry_window_count_ = 0;
};

class HardwareRandom final : public p2::RandomSource {
public:
    uint32_t next(uint32_t low, uint32_t high) override {
        if (high <= low) return low;
        return low + esp_random() % (high - low);
    }
};

class ReportingStore final : public p2::CheckpointStore {
public:
    ReportingStore(uint64_t base_us, bool known, int64_t started_us)
        : base_us_(base_us), known_(known), started_us_(started_us) {}
    p2::LoadStatus load(p2::Checkpoint &state) override {
        return p2_store.load(state);
    }
    bool save(const p2::Checkpoint &state) override {
        p2::Checkpoint saved = state;
        saved.activeElapsedUs = active_elapsed_us(base_us_, started_us_,
                                                   esp_timer_get_time());
        saved.elapsedKnown = known_;
        if (!p2_store.save(saved)) return false;
        portENTER_CRITICAL(&status_mux);
        live_status.checkpoint = true;
        live_status.saved_attempts = saved.attempts;
        live_status.total_elapsed_sec = saved.activeElapsedUs / 1000000u;
        live_status.elapsed_known = known_;
        portEXIT_CRITICAL(&status_mux);
        return true;
    }
    bool save_final_elapsed(int64_t ended_us) {
        p2::Checkpoint saved;
        if (p2_store.load(saved) != p2::LoadStatus::Loaded) return false;
        p2::ModuleBinding expected{};
        expected.identity = identity_from(worker_module);
        expected.livePart = worker_part;
        expected.sessionId = worker_session_id;
        snprintf(expected.profileId.data(), expected.profileId.size(),
                 "%s", p2::rank_profile_id(worker_rank_profile));
        expected.manualCemType = worker_manual_cem_type;
        expected.manualShuffle = worker_manual_shuffle;
        expected.connectionMode = worker_connection_mode;
        const uint32_t fingerprint = p2::checkpoint_fingerprint(
                worker_config, worker_shuffle, worker_pacing_profile,
                worker_connection_mode);
        if (!checkpoint_matches_elapsed_binding(saved, expected,
                worker_checkpoint_magic, fingerprint, worker_shuffle))
            return false;
        saved.activeElapsedUs = active_elapsed_us(base_us_, started_us_,
                                                   ended_us);
        saved.elapsedKnown = known_;
        return p2_store.save(saved);
    }
 private:
    uint64_t base_us_;
    bool known_;
    int64_t started_us_;
};

class ProgressObserver final : public p2::Observer {
public:
    ProgressObserver(uint64_t base_us, bool known, int64_t started_us)
        : base_us_(base_us), known_(known), session_started_us_(started_us) {}
    bool beforeAttempt(const p2::Progress &progress) override {
        trace_stage(3);
        if (stop_requested.load()) return false;
        const uint8_t phase = static_cast<uint8_t>(progress.phase);
        const bool phase_changed = current_phase.exchange(phase) != phase;
        if (phase != observed_phase_) {
            rolling_rate_.reset();
            observed_phase_ = phase;
        }
        if (phase_changed) {
            // Status pacing must switch at the same phase boundary as the
            // actual CAN spacing, including before verification re-identifies.
            portENTER_CRITICAL(&status_mux);
            live_status.phase = phase;
            portEXIT_CRITICAL(&status_mux);
        }
        const int64_t now_us = esp_timer_get_time();
        if (!started_us_) {
            started_us_ = now_us;
        }
        if (progress.phase == p2::Phase::Verify) {
            // The accepted candidate is checked after leaving and re-entering
            // programming mode, with a fresh exact part-number reply.
            const p2_bench::StopResult stopped =
                    p2_bench::stop_checked(false);
            const p2_bench::Status released = p2_bench::snapshot();
            if (!stopped.exit_attempted || stopped.exit_tx_fault() ||
                stopped.release_fault() || released.can_ready ||
                released.rmt_ready || released.programming_mode) {
                set_error("verify_can_release_failed");
                return false;
            }
            const p2_bench::IdentifyResult identity = p2_bench::identify(false);
            if (identity.code != p2_bench::IdentifyCode::Ok ||
                identity.part == 0 ||
                (worker_part != 0 && identity.part != worker_part) ||
                (cem_fingerprint::token_namespace(worker_module) &&
                 (!identity.identity_repeat_confirmed ||
                  strcmp(identity.identity_fingerprint,
                         worker_module) != 0))) {
                set_error("verify_identity_failed");
                return false;
            }
        }
        if ((progress.attempts & 31u) == 0 || phase_changed ||
            progress.phase == p2::Phase::Verify) {
            const uint32_t rolling_rate =
                    rolling_rate_.observe(now_us, progress.attempts);
            portENTER_CRITICAL(&status_mux);
            live_status.phase = static_cast<uint8_t>(progress.phase);
            live_status.position = progress.position;
            live_status.round = progress.round;
            live_status.rank_depth = progress.rankDepth;
            live_status.beam_count = progress.beamCount;
            snprintf(live_status.fallback_reason,
                     sizeof(live_status.fallback_reason), "%s",
                     fallback_reason(progress.thirdByteFallback));
            live_status.locked_mask = progress.lockedMask;
            live_status.active_mask = progress.activeMask;
            live_status.rank_conf_pct = progress.rankConfPct;
            memcpy(live_status.display_pin, progress.displayPin.data(),
                   sizeof(live_status.display_pin));
            live_status.attempts = progress.attempts;
            live_status.brute_index = progress.bruteIndex;
            live_status.brute_total = progress.bruteTotal;
            live_status.rank_remaining_samples = progress.rankRemainingSamples;
            live_status.rank_total_samples = progress.rankTotalSamples;
            const uint64_t elapsed_us = static_cast<uint64_t>(now_us - started_us_);
            live_status.elapsed_sec = static_cast<uint32_t>(elapsed_us / 1000000u);
            live_status.total_elapsed_sec =
                    active_elapsed_us(base_us_, session_started_us_, now_us) /
                    1000000u;
            live_status.elapsed_known = known_;
            live_status.rate_per_sec = rolling_rate;
            if (progress.phase == p2::Phase::Rank)
                live_status.rank_rate_per_sec = rolling_rate;
            else if (progress.phase == p2::Phase::BruteForce)
                live_status.brute_rate_per_sec = rolling_rate;
            portEXIT_CRITICAL(&status_mux);
        }
        return !stop_requested.load();
    }
private:
    uint64_t base_us_;
    bool known_;
    int64_t session_started_us_;
    int64_t started_us_ = 0;
    uint8_t observed_phase_ = 0xff;
    RollingRate3s rolling_rate_{};
};

void worker(void *) {
    retained_worker_trace.data.exchanges = 0;
    retained_worker_trace.data.stack_min_bytes = 0;
    trace_stage(1);
    BenchPort port;
    HardwareRandom random;
    const int64_t session_started_us = esp_timer_get_time();
    ProgressObserver observer(worker_elapsed_base_us, worker_elapsed_known,
                              session_started_us);
    ReportingStore reporting_store(worker_elapsed_base_us, worker_elapsed_known,
                                   session_started_us);
    p2::ModuleBinding binding;
    binding.identity = identity_from(worker_module);
    binding.livePart = worker_part;
    binding.sessionId = worker_session_id;
    snprintf(binding.profileId.data(), binding.profileId.size(), "%s",
             p2::rank_profile_id(worker_rank_profile));
    binding.manualCemType = worker_manual_cem_type;
    binding.manualShuffle = worker_manual_shuffle;
    binding.connectionMode = worker_connection_mode;
    binding.deviceUnique = false;
    binding.resumeConfirmed = worker_confirmed;
    const p2::Shuffle &active_shuffle = worker_shuffle;
    p2::Search search(port, random, observer, worker_config,
                      active_shuffle, binding, worker_checkpoint_magic,
                      worker_pacing_profile);
    trace_stage(2);
    const p2::Result result = search.run(reporting_store);
    trace_stage(6);
    const bool journalled_run = result.status == p2::ResultStatus::Stopped ||
            result.status == p2::ResultStatus::TransportError ||
            result.status == p2::ResultStatus::Verified ||
            result.status == p2::ResultStatus::Exhausted ||
            result.status == p2::ResultStatus::VerificationFailed;
    if (journalled_run &&
        !reporting_store.save_final_elapsed(esp_timer_get_time()))
        set_error_if_empty("p2_elapsed_save_failed");
    const p2_bench::StopResult stopped = p2_bench::stop_checked(false);
    const p2_bench::Status bus = p2_bench::snapshot();
    const p2_worker_teardown::Result teardown =
        p2_worker_teardown::assess({
            stopped.exit_attempted, stopped.exit_tx_fault(),
            stopped.release_fault(), bus.can_ready, bus.rmt_ready,
            bus.programming_mode});
    const bool released = teardown.released;
    if (!released)
        set_error_if_empty(p2_worker_teardown::diagnostic("", teardown));
    bool release_recorded = result.status != p2::ResultStatus::Verified;
    if (result.status == p2::ResultStatus::Verified && released) {
        p2::Checkpoint completed{}, checked{};
        const uint32_t fingerprint = p2::checkpoint_fingerprint(
                worker_config, worker_shuffle, worker_pacing_profile,
                worker_connection_mode);
        if (p2_store.load(completed) == p2::LoadStatus::Loaded &&
            completed.stage == p2::CheckpointStage::Complete &&
            completed.terminalStatus == p2::ResultStatus::Verified &&
            checkpoint_matches_elapsed_binding(completed, binding,
                worker_checkpoint_magic, fingerprint, worker_shuffle)) {
            completed.releaseVerified = true;
            release_recorded = p2_store.save(completed) &&
                    p2_store.load(checked) == p2::LoadStatus::Loaded &&
                    same_search_checkpoint(completed, checked);
        }
        if (!release_recorded)
            set_error_if_empty("p2_release_checkpoint_failed");
    }
    // Keep the worker exclusion active while reading the final FRAM slot.
    refresh_checkpoint_status();
    portENTER_CRITICAL(&status_mux);
    live_status.attempts = result.attempts;
    live_status.release_fault = !released;
    live_status.exit_tx_fault = !teardown.exit_tx_confirmed;
    live_status.transport_release_checked = true;
    live_status.transport_released = teardown.transport_released;
    live_status.release_verified =
            result.status == p2::ResultStatus::Verified &&
            released && release_recorded;
    live_status.current_session_verified = live_status.release_verified;
    snprintf(live_status.result, sizeof(live_status.result), "%s",
             result.status == p2::ResultStatus::Verified &&
             !live_status.release_verified ?
                 "release_unconfirmed" : result_name(result.status));
    if (result.status == p2::ResultStatus::Verified &&
        !live_status.release_verified)
        live_status.has_pin = false;
    if (result.status == p2::ResultStatus::TransportError && !live_status.error[0])
        snprintf(live_status.error, sizeof(live_status.error), "transport_error");
    live_status.running = false;
    live_status.stopping = false;
    live_status.pacing_calibrated = false;
    portEXIT_CRITICAL(&status_mux);
    // A stopped run must not silently keep the faster spacing armed for a
    // later reconnection or a different CEM.
    fast_pacing.store(false);
    fast_diagnostic_passed_flag.store(false);
    fast_can_cohort_passed.store(false);
    turbo_can_cohort_passed.store(false);
    ultra_can_cohort_passed.store(false);
    fast_rank_cohort_passed.store(false);
    medium_rank_cohort_passed.store(false);
    healthy_rank_pacing_tier.store(0);
    healthy_pacing_tier.store(0);
    safe_probe_rate.store(0);
    rank_fast_probe_rate.store(0);
    rank_medium_probe_rate.store(0);
    rank_turbo_probe_rate.store(0);
    fast_probe_rate.store(0);
    turbo_probe_rate.store(0);
    ultra_probe_rate.store(0);
    activate_rank_pace(p2_pacing::SafeSpacingUs, p2_pacing::SafeRmtIdleNs);
    activate_brute_pace(p2_pacing::SafeSpacingUs, p2_pacing::SafeRmtIdleNs);
    worker_running.store(false);
    stop_requested.store(false);
    trace_stage(7);
    vTaskDelete(nullptr);
}

} // namespace

void trace_boot() {
    if (retained_worker_trace.magic != WorkerTraceMagic) {
        retained_worker_trace = {WorkerTraceMagic, {}};
    }
    WorkerTrace &trace = retained_worker_trace.data;
    ++trace.boot_count;
    trace.reset_reason = static_cast<uint32_t>(esp_reset_reason());
    if (trace.reset_reason != static_cast<uint32_t>(ESP_RST_USB))
        trace.last_non_usb_reset = trace.reset_reason;
}

WorkerTrace worker_trace() {
    return retained_worker_trace.magic == WorkerTraceMagic ?
            retained_worker_trace.data : WorkerTrace{};
}

void set_storage_ready(bool ready) {
    storage_ready.store(ready);
    if (ready && !worker_running.load()) refresh_checkpoint_status();
}

ArchiveCode archive_page(uint16_t page, ArchivePage &out) {
    if (worker_running.load() || import_state.active) return ArchiveCode::Busy;
    if (!storage_ready.load()) return ArchiveCode::StorageUnavailable;
    std::size_t length = 0;
    uint64_t generation = 0;
    // Archive requests are serialized on the main command task, and the
    // worker/import guards above prevent concurrent archive access.
    static p2::Checkpoint checkpoint{};
    const p2::LoadStatus loaded = p2_store.export_archive(archive_record,
            sizeof(archive_record), length, checkpoint, generation);
    if (loaded == p2::LoadStatus::Empty) return ArchiveCode::NoCheckpoint;
    if (loaded == p2::LoadStatus::Unavailable)
        return ArchiveCode::StorageUnavailable;
    if (loaded != p2::LoadStatus::Loaded)
        return ArchiveCode::Mismatch;
    const std::size_t offset = std::size_t(page) * ArchivePageBytes;
    if (offset >= length) return ArchiveCode::InvalidRequest;
    out = ArchivePage{};
    out.part = checkpoint.livePart;
    out.session_id = checkpoint.sessionId;
    out.fingerprint = checkpoint.configFingerprint;
    out.record_crc = record_crc(archive_record);
    out.generation = generation;
    out.total_bytes = static_cast<uint16_t>(length);
    out.offset = static_cast<uint16_t>(offset);
    out.page_bytes = static_cast<uint8_t>(
            length - offset < ArchivePageBytes ? length - offset :
            ArchivePageBytes);
    out.contains_verified_pin =
            checkpoint.stage == p2::CheckpointStage::Complete &&
            checkpoint.terminalStatus == p2::ResultStatus::Verified;
    p2::RankProfile saved_profile{};
    copy_module(checkpoint.moduleIdentity, out.module);
    out.resumable = checkpoint.stage != p2::CheckpointStage::Complete &&
            checkpoint.connectionMode != p2::ConnectionMode::Unknown &&
            p2::rank_profile_from_id(checkpoint.profileId.data(),
                                     &saved_profile);
    memcpy(out.shuffle, checkpoint.shuffle.data(), checkpoint.shuffle.size());
    out.manual_shuffle = checkpoint.manualShuffle;
    snprintf(out.profile_id, sizeof(out.profile_id), "%s",
             checkpoint.profileId.data());
    snprintf(out.conn_mode, sizeof(out.conn_mode), "%s",
             connection_mode_name(checkpoint.connectionMode));
    constexpr char digits[] = "0123456789abcdef";
    for (uint8_t i = 0; i < out.page_bytes; ++i) {
        const uint8_t value = archive_record[offset + i];
        out.hex[i * 2] = digits[value >> 4];
        out.hex[i * 2 + 1] = digits[value & 0xf];
    }
    return ArchiveCode::Ok;
}

ArchiveCode archive_ack(uint64_t generation, uint32_t record_crc_value) {
    static ArchivePage first{};
    const ArchiveCode code = archive_page(0, first);
    if (code != ArchiveCode::Ok) return code;
    if (generation != first.generation ||
        record_crc_value != first.record_crc)
        return ArchiveCode::Mismatch;
    archived_generation = generation;
    archived_crc = record_crc_value;
    return ArchiveCode::Ok;
}

ArchiveCode archive_begin(uint32_t part, const char *module,
        uint32_t session_id, const char *profile_id, uint32_t fingerprint,
        uint16_t total_bytes, uint32_t crc, bool same_cem,
        bool discard_unarchived) {
    if (worker_running.load() || import_state.active) return ArchiveCode::Busy;
    if (!storage_ready.load()) return ArchiveCode::StorageUnavailable;
    p2::RankProfile archived_profile{};
    if (!part || !session_id || !fingerprint || !crc || !same_cem ||
        !valid_module(module) || !valid_profile(profile_id) ||
        !p2::rank_profile_from_id(profile_id, &archived_profile) ||
        total_bytes < 20 || total_bytes > p2::kP2JournalSlotBytes)
        return ArchiveCode::InvalidRequest;
    static p2::Checkpoint current{};
    const p2::LoadStatus loaded = p2_store.load(current);
    if (loaded == p2::LoadStatus::Unavailable)
        return ArchiveCode::StorageUnavailable;
    if (loaded == p2::LoadStatus::Corrupt && !discard_unarchived)
        return ArchiveCode::Mismatch;
    if (loaded == p2::LoadStatus::Loaded && !discard_unarchived) {
        static ArchivePage first{};
        const ArchiveCode code = archive_page(0, first);
        if (code != ArchiveCode::Ok ||
            first.generation != archived_generation ||
            first.record_crc != archived_crc)
            return ArchiveCode::Mismatch;
    }
    import_state = ImportState{};
    import_state.part = part;
    import_state.session = session_id;
    import_state.fingerprint = fingerprint;
    import_state.crc = crc;
    import_state.size = total_bytes;
    memcpy(import_state.module, module, 18);
    snprintf(import_state.profile, sizeof(import_state.profile), "%s", profile_id);
    import_state.active = true;
    return ArchiveCode::Ok;
}

ArchiveCode archive_chunk(uint16_t offset, const char *hex) {
    if (worker_running.load()) return ArchiveCode::Busy;
    if (!import_state.active || !hex || offset != import_state.next)
        return ArchiveCode::InvalidRequest;
    const std::size_t length = strlen(hex);
    if (!length || length > ArchivePageBytes * 2 || (length & 1) ||
        std::size_t(offset) + length / 2 > import_state.size)
        return ArchiveCode::InvalidRequest;
    auto nibble = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < length; i += 2) {
        const int high = nibble(hex[i]), low = nibble(hex[i + 1]);
        if (high < 0 || low < 0) {
            import_state = ImportState{};
            return ArchiveCode::InvalidRequest;
        }
        import_state.record[offset + i / 2] =
                static_cast<uint8_t>((high << 4) | low);
    }
    import_state.next += static_cast<uint16_t>(length / 2);
    return ArchiveCode::Ok;
}

ArchiveCode archive_commit() {
    if (worker_running.load()) return ArchiveCode::Busy;
    if (!storage_ready.load()) return ArchiveCode::StorageUnavailable;
    if (!import_state.active || import_state.next != import_state.size)
        return ArchiveCode::Incomplete;
    if (record_crc(import_state.record) != import_state.crc)
        return ArchiveCode::Mismatch;
    if (p2::P2FramJournal::archive_connection_mode(
            import_state.record, import_state.size) != current_connection_mode())
        return ArchiveCode::ConnectionModeMismatch;
    const p2_bench::IdentifyResult identity = p2_bench::identify(false);
    const p2_bench::StopResult exit = p2_bench::stop_checked(false);
    if ((identity.code == p2_bench::IdentifyCode::Ok &&
         !exit.exit_attempted) ||
        exit.release_fault() || exit.exit_tx_fault())
        return ArchiveCode::ReleaseFailed;
    if (identity.code != p2_bench::IdentifyCode::Ok ||
        identity.part != import_state.part ||
        (cem_fingerprint::token_namespace(import_state.module) &&
         (!identity.identity_repeat_confirmed ||
          strcmp(import_state.module,
                 identity.identity_fingerprint) != 0)))
        return ArchiveCode::IdentityFailed;
    p2::ModuleBinding binding{};
    binding.identity = identity_from(import_state.module);
    binding.livePart = identity.part;
    binding.sessionId = import_state.session;
    snprintf(binding.profileId.data(), binding.profileId.size(), "%s",
             import_state.profile);
    binding.resumeConfirmed = true;
    binding.connectionMode = current_connection_mode();
    const bool imported = p2_store.import_archive(import_state.record,
            import_state.size, binding, import_state.fingerprint);
    import_state = ImportState{};
    if (!imported) return ArchiveCode::WriteFailed;
    portENTER_CRITICAL(&status_mux);
    live_status.current_session_verified = false;
    portEXIT_CRITICAL(&status_mux);
    archived_generation = 0;
    archived_crc = 0;
    refresh_checkpoint_status();
    return ArchiveCode::Ok;
}

void archive_cancel() {
    if (!worker_running.load()) import_state = ImportState{};
}

const char *archive_code_name(ArchiveCode code) {
    switch (code) {
        case ArchiveCode::Ok: return "";
        case ArchiveCode::Busy: return "busy";
        case ArchiveCode::StorageUnavailable: return "storage_unavailable";
        case ArchiveCode::NoCheckpoint: return "no_checkpoint";
        case ArchiveCode::InvalidRequest: return "invalid_archive_request";
        case ArchiveCode::Mismatch: return "p2_archive_mismatch";
        case ArchiveCode::Incomplete: return "p2_archive_incomplete";
        case ArchiveCode::ConnectionModeMismatch:
            return "p2_checkpoint_conn_mode_mismatch";
        case ArchiveCode::IdentityFailed: return "p2_archive_live_part_mismatch";
        case ArchiveCode::ReleaseFailed: return "p2_archive_can_release_failed";
        case ArchiveCode::WriteFailed: return "p2_archive_write_failed";
    }
    return "p2_archive_unknown_error";
}

bool refresh_checkpoint() {
    if (!storage_ready.load() || worker_running.load()) return false;
    return refresh_checkpoint_status() != p2::LoadStatus::Unavailable;
}

ElapsedSeedCode seed_legacy_elapsed(uint32_t expected_part,
        const char *module, uint32_t expected_attempts,
        uint32_t elapsed_seconds) {
    // Historical v1/v2 records lack a live part/session/profile binding and
    // remain read-only. Seed elapsed time only on a fully keyed v3 record.
    if (expected_part == 0 || !valid_module(module) ||
        expected_attempts == 0 || elapsed_seconds == 0)
        return ElapsedSeedCode::CheckpointMismatch;
    if (worker_running.load() || import_state.active)
        return ElapsedSeedCode::Busy;
    if (!storage_ready.load()) return ElapsedSeedCode::StorageUnavailable;
    p2::Checkpoint before;
    const p2::LoadStatus loaded = p2_store.load(before);
    if (loaded == p2::LoadStatus::Unavailable)
        return ElapsedSeedCode::StorageUnavailable;
    const bool legacy_h = before.magic == p2::kLegacyCheckpointMagic ||
                          before.magic == p2::kP2HCheckpointMagic;
    const bool legacy_l = before.magic == p2::kP2LCheckpointMagic;
    const p2::Shuffle &shuffle = legacy_l ?
            p2::kP2LShuffle : p2::kP2HShuffle;
    p2::RankProfile saved_profile{};
    if (loaded != p2::LoadStatus::Loaded ||
        before.moduleIdentity != identity_from(module) ||
        before.livePart != expected_part || !before.sessionId ||
        !p2::rank_profile_from_id(before.profileId.data(), &saved_profile) ||
        before.connectionMode != current_connection_mode() ||
        (!legacy_h && !legacy_l) ||
        before.configFingerprint != p2::checkpoint_fingerprint(
                p2::rank_profile_config(saved_profile), shuffle,
                p2::PacingProfile::Safe10ms,
                before.connectionMode) ||
        before.stage != p2::CheckpointStage::Rank ||
        before.attempts != expected_attempts)
        return ElapsedSeedCode::CheckpointMismatch;
    if (before.elapsedKnown) return ElapsedSeedCode::AlreadyKnown;
    if (before.activeElapsedUs != 0)
        return ElapsedSeedCode::CheckpointMismatch;
    p2::Checkpoint seeded = before;
    seeded.activeElapsedUs = uint64_t(elapsed_seconds) * 1000000u;
    seeded.elapsedKnown = true;
    if (!p2_store.save(seeded)) return ElapsedSeedCode::WriteFailed;
    p2::Checkpoint after;
    if (p2_store.load(after) != p2::LoadStatus::Loaded ||
        !same_search_checkpoint(seeded, after) ||
        after.activeElapsedUs != seeded.activeElapsedUs ||
        !after.elapsedKnown)
        return ElapsedSeedCode::VerifyFailed;
    update_from_checkpoint(after);
    return ElapsedSeedCode::Seeded;
}

const char *elapsed_seed_code_name(ElapsedSeedCode code) {
    switch (code) {
        case ElapsedSeedCode::Seeded: return "";
        case ElapsedSeedCode::Busy: return "busy";
        case ElapsedSeedCode::StorageUnavailable: return "storage_unavailable";
        case ElapsedSeedCode::CheckpointMismatch: return "p2_elapsed_seed_checkpoint_mismatch";
        case ElapsedSeedCode::AlreadyKnown: return "p2_elapsed_already_known";
        case ElapsedSeedCode::WriteFailed: return "p2_elapsed_seed_write_failed";
        case ElapsedSeedCode::VerifyFailed: return "p2_elapsed_seed_verify_failed";
    }
    return "unknown_error";
}

bool reset_checkpoint(bool force_verified_overwrite,
                      bool discard_unarchived) {
    if (worker_running.load() || import_state.active ||
        !storage_ready.load()) return false;
    p2::Checkpoint checkpoint;
    const p2::LoadStatus loaded = p2_store.load(checkpoint);
    if (loaded == p2::LoadStatus::Unavailable) return false;
    if (!force_verified_overwrite && loaded == p2::LoadStatus::Loaded &&
        checkpoint.stage == p2::CheckpointStage::Complete &&
        checkpoint.terminalStatus == p2::ResultStatus::Verified) {
        return false;
    }
    if (loaded == p2::LoadStatus::Loaded &&
        checkpoint.stage != p2::CheckpointStage::Complete &&
        !discard_unarchived) {
        static ArchivePage first{};
        if (archive_page(0, first) != ArchiveCode::Ok ||
            first.generation != archived_generation ||
            first.record_crc != archived_crc) return false;
    }
    if (!p2_store.clear()) return false;
    archived_generation = 0;
    archived_crc = 0;
    import_state = ImportState{};
    fast_pacing.store(false);
    fast_diagnostic_passed_flag.store(false);
    fast_can_cohort_passed.store(false);
    turbo_can_cohort_passed.store(false);
    ultra_can_cohort_passed.store(false);
    fast_rank_cohort_passed.store(false);
    medium_rank_cohort_passed.store(false);
    healthy_rank_pacing_tier.store(0);
    healthy_pacing_tier.store(0);
    safe_probe_rate.store(0);
    rank_fast_probe_rate.store(0);
    rank_medium_probe_rate.store(0);
    rank_turbo_probe_rate.store(0);
    fast_probe_rate.store(0);
    turbo_probe_rate.store(0);
    ultra_probe_rate.store(0);
    activate_rank_pace(p2_pacing::SafeSpacingUs, p2_pacing::SafeRmtIdleNs);
    activate_brute_pace(p2_pacing::SafeSpacingUs, p2_pacing::SafeRmtIdleNs);
    manual_pacing_preference.store(-1);
    pacing_fallbacks.store(0);
    worker_part = 0;
    worker_session_id = 0;
    worker_manual_cem_type = false;
    worker_shuffle = p2::kP2HShuffle;
    worker_manual_shuffle = false;
    worker_checkpoint_magic = p2::kP2HCheckpointMagic;
    worker_pacing_profile = p2::PacingProfile::Safe10ms;
    worker_config = p2::rank_profile_config(p2::RankProfile::Standard);
    worker_rank_profile = p2::RankProfile::Standard;
    worker_connection_mode = p2::ConnectionMode::Bench;
    worker_elapsed_base_us = 0;
    worker_elapsed_known = false;
    refresh_checkpoint_status();
    current_phase.store(0);
    worker_module[0] = 0;
    portENTER_CRITICAL(&status_mux);
    live_status.part = 0;
    live_status.session_id = 0;
    live_status.profile_fingerprint = 0;
    live_status.profile_id[0] = 0;
    snprintf(live_status.rank_profile, sizeof(live_status.rank_profile),
             "standard");
    live_status.rank_depth = 0;
    live_status.beam_count = 0;
    live_status.fallback_reason[0] = 0;
    live_status.checkpoint_conn_mode[0] = 0;
    live_status.release_verified = false;
    live_status.release_fault = false;
    live_status.exit_tx_fault = false;
    live_status.transport_release_checked = false;
    live_status.transport_released = false;
    live_status.cem_type[0] = 0;
    memcpy(live_status.shuffle, p2::kP2HShuffle.data(),
           p2::kP2HShuffle.size());
    live_status.manual_shuffle = false;
    memcpy(live_status.checkpoint_shuffle, p2::kP2HShuffle.data(),
           p2::kP2HShuffle.size());
    live_status.checkpoint_manual_shuffle = false;
    live_status.rate_per_sec = 0;
    live_status.elapsed_sec = 0;
    live_status.total_elapsed_sec = 0;
    live_status.elapsed_known = false;
    live_status.turbo_profile = false;
    live_status.pacing_calibrated = false;
    live_status.pacing_fallbacks = 0;
    live_status.rank_spacing_us = p2_pacing::SafeSpacingUs;
    live_status.rank_rmt_idle_ns = p2_pacing::SafeRmtIdleNs;
    live_status.brute_spacing_us = p2_pacing::SafeSpacingUs;
    live_status.brute_rmt_idle_ns = p2_pacing::SafeRmtIdleNs;
    live_status.fault = Fault{};
    portEXIT_CRITICAL(&status_mux);
    return true;
}

StartCode start(const char *module, bool resume, bool replace,
                bool confirm_same_cem, bool force_verified_overwrite,
                uint32_t expected_part, CemTypeSelection cem_type,
                SearchPacingSelection search_pacing,
                bool discard_unarchived,
                const p2::Shuffle *requested_shuffle,
                RankProfileSelection rank_profile) {
#if !P2_SEARCH_EXPERIMENTAL
    (void)module; (void)resume; (void)replace; (void)confirm_same_cem;
    (void)force_verified_overwrite; (void)expected_part; (void)cem_type;
    (void)search_pacing; (void)discard_unarchived; (void)rank_profile;
    (void)requested_shuffle;
    return StartCode::FeatureDisabled;
#else
    if (worker_running.load() || import_state.active) return StartCode::Busy;
    if (!storage_ready.load()) return StartCode::StorageUnavailable;
    if (requested_shuffle && !p2::valid_shuffle(*requested_shuffle))
        return StartCode::InvalidShuffle;
    if (rank_profile != RankProfileSelection::Auto &&
        rank_profile != RankProfileSelection::Standard &&
        rank_profile != RankProfileSelection::Robust)
        return StartCode::RankProfileMismatch;
    const bool has_module = module && module[0];
    if ((has_module && !valid_module(module)) || (resume && !has_module) ||
        (!resume && has_module &&
         (cem_fingerprint::token_namespace(module) ||
          cem_physical_binding::serial_namespace(module))))
        return StartCode::InvalidModule;
    char resolved_module[18] = {};
    if (has_module)
        snprintf(resolved_module, sizeof(resolved_module), "%s", module);
    p2::Checkpoint checkpoint;
    const p2::LoadStatus loaded = p2_store.load(checkpoint);
    if (loaded == p2::LoadStatus::Unavailable)
        return StartCode::StorageUnavailable;
    if (loaded == p2::LoadStatus::Corrupt && !replace)
        return StartCode::CorruptCheckpoint;
    if (replace && !force_verified_overwrite &&
        loaded == p2::LoadStatus::Loaded &&
        checkpoint.stage == p2::CheckpointStage::Complete &&
        checkpoint.terminalStatus == p2::ResultStatus::Verified)
        return StartCode::VerifiedCheckpointProtected;
    if (replace && loaded == p2::LoadStatus::Loaded &&
        checkpoint.stage != p2::CheckpointStage::Complete &&
        !discard_unarchived) {
        static ArchivePage first{};
        if (archive_page(0, first) != ArchiveCode::Ok ||
            first.generation != archived_generation ||
            first.record_crc != archived_crc)
            return StartCode::ArchiveRequired;
    }
    if (resume) {
        if (loaded == p2::LoadStatus::Empty) return StartCode::NoCheckpoint;
        if (loaded == p2::LoadStatus::Corrupt) return StartCode::CorruptCheckpoint;
        p2::RankProfile saved_profile{};
        if (!checkpoint.livePart || !checkpoint.sessionId ||
            !p2::rank_profile_from_id(checkpoint.profileId.data(),
                                      &saved_profile))
            return StartCode::CheckpointProfileMismatch;
        if (checkpoint.moduleIdentity != identity_from(module))
            return StartCode::ModuleMismatch;
        if (cem_generated_module::p2(module))
            return StartCode::GeneratedModuleResumeBlocked;
        if (checkpoint.stage == p2::CheckpointStage::Complete)
            return StartCode::AlreadyComplete;
        if (!confirm_same_cem) return StartCode::ConfirmationRequired;
    } else if (loaded == p2::LoadStatus::Loaded && !replace) {
        return StartCode::CheckpointExists;
    }
    p2::CemType selected_type = p2::CemType::H;
    bool selected_manual_type = false;
    bool selected_manual_shuffle = false;
    p2::Shuffle active_shuffle = p2::kP2HShuffle;
    uint32_t active_magic = p2::kP2HCheckpointMagic;
    p2::PacingProfile active_pacing = p2::PacingProfile::Safe10ms;
    p2::RankProfile selected_rank_profile = p2::RankProfile::Standard;
    const p2::ConnectionMode active_mode = current_connection_mode();
    if (resume) {
        if (checkpoint.connectionMode != active_mode)
            return StartCode::ConnectionModeMismatch;
        if (!p2::rank_profile_from_id(checkpoint.profileId.data(),
                                      &selected_rank_profile))
            return StartCode::CheckpointProfileMismatch;
        if ((rank_profile == RankProfileSelection::Standard &&
             p2::rank_profile_robust(selected_rank_profile)) ||
            (rank_profile == RankProfileSelection::Robust &&
             !p2::rank_profile_robust(selected_rank_profile)))
            return StartCode::RankProfileMismatch;
        selected_manual_type = checkpoint.manualCemType;
        selected_manual_shuffle = checkpoint.manualShuffle;
        active_shuffle = checkpoint.shuffle;
        if (checkpoint.magic == p2::kP2LTurboCheckpointMagic) {
            selected_type = p2::CemType::L;
            active_magic = p2::kP2LTurboCheckpointMagic;
            active_pacing = p2::PacingProfile::Turbo0us500usIdle;
        } else if (checkpoint.magic == p2::kP2HTurboCheckpointMagic) {
            active_magic = p2::kP2HTurboCheckpointMagic;
            active_pacing = p2::PacingProfile::Turbo0us500usIdle;
        } else if (checkpoint.magic == p2::kP2LCheckpointMagic) {
            selected_type = p2::CemType::L;
            active_magic = p2::kP2LCheckpointMagic;
        } else if (checkpoint.magic == p2::kLegacyCheckpointMagic) {
            // Keep an interrupted old run on its original byte order.
            active_magic = p2::kLegacyCheckpointMagic;
        } else if (checkpoint.magic != p2::kP2HCheckpointMagic) {
            return StartCode::CheckpointProfileMismatch;
        }
        if (checkpoint.configFingerprint !=
            p2::checkpoint_fingerprint(
                    p2::rank_profile_config(selected_rank_profile),
                    active_shuffle, active_pacing, active_mode))
            return StartCode::CheckpointProfileMismatch;
        if (requested_shuffle && *requested_shuffle != active_shuffle)
            return StartCode::CheckpointShuffleMismatch;
        // A live brute pacing choice may differ from the saved rank profile.
        // The rank path itself still uses its checkpoint-fingerprinted pace.
        if (active_pacing == p2::PacingProfile::Turbo0us500usIdle &&
            !P2_TURBO_EXPERIMENTAL_ENABLE)
            return StartCode::TurboNotEnabled;
        if ((cem_type == CemTypeSelection::H && selected_type != p2::CemType::H) ||
            (cem_type == CemTypeSelection::L && selected_type != p2::CemType::L))
            return StartCode::CemTypeMismatch;
    }
    // An unsuccessful start must release both transport peripherals. FF C8
    // has no ECU acknowledgement, so only local TX and release are checked.
    const auto release_after_start = [](StartCode cause) {
        const p2_bench::StopResult stopped = p2_bench::stop_checked(false);
        const p2_bench::Status bus = p2_bench::snapshot();
        return stopped.release_fault() || stopped.exit_tx_fault() ||
               bus.can_ready || bus.rmt_ready || bus.programming_mode ?
                   StartCode::ReleaseFailed : cause;
    };
    // No CAN trial is sent before a live CEM identification and a
    // complete 16-sample RXD/CAN preflight on the current bench connection.
    if (!resume && release_after_start(StartCode::Started) != StartCode::Started)
        return StartCode::ReleaseFailed;
    const p2_bench::IdentifyResult identity = p2_bench::identify(false);
    if (identity.code != p2_bench::IdentifyCode::Ok ||
        identity.part == 0) {
        if (identity.code ==
            p2_bench::IdentifyCode::TransportReleaseFailed)
            return StartCode::ReleaseFailed;
        if (identity.code == p2_bench::IdentifyCode::P3ModuleDetected)
            return release_after_start(StartCode::P3ModuleDetected);
        if (identity.code == p2_bench::IdentifyCode::Obd2BusNotQuiet)
            return release_after_start(StartCode::Obd2BusNotQuiet);
        return release_after_start(identity.code == p2_bench::IdentifyCode::LivePartMismatch ||
               (identity.code == p2_bench::IdentifyCode::Ok && identity.part == 0) ?
               StartCode::LivePartMismatch : StartCode::IdentityFailed);
    }
    // The UI can bind its confirmation to this fresh probe before FRAM is
    // cleared. Existing callers omit expected_part to use the legacy flow.
    if (expected_part != 0 && identity.part != expected_part) {
        return release_after_start(StartCode::ExpectedPartMismatch);
    }
    if (resume && checkpoint.livePart != identity.part) {
        return release_after_start(StartCode::ExpectedPartMismatch);
    }
    if (resume && cem_fingerprint::token_namespace(module)) {
        if (!identity.identity_repeat_confirmed ||
            !identity.identity_fingerprint[0])
            return release_after_start(StartCode::FingerprintUnavailable);
        if (strcmp(module, identity.identity_fingerprint) != 0)
            return release_after_start(StartCode::FingerprintMismatch);
    }
    if (!resume && identity.identity_repeat_confirmed &&
        identity.identity_fingerprint[0])
        snprintf(resolved_module, sizeof(resolved_module), "%s",
                 identity.identity_fingerprint);
    if (!resume) {
        selected_rank_profile =
                rank_profile == RankProfileSelection::Robust ?
                p2::RankProfile::Robust : p2::RankProfile::Standard;
        selected_manual_type = cem_type != CemTypeSelection::Auto;
        selected_type = cem_type == CemTypeSelection::L ? p2::CemType::L :
                        p2::CemType::H;
        // The live identity reply has no H/L marker. Auto uses the shared
        // P2 byte order; an explicit H/L selection remains available.
        active_shuffle = selected_type == p2::CemType::L ?
                         p2::kP2LShuffle : p2::kP2HShuffle;
        if (requested_shuffle) active_shuffle = *requested_shuffle;
        selected_manual_shuffle = requested_shuffle != nullptr;
        // A new checkpoint always uses the proven Safe rank/profile timing.
        // Live calibration selects its independent brute-phase speed below.
        active_pacing = p2::PacingProfile::Safe10ms;
        active_magic = selected_type == p2::CemType::L ?
                p2::kP2LCheckpointMagic : p2::kP2HCheckpointMagic;
    }
    const uint32_t session_id = resume ? checkpoint.sessionId :
            ((esp_random() & 0x7fffffffu) | 1u);
    if (!resolved_module[0])
        generated_module(identity.part, session_id, resolved_module);
    const int64_t preflight_started_us = esp_timer_get_time();
    const auto verify_preflight_positive = [&](const uint8_t wire_pin[6]) {
        // A valid positive 50 B9 reply can occur in either bounded preflight.
        // Confirm it twice after fresh exact-part identification before
        // replacing or updating the existing journal.
        p2::Frame request{p2::kTxId, true, 8,
                          {p2::kCemId, 0xBE, 0, 0, 0, 0, 0, 0}};
        for (unsigned byte = 0; byte < p2::kPinLength; ++byte) {
            if (!p2::isBcd(wire_pin[byte]))
                return release_after_start(StartCode::PreflightPositiveUnconfirmed);
            request.data[2 + byte] = wire_pin[byte];
        }
        for (unsigned repeat = 0; repeat < 2; ++repeat) {
            const p2_bench::StopResult exit = p2_bench::stop_checked(false);
            const p2_bench::Status released = p2_bench::snapshot();
            if (!exit.exit_attempted || exit.exit_tx_fault() ||
                exit.release_fault() || released.can_ready ||
                released.rmt_ready || released.programming_mode)
                return StartCode::ReleaseFailed;
            const p2_bench::IdentifyResult fresh = p2_bench::identify(false);
            if (fresh.code != p2_bench::IdentifyCode::Ok ||
                fresh.part != identity.part ||
                (cem_fingerprint::token_namespace(resolved_module) &&
                 (!fresh.identity_repeat_confirmed ||
                  strcmp(fresh.identity_fingerprint,
                         resolved_module) != 0)))
                return release_after_start(StartCode::PreflightPositiveUnconfirmed);
            const p2_bench::TrialExchange confirmed = p2_bench::exchange_trial(
                    request,
                    p2::rank_profile_config(selected_rank_profile).verifyTimeoutMs,
                    false, false, p2_pacing::SafeRmtIdleNs, false, true);
            if (confirmed.error != p2_bench::TrialError::None ||
                !confirmed.paired_reply || confirmed.reply_status != 0)
                return release_after_start(StartCode::PreflightPositiveUnconfirmed);
        }
        const p2_bench::StopResult exit = p2_bench::stop_checked(false);
        const p2_bench::Status released = p2_bench::snapshot();
        if (!exit.exit_attempted || exit.exit_tx_fault() ||
            exit.release_fault() || released.can_ready ||
            released.rmt_ready || released.programming_mode)
            return StartCode::ReleaseFailed;
        p2::Checkpoint found = resume ? checkpoint : p2::Checkpoint{};
        found.magic = active_magic;
        found.configFingerprint = p2::checkpoint_fingerprint(
                p2::rank_profile_config(selected_rank_profile),
                active_shuffle, active_pacing, active_mode);
        found.moduleIdentity = identity_from(resolved_module);
        found.livePart = identity.part;
        found.sessionId = session_id;
        snprintf(found.profileId.data(), found.profileId.size(), "%s",
                 p2::rank_profile_id(selected_rank_profile));
        found.manualCemType = selected_manual_type;
        found.shuffle = active_shuffle;
        found.manualShuffle = selected_manual_shuffle;
        found.connectionMode = active_mode;
        found.stage = p2::CheckpointStage::Complete;
        found.terminalStatus = p2::ResultStatus::Verified;
        found.releaseVerified = true;
        found.elapsedKnown = true;
        found.activeElapsedUs += static_cast<uint64_t>(
                esp_timer_get_time() - preflight_started_us);
        for (unsigned byte = 0; byte < p2::kPinLength; ++byte)
            found.pin[byte] = wire_pin[byte];
        // Save directly into the inactive FRAM slot. If power or FRAM fails
        // during this write, the previous committed checkpoint survives.
        p2::Checkpoint checked{};
        if (!p2_store.save(found) ||
            p2_store.load(checked) != p2::LoadStatus::Loaded ||
            !same_search_checkpoint(found, checked))
            return StartCode::PreflightVerifiedSaveFailed;
        archived_generation = 0;
        archived_crc = 0;
        refresh_checkpoint_status();
        portENTER_CRITICAL(&status_mux);
        live_status.current_session_verified = true;
        portEXIT_CRITICAL(&status_mux);
        return StartCode::VerifiedDuringPreflight;
    };
    twai_status_info_t before_timing{};
    const bool before_status_ok = twai_get_status_info(&before_timing) == ESP_OK;
    const p2_bench::TimingSummary timing = p2_bench::timing_diagnostic(false);
    if (timing.trial_accepted)
        return verify_preflight_positive(timing.accepted_wire_pin);
    twai_status_info_t after_timing{};
    const bool after_status_ok = twai_get_status_info(&after_timing) == ESP_OK;
    if (timing.error != p2_bench::TimingError::None ||
        !before_status_ok || !after_status_ok ||
        after_timing.bus_error_count != before_timing.bus_error_count ||
        after_timing.tx_failed_count != before_timing.tx_failed_count ||
        after_timing.rx_missed_count != before_timing.rx_missed_count ||
        after_timing.rx_overrun_count != before_timing.rx_overrun_count ||
        after_timing.arb_lost_count != before_timing.arb_lost_count ||
        after_timing.state != TWAI_STATE_RUNNING ||
        timing.preflight.code != p2_bench::IdentifyCode::Ok ||
        timing.preflight.part != identity.part ||
        timing.attempted != p2_bench::TimingSummary::kMaxSamples ||
        timing.valid != timing.attempted || timing.paired != timing.attempted ||
        timing.captured != timing.attempted || timing.trial_accepted ||
        timing.min_ns == 0 || timing.max_ns >= 2000000u ||
        timing.tx_errors != 0 || timing.rx_errors != 0) {
        if (timing.preflight.code ==
            p2_bench::IdentifyCode::TransportReleaseFailed)
            return StartCode::ReleaseFailed;
        if (timing.preflight.code ==
            p2_bench::IdentifyCode::P3ModuleDetected)
            return release_after_start(StartCode::P3ModuleDetected);
        if (timing.preflight.code ==
            p2_bench::IdentifyCode::Obd2BusNotQuiet)
            return release_after_start(StartCode::Obd2BusNotQuiet);
        if (timing.preflight.code == p2_bench::IdentifyCode::LivePartMismatch ||
            (timing.preflight.code == p2_bench::IdentifyCode::Ok &&
             timing.preflight.part != identity.part))
            return release_after_start(StartCode::LivePartMismatch);
        // A CEM that loses power while the timing preflight is in progress
        // may return after the ESP is already running. Retry only the
        // explicit transport-loss cases; a mismatched timing profile still
        // requires an operator to inspect the connection.
        if (timing.error == p2_bench::TimingError::LiveIdentityLost ||
            timing.error == p2_bench::TimingError::CanUnavailable ||
            timing.preflight.code == p2_bench::IdentifyCode::NoValidReply ||
            timing.preflight.code == p2_bench::IdentifyCode::CanInitFailed ||
            timing.preflight.code == p2_bench::IdentifyCode::CanTransmitFailed)
            return release_after_start(StartCode::IdentityFailed);
        return release_after_start(StartCode::TimingFailed);
    }
    const int8_t manual_preference =
            search_pacing == SearchPacingSelection::Safe ? 0 :
            search_pacing == SearchPacingSelection::Fast ? 1 :
            search_pacing == SearchPacingSelection::Turbo ? 2 :
            manual_pacing_preference.load();
    // Validate every enabled tier on this physical CEM, even when the run
    // starts with a manual slower preference. A later live tier change can
    // then use the proven tier without stopping or rewriting the checkpoint.
    const p2_bench::AutoPacingLimit speed_limit =
            P2_TURBO_EXPERIMENTAL_ENABLE ?
                    p2_bench::AutoPacingLimit::Turbo :
                    p2_bench::AutoPacingLimit::Fast;
    const p2_bench::AutoPacingSummary calibration =
            p2_bench::auto_calibrate_pacing(identity.part, false,
                                            speed_limit);
    if (calibration.trial_accepted)
        return verify_preflight_positive(calibration.accepted_wire_pin);
    if (!calibration.ready || calibration.trial_accepted ||
        calibration.preflight.code != p2_bench::IdentifyCode::Ok ||
        calibration.preflight.part != identity.part) {
        if (calibration.preflight.code ==
            p2_bench::IdentifyCode::TransportReleaseFailed)
            return StartCode::ReleaseFailed;
        if (calibration.preflight.code ==
            p2_bench::IdentifyCode::P3ModuleDetected)
            return release_after_start(StartCode::P3ModuleDetected);
        if (calibration.preflight.code ==
            p2_bench::IdentifyCode::Obd2BusNotQuiet)
            return release_after_start(StartCode::Obd2BusNotQuiet);
        return release_after_start(
            calibration.error == p2_bench::TimingError::LiveIdentityLost ?
                StartCode::IdentityFailed : StartCode::TimingFailed);
    }
    const int8_t calibrated_rank_tier =
            (P2_TURBO_EXPERIMENTAL_ENABLE && calibration.rank_turbo.passed) ? 2 :
            (calibration.rank_medium.passed || calibration.rank_fast.passed) ? 1 : 0;
    const int8_t auto_recommended_rank_tier =
            (P2_TURBO_EXPERIMENTAL_ENABLE &&
             calibration.selected_rank_rmt_idle_ns == p2_pacing::TurboRmtIdleNs) ? 2 :
            (calibration.selected_rank_rmt_idle_ns == p2_pacing::MediumRmtIdleNs ||
             calibration.selected_rank_rmt_idle_ns == p2_pacing::FastRmtIdleNs) ? 1 : 0;
    const int8_t calibrated_brute_tier =
            (P2_TURBO_EXPERIMENTAL_ENABLE &&
             (calibration.ultra.passed || calibration.turbo.passed)) ? 2 :
            calibration.fast.passed ? 1 : 0;
    const int8_t selected_rank_tier = manual_preference < 0 ?
            auto_recommended_rank_tier :
            std::min(manual_preference, calibrated_rank_tier);
    const int8_t selected_brute_tier = manual_preference < 0 ?
            calibrated_brute_tier :
            std::min(manual_preference, calibrated_brute_tier);
    const bool use_medium_rank = selected_rank_tier == 1 &&
            manual_preference < 0 &&
            calibration.selected_rank_rmt_idle_ns == p2_pacing::MediumRmtIdleNs;
    const uint32_t selected_rank_spacing = use_medium_rank ?
            p2_pacing::MediumRankSpacingUs :
            p2_pacing::rankSpacingUs(selected_rank_tier, false);
    const uint32_t selected_rank_idle = use_medium_rank ?
            p2_pacing::MediumRmtIdleNs :
            p2_pacing::rankRmtIdleNs(selected_rank_tier, false);
    const uint32_t selected_spacing = selected_brute_tier >= 2 ?
            (calibration.ultra.passed ? p2_pacing::UltraCanOnlySpacingUs :
                                        p2_pacing::TurboCanOnlySpacingUs) :
            selected_brute_tier == 1 ? p2_pacing::FastCanOnlySpacingUs :
                                       p2_pacing::SafeSpacingUs;
    const uint32_t selected_idle = p2_pacing::SafeRmtIdleNs;
    if (resume && active_pacing ==
            p2::PacingProfile::Turbo0us500usIdle &&
        checkpoint.stage < p2::CheckpointStage::BruteForce &&
        !calibration.rank_turbo.passed) {
        // Existing H3/L3 rank scores were collected under the turbo timing
        // profile. Revalidate that timed RMT profile before resuming Rank.
        return release_after_start(StartCode::TimingFailed);
    }
    if (!resume && replace && !p2_store.clear()) {
        return release_after_start(StartCode::CheckpointClearFailed);
    }
    if (!resume && replace) {
        archived_generation = 0;
        archived_crc = 0;
    }
    portENTER_CRITICAL(&status_mux);
    live_status.running = true;
    live_status.stopping = false;
    live_status.checkpoint = resume;
    live_status.phase = resume ?
            static_cast<uint8_t>(checkpoint.stage) : 0;
    live_status.position = resume ? checkpoint.position : 0;
    live_status.round = resume ? checkpoint.round : 0;
    const bool selected_sweep = resume &&
            checkpoint_brute_total(checkpoint) != 0;
    live_status.rank_depth = selected_sweep ? checkpoint.rankDepth : 0;
    live_status.beam_count = selected_sweep ? checkpoint.rankBeamCount : 0;
    snprintf(live_status.fallback_reason,
             sizeof(live_status.fallback_reason), "%s",
             fallback_reason(selected_sweep && checkpoint.rankThirdWeak));
    live_status.locked_mask = 0;
    live_status.active_mask = 0;
    live_status.rank_conf_pct = 0;
    memset(live_status.display_pin, 0, sizeof(live_status.display_pin));
    live_status.attempts = resume ? checkpoint.attempts : 0;
    live_status.saved_attempts = resume ? checkpoint.attempts : 0;
    live_status.brute_index = resume ? checkpoint.bruteIndex : 0;
    live_status.brute_total = resume ? checkpoint_brute_total(checkpoint) : 0;
    live_status.rank_remaining_samples = resume ?
            p2::remainingRankTrials(
                    p2::rank_profile_config(selected_rank_profile),
                    checkpoint) :
            p2::remainingRankTrials(
                    p2::rank_profile_config(selected_rank_profile),
                    p2::Checkpoint{});
    live_status.rank_total_samples = live_status.rank_remaining_samples;
    live_status.has_pin = false;
    live_status.current_session_verified = false;
    live_status.part = identity.part;
    live_status.session_id = session_id;
    live_status.profile_fingerprint =
            p2::checkpoint_fingerprint(
                    p2::rank_profile_config(selected_rank_profile),
                    active_shuffle, active_pacing, active_mode);
    snprintf(live_status.profile_id, sizeof(live_status.profile_id), "%s",
             p2::rank_profile_id(selected_rank_profile));
    snprintf(live_status.rank_profile, sizeof(live_status.rank_profile), "%s",
             rank_profile_name(selected_rank_profile));
    snprintf(live_status.checkpoint_conn_mode,
             sizeof(live_status.checkpoint_conn_mode), "%s",
             connection_mode_name(active_mode));
    live_status.release_verified = false;
    live_status.release_fault = false;
    live_status.exit_tx_fault = false;
    live_status.transport_release_checked = false;
    live_status.transport_released = false;
    snprintf(live_status.cem_type, sizeof(live_status.cem_type), "%s",
             !selected_manual_type ?
                 "CEM-P2" : p2::p2_cem_type_name(selected_type));
    snprintf(live_status.cem_type_source,
             sizeof(live_status.cem_type_source), "%s",
             selected_manual_type ? "manual" : "auto");
    live_status.result[0] = 0;
    live_status.error[0] = 0;
    live_status.fault = Fault{};
    const uint32_t initial_rank_rate =
            selected_rank_idle == p2_pacing::TurboRmtIdleNs ?
                calibration.rank_turbo.attempts_per_second :
            selected_rank_idle == p2_pacing::MediumRmtIdleNs ?
                calibration.rank_medium.attempts_per_second :
            selected_rank_idle == p2_pacing::FastRmtIdleNs ?
                calibration.rank_fast.attempts_per_second :
                calibration.safe.attempts_per_second;
    live_status.rate_per_sec = 0;
    live_status.rank_rate_per_sec = initial_rank_rate;
    live_status.brute_rate_per_sec = 0;
    live_status.elapsed_sec = 0;
    live_status.total_elapsed_sec = resume ?
            checkpoint.activeElapsedUs / 1000000u : 0;
    live_status.elapsed_known = resume ? checkpoint.elapsedKnown : true;
    live_status.turbo_profile =
            active_pacing == p2::PacingProfile::Turbo0us500usIdle;
    live_status.pacing_calibrated = true;
    memcpy(live_status.shuffle, active_shuffle.data(), active_shuffle.size());
    live_status.manual_shuffle = selected_manual_shuffle;
    live_status.pacing_fallbacks = 0;
    live_status.rank_spacing_us = selected_rank_spacing;
    live_status.rank_rmt_idle_ns = selected_rank_idle;
    live_status.brute_spacing_us = selected_spacing;
    live_status.brute_rmt_idle_ns = selected_idle;
    snprintf(live_status.module, sizeof(live_status.module), "%s", resolved_module);
    portEXIT_CRITICAL(&status_mux);
    memcpy(worker_module, resolved_module, sizeof(worker_module));
    worker_part = identity.part;
    worker_session_id = session_id;
    worker_manual_cem_type = selected_manual_type;
    worker_shuffle = active_shuffle;
    worker_manual_shuffle = selected_manual_shuffle;
    worker_checkpoint_magic = active_magic;
    worker_pacing_profile = active_pacing;
    worker_rank_profile = selected_rank_profile;
    worker_config = p2::rank_profile_config(selected_rank_profile);
    // Commit every 1024 rejected brute attempts (~0.85 s replay window on hard
    // power loss at 1,200/s) instead of stalling I2C FRAM every 63 attempts.
    // Explicit Stop, fault, and Verify still flush immediately.
    worker_config.bruteSaveInterval = 1024;
    worker_connection_mode = active_mode;
    activate_rank_pace(selected_rank_spacing, selected_rank_idle);
    activate_brute_pace(selected_spacing, selected_idle);
    safe_probe_rate.store(calibration.safe.attempts_per_second);
    rank_fast_probe_rate.store(calibration.rank_fast.passed ?
                               calibration.rank_fast.attempts_per_second : 0);
    rank_medium_probe_rate.store(calibration.rank_medium.passed ?
                                 calibration.rank_medium.attempts_per_second : 0);
    rank_turbo_probe_rate.store(calibration.rank_turbo.passed ?
                                calibration.rank_turbo.attempts_per_second : 0);
    fast_probe_rate.store(calibration.fast.passed ?
                          calibration.fast.attempts_per_second : 0);
    turbo_probe_rate.store(calibration.turbo.passed ?
                           calibration.turbo.attempts_per_second : 0);
    ultra_probe_rate.store(calibration.ultra.passed ?
                           calibration.ultra.attempts_per_second : 0);
    fast_diagnostic_passed_flag.store(
            calibration.fast.passed || calibration.rank_fast.passed);
    fast_can_cohort_passed.store(calibration.fast.passed);
    turbo_can_cohort_passed.store(calibration.turbo.passed);
    ultra_can_cohort_passed.store(calibration.ultra.passed);
    fast_rank_cohort_passed.store(calibration.rank_fast.passed);
    medium_rank_cohort_passed.store(
            calibration.selected_rank_rmt_idle_ns == p2_pacing::MediumRmtIdleNs &&
            calibration.rank_medium.passed);
    healthy_rank_pacing_tier.store(calibrated_rank_tier);
    auto_rank_pacing_tier.store(auto_recommended_rank_tier);
    healthy_pacing_tier.store(calibrated_brute_tier);
    manual_pacing_preference.store(manual_preference);
    pacing_fallbacks.store(0);
    worker_elapsed_base_us = resume ? checkpoint.activeElapsedUs : 0;
    worker_elapsed_known = resume ? checkpoint.elapsedKnown : true;
    worker_confirmed = confirm_same_cem;
    stop_requested.store(false);
    worker_running.store(true);
    // The first journal commit can nest worker, search, reporting-store,
    // journal-save, and readback frames beyond 18 KiB. Keep a measured margin
    // so the task does not reset native USB after a successful preflight.
    if (xTaskCreate(worker, "p2_search", 24576, nullptr, 7, nullptr) != pdPASS) {
        worker_running.store(false);
        portENTER_CRITICAL(&status_mux);
        live_status.running = false;
        live_status.pacing_calibrated = false;
        portEXIT_CRITICAL(&status_mux);
        return release_after_start(StartCode::TaskCreateFailed);
    }
    return StartCode::Started;
#endif
}

bool request_stop() {
    if (!worker_running.load()) return false;
    stop_requested.store(true);
    portENTER_CRITICAL(&status_mux);
    live_status.stopping = true;
    portEXIT_CRITICAL(&status_mux);
    return true;
}

void set_fast_diagnostic_passed(bool passed) {
    if (worker_running.load()) return;
    fast_diagnostic_passed_flag.store(passed);
    fast_can_cohort_passed.store(false);
    turbo_can_cohort_passed.store(false);
    ultra_can_cohort_passed.store(false);
    fast_rank_cohort_passed.store(false);
    medium_rank_cohort_passed.store(false);
    if (!passed) {
        safe_probe_rate.store(0);
        rank_fast_probe_rate.store(0);
        rank_medium_probe_rate.store(0);
        rank_turbo_probe_rate.store(0);
        fast_probe_rate.store(0);
        turbo_probe_rate.store(0);
        ultra_probe_rate.store(0);
        activate_rank_pace(p2_pacing::SafeSpacingUs,
                           p2_pacing::SafeRmtIdleNs);
        activate_brute_pace(p2_pacing::SafeSpacingUs,
                            p2_pacing::SafeRmtIdleNs);
        portENTER_CRITICAL(&status_mux);
        live_status.pacing_calibrated = false;
        portEXIT_CRITICAL(&status_mux);
    }
}

void clear_speed_state() {
    if (worker_running.load()) return;
    // A connection-mode change or module swap must start from Auto; no pace
    // or manual preference from the previous physical CEM may carry across.
    fast_diagnostic_passed_flag.store(false);
    fast_can_cohort_passed.store(false);
    turbo_can_cohort_passed.store(false);
    ultra_can_cohort_passed.store(false);
    fast_rank_cohort_passed.store(false);
    medium_rank_cohort_passed.store(false);
    healthy_rank_pacing_tier.store(0);
    healthy_pacing_tier.store(0);
    manual_pacing_preference.store(-1);
    activate_rank_pace(p2_pacing::SafeSpacingUs,
                       p2_pacing::SafeRmtIdleNs);
    activate_brute_pace(p2_pacing::SafeSpacingUs,
                        p2_pacing::SafeRmtIdleNs);
    pacing_fallbacks.store(0);
    safe_probe_rate.store(0);
    rank_fast_probe_rate.store(0);
    rank_medium_probe_rate.store(0);
    rank_turbo_probe_rate.store(0);
    fast_probe_rate.store(0);
    turbo_probe_rate.store(0);
    ultra_probe_rate.store(0);
    portENTER_CRITICAL(&status_mux);
    live_status.pacing_calibrated = false;
    live_status.pacing_fallbacks = 0;
    portEXIT_CRITICAL(&status_mux);
}

bool worker_idle() { return !worker_running.load(); }

PacingCode select_pacing(bool fast) {
    if (worker_running.load()) return PacingCode::Busy;
    return select_pacing_mode(fast ? PacingMode::Fast : PacingMode::Safe);
}

PacingCode select_pacing_mode(PacingMode mode) {
    const int8_t requested = mode == PacingMode::Safe ? 0 :
            mode == PacingMode::Fast ? 1 :
            mode == PacingMode::Turbo ? 2 : -1;
    portENTER_CRITICAL(&pacing_mux);
    const int8_t phase_healthy = current_phase.load() == p2_pacing::BrutePhase ?
            healthy_pacing_tier.load() :
            std::max(healthy_rank_pacing_tier.load(),
                     healthy_pacing_tier.load());
    if (!p2_pacing::canSelectTier(requested, phase_healthy,
                                  worker_running.load())) {
        portEXIT_CRITICAL(&pacing_mux);
        return PacingCode::DiagnosticRequired;
    }
    manual_pacing_preference.store(requested);
    // The worker reads the atomic spacing between trials for both Rank and
    // Brute without recreating FRAM state.
    activate_requested_paces();
    portEXIT_CRITICAL(&pacing_mux);
    return PacingCode::Set;
}

bool fast_pacing_selected() { return fast_pacing.load(); }
bool fast_diagnostic_passed() { return fast_diagnostic_passed_flag.load(); }

const char *pacing_code_name(PacingCode code) {
    switch (code) {
        case PacingCode::Set: return "";
        case PacingCode::Busy: return "busy";
        case PacingCode::DiagnosticRequired: return "p2_speed_diagnostic_required";
        case PacingCode::BruteCheckpointRequired: return "p2_brute_checkpoint_required";
        case PacingCode::StorageUnavailable: return "storage_unavailable";
    }
    return "unknown_error";
}

Status snapshot() {
    Status result;
    portENTER_CRITICAL(&status_mux);
    result = live_status;
    portEXIT_CRITICAL(&status_mux);
    result.rank_spacing_us = rank_spacing_us.load();
    result.rank_rmt_idle_ns = rank_rmt_idle_ns.load();
    result.brute_spacing_us = brute_spacing_us.load();
    result.brute_rmt_idle_ns = brute_rmt_idle_ns.load();
    result.pacing_fallbacks = pacing_fallbacks.load();
    result.expected_rank_rate_per_sec =
            result.rank_rmt_idle_ns == p2_pacing::TurboRmtIdleNs ?
                    rank_turbo_probe_rate.load() :
            result.rank_rmt_idle_ns == p2_pacing::MediumRmtIdleNs ?
                    rank_medium_probe_rate.load() :
            result.rank_rmt_idle_ns == p2_pacing::FastRmtIdleNs ?
                    rank_fast_probe_rate.load() : safe_probe_rate.load();
    result.expected_brute_rate_per_sec =
            result.brute_spacing_us == p2_pacing::UltraCanOnlySpacingUs ?
                    ultra_probe_rate.load() :
            result.brute_spacing_us == p2_pacing::TurboCanOnlySpacingUs ?
                    turbo_probe_rate.load() :
            result.brute_spacing_us == p2_pacing::FastCanOnlySpacingUs ?
                    fast_probe_rate.load() : safe_probe_rate.load();
    const int8_t requested = manual_pacing_preference.load();
    snprintf(result.pacing_requested, sizeof(result.pacing_requested), "%s",
             requested == 0 ? "safe" : requested == 1 ? "fast" :
             requested == 2 ? "turbo" : "auto");
    return result;
}

void clear_current_authorization() {
    portENTER_CRITICAL(&status_mux);
    live_status.current_session_verified = false;
    portEXIT_CRITICAL(&status_mux);
}

bool reveal(char out_pin[13], char out_module[18],
            RevealIdentity *out_identity) {
    if (!out_pin || !out_module || !storage_ready.load() || worker_running.load())
        return false;
    p2::Checkpoint checkpoint;
    if (p2_store.load(checkpoint) != p2::LoadStatus::Loaded ||
        checkpoint.stage != p2::CheckpointStage::Complete ||
        checkpoint.terminalStatus != p2::ResultStatus::Verified ||
        (!checkpoint.releaseVerified && checkpoint.sessionId != 0))
        return false;
    const p2_bench::Status live_bench = p2_bench::snapshot();
    char saved_module[18]{};
    copy_module(checkpoint.moduleIdentity, saved_module);
    const bool live_matches = live_bench.identified &&
        live_bench.identity_repeat_confirmed &&
        live_bench.part == checkpoint.livePart &&
        strcmp(live_bench.identity_fingerprint, saved_module) == 0;
    if (cem_fingerprint::token_namespace(saved_module) &&
        !cem_found_result::reveal_saved_id1(live_bench.identified,
                                           live_matches))
        return false;
    if (live_bench.identified &&
        (!checkpoint.livePart || live_bench.part != checkpoint.livePart))
        return false;
    for (uint8_t byte : checkpoint.pin)
        if (!p2::isBcd(byte)) return false;
    static constexpr char digits[] = "0123456789ABCDEF";
    for (int i = 0; i < 6; ++i) {
        out_pin[i * 2] = digits[checkpoint.pin[i] >> 4];
        out_pin[i * 2 + 1] = digits[checkpoint.pin[i] & 0xF];
    }
    out_pin[12] = 0;
    copy_module(checkpoint.moduleIdentity, out_module);
    if (!out_module[0]) return false;
    if (out_identity)
        *out_identity = reveal_identity_from_checkpoint(checkpoint);
    return true;
}

const char *start_code_name(StartCode code) {
    switch (code) {
        case StartCode::Started: return "";
        case StartCode::VerifiedDuringPreflight: return "";
        case StartCode::FeatureDisabled: return "p2_search_not_validated";
        case StartCode::Busy: return "busy";
        case StartCode::StorageUnavailable: return "storage_unavailable";
        case StartCode::InvalidModule: return "invalid_module_label";
        case StartCode::CheckpointExists: return "checkpoint_exists_use_resume";
        case StartCode::NoCheckpoint: return "no_checkpoint";
        case StartCode::CorruptCheckpoint: return "p2_checkpoint_corrupt";
        case StartCode::ModuleMismatch: return "module_mismatch";
        case StartCode::GeneratedModuleResumeBlocked:
            return "physical_module_label_required_for_resume";
        case StartCode::ConfirmationRequired: return "confirm_same_cem_required";
        case StartCode::AlreadyComplete: return "already_complete";
        case StartCode::IdentityFailed: return "p2_identity_failed";
        case StartCode::FingerprintUnavailable:
            return "identity_fingerprint_unavailable";
        case StartCode::FingerprintMismatch:
            return "identity_fingerprint_mismatch";
        case StartCode::TimingFailed: return "p2_timing_preflight_failed";
        case StartCode::PreflightPositiveUnconfirmed:
            return "p2_preflight_positive_unconfirmed";
        case StartCode::PreflightVerifiedSaveFailed:
            return "p2_preflight_verified_save_failed";
        case StartCode::P3ModuleDetected: return "p3_module_detected_on_p2";
        case StartCode::Obd2BusNotQuiet:
            return "obd2_bus_woke_close_doors_and_resume";
        case StartCode::VerifiedCheckpointProtected: return "verified_pin_checkpoint_protected";
        case StartCode::CheckpointClearFailed: return "p2_checkpoint_clear_failed";
        case StartCode::TaskCreateFailed: return "p2_task_create_failed";
        case StartCode::LivePartMismatch: return "p2_live_part_mismatch";
        case StartCode::ExpectedPartMismatch: return "p2_part_changed";
        case StartCode::CheckpointProfileMismatch: return "p2_checkpoint_profile_mismatch";
        case StartCode::CemTypeMismatch: return "p2_checkpoint_cem_type_mismatch";
        case StartCode::InvalidShuffle: return "invalid_p2_shuffle";
        case StartCode::CheckpointShuffleMismatch:
            return "p2_checkpoint_shuffle_mismatch";
        case StartCode::ConnectionModeMismatch:
            return "p2_checkpoint_connection_mode_mismatch";
        case StartCode::RankProfileMismatch:
            return "p2_checkpoint_rank_profile_mismatch";
        case StartCode::ReleaseFailed: return "p2_transport_release_failed";
        case StartCode::TurboRequiresReset: return "p2_turbo_requires_start0";
        case StartCode::TurboNotEnabled: return "p2_turbo_experimental_disabled";
        case StartCode::SearchPacingMismatch: return "p2_checkpoint_search_pacing_mismatch";
        case StartCode::ArchiveRequired: return "p2_checkpoint_archive_required";
    }
    return "unknown_error";
}

} // namespace p2_app
