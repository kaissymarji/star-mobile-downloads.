// SPDX-License-Identifier: GPL-3.0-only
#include "P1ValidationJson.h"
#include "CommandJsonParsers.h"
#include "P1RankValidation.h"

#include <cstdio>
#include <cstring>

namespace p1_validation_json {
namespace {
constexpr size_t kStatusJsonCapacity = 4096;
} // namespace

bool try_handle_command(const char *op, const char *command_json,
                        bool workers_idle, const Callbacks &cb) {
    if (!op || !command_json || !cb.respond || !cb.respond_error) return false;
        if (strcmp(op, "p1refdiag") == 0) {
            if (!workers_idle || p1_rank_validation::running()) {
                cb.respond_error(cb.ctx, op, "p1_busy"); return true;
            }
            p1_rank_validation::Config config{};
            if (!parseP2ExpectedPart(command_json, config.expected_part)) {
                cb.respond_error(cb.ctx, op, "invalid_expected_part"); return true;
            }
            uint32_t parsed = 0;
            if (strstr(command_json, "\"position\"")) {
                if (!parseP1Unsigned(command_json, "position", &parsed) ||
                    parsed > 2) {
                    cb.respond_error(cb.ctx, op, "position_0_to_2_required"); return true;
                }
                config.position = static_cast<uint8_t>(parsed);
            }
            if (!parseP1ReferencePrefix(command_json, config.position,
                                        config.prefix)) {
                cb.respond_error(cb.ctx, op, "logical_prefix_required"); return true;
            }
            if (strstr(command_json, "\"repeats\"")) {
                if (!parseP1Unsigned(command_json, "repeats", &parsed) ||
                    parsed < 1 || parsed > 10) {
                    cb.respond_error(cb.ctx, op, "repeats_1_to_10_required"); return true;
                }
                config.repeats = static_cast<uint8_t>(parsed);
            }
            if (strstr(command_json, "\"passes\"")) {
                if (!parseP1Unsigned(command_json, "passes", &parsed) ||
                    parsed < 1 || parsed > 2) {
                    cb.respond_error(cb.ctx, op, "passes_1_to_2_required"); return true;
                }
                config.passes = static_cast<uint8_t>(parsed);
            }
            const bool known_byte = strstr(command_json, "\"knownByte\"");
            const bool known_b0 = strstr(command_json, "\"knownB0\"");
            if (known_byte && known_b0) {
                cb.respond_error(cb.ctx, op, "one_known_byte_field_required"); return true;
            }
            if (known_byte || known_b0) {
                if ((known_b0 && config.position != 0) ||
                    !parseP1Unsigned(command_json,
                            known_byte ? "knownByte" : "knownB0", &parsed) ||
                    parsed > 99) {
                    cb.respond_error(cb.ctx, op, "known_byte_0_to_99_required");
                    return true;
                }
                config.known_byte = static_cast<int16_t>(parsed);
            }
            bool manual = false;
            if (!parseP1Shuffle(command_json, config.shuffle, manual)) {
                cb.respond_error(cb.ctx, op, "invalid_p1_shuffle"); return true;
            }
            config.manual_shuffle = manual;
            // This diagnostic freshly identifies its own physical module.
            // A pending Apply from another session must never select its
            // shuffle or prevent a module swap. Only this command's explicit
            // p1Shuffle overrides the module-neutral default byte order.
            if (!p1_rank_validation::start(config)) {
                cb.respond_error(cb.ctx, op, "p1_reference_start_failed"); return true;
            }
            char response[240];
            std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1refdiag\",\"platform\":\"p1\","
                    "\"started\":true,\"state\":\"identify\","
                    "\"position\":%u,\"repeats\":%u,\"passes\":%u,"
                    "\"error\":\"\"}", config.position, config.repeats,
                    config.passes);
            cb.respond(cb.ctx, response, true);
            return true;
        }
        if (strcmp(op, "p1refstatus") == 0) {
            const p1_rank_validation::Summary status =
                    p1_rank_validation::snapshot();
            static char response[kStatusJsonCapacity];
            size_t used = 0;
            const auto append = [&](const char *fmt, auto... args) {
                if (used >= sizeof(response)) return false;
                const int count = std::snprintf(response + used,
                        sizeof(response) - used, fmt, args...);
                if (count < 0 || static_cast<size_t>(count) >=
                                 sizeof(response) - used) return false;
                used += static_cast<size_t>(count);
                return true;
            };
            bool ok = append(
                    "{\"proto\":1,\"op\":\"p1refstatus\",\"platform\":\"p1\","
                    "\"state\":\"%s\",\"part\":%lu,\"shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"position\":%u,\"repeats\":%u,\"passes\":%u,"
                    "\"pass\":%u,\"candidate\":%u,\"adjacent\":%u,"
                    "\"attempted\":%lu,\"valid\":%lu,"
                    "\"captureFaults\":%lu,\"canFaults\":%lu,"
                    "\"unexpectedFrames\":%lu,\"nonstandardReplies\":%lu,"
                    "\"positiveObserved\":%s,\"profileAverageUs\":%lu,"
                    "\"completedPasses\":%u,\"passesCompleted\":%u,"
                    "\"reportRows\":%u,"
                    "\"knownByte\":%d,\"knownOriginalRank\":[%u,%u],"
                    "\"knownAckRank\":[%u,%u],\"originalTop\":[",
                    p1_rank_validation::state_name(status.state),
                    static_cast<unsigned long>(status.part),
                    status.shuffle[0], status.shuffle[1], status.shuffle[2],
                    status.shuffle[3], status.shuffle[4], status.shuffle[5],
                    status.position, status.repeats, status.passes,
                    status.pass, status.candidate, status.adjacent,
                    static_cast<unsigned long>(status.attempted),
                    static_cast<unsigned long>(status.valid),
                    static_cast<unsigned long>(status.capture_faults),
                    static_cast<unsigned long>(status.can_faults),
                    static_cast<unsigned long>(status.unexpected_frames),
                    static_cast<unsigned long>(status.nonstandard_replies),
                    status.positive_observed ? "true" : "false",
                    static_cast<unsigned long>(status.profile_average_us),
                    status.completed_passes, status.completed_passes,
                    status.completed_passes ? 100u : 0u,
                    status.known_byte, status.known_original_rank[0],
                    status.known_original_rank[1], status.known_ack_rank[0],
                    status.known_ack_rank[1]);
            for (unsigned pass = 0; pass < 2 && ok; ++pass) {
                ok = append("%s[", pass ? "," : "");
                for (unsigned i = 0; i < 10 && ok; ++i)
                    ok = append("%s%u", i ? "," : "",
                                status.original_top[pass][i]);
                if (ok) ok = append("]");
            }
            if (ok) ok = append("],\"ackTop\":[");
            for (unsigned pass = 0; pass < 2 && ok; ++pass) {
                ok = append("%s[", pass ? "," : "");
                for (unsigned i = 0; i < 10 && ok; ++i)
                    ok = append("%s%u", i ? "," : "",
                                status.ack_top[pass][i]);
                if (ok) ok = append("]");
            }
            if (ok) ok = append("],\"error\":\"%s\"}", status.error);
            if (!ok) cb.respond_error(cb.ctx, op, "p1_reference_status_overflow");
            else cb.respond(cb.ctx, response, true);
            return true;
        }
        if (strcmp(op, "p1refpage") == 0) {
            uint32_t pass = 0, offset = 0;
            if (!parseP1Unsigned(command_json, "pass", &pass) || pass > 1 ||
                !parseP1Unsigned(command_json, "offset", &offset) ||
                offset > 80 || offset % 20u != 0u) {
                cb.respond_error(cb.ctx, op, "invalid_reference_page"); return true;
            }
            p1_rank_validation::Page page{};
            if (!p1_rank_validation::page(static_cast<uint8_t>(pass),
                                          static_cast<uint8_t>(offset), page)) {
                cb.respond_error(cb.ctx, op, "reference_page_not_ready"); return true;
            }
            static char response[kStatusJsonCapacity];
            size_t used = 0;
            const auto append = [&](const char *fmt, auto... args) {
                if (used >= sizeof(response)) return false;
                const int count = std::snprintf(response + used,
                        sizeof(response) - used, fmt, args...);
                if (count < 0 || static_cast<size_t>(count) >=
                                 sizeof(response) - used) return false;
                used += static_cast<size_t>(count);
                return true;
            };
            bool ok = append(
                    "{\"proto\":1,\"op\":\"p1refpage\",\"platform\":\"p1\","
                    "\"pass\":%u,\"offset\":%u,\"rows\":[",
                    page.pass, page.offset);
            for (unsigned i = 0; i < page.count && ok; ++i) {
                const auto &row = page.rows[i];
                ok = append("%s[%u,%lu,%lu,%u,%lu]", i ? "," : "",
                        row.ordinal,
                        static_cast<unsigned long>(row.original_score_us),
                        static_cast<unsigned long>(row.ack_trimmed_milliticks),
                        row.ack_median_ticks,
                        static_cast<unsigned long>(row.reply_max_mean_ns));
            }
            if (ok) ok = append("],\"next\":%d,\"error\":\"\"}",
                    offset + page.count < 100u ?
                    static_cast<int>(offset + page.count) : -1);
            if (!ok) cb.respond_error(cb.ctx, op, "p1_reference_page_overflow");
            else cb.respond(cb.ctx, response, true);
            return true;
        }
        if (strcmp(op, "p1pairholdout") == 0) {
            if (!workers_idle || p1_rank_validation::running()) {
                cb.respond_error(cb.ctx, op, "p1_busy"); return true;
            }
            p1_rank_validation::PairConfig config{};
            if (!parseP2ExpectedPart(command_json, config.expected_part)) {
                cb.respond_error(cb.ctx, op, "invalid_expected_part"); return true;
            }
            uint32_t parsed = 0;
            if (strstr(command_json, "\"position\"")) {
                if (!parseP1Unsigned(command_json, "position", &parsed) ||
                    parsed > 2) {
                    cb.respond_error(cb.ctx, op, "position_0_to_2_required"); return true;
                }
                config.position = static_cast<uint8_t>(parsed);
            }
            if (!parseP1ReferencePrefix(command_json, config.position,
                                        config.prefix)) {
                cb.respond_error(cb.ctx, op, "logical_prefix_required"); return true;
            }
            uint32_t a = 0, b = 0;
            if (!parseP1Unsigned(command_json, "candidateA", &a) ||
                !parseP1Unsigned(command_json, "candidateB", &b) ||
                a > 99 || b > 99 || a == b) {
                cb.respond_error(cb.ctx, op, "two_distinct_candidates_0_to_99_required");
                return true;
            }
            config.candidate_a = static_cast<uint8_t>(a);
            config.candidate_b = static_cast<uint8_t>(b);
            if (strstr(command_json, "\"pairs\"")) {
                if (!parseP1Unsigned(command_json, "pairs", &parsed) ||
                    parsed < 1 || parsed > 10000) {
                    cb.respond_error(cb.ctx, op, "pairs_1_to_10000_required");
                    return true;
                }
                config.pairs = static_cast<uint16_t>(parsed);
            }
            bool manual = false;
            if (!parseP1Shuffle(command_json, config.shuffle, manual)) {
                cb.respond_error(cb.ctx, op, "invalid_p1_shuffle"); return true;
            }
            config.manual_shuffle = manual;
            // The diagnostic's own fresh Identify owns this selection.
            // Ignore a pending shuffle from an earlier physical module.
            if (!p1_rank_validation::start_pair(config)) {
                cb.respond_error(cb.ctx, op, "p1_pair_start_failed"); return true;
            }
            char response[240];
            std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1pairholdout\","
                    "\"platform\":\"p1\",\"started\":true,"
                    "\"state\":\"identify\",\"position\":%u,"
                    "\"candidateA\":%u,\"candidateB\":%u,"
                    "\"pairsRequested\":%u,\"error\":\"\"}",
                    config.position, config.candidate_a,
                    config.candidate_b, config.pairs);
            cb.respond(cb.ctx, response, true);
            return true;
        }
        if (strcmp(op, "p1pairstatus") == 0) {
            const p1_rank_validation::PairSummary status =
                    p1_rank_validation::pair_snapshot();
            static char response[kStatusJsonCapacity];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1pairstatus\","
                    "\"platform\":\"p1\",\"state\":\"%s\","
                    "\"part\":%lu,\"shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"position\":%u,\"candidateA\":%u,"
                    "\"candidateB\":%u,\"pairsRequested\":%u,"
                    "\"pairsCompleted\":%u,\"paired\":%u,"
                    "\"attempted\":%lu,\"valid\":%lu,"
                    "\"captureFaults\":%lu,\"canFaults\":%lu,"
                    "\"unexpectedFrames\":%lu,"
                    "\"nonstandardReplies\":%lu,"
                    "\"positiveObserved\":%s,\"blockSize\":500,"
                    "\"completedBlocks\":%u,\"reportRows\":%u,"
                    "\"positiveBlocks\":%u,\"negativeBlocks\":%u,"
                    "\"meanUs\":%.4f,\"sdUs\":%.4f,"
                    "\"ciLowUs\":%.4f,\"ciHighUs\":%.4f,"
                    "\"sofMeanUs\":%.4f,\"sofSdUs\":%.4f,"
                    "\"sofCiLowUs\":%.4f,\"sofCiHighUs\":%.4f,"
                    "\"error\":\"%s\"}",
                    p1_rank_validation::state_name(status.state),
                    static_cast<unsigned long>(status.part),
                    status.shuffle[0], status.shuffle[1], status.shuffle[2],
                    status.shuffle[3], status.shuffle[4], status.shuffle[5],
                    status.position, status.candidate_a, status.candidate_b,
                    status.pairs_requested, status.pairs_completed,
                    status.pairs_completed,
                    static_cast<unsigned long>(status.attempted),
                    static_cast<unsigned long>(status.valid),
                    static_cast<unsigned long>(status.capture_faults),
                    static_cast<unsigned long>(status.can_faults),
                    static_cast<unsigned long>(status.unexpected_frames),
                    static_cast<unsigned long>(status.nonstandard_replies),
                    status.positive_observed ? "true" : "false",
                    status.completed_blocks, status.completed_blocks,
                    status.positive_blocks, status.negative_blocks,
                    status.mean_us, status.sd_us, status.ci_low_us,
                    status.ci_high_us, status.sof_mean_us,
                    status.sof_sd_us, status.sof_ci_low_us,
                    status.sof_ci_high_us, status.error);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                cb.respond_error(cb.ctx, op, "p1_pair_status_overflow");
            else cb.respond(cb.ctx, response, true);
            return true;
        }
        if (strcmp(op, "p1pairpage") == 0) {
            uint32_t offset = 0;
            if (!parseP1Unsigned(command_json, "offset", &offset) ||
                offset > 10 || offset % 10u != 0u) {
                cb.respond_error(cb.ctx, op, "invalid_pair_page"); return true;
            }
            p1_rank_validation::PairPage page{};
            if (!p1_rank_validation::pair_page(
                    static_cast<uint8_t>(offset), page)) {
                cb.respond_error(cb.ctx, op, "pair_page_not_ready"); return true;
            }
            static char response[kStatusJsonCapacity];
            size_t used = 0;
            const auto append = [&](const char *fmt, auto... args) {
                if (used >= sizeof(response)) return false;
                const int count = std::snprintf(response + used,
                        sizeof(response) - used, fmt, args...);
                if (count < 0 || static_cast<size_t>(count) >=
                                 sizeof(response) - used) return false;
                used += static_cast<size_t>(count);
                return true;
            };
            bool ok = append(
                    "{\"proto\":1,\"op\":\"p1pairpage\","
                    "\"platform\":\"p1\",\"offset\":%u,\"rows\":[",
                    page.offset);
            for (unsigned i = 0; i < page.count && ok; ++i) {
                const auto &row = page.rows[i];
                ok = append("%s[%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,"
                            "%.4f,%.4f,%.4f,%.4f]",
                        i ? "," : "", row.pairs, row.mean_us, row.sd_us,
                        row.ci_low_us, row.ci_high_us,
                        row.min_us, row.max_us,
                        row.sof_mean_us, row.sof_sd_us,
                        row.sof_ci_low_us, row.sof_ci_high_us);
            }
            if (ok) ok = append("],\"next\":%d,\"error\":\"\"}",
                    offset + page.count <
                    p1_rank_validation::pair_snapshot().completed_blocks ?
                    static_cast<int>(offset + page.count) : -1);
            if (!ok) cb.respond_error(cb.ctx, op, "p1_pair_page_overflow");
            else cb.respond(cb.ctx, response, true);
            return true;
        }

        if (strcmp(op, "p1pairrank") == 0) {
            if (!workers_idle || p1_rank_validation::running()) {
                cb.respond_error(cb.ctx, op, "p1_busy"); return true;
            }
            p1_rank_validation::PairRankConfig config{};
            if (!parseP2ExpectedPart(command_json, config.expected_part)) {
                cb.respond_error(cb.ctx, op, "invalid_expected_part"); return true;
            }
            bool manual = false;
            if (!parseP1Shuffle(command_json, config.shuffle, manual)) {
                cb.respond_error(cb.ctx, op, "invalid_p1_shuffle"); return true;
            }
            config.manual_shuffle = manual;
            // A stale pending UI shuffle never gates or silently changes the
            // diagnostic when a different CEM is attached. Explicit
            // p1Shuffle is the only manual override for this command.
            if (!p1_rank_validation::start_pair_rank(config)) {
                cb.respond_error(cb.ctx, op, "p1_pair_rank_start_failed");
                return true;
            }
            cb.respond(cb.ctx,
                    "{\"proto\":1,\"op\":\"p1pairrank\","
                    "\"platform\":\"p1\",\"started\":true,"
                    "\"state\":\"identify\",\"referenceByte\":0,"
                    "\"passes\":2,\"pairsPerCandidate\":100,"
                    "\"pairsRequested\":19800,\"error\":\"\"}", true);
            return true;
        }
        if (strcmp(op, "p1prstatus") == 0) {
            const p1_rank_validation::PairRankSummary status =
                    p1_rank_validation::pair_rank_snapshot();
            static char response[kStatusJsonCapacity];
            size_t used = 0;
            const auto append = [&](const char *fmt, auto... args) {
                if (used >= sizeof(response)) return false;
                const int count = std::snprintf(response + used,
                        sizeof(response) - used, fmt, args...);
                if (count < 0 || static_cast<size_t>(count) >=
                                 sizeof(response) - used) return false;
                used += static_cast<size_t>(count);
                return true;
            };
            bool ok = append(
                    "{\"proto\":1,\"op\":\"p1prstatus\","
                    "\"platform\":\"p1\",\"state\":\"%s\","
                    "\"part\":%lu,\"shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"byteOrder\":\"%u,%u,%u,%u,%u,%u\","
                    "\"byteOrderSource\":\"diagnostic_confirmed\","
                    "\"referenceByte\":0,\"passes\":2,"
                    "\"pairsPerCandidate\":100,\"pairsRequested\":19800,"
                    "\"pass\":%u,\"block\":%u,\"candidate\":%u,"
                    "\"completedPasses\":%u,\"reportRows\":%u,"
                    "\"pairsCompleted\":%lu,\"attempted\":%lu,"
                    "\"valid\":%lu,\"captureFaults\":%lu,"
                    "\"canFaults\":%lu,\"unexpectedFrames\":%lu,"
                    "\"nonstandardReplies\":%lu,"
                    "\"positiveObserved\":%s,\"ackTop\":[",
                    p1_rank_validation::state_name(status.state),
                    static_cast<unsigned long>(status.part),
                    status.shuffle[0], status.shuffle[1], status.shuffle[2],
                    status.shuffle[3], status.shuffle[4], status.shuffle[5],
                    status.shuffle[0], status.shuffle[1], status.shuffle[2],
                    status.shuffle[3], status.shuffle[4], status.shuffle[5],
                    status.pass, status.block, status.candidate,
                    status.completed_passes,
                    status.completed_passes ? 100u : 0u,
                    static_cast<unsigned long>(status.pairs_completed),
                    static_cast<unsigned long>(status.attempted),
                    static_cast<unsigned long>(status.valid),
                    static_cast<unsigned long>(status.capture_faults),
                    static_cast<unsigned long>(status.can_faults),
                    static_cast<unsigned long>(status.unexpected_frames),
                    static_cast<unsigned long>(status.nonstandard_replies),
                    status.positive_observed ? "true" : "false");
            for (unsigned pass = 0; pass < 2 && ok; ++pass) {
                ok = append("%s[", pass ? "," : "");
                for (unsigned i = 0; i < 10 && ok; ++i)
                    ok = append("%s%u", i ? "," : "",
                                status.ack_top[pass][i]);
                if (ok) ok = append("]");
            }
            if (ok) ok = append("],\"sofTop\":[");
            for (unsigned pass = 0; pass < 2 && ok; ++pass) {
                ok = append("%s[", pass ? "," : "");
                for (unsigned i = 0; i < 10 && ok; ++i)
                    ok = append("%s%u", i ? "," : "",
                                status.sof_top[pass][i]);
                if (ok) ok = append("]");
            }
            if (ok) ok = append("],\"error\":\"%s\"}", status.error);
            if (!ok) cb.respond_error(cb.ctx, op, "p1_pair_rank_status_overflow");
            else cb.respond(cb.ctx, response, true);
            return true;
        }
        if (strcmp(op, "p1prpage") == 0) {
            uint32_t pass = 0, offset = 0;
            if (!parseP1Unsigned(command_json, "pass", &pass) || pass > 1 ||
                !parseP1Unsigned(command_json, "offset", &offset) ||
                offset > 80 || offset % 20u != 0u) {
                cb.respond_error(cb.ctx, op, "invalid_pair_rank_page"); return true;
            }
            p1_rank_validation::PairRankPage page{};
            if (!p1_rank_validation::pair_rank_page(
                    static_cast<uint8_t>(pass),
                    static_cast<uint8_t>(offset), page)) {
                cb.respond_error(cb.ctx, op, "pair_rank_page_not_ready"); return true;
            }
            static char response[kStatusJsonCapacity];
            size_t used = 0;
            const auto append = [&](const char *fmt, auto... args) {
                if (used >= sizeof(response)) return false;
                const int count = std::snprintf(response + used,
                        sizeof(response) - used, fmt, args...);
                if (count < 0 || static_cast<size_t>(count) >=
                                 sizeof(response) - used) return false;
                used += static_cast<size_t>(count);
                return true;
            };
            bool ok = append(
                    "{\"proto\":1,\"op\":\"p1prpage\","
                    "\"platform\":\"p1\",\"pass\":%u,"
                    "\"offset\":%u,\"rows\":[", page.pass, page.offset);
            for (unsigned i = 0; i < page.count && ok; ++i) {
                const auto &row = page.rows[i];
                ok = append("%s[%u,%u,%.4f,%.4f,%u,%.4f,%.4f]",
                        i ? "," : "", row.ack_rank, row.ordinal,
                        row.ack_mean_us, row.ack_sd_us, row.sof_rank,
                        row.sof_mean_us, row.sof_sd_us);
            }
            if (ok) ok = append("],\"next\":%d,\"error\":\"\"}",
                    offset + page.count < 100u ?
                    static_cast<int>(offset + page.count) : -1);
            if (!ok) cb.respond_error(cb.ctx, op, "p1_pair_rank_page_overflow");
            else cb.respond(cb.ctx, response, true);
            return true;
        }
    return false;
}

} // namespace p1_validation_json
