// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1DepthSearch.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace p1_depth_usb {

inline const char *boolean(bool value) { return value ? "true" : "false"; }
inline const char *pacing(p1_depth_app::RankPacing value) {
    switch (value) {
        case p1_depth_app::RankPacing::Auto: return "auto";
        case p1_depth_app::RankPacing::Safe: return "safe";
        case p1_depth_app::RankPacing::Fast: return "fast";
        case p1_depth_app::RankPacing::Turbo: return "turbo";
    }
    return "invalid";
}
inline const char *depth(unsigned value) {
    return value == 2 ? "2" : value == 3 ? "3" : "auto";
}

inline bool status_json(char *out, size_t capacity, const char *op,
                        const p1_depth_app::Status &s,
                        bool live_identified,
                        bool can_ready, bool rmt_ready,
                        bool programming_mode) {
    if (!out || !capacity || !op) return false;
    const bool identified = live_identified && s.part != 0;
    const bool shuffle_confirmed = s.part != 0;
    const bool ranking = s.state == p1_depth_app::State::Ranking;
    const bool sweeping = s.state == p1_depth_app::State::Sweeping;
    const uint32_t cur_spacing = ranking ? s.rank_spacing_us : s.sweep_spacing_us;
    const char *active_pacing = !ranking && !sweeping ? "pending" :
        cur_spacing <= p1_depth_app::TurboRankSpacingUs ? "turbo" :
        cur_spacing <= p1_depth_app::LegacyFastSpacingUs ? "fast" : "safe";
    const int n = std::snprintf(out, capacity,
        "{\"proto\":1,\"op\":\"%s\",\"platform\":\"p1\","
        "\"p1DepthCapable\":true,\"searchProfile\":\"depth\","
        "\"searchState\":\"%s\",\"sessionId\":%lu,"
        "\"moduleId\":\"%s\",\"profileId\":\"%s\","
        "\"profileFingerprint\":%lu,\"part\":%lu,"
        "\"branchMode\":%s,\"originRankSessionId\":%lu,"
        "\"originProfileId\":\"%s\","
        "\"originProfileFingerprint\":%lu,"
        "\"branchPrefix\":[%u,%u,%u],"
        "\"identified\":%s,\"connMode\":\"%s\","
        "\"shuffle\":[%u,%u,%u,%u,%u,%u],"
        "\"shuffleConfirmed\":%s,\"shuffleSource\":\"%s\","
        "\"prefixDepthRequested\":\"%s\",\"prefixDepthActive\":%u,"
        "\"fallbackReason\":\"%s\","
        "\"beamActive\":%s,\"beamStage\":%u,"
        "\"beamCursor\":%u,\"beamCount\":%u,"
        "\"rankPosition\":%u,"
        "\"rankCompletedCells\":%u,\"rankCallsPerPosition\":%lu,"
        "\"rankEvidenceMask\":%u,"
        "\"rankRunGeneration\":[%lu,%lu,%lu],"
        "\"rankRunSeed\":[%lu,%lu,%lu],"
        "\"rankPrefix\":[[%u,%u],[%u,%u],[%u,%u]],"
        "\"rankConfident\":[%s,%s,%s],"
        "\"rankTop3\":[[%u,%u,%u],[%u,%u,%u],[%u,%u,%u]],"
        "\"rankPassTop3\":[[[%u,%u,%u],[%u,%u,%u]],"
        "[[%u,%u,%u],[%u,%u,%u]],[[%u,%u,%u],[%u,%u,%u]]],"
        "\"rankTopCount\":[%u,%u,%u],"
        "\"rankNearTieCount\":[%u,%u,%u],"
        "\"rankTop3OverlapCount\":[%u,%u,%u],"
        "\"rankPassNearTieCount\":[[%u,%u],[%u,%u],[%u,%u]],"
        "\"rankPassRanks\":[[%u,%u],[%u,%u],[%u,%u]],"
        "\"rankPooledMarginUs\":[%.5f,%.5f,%.5f],"
        "\"rankDecision\":[\"%s\",\"%s\",\"%s\"],"
        "\"suffixIndex\":%lu,\"suffixTotal\":%lu,"
        "\"suffixBudget\":%lu,\"suffixSliceAttempted\":%lu,"
        "\"authorizationCalls\":%llu,"
        "\"savedAttempts\":%llu,\"attemptsExact\":%s,"
        "\"totalElapsedSec\":%lu,\"liveRate\":%lu,\"rate\":%lu,"
        "\"pacingRequested\":\"%s\","
        "\"pacingActive\":\"%s\","
        "\"pacingControl\":\"%s\","
        "\"rankSpacingUs\":%lu,\"sweepSpacingUs\":%lu,"
        "\"fastCalibrated\":%s,\"pacingFallbacks\":%lu,"
        "\"captureFaults\":%lu,\"captureRetries\":%lu,"
        "\"lastCaptureFault\":\"%s\",\"associationFaults\":%lu,"
        "\"canFaults\":%lu,\"unexpectedFrames\":%lu,"
        "\"nonstandardReplies\":%lu,"
        "\"positiveObserved\":%s,\"pinVerified\":%s,"
        "\"foundHydrated\":%s,"
        "\"pinCurrentAuthorizationVerified\":%s,"
        "\"checkpoint\":%s,\"checkpointResumable\":%s,"
        "\"checkpointGeneration\":%lu,"
        "\"checkpointModule\":\"%s\",\"checkpointPart\":%lu,"
        "\"checkpointSessionId\":%lu,"
        "\"checkpointProfileId\":\"%s\","
        "\"checkpointProfileFingerprint\":%lu,"
        "\"checkpointPrefixDepthRequested\":\"%s\","
        "\"checkpointPacingRequested\":\"%s\","
        "\"checkpointShuffle\":[%u,%u,%u,%u,%u,%u],"
        "\"canReady\":%s,\"rmtReady\":%s,"
        "\"programmingMode\":%s,\"canReleased\":%s,"
        "\"exitTxFault\":%s,\"releaseFault\":%s,"
        "\"exitFramesQueued\":%u,\"exitTxErrors\":%u,"
        "\"fault\":\"%s\",\"lockout\":\"%s\"}",
        op, p1_depth_app::state_name(s.state),
        static_cast<unsigned long>(s.session_id),
        s.module_id, s.profile_id,
        static_cast<unsigned long>(s.profile_fingerprint),
        static_cast<unsigned long>(s.part),
        boolean(s.branch_mode),
        static_cast<unsigned long>(s.origin_session_id),
        s.origin_profile_id,
        static_cast<unsigned long>(s.origin_profile_fingerprint),
        static_cast<unsigned>(p1_depth::ordinal(s.branch_prefix[0])),
        static_cast<unsigned>(p1_depth::ordinal(s.branch_prefix[1])),
        static_cast<unsigned>(p1_depth::ordinal(s.branch_prefix[2])),
        boolean(identified), s.conn_mode,
        s.shuffle[0], s.shuffle[1], s.shuffle[2],
        s.shuffle[3], s.shuffle[4], s.shuffle[5],
        boolean(shuffle_confirmed), s.shuffle_source,
        depth(s.requested_depth), s.active_depth, s.fallback_reason,
        boolean(s.beam_active), s.beam_stage, s.beam_cursor, s.beam_count,
        s.rank_position, s.rank_completed_cells,
        static_cast<unsigned long>(s.rank_calls_per_position),
        s.rank_evidence_mask,
        static_cast<unsigned long>(s.rank_run_generation[0]),
        static_cast<unsigned long>(s.rank_run_generation[1]),
        static_cast<unsigned long>(s.rank_run_generation[2]),
        static_cast<unsigned long>(s.rank_run_seed[0]),
        static_cast<unsigned long>(s.rank_run_seed[1]),
        static_cast<unsigned long>(s.rank_run_seed[2]),
        p1_depth::ordinal(s.rank_prefix[0][0]),
        p1_depth::ordinal(s.rank_prefix[0][1]),
        p1_depth::ordinal(s.rank_prefix[1][0]),
        p1_depth::ordinal(s.rank_prefix[1][1]),
        p1_depth::ordinal(s.rank_prefix[2][0]),
        p1_depth::ordinal(s.rank_prefix[2][1]),
        boolean(s.rank[0].confident), boolean(s.rank[1].confident),
        boolean(s.rank[2].confident),
        s.rank[0].top_candidates[0], s.rank[0].top_candidates[1],
        s.rank[0].top_candidates[2],
        s.rank[1].top_candidates[0], s.rank[1].top_candidates[1],
        s.rank[1].top_candidates[2],
        s.rank[2].top_candidates[0], s.rank[2].top_candidates[1],
        s.rank[2].top_candidates[2],
        s.rank[0].pass_top_candidates[0][0],
        s.rank[0].pass_top_candidates[0][1],
        s.rank[0].pass_top_candidates[0][2],
        s.rank[0].pass_top_candidates[1][0],
        s.rank[0].pass_top_candidates[1][1],
        s.rank[0].pass_top_candidates[1][2],
        s.rank[1].pass_top_candidates[0][0],
        s.rank[1].pass_top_candidates[0][1],
        s.rank[1].pass_top_candidates[0][2],
        s.rank[1].pass_top_candidates[1][0],
        s.rank[1].pass_top_candidates[1][1],
        s.rank[1].pass_top_candidates[1][2],
        s.rank[2].pass_top_candidates[0][0],
        s.rank[2].pass_top_candidates[0][1],
        s.rank[2].pass_top_candidates[0][2],
        s.rank[2].pass_top_candidates[1][0],
        s.rank[2].pass_top_candidates[1][1],
        s.rank[2].pass_top_candidates[1][2],
        s.rank[0].top_candidates_count,
        s.rank[1].top_candidates_count,
        s.rank[2].top_candidates_count,
        s.rank[0].near_tie_count, s.rank[1].near_tie_count,
        s.rank[2].near_tie_count,
        s.rank[0].top3_overlap_count, s.rank[1].top3_overlap_count,
        s.rank[2].top3_overlap_count,
        s.rank[0].pass_near_tie_count[0],
        s.rank[0].pass_near_tie_count[1],
        s.rank[1].pass_near_tie_count[0],
        s.rank[1].pass_near_tie_count[1],
        s.rank[2].pass_near_tie_count[0],
        s.rank[2].pass_near_tie_count[1],
        s.rank[0].leader_pass_rank[0], s.rank[0].leader_pass_rank[1],
        s.rank[1].leader_pass_rank[0], s.rank[1].leader_pass_rank[1],
        s.rank[2].leader_pass_rank[0], s.rank[2].leader_pass_rank[1],
        s.rank[0].pooled_margin_us, s.rank[1].pooled_margin_us,
        s.rank[2].pooled_margin_us,
        p1_depth_app::rank_reason_name(s.rank[0].reason),
        p1_depth_app::rank_reason_name(s.rank[1].reason),
        p1_depth_app::rank_reason_name(s.rank[2].reason),
        static_cast<unsigned long>(s.suffix_index),
        static_cast<unsigned long>(s.suffix_total),
        static_cast<unsigned long>(s.suffix_budget),
        static_cast<unsigned long>(s.suffix_slice_attempted),
        static_cast<unsigned long long>(s.authorization_calls),
        static_cast<unsigned long long>(s.saved_attempts_minimum),
        boolean(s.attempts_exact),
        static_cast<unsigned long>(s.elapsed_seconds),
        static_cast<unsigned long>(s.live_rate),
        static_cast<unsigned long>(s.live_rate),
        pacing(s.rank_pacing_requested),
        active_pacing,
        s.rank_pacing_requested == p1_depth_app::RankPacing::Auto ?
            "auto" : "manual",
        static_cast<unsigned long>(s.rank_spacing_us),
        static_cast<unsigned long>(s.sweep_spacing_us),
        boolean(s.fast_calibrated),
        static_cast<unsigned long>(s.pacing_fallbacks),
        static_cast<unsigned long>(s.capture_faults),
        static_cast<unsigned long>(s.capture_retries),
        s.last_capture_fault,
        static_cast<unsigned long>(s.association_faults),
        static_cast<unsigned long>(s.can_faults),
        static_cast<unsigned long>(s.unexpected_frames),
        static_cast<unsigned long>(s.nonstandard_replies),
        boolean(s.positive_observed), boolean(s.pin_verified),
        boolean(s.found_hydrated),
        boolean(s.current_authorization_verified),
        boolean(s.checkpoint_generation), boolean(s.checkpoint_resumable),
        static_cast<unsigned long>(s.checkpoint_generation),
        s.module_id, static_cast<unsigned long>(s.part),
        static_cast<unsigned long>(s.session_id), s.profile_id,
        static_cast<unsigned long>(s.profile_fingerprint),
        depth(s.requested_depth), pacing(s.rank_pacing_requested),
        s.shuffle[0], s.shuffle[1], s.shuffle[2],
        s.shuffle[3], s.shuffle[4], s.shuffle[5],
        boolean(can_ready), boolean(rmt_ready),
        boolean(programming_mode), boolean(s.can_released),
        boolean(s.exit_tx_fault), boolean(s.release_fault),
        s.exit_frames_queued, s.exit_tx_errors,
        s.fault, s.lockout);
    return n >= 0 && static_cast<size_t>(n) < capacity;
}

inline bool rank_page_json(char *out, size_t capacity,
                           const p1_depth_app::Status &s,
                           unsigned position, unsigned page,
                           const std::array<p1_depth::CandidateEvidence, 5> &rows) {
    if (!out || !capacity) return false;
    int used = std::snprintf(out, capacity,
        "{\"proto\":1,\"op\":\"p1depthrankpage\","
        "\"platform\":\"p1\",\"sessionId\":%lu,"
        "\"moduleId\":\"%s\",\"profileId\":\"%s\","
        "\"profileFingerprint\":%lu,\"part\":%lu,"
        "\"shuffle\":[%u,%u,%u,%u,%u,%u],"
        "\"checkpointGeneration\":%lu,"
        "\"rankRunGeneration\":%lu,\"rankRunSeed\":%lu,"
        "\"rankPrefix\":[%u,%u],"
        "\"position\":%u,\"page\":%u,\"available\":true,"
        "\"rows\":[",
        static_cast<unsigned long>(s.session_id), s.module_id,
        s.profile_id, static_cast<unsigned long>(s.profile_fingerprint),
        static_cast<unsigned long>(s.part),
        s.shuffle[0], s.shuffle[1], s.shuffle[2],
        s.shuffle[3], s.shuffle[4], s.shuffle[5],
        static_cast<unsigned long>(s.checkpoint_generation),
        static_cast<unsigned long>(s.rank_run_generation[position]),
        static_cast<unsigned long>(s.rank_run_seed[position]),
        p1_depth::ordinal(s.rank_prefix[position][0]),
        p1_depth::ordinal(s.rank_prefix[position][1]),
        position, page);
    if (used < 0 || static_cast<size_t>(used) >= capacity) return false;
    // Avoid the ESP newlib floating-point printf path in a live search.
    // The host still receives the same four-decimal JSON numbers.
    for (unsigned i = 0; i < rows.size(); ++i) {
        const auto &r = rows[i];
        int added = std::snprintf(out + used, capacity - used,
            "%s{\"candidate\":%u,\"blockScoresUs\":[",
            i ? "," : "", page * 5u + i);
        if (added < 0 || static_cast<size_t>(added) >= capacity - used)
            return false;
        used += added;
        for (unsigned block = 0; block < r.block_mean_us.size(); ++block) {
            const double score = r.block_mean_us[block];
            if (!p1_depth::finiteScore(score) ||
                score < -1000000000.0 || score > 1000000000.0)
                return false;
            const bool negative = score < 0;
            const double magnitude = negative ? -score : score;
            const uint64_t scaled = static_cast<uint64_t>(
                magnitude * 10000.0 + 0.5);
            added = std::snprintf(out + used, capacity - used,
                "%s%s%llu.%04llu", block ? "," : "",
                negative ? "-" : "",
                static_cast<unsigned long long>(scaled / 10000u),
                static_cast<unsigned long long>(scaled % 10000u));
            if (added < 0 || static_cast<size_t>(added) >= capacity - used)
                return false;
            used += added;
        }
        added = std::snprintf(out + used, capacity - used,
            "],\"complete\":%s}", boolean(r.completed_blocks == 4));
        if (added < 0 || static_cast<size_t>(added) >= capacity - used)
            return false;
        used += added;
    }
    const int added = std::snprintf(out + used, capacity - used,
                                    "],\"error\":\"\"}");
    return added >= 0 && static_cast<size_t>(added) < capacity - used;
}

} // namespace p1_depth_usb
