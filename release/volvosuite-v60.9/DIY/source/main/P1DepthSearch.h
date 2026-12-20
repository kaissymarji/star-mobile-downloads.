// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1DepthJournal.h"
#include "P1DepthPolicy.h"
#include "P1DepthProgressive.h"
#include "P1DepthReset.h"
#include "P1Shuffle.h"
#include "p1_protocol.hpp"

#include <array>
#include <cstdint>

namespace p1_depth_app {

constexpr char ProfileId[] = "P1-DEPTH-S2";
constexpr char BranchProfileId[] = "P1-BRANCH-S1";
constexpr uint32_t RankSpacingUs = 2500;
constexpr uint32_t SafeSweepSpacingUs = 2500;
constexpr uint32_t FastSweepSpacingUs = 250;
constexpr uint32_t TurboRankSpacingUs = 80;
constexpr uint32_t TurboSweepSpacingUs = 0;
constexpr uint32_t LegacyRankSpacingUs = 5000;
constexpr uint32_t LegacyFastSpacingUs = 1000;
constexpr uint32_t RankCallsPerPosition =
    p1_depth_progressive::ProgressiveRankCallsPerPosition;
constexpr uint32_t LegacyRankCallsPerPosition = 400000;
constexpr uint32_t MaxRankSecondsPerPosition = 3600;
constexpr uint32_t MaxSuffixSlice = p1_depth::MaxUniquePerSession;

enum class State : uint8_t {
    Idle, Starting, Ranking, Sweeping, Incomplete, Found,
    PrefixExhausted, Exhausted, Inconclusive, Stopping, Cancelled, Error
};
// A depth-three legacy single-prefix sweep reports only that prefix as
// exhausted. A Top-K beam/tree has exhausted its selected plan after its last
// leaf, even when that leaf uses a three-byte prefix.
constexpr State sweep_terminal_state(bool all_space, bool more_prefix,
        bool planned_paths, uint8_t depth) {
    if (!all_space || more_prefix) return State::Incomplete;
    return planned_paths || depth == 2 ?
        State::Exhausted : State::PrefixExhausted;
}
// A bus-positive PIN is publishable only after checked transport release and
// both durable Found records have been written and read back.
constexpr bool terminal_found_publishable(bool release_ok,
        bool positive_verified, bool pin_sidecar_saved,
        bool found_header_committed) {
    return release_ok && positive_verified && pin_sidecar_saved &&
           found_header_committed;
}
enum class RankPacing : uint8_t { Auto = 0, Safe = 1, Fast = 2, Turbo = 3 };
struct Config {
    uint32_t expected_part = 0; // Optional, never an allowlist.
    bool manual_shuffle = false;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char module_id[18]{}; // Auto-generated from live part+nonce when blank.
    bool obd2 = false;
    uint8_t requested_depth = 0; // 0=Auto, 2=skip B2 rank, 3=try B2.
    RankPacing rank_pacing = RankPacing::Auto;
    uint32_t max_suffix_requests = MaxSuffixSlice;
    bool auto_continue = true; // Explicit bounded diagnostic slices disable this.
    bool legacy_profile = false; // Resume pre-beam P1S5 fingerprints only.
    bool legacy_beam_profile = false; // Resume P1B6 fingerprints only.
    bool legacy_v7_tree_profile = false; // Resume 400k-call v7 P1B7 checkpoints.
    bool legacy_v8_tree_profile = false; // Resume v57 without adaptive shortcut.
    bool discard_unarchived = false; // Explicit host confirmation for shared P1 FRAM.
};
struct BranchConfig {
    Config search{};
    uint32_t origin_session_id = 0;
    char origin_profile_id[17]{};
    uint32_t origin_profile_fingerprint = 0;
    uint8_t depth = 0;
    std::array<uint8_t, 3> prefix{}; // Explicit packed BCD logical B0/B1/B2.
};
struct RankSummary {
    bool complete = false;
    bool confident = false;
    uint8_t leader = 0;
    std::array<uint8_t, 2> pass_leaders{};
    std::array<uint8_t, p1_depth::RankedAlternates> top_candidates{};
    std::array<std::array<uint8_t, p1_depth::RankedAlternates>, 2>
        pass_top_candidates{};
    uint8_t top_candidates_count = 0;
    std::array<uint8_t, 2> leader_pass_rank{};
    std::array<uint8_t, 2> pass_near_tie_count{};
    uint8_t top3_overlap_count = 0;
    uint8_t near_tie_count = 0;
    double pooled_margin_us = 0;
    p1_depth::RankReason reason = p1_depth::RankReason::InvalidEvidence;
    double min_lower_margin_us = 0;
};
inline RankSummary restored_rank_selection(uint8_t selected) {
    RankSummary row{};
    row.complete = true;
    row.confident = false;
    row.leader = selected;
    row.top_candidates[0] = selected;
    row.top_candidates_count = 1;
    row.reason = p1_depth::RankReason::RestoredSelection;
    return row;
}
struct Status {
    State state = State::Idle;
    uint32_t session_id = 0;
    uint32_t part = 0;
    char module_id[18]{};
    char profile_id[17]{};
    uint32_t profile_fingerprint = 0;
    bool branch_mode = false;
    uint32_t origin_session_id = 0;
    char origin_profile_id[17]{};
    uint32_t origin_profile_fingerprint = 0;
    std::array<uint8_t, 3> branch_prefix{};
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char shuffle_source[10]{};
    char conn_mode[6]{};
    uint8_t requested_depth = 0;
    uint8_t active_depth = 0;
    bool beam_active = false;
    uint8_t beam_stage = 0; // 1=B1, 2=B2, 3=depth2, 4=depth3.
    uint8_t beam_cursor = 0, beam_count = 0;
    RankPacing rank_pacing_requested = RankPacing::Auto;
    uint32_t rank_spacing_us = RankSpacingUs;
    char fallback_reason[48]{};
    uint8_t rank_position = 0;
    uint16_t rank_completed_cells = 0;
    uint32_t rank_calls_per_position = RankCallsPerPosition;
    uint8_t rank_evidence_mask = 0;
    std::array<uint32_t, 3> rank_run_generation{};
    std::array<uint32_t, 3> rank_run_seed{};
    std::array<std::array<uint8_t, 2>, 3> rank_prefix{};
    std::array<RankSummary, 3> rank{};
    uint32_t suffix_index = 0;
    uint32_t suffix_total = 0;
    uint32_t suffix_budget = 0;
    uint32_t suffix_slice_attempted = 0;
    uint64_t authorization_calls = 0;
    uint64_t saved_attempts_minimum = 0;
    bool attempts_exact = true;
    uint32_t capture_faults = 0;
    uint32_t capture_retries = 0;
    char last_capture_fault[32]{};
    uint32_t association_faults = 0;
    uint32_t can_faults = 0;
    uint32_t unexpected_frames = 0;
    uint32_t nonstandard_replies = 0;
    uint32_t pacing_fallbacks = 0;
    uint32_t sweep_spacing_us = SafeSweepSpacingUs;
    bool fast_calibrated = false;
    bool positive_observed = false;
    bool pin_verified = false;
    bool found_hydrated = false;
    bool current_authorization_verified = false;
    p1_wire::Pin wire_pin{};
    p1_wire::Pin logical_pin{};
    bool checkpoint_resumable = false;
    uint32_t checkpoint_generation = 0;
    bool can_released = false;
    bool release_fault = false;
    bool exit_tx_fault = false;
    uint8_t exit_frames_queued = 0;
    uint8_t exit_tx_errors = 0;
    uint32_t elapsed_seconds = 0;
    uint32_t live_rate = 0;
    char fault[64]{};
    char lockout[64]{};
};

bool start(const Config &requested, uint32_t *session_id);
bool resume(const Config &requested, uint32_t session_id,
            uint32_t profile_fingerprint);
bool start_branch(const BranchConfig &requested, uint32_t *session_id);
bool resume_branch(const BranchConfig &requested, uint32_t session_id,
                   uint32_t profile_fingerprint);
bool request_cancel(uint32_t session_id);
bool running();
void set_led_tick(void (*tick)());
bool archive_import_pending();
Status snapshot();
void clear_current_authorization();
enum class RankPageCode : uint8_t {
    Available, Unavailable, ContextChanged
};
RankPageCode rank_page(uint32_t session_id, uint8_t position, uint8_t page,
                       uint32_t expected_run_generation,
                       uint32_t expected_run_seed,
                       std::array<p1_depth::CandidateEvidence, 5> *out);
bool checkpoint_info(p1_depth_journal::Record *out,
                     uint32_t *generation);
p1_depth_reset::Code reset_checkpoint(uint32_t part, const char *module_id,
        uint32_t session_id, const char *profile_id,
        uint32_t profile_fingerprint);
constexpr uint16_t ArchivePageBytes = 128;
struct ArchivePage {
    uint32_t part = 0, session_id = 0, fingerprint = 0;
    uint32_t generation = 0, record_crc = 0;
    uint16_t total_bytes = 0, offset = 0;
    uint8_t page_bytes = 0;
    char module_id[18] = {}, profile_id[17] = {};
    char conn_mode[8] = {};
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    bool contains_verified_pin = false, resumable = false;
    char hex[ArchivePageBytes * 2 + 1] = {};
};
enum class ArchiveCode : uint8_t {
    Ok, Busy, StorageUnavailable, NoCheckpoint, InvalidRequest,
    Mismatch, Incomplete, IdentityFailed, ModeMismatch, ReleaseFailed,
    WriteFailed,
};
ArchiveCode archive_page(uint16_t page, ArchivePage &out);
ArchiveCode archive_ack(uint32_t generation, uint32_t record_crc);
bool archive_replacement_allowed(bool discard_unarchived);
ArchiveCode archive_begin(uint32_t part, const char *module_id,
        uint32_t session_id, const char *profile_id, uint32_t fingerprint,
        const p1_shuffle::Shuffle &shuffle, uint16_t total_bytes,
        uint32_t record_crc, bool same_cem, bool discard_unarchived);
ArchiveCode archive_chunk(uint16_t offset, const char *hex);
ArchiveCode archive_commit(p1_depth_journal::Record *out);
void archive_cancel();
const char *archive_code_name(ArchiveCode code);
bool reveal_verified(uint32_t session_id, p1_wire::Pin *out_wire);
const char *state_name(State state);
const char *rank_reason_name(p1_depth::RankReason reason);

} // namespace p1_depth_app
