// SPDX-License-Identifier: GPL-3.0-only
#include "P1StatusJson.h"

#include "CemCore.h"
#include "CemFingerprintPolicy.h"
#include "CemFoundResultPolicy.h"
#include "CemGeneratedModulePolicy.h"
#include "P1AdaptiveRank.h"
#include "P1All100Rank.h"
#include "P1AltSearchApp.h"
#include "P1DepthJournal.h"
#include "P1DepthProfile.h"
#include "P1DepthSearch.h"
#include "P1DepthStatusCache.h"
#include "P1DepthUsbStatus.h"
#include "P1PacingPilot.h"
#include "P1PrefixSweep.h"
#include "P1S3Journal.h"
#include "p2_search.h"

#include <cstdio>
#include <cstring>

namespace p1_status_json {

void build_alt_status(char out[kStatusJsonCapacity], const char *op,
                      bool include_live_hex, const AltStatusContext &ctx) {
    const p2_bench::Status bench = p2_bench::snapshot();
    const p1_alt_app::Status search = p1_alt_app::snapshot();
    const p1_depth_app::Status depth = p1_depth_app::snapshot();
    const bool depth_id1_match = bench.identified &&
        cem_fingerprint::token_namespace(depth.module_id) &&
        bench.identity_repeat_confirmed && bench.part == depth.part &&
        strcmp(bench.identity_fingerprint, depth.module_id) == 0;
    const bool depth_matches_live = !bench.identified || !depth.part ||
        (bench.part == depth.part &&
         (!cem_fingerprint::token_namespace(depth.module_id) ||
          depth_id1_match));
    // After a reboot the direct-command route marker is gone, while a
    // committed P1S5 Found record can be hydrated from FRAM. Report that
    // verified result in the canonical P1 status fields as well as the
    // depth fields; otherwise clients can see a false legacy "idle" state.
    const bool hydrated_depth_found = !ctx.direct_depth_session_id &&
        depth.state == p1_depth_app::State::Found && depth.pin_verified &&
        depth.found_hydrated && depth_id1_match &&
        !search.has_pin && !ctx.session_pin_verified;
    const bool use_depth = depth_matches_live &&
        (hydrated_depth_found ||
         (ctx.direct_depth_session_id != 0 &&
          ctx.direct_depth_session_id == depth.session_id));
    const bool depth_running = use_depth &&
        (depth.state == p1_depth_app::State::Starting ||
         depth.state == p1_depth_app::State::Ranking ||
         depth.state == p1_depth_app::State::Sweeping ||
         depth.state == p1_depth_app::State::Stopping);
    const bool depth_found = use_depth &&
        depth.state == p1_depth_app::State::Found && depth.pin_verified;
    const bool search_bound_to_live = bench.identified &&
        (!search.part || bench.part == search.part) &&
        (!cem_fingerprint::token_namespace(search.module) ||
         (bench.identity_repeat_confirmed &&
          strcmp(bench.identity_fingerprint, search.module) == 0));
    const bool search_id1_match = search_bound_to_live &&
        cem_fingerprint::token_namespace(search.module) &&
        bench.identity_repeat_confirmed;
    const bool search_identity_conflict = bench.identified &&
        !search_bound_to_live;
    const bool search_checkpoint_bound =
        !cem_fingerprint::token_namespace(search.checkpoint_module) ||
        (bench.identified && bench.identity_repeat_confirmed &&
         bench.part == search.checkpoint_part &&
         strcmp(bench.identity_fingerprint,
                search.checkpoint_module) == 0);
    const uint32_t part = use_depth ? depth.part :
        bench.identified ? bench.part :
        ctx.session_pin_verified ? ctx.session_part :
        ctx.observed_mcu_part ? ctx.observed_mcu_part : search.part;
    const bool session_bound_to_live =
        cem_found_result::ram_pin_matches_current(bench.identified,
            ctx.session_part, bench.part, ctx.session_identity_fingerprint,
            bench.identity_repeat_confirmed, bench.identity_fingerprint);
    const bool session_has_pin = ctx.session_pin_verified &&
        ctx.session_part == part && session_bound_to_live;
    const bool session_only = session_has_pin &&
        (!search.has_pin || search_identity_conflict);
    const bool has_pin = use_depth ? depth_found :
        (search.has_pin && !search_identity_conflict &&
         cem_found_result::current_result_visible(
             search.found_hydrated, search_id1_match)) || session_has_pin;
    const bool session_id1_match = bench.identified &&
        session_bound_to_live && ctx.session_identity_fingerprint[0];
    const bool live_identity_confirmed = use_depth ? depth_id1_match :
        session_only ? session_id1_match : search_id1_match;
    const bool pin_current_authorization_verified = has_pin &&
        (use_depth ? depth.current_authorization_verified :
         session_only ? ctx.session_current_positive :
         search.current_authorization_verified);
    const char *pin_origin = !has_pin ? "none" :
        pin_current_authorization_verified ? "session_result" :
        "saved_checkpoint";
    const char *state = use_depth ?
        depth_found ? "found" :
        depth.state == p1_depth_app::State::Stopping ? "stopping" :
        depth_running ? "searching" :
        depth.state == p1_depth_app::State::Error ? "error" :
        depth.state == p1_depth_app::State::Idle ? "idle" : "stopped" :
        session_has_pin ? "found" :
        search_identity_conflict ? "identity_changed" :
        search.stopping ? "stopping" :
        search.running ? "searching" :
        has_pin ? "found" :
        search.checkpoint && search.phase == 5 ? "complete" :
        bench.identified ? "identified" : "idle";
    const char *search_state = use_depth ?
        depth_found ? "verified" : depth_running ? "running" : "idle" :
        session_has_pin ? "verified" :
        search_identity_conflict ? "idle" :
        search.stopping ? "stopping" :
        search.running ? "running" :
        has_pin ? "verified" : "idle";
    const bool live_mcu_observed = ctx.observed_mcu_part == part &&
        ctx.observed_mcu_id != 0;
    const bool supported_mcu = live_mcu_observed &&
        p1_wire::is_supported_mcu_part_id(ctx.observed_mcu_id);
    const char *memory_support = !live_mcu_observed ? "unconfirmed" :
        supported_mcu ? "supported" : "unsupported";
    const bool pending_for_part = bench.identified &&
        ctx.pending_shuffle_manual && ctx.pending_shuffle_part == part;
    // P1S5's saved order is reported in checkpointShuffle below. Once its
    // worker stops, a fresh Start uses the pending/default order rather than
    // silently inheriting a prior same-part module's saved permutation.
    const bool depth_order_active = use_depth && depth_running;
    const p1_shuffle::Selection selected = depth_order_active ?
        p1_shuffle::Selection{depth.shuffle,
            strcmp(depth.shuffle_source, "table") == 0,
            strcmp(depth.shuffle_source, "manual") == 0, true} :
        pending_for_part ?
        p1_shuffle::select(part, &ctx.pending_shuffle) :
        search.running && search.part && search_bound_to_live ?
        p1_shuffle::Selection{search.shuffle, search.known_part,
                              search.shuffle_overridden, true} :
        p1_shuffle::select(part);
    const char *shuffle_source = depth_order_active ? depth.shuffle_source :
        pending_for_part ? "manual_pending" :
        selected.overridden ? "override" :
        selected.known_part ? "table" : "default";
    const bool reveal_full = include_live_hex && has_pin && ctx.is_unlocked;
    const uint8_t visible = use_depth || !include_live_hex ? 0 :
        !session_only && search.has_pin && search_bound_to_live ?
            (reveal_full ? 0x3f : 0) :
        session_only ? 0 :
        static_cast<uint8_t>(search.locked_mask | search.active_mask);
    char live_hex[13]{};
    static constexpr char digits[] = "0123456789ABCDEF";
    for (unsigned i = 0; i < 6; ++i) {
        const uint8_t value = reveal_full && ctx.session_pin_verified &&
            !search.running ?
            ctx.session_pin[i] :
            visible & (1u << i) ? search.display_pin[i] : 0;
        live_hex[2 * i] = digits[value >> 4];
        live_hex[2 * i + 1] = digits[value & 15];
    }
    const char *dump_kind = ctx.dump_kind ? ctx.dump_kind : "";
    const char *active_error = ctx.error_code[0] &&
            strcmp(ctx.error_code, "fram_unready") != 0 ? ctx.error_code :
            search.error[0] ? search.error : "";
    uint8_t depth_locked_mask = 0;
    for (unsigned i = 0; use_depth && i < 3; ++i)
        if (depth.rank[i].complete)
            depth_locked_mask |= static_cast<uint8_t>(
                1u << depth.shuffle[i]);
    const unsigned depth_rank_index = depth.rank_position < 3 ?
        depth.rank_position : 2;
    const unsigned depth_phase = depth_found ? 4u :
        depth.state == p1_depth_app::State::Sweeping ? 3u :
        depth.state == p1_depth_app::State::Ranking ? 1u :
        depth.state == p1_depth_app::State::Exhausted ? 5u : 0u;
    const uint8_t depth_active_mask = !use_depth ? 0 :
        depth.state == p1_depth_app::State::Ranking &&
        depth.rank_position < 3 ?
            static_cast<uint8_t>(1u << depth.shuffle[depth.rank_position]) :
        depth.state == p1_depth_app::State::Sweeping ?
            static_cast<uint8_t>(0x3fu & ~depth_locked_mask) : 0;
    const char *depth_active_pacing = !depth_running ? "pending" :
        (depth.state == p1_depth_app::State::Ranking ?
            depth.rank_spacing_us : depth.sweep_spacing_us) <=
                p1_depth_app::FastSweepSpacingUs ? "fast" : "safe";
    const char *depth_error = depth.fault[0] ? depth.fault : depth.lockout;
    const int written = snprintf(out, kStatusJsonCapacity,
        "{\"proto\":1,\"op\":\"%s\",\"platform\":\"p1\","
        "\"searchProfile\":\"%s\",\"connMode\":\"%s\","
        "\"platformSelected\":true,\"module\":\"CEM-P1\","
        "\"moduleLabel\":\"%s\",\"part\":%lu,\"identified\":%s,"
        "\"sessionId\":%lu,\"profileId\":\"%s\","
        "\"profileFingerprint\":%lu,"
        "\"canReady\":%s,\"rmtReady\":%s,\"programmingMode\":%s,"
        "\"storageReady\":%s,\"state\":\"%s\",\"search\":\"%s\","
        "\"checkpoint\":%s,\"checkpointResumable\":%s,"
        "\"checkpointGeneration\":%llu,"
        "\"checkpointPart\":%lu,\"checkpointModule\":\"%s\","
        "\"checkpointSessionId\":%lu,"
        "\"checkpointProfileId\":\"%s\","
        "\"checkpointProfileFingerprint\":%lu,"
        "\"checkpointShuffle\":[%u,%u,%u,%u,%u,%u],"
        "\"hasPin\":%s,\"p1SearchCapable\":%s,"
        "\"p1MemoryReadCapable\":%s,\"p1MemorySupport\":\"%s\","
        "\"p1MemoryMcuId\":\"0x%04X\",\"experimental\":true,"
        "\"phase\":%u,\"position\":%u,\"round\":%u,"
        "\"rankTop\":[%u,%u,%u,%u,%u],\"rankTopProvisional\":true,"
        "\"lockedMask\":%u,\"activeMask\":%u,\"signalLockPct\":0,"
        "\"attempts\":%llu,\"savedAttempts\":%llu,"
        "\"bruteIndex\":%lu,\"bruteTotal\":%lu,\"rate\":%lu,"
        "\"rankRemainingProbes\":%llu,\"expectedBruteRate\":0,"
        "\"totalElapsedSec\":%llu,\"elapsedKnown\":%s,"
        "\"pacingRequested\":\"%s\",\"pacingActive\":\"%s\","
        "\"pacingControl\":\"%s\",\"pacingCalibrated\":%s,"
        "\"pacingFallbacks\":%lu,\"dumpKind\":\"%s\",\"dumpDone\":%lu,"
        "\"dumpTotal\":%lu,\"p1Shuffle\":[%u,%u,%u,%u,%u,%u],"
        "\"shuffleSource\":\"%s\",\"knownPart\":%s,"
        "\"searchPart\":%lu,\"searchBoundToLive\":%s,"
        "\"liveIdentityConfirmed\":%s,\"pinOrigin\":\"%s\","
        "\"pinCurrentAuthorizationVerified\":%s,"
        "\"liveHex\":\"%s\",\"result\":\"%s\",\"error\":\"%s\"}",
        op, use_depth ? "depth" : "shuffled3",
        use_depth ? depth.conn_mode : ctx.conn_mode_name,
        use_depth ? depth.module_id :
            session_only ? ctx.session_module : search.module,
        static_cast<unsigned long>(part),
        bench.identified ? "true" : "false",
        static_cast<unsigned long>(use_depth ? depth.session_id :
                                   session_only ? 0 : search.session_id),
        use_depth ? depth.profile_id :
            !session_only && search.session_id ? p1_s3::ProfileId : "",
        static_cast<unsigned long>(use_depth ? depth.profile_fingerprint :
                                   !session_only && search.session_id ?
                                   p1_s3::ProfileFingerprint : 0),
        bench.can_ready ? "true" : "false",
        bench.rmt_ready ? "true" : "false",
        bench.programming_mode ? "true" : "false",
        use_depth || search.storage_ready ? "true" : "false",
        state, search_state,
        use_depth ? depth.checkpoint_resumable &&
            (!cem_fingerprint::token_namespace(depth.module_id) ||
             depth_id1_match) ? "true" : "false" :
            search.checkpoint ? "true" : "false",
        use_depth ? depth.checkpoint_resumable &&
            !cem_generated_module::p1(depth.module_id) ? "true" : "false" :
            search.checkpoint_resumable && search_checkpoint_bound ?
                "true" : "false",
        static_cast<unsigned long long>(use_depth ?
            depth.checkpoint_generation : search.checkpoint_generation),
        static_cast<unsigned long>(use_depth ?
            depth.checkpoint_resumable ? depth.part : 0 :
            search.checkpoint_part),
        use_depth ? depth.checkpoint_resumable ? depth.module_id : "" :
            search.checkpoint_module,
        static_cast<unsigned long>(use_depth ?
            depth.checkpoint_resumable ? depth.session_id : 0 :
            search.checkpoint_session_id),
        use_depth ? depth.checkpoint_resumable ? depth.profile_id : "" :
            search.checkpoint ? p1_s3::ProfileId : "",
        static_cast<unsigned long>(use_depth ?
            depth.checkpoint_resumable ? depth.profile_fingerprint : 0 :
            search.checkpoint ?
                                   p1_s3::ProfileFingerprint : 0),
        use_depth ? depth.shuffle[0] : search.checkpoint_shuffle[0],
        use_depth ? depth.shuffle[1] : search.checkpoint_shuffle[1],
        use_depth ? depth.shuffle[2] : search.checkpoint_shuffle[2],
        use_depth ? depth.shuffle[3] : search.checkpoint_shuffle[3],
        use_depth ? depth.shuffle[4] : search.checkpoint_shuffle[4],
        use_depth ? depth.shuffle[5] : search.checkpoint_shuffle[5],
        has_pin ? "true" : "false",
        (use_depth ? depth.part != 0 :
            bench.identified && part != 0 && search.storage_ready) ?
            "true" : "false",
        has_pin && !depth_running && !search.running && supported_mcu ?
            "true" : "false",
        memory_support, static_cast<unsigned>(live_mcu_observed ?
                                                ctx.observed_mcu_id : 0),
        use_depth ? depth_phase : session_only ? 4u : search.phase,
        use_depth ? static_cast<unsigned>(depth.rank_position) :
            session_only ? 0u : search.position,
        use_depth ? 0u : session_only ? 0u : search.round,
        use_depth ? depth.rank[depth_rank_index].top_candidates[0] :
            session_only ? 0u : search.rank_top[0],
        use_depth ? depth.rank[depth_rank_index].top_candidates[1] :
            session_only ? 0u : search.rank_top[1],
        use_depth ? depth.rank[depth_rank_index].top_candidates[2] :
            session_only ? 0u : search.rank_top[2],
        use_depth ? 0u : session_only ? 0u : search.rank_top[3],
        use_depth ? 0u : session_only ? 0u : search.rank_top[4],
        use_depth ? depth_locked_mask :
            session_only ? 0u : search.locked_mask,
        use_depth ? depth_active_mask :
            session_only ? 0u : search.active_mask,
        static_cast<unsigned long long>(use_depth ?
            depth.authorization_calls : session_only ? 0 : search.attempts),
        static_cast<unsigned long long>(use_depth ?
            depth.saved_attempts_minimum : search.saved_attempts),
        static_cast<unsigned long>(use_depth ? depth.suffix_index :
            session_only ? 0 : search.sweep_index),
        static_cast<unsigned long>(use_depth ? depth.suffix_total :
            1000000u),
        static_cast<unsigned long>(use_depth ? depth.live_rate :
            session_only ? 0 : search.rate_per_sec),
        static_cast<unsigned long long>(use_depth ? 0 :
            session_only ? 0 : search.rank_remaining_probes),
        static_cast<unsigned long long>(use_depth ? depth.elapsed_seconds :
            session_only ? 0 : search.total_elapsed_sec),
        use_depth || session_only || search.elapsed_known ? "true" : "false",
        use_depth ? p1_depth_usb::pacing(depth.rank_pacing_requested) :
            search.pacing_requested,
        use_depth ? depth_active_pacing : search.pacing_active,
        use_depth ? depth.rank_pacing_requested ==
            p1_depth_app::RankPacing::Auto ? "auto" : "manual" :
            strcmp(search.pacing_requested, "auto") == 0 ?
                "auto" : "manual",
        use_depth && depth.fast_calibrated ? "true" : "false",
        static_cast<unsigned long>(use_depth ? depth.pacing_fallbacks :
                                   search.pacing_fallbacks), dump_kind,
        static_cast<unsigned long>(ctx.dump_offset),
        static_cast<unsigned long>(ctx.dump_total),
        selected.shuffle[0], selected.shuffle[1], selected.shuffle[2],
        selected.shuffle[3], selected.shuffle[4], selected.shuffle[5],
        shuffle_source, selected.known_part ? "true" : "false",
        static_cast<unsigned long>(use_depth ? depth.part : search.part),
        (use_depth ? depth_id1_match :
         session_only ? session_id1_match : search_bound_to_live) ?
            "true" : "false",
        live_identity_confirmed ? "true" : "false",
        pin_origin,
        pin_current_authorization_verified ? "true" : "false",
        live_hex,
        use_depth ? p1_depth_app::state_name(depth.state) :
            session_has_pin ? "verified" : search.result,
        use_depth ? depth_error : active_error);
    if (written < 0 || written >= static_cast<int>(kStatusJsonCapacity))
        snprintf(out, kStatusJsonCapacity,
            "{\"proto\":1,\"op\":\"%s\",\"platform\":\"p1\","
            "\"state\":\"error\",\"error\":\"status_overflow\"}", op);
    if (ctx.append_identity) ctx.append_identity(out, kStatusJsonCapacity, op, bench);
}

// The legacy P1 status schema stays intact. Depth resume discovery is a
// separate namespace because the two workers use different FRAM records.

static p1_depth_status_cache::DiscoveryCache<p1_depth_journal::Record>
    p1DepthDiscoveryCache;

void invalidate_depth_discovery_cache() {
    p1DepthDiscoveryCache.invalidate();
}

void append_depth_discovery(char out[kStatusJsonCapacity],
                            uint32_t direct_depth_session_id,
                            bool all_other_workers_idle) {
    const size_t length = strlen(out);
    if (!length || length >= kStatusJsonCapacity || out[length - 1] != '}')
        return;
    const p1_depth_app::Status live = p1_depth_app::snapshot();
    const p2_bench::Status bench = p2_bench::snapshot();
    const bool depth_selected = direct_depth_session_id != 0 &&
        direct_depth_session_id == live.session_id &&
        (!bench.identified || !live.part || bench.part == live.part) &&
        (!cem_fingerprint::token_namespace(live.module_id) ||
         (bench.identified && bench.identity_repeat_confirmed &&
          strcmp(bench.identity_fingerprint, live.module_id) == 0));
    p1_depth_journal::Record saved{};
    uint32_t generation = 0;
    const bool depth_running = p1_depth_app::running();
    const bool cached = p1DepthDiscoveryCache.copy_if_current(
        depth_running, live.session_id, live.checkpoint_generation,
        saved, generation);
    const bool can_read = !depth_running && all_other_workers_idle;
    const bool has_saved = can_read &&
        (cached || p1_depth_app::checkpoint_info(&saved, &generation));
    if (has_saved && !cached)
        p1DepthDiscoveryCache.store(saved, generation);
    const bool branch_saved = has_saved &&
        p1_depth_journal::branch_mode(saved.requested_depth);
    const bool policy_resumable = has_saved &&
        p1_depth_profile::checkpoint_resumable(saved) &&
        !cem_generated_module::p1(saved.module_id);
    const bool depth_fingerprint_bound = has_saved &&
        cem_fingerprint::token_namespace(saved.module_id);
    const bool depth_identity_matches = !depth_fingerprint_bound ||
        (bench.identified && bench.identity_repeat_confirmed &&
         bench.part == saved.part &&
         strcmp(bench.identity_fingerprint, saved.module_id) == 0);
    const bool resumable = policy_resumable && !branch_saved &&
        depth_identity_matches;
    const bool branch_resumable = policy_resumable && branch_saved &&
        depth_identity_matches;
    const uint8_t requested_depth = has_saved ?
        p1_depth_journal::depth_value(saved.requested_depth) : 0;
    const auto requested_pacing = has_saved ?
        static_cast<p1_depth_app::RankPacing>(
            p1_depth_journal::pacing_value(saved.requested_depth)) :
        p1_depth_app::RankPacing::Auto;
    char suffix[1280]{};
    const int added = snprintf(suffix, sizeof(suffix),
        ",\"p1DepthCapable\":true,\"depthSearchState\":\"%s\","
        "\"depthSessionId\":%lu,\"depthCheckpoint\":%s,"
        "\"depthSelected\":%s,\"depthModuleId\":\"%s\","
        "\"depthPart\":%lu,\"depthProfileId\":\"%s\","
        "\"depthProfileFingerprint\":%lu,"
        "\"depthIdentityPending\":%s,\"depthConnMode\":\"%s\","
        "\"depthShuffle\":[%u,%u,%u,%u,%u,%u],"
        "\"depthCheckpointResumable\":%s,"
        "\"depthCheckpointIdentityState\":\"%s\","
        "\"depthCheckpointGeneration\":%lu,"
        "\"depthCheckpointModule\":\"%s\","
        "\"depthCheckpointPart\":%lu,"
        "\"depthCheckpointSessionId\":%lu,"
        "\"depthCheckpointProfileId\":\"%s\","
        "\"depthCheckpointProfileFingerprint\":%lu,"
        "\"depthCheckpointPrefixDepthRequested\":\"%s\","
        "\"depthCheckpointPacingRequested\":\"%s\","
        "\"depthCheckpointNextSuffix\":%lu,"
        "\"depthBeamActive\":%s,\"depthBeamStage\":%u,"
        "\"depthBeamCursor\":%u,\"depthBeamCount\":%u,"
        "\"depthCheckpointBranchMode\":%s,"
        "\"depthCheckpointBranchResumable\":%s,"
        "\"depthCheckpointOriginRankSessionId\":%lu,"
        "\"depthCheckpointOriginProfileFingerprint\":%lu,"
        "\"depthCheckpointBranchPrefix\":[%u,%u,%u],"
        "\"depthCheckpointShuffle\":[%u,%u,%u,%u,%u,%u]}",
        p1_depth_app::state_name(live.state),
        static_cast<unsigned long>(live.session_id),
        has_saved ? "true" : "false",
        depth_selected ? "true" : "false",
        depth_selected ? live.module_id : "",
        static_cast<unsigned long>(depth_selected ? live.part : 0),
        depth_selected ? live.profile_id : "",
        static_cast<unsigned long>(depth_selected ?
            live.profile_fingerprint : 0),
        depth_selected && !live.part ? "true" : "false",
        depth_selected ? live.conn_mode : "",
        depth_selected ? live.shuffle[0] : 0,
        depth_selected ? live.shuffle[1] : 1,
        depth_selected ? live.shuffle[2] : 2,
        depth_selected ? live.shuffle[3] : 3,
        depth_selected ? live.shuffle[4] : 4,
        depth_selected ? live.shuffle[5] : 5,
        resumable ? "true" : "false",
        !has_saved ? "none" :
            cem_generated_module::p1(saved.module_id) ?
            "automatic_session_label" : !depth_fingerprint_bound ?
            "manual_unverified" : !bench.identified ?
            "fingerprint_unobserved" : depth_identity_matches ?
            "fingerprint_match" : "fingerprint_mismatch_or_unavailable",
        static_cast<unsigned long>(generation),
        has_saved ? saved.module_id : "",
        static_cast<unsigned long>(has_saved ? saved.part : 0),
        static_cast<unsigned long>(has_saved ? saved.session_id : 0),
        has_saved ? saved.profile_id : "",
        static_cast<unsigned long>(has_saved ? saved.profile_fingerprint : 0),
        p1_depth_usb::depth(requested_depth),
        p1_depth_usb::pacing(requested_pacing),
        static_cast<unsigned long>(has_saved ? saved.next_suffix : 0),
        live.beam_active ? "true" : "false",
        live.beam_stage, live.beam_cursor, live.beam_count,
        branch_saved ? "true" : "false",
        branch_resumable ? "true" : "false",
        static_cast<unsigned long>(branch_saved ? saved.rank_seed : 0),
        static_cast<unsigned long>(branch_saved ? saved.score_crc : 0),
        has_saved ? p1_depth::ordinal(saved.prefix[0]) : 0,
        has_saved ? p1_depth::ordinal(saved.prefix[1]) : 0,
        branch_saved && saved.active_depth == 3 ?
            p1_depth::ordinal(saved.rank_position) : 0,
        has_saved ? saved.shuffle[0] : 0,
        has_saved ? saved.shuffle[1] : 1,
        has_saved ? saved.shuffle[2] : 2,
        has_saved ? saved.shuffle[3] : 3,
        has_saved ? saved.shuffle[4] : 4,
        has_saved ? saved.shuffle[5] : 5);
    if (added < 0 || static_cast<size_t>(added) >= sizeof(suffix) ||
        length - 1 + static_cast<size_t>(added) >= kStatusJsonCapacity)
        return;
    memcpy(out + length - 1, suffix, static_cast<size_t>(added) + 1);
}


const char *with_guardrail_metadata(const char *json,
                                    char out[kStatusJsonCapacity],
                                    size_t output_capacity,
                                    const GuardrailContext &ctx) {
    if (!json) return json;
    const size_t length = strlen(json);
    if (!length || length >= output_capacity || json[length - 1] != '}')
        return json;
    const p2_bench::Status bench = p2_bench::snapshot();
    const p1_alt_app::Status p1 = p1_alt_app::snapshot();
    const p2_app::Status p2 = p2_app::snapshot();
    char identity[18]{};
    const char *identity_source = "none";
    const char *pacing_requested = "auto";
    const char *pacing_active = "safe";
    const char *order = "uds";
    const char *order_source = "protocol";
    char selected_order[24]{};
    if (ctx.platform == Platform::P1 &&
        strstr(json, "\"op\":\"p1depth") != nullptr) {
        const p1_depth_app::Status depth = p1_depth_app::snapshot();
        const bool depth_live = depth.state == p1_depth_app::State::Starting ||
            depth.state == p1_depth_app::State::Ranking ||
            depth.state == p1_depth_app::State::Sweeping ||
            depth.state == p1_depth_app::State::Stopping;
        pacing_requested = p1_depth_usb::pacing(depth.rank_pacing_requested);
        pacing_active = depth.state == p1_depth_app::State::Sweeping ?
            (depth.sweep_spacing_us == p1_depth_app::FastSweepSpacingUs ?
                "fast" : "safe") :
            (depth.rank_spacing_us == p1_depth_app::FastSweepSpacingUs ?
                "fast" : "safe");
        order = "";
        order_source = "pending";
        if (depth_live && depth.part &&
            strstr(json, "\"part\":0") == nullptr) {
            snprintf(identity, sizeof(identity), "%lu",
                     static_cast<unsigned long>(depth.part));
            identity_source = "depth_live";
            snprintf(selected_order, sizeof(selected_order),
                     "%u,%u,%u,%u,%u,%u",
                     depth.shuffle[0], depth.shuffle[1], depth.shuffle[2],
                     depth.shuffle[3], depth.shuffle[4], depth.shuffle[5]);
            order = selected_order;
            order_source = depth.shuffle_source[0] ?
                           depth.shuffle_source : "depth_live";
        } else if (bench.identified && bench.part) {
            // An idle depth record's byte order belongs to its checkpoint.
            // Report the order a new Start would use on this live CEM.
            snprintf(identity, sizeof(identity), "%lu",
                     static_cast<unsigned long>(bench.part));
            identity_source = "last_verified";
            const bool pending = ctx.p1_pending_shuffle_manual &&
                ctx.p1_pending_shuffle_part == bench.part;
            const auto selected = pending ?
                p1_shuffle::select(bench.part, &ctx.p1_pending_shuffle) :
                p1_shuffle::select(bench.part);
            snprintf(selected_order, sizeof(selected_order),
                     "%u,%u,%u,%u,%u,%u", selected.shuffle[0],
                     selected.shuffle[1], selected.shuffle[2],
                     selected.shuffle[3], selected.shuffle[4],
                     selected.shuffle[5]);
            order = selected_order;
            order_source = pending ? "manual_pending" : "default";
        } else if (depth.part) {
            snprintf(identity, sizeof(identity), "%lu",
                     static_cast<unsigned long>(depth.part));
            identity_source = "checkpoint_record";
            order_source = "not_identified";
        }
    } else if (ctx.platform == Platform::P1 &&
        strstr(json, "\"op\":\"p1all100") != nullptr) {
        const p1_all100_rank::Status rank = p1_all100_rank::snapshot();
        pacing_requested = rank.spacing_us == 1000 ? "fast" : "safe";
        pacing_active = pacing_requested;
        order = "";
        order_source = "pending";
        if (rank.part && strstr(json, "\"part\":0") == nullptr) {
            snprintf(identity, sizeof(identity), "%lu",
                     static_cast<unsigned long>(rank.part));
            identity_source = "all100_live";
            snprintf(selected_order, sizeof(selected_order),
                     "%u,%u,%u,%u,%u,%u",
                     rank.shuffle[0], rank.shuffle[1], rank.shuffle[2],
                     rank.shuffle[3], rank.shuffle[4], rank.shuffle[5]);
            order = selected_order;
            order_source = rank.shuffle_source[0] ?
                           rank.shuffle_source : "all100_live";
        }
    } else if (ctx.platform == Platform::P1 &&
        strstr(json, "\"op\":\"p1pace") != nullptr) {
        const p1_pace_pilot::Status pilot = p1_pace_pilot::snapshot();
        pacing_requested = "paired_safe_fast_pilot";
        pacing_active = p1_pace_pilot::tier_name(pilot.active_tier);
        order = "";
        order_source = "pending";
        if (pilot.part && strstr(json, "\"part\":0") == nullptr) {
            snprintf(identity, sizeof(identity), "%lu",
                     static_cast<unsigned long>(pilot.part));
            identity_source = "pace_pilot_live";
            snprintf(selected_order, sizeof(selected_order),
                     "%u,%u,%u,%u,%u,%u",
                     pilot.shuffle[0], pilot.shuffle[1], pilot.shuffle[2],
                     pilot.shuffle[3], pilot.shuffle[4], pilot.shuffle[5]);
            order = selected_order;
            order_source = pilot.shuffle_source[0] ?
                           pilot.shuffle_source : "pace_pilot_live";
        }
    } else if (ctx.platform == Platform::P1 &&
        strstr(json, "\"op\":\"p1prefix") != nullptr) {
        const p1_prefix_sweep::Status sweep = p1_prefix_sweep::snapshot();
        pacing_requested = "auto";
        pacing_active = sweep.spacing_us == p1_prefix_sweep::FastSpacingUs ?
                        "fast" : "safe";
        order = "";
        order_source = "pending";
        if (sweep.part && strstr(json, "\"part\":0") == nullptr) {
            snprintf(identity, sizeof(identity), "%lu",
                     static_cast<unsigned long>(sweep.part));
            identity_source = "prefix_sweep_live";
            snprintf(selected_order, sizeof(selected_order),
                     "%u,%u,%u,%u,%u,%u",
                     sweep.shuffle[0], sweep.shuffle[1], sweep.shuffle[2],
                     sweep.shuffle[3], sweep.shuffle[4], sweep.shuffle[5]);
            order = selected_order;
            order_source = sweep.shuffle_source[0] ?
                           sweep.shuffle_source : "prefix_sweep_live";
        }
    } else if (ctx.platform == Platform::P1 &&
               strstr(json, "\"op\":\"p1adapt") != nullptr) {
        const p1_adapt::Summary adaptive = p1_adapt::snapshot();
        // Adaptive commands report the worker's confirmed session state, not
        // a prior P1 search or a pending manual byte-order selection.
        pacing_requested = "safe";
        pacing_active = "safe";
        order = "";
        order_source = "pending";
        if (adaptive.part && strstr(json, "\"part\":0") == nullptr) {
            snprintf(identity, sizeof(identity), "%lu",
                     static_cast<unsigned long>(adaptive.part));
            identity_source = "adaptive_live";
            snprintf(selected_order, sizeof(selected_order),
                     "%u,%u,%u,%u,%u,%u",
                     adaptive.shuffle[0], adaptive.shuffle[1],
                     adaptive.shuffle[2], adaptive.shuffle[3],
                     adaptive.shuffle[4], adaptive.shuffle[5]);
            order = selected_order;
            order_source = adaptive.shuffle_source[0] ?
                           adaptive.shuffle_source : "adaptive_live";
        }
    } else if (ctx.platform == Platform::P1) {
        const uint32_t part = bench.identified ? bench.part :
                ctx.p1_session_pin_verified ? ctx.p1_session_part :
                ctx.p1_observed_mcu_part ? ctx.p1_observed_mcu_part : p1.part;
        if (part) {
            snprintf(identity, sizeof(identity), "%lu",
                     static_cast<unsigned long>(part));
            identity_source = bench.identified ? "last_verified" :
                              ctx.p1_session_pin_verified ? "verified_pin" :
                              ctx.p1_observed_mcu_part ? "last_mcu_observation" :
                              p1.running ? "search" : "cached";
        }
        const p1_shuffle::Selection selected = bench.identified &&
                ctx.p1_pending_shuffle_manual && ctx.p1_pending_shuffle_part == part ?
            p1_shuffle::select(part, &ctx.p1_pending_shuffle) :
            p1.running && p1.part && p1.part == part ?
                p1_shuffle::Selection{p1.shuffle, p1.known_part,
                                      p1.shuffle_overridden, true} :
                p1_shuffle::select(part);
        snprintf(selected_order, sizeof(selected_order), "%u,%u,%u,%u,%u,%u",
                 selected.shuffle[0], selected.shuffle[1], selected.shuffle[2],
                 selected.shuffle[3], selected.shuffle[4], selected.shuffle[5]);
        order = selected_order;
        order_source = bench.identified && ctx.p1_pending_shuffle_manual &&
                ctx.p1_pending_shuffle_part == part ? "manual_pending" :
                selected.overridden ? "override" :
                       selected.known_part ? "table" : "default";
        pacing_requested = p1.pacing_requested;
        pacing_active = p1.pacing_active;
    } else if (ctx.platform == Platform::P2) {
        const uint32_t part = bench.identified ? bench.part : p2.part;
        if (part) {
            snprintf(identity, sizeof(identity), "%lu",
                     static_cast<unsigned long>(part));
            identity_source = bench.identified ? "last_verified" :
                              p2.running ? "search" : "cached";
        }
        if (strstr(json, "\"op\":\"p2archivepage\"")) {
            // The page carries its own checkpoint shuffle. It is not the
            // active bus order merely because it has the same part number.
            order = "";
            order_source = "archive_record";
        } else {
            const bool active = p2.running && p2.part != 0 &&
                    p2.part == part;
            const uint8_t *shuffle = active ? p2.shuffle :
                    p2::kP2HShuffle.data();
            snprintf(selected_order, sizeof(selected_order),
                     "%u,%u,%u,%u,%u,%u", shuffle[0], shuffle[1],
                     shuffle[2], shuffle[3], shuffle[4], shuffle[5]);
            order = selected_order;
            order_source = active && p2.manual_shuffle ?
                    "manual" : "default";
        }
        pacing_requested = p2.pacing_requested;
        pacing_active = ctx.p2_active_pacing_name;
    } else {
        if (cem::validVin(ctx.current_vin)) {
            snprintf(identity, sizeof(identity), "%s", ctx.current_vin);
            identity_source = "last_verified";
        }
        pacing_requested = cem::p3PacingName(ctx.p3_pacing_requested);
        pacing_active = cem::modeName(ctx.search_mode);
    }
    char metadata[320]{};
    size_t used = 0;
    const auto append = [&](const char *key, const char *value) {
        if (strstr(json, key) || used >= sizeof(metadata)) return;
        const int added = snprintf(metadata + used, sizeof(metadata) - used,
                                   ",%s:\"%s\"", key, value);
        if (added > 0) used += static_cast<size_t>(added);
    };
    append("\"connMode\"", ctx.conn_mode_name);
    append("\"pacingRequested\"", pacing_requested);
    append("\"pacingActive\"", pacing_active);
    append("\"byteOrder\"", order);
    append("\"byteOrderSource\"", order_source);
    append("\"liveIdentity\"", identity);
    append("\"identitySource\"", identity_source);
    char build_id[13]{};
    snprintf(build_id, sizeof(build_id), "%.12s", ctx.elf_sha256_prefix ? ctx.elf_sha256_prefix : "");
    append("\"buildId\"", build_id);
    if (used >= sizeof(metadata) || length + used >= output_capacity)
        return json;
    memcpy(out, json, length - 1);
    memcpy(out + length - 1, metadata, used);
    out[length - 1 + used] = '}';
    out[length + used] = 0;
    return out;
}


} // namespace p1_status_json
