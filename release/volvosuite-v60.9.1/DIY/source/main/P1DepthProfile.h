// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "CemSessionProfile.hpp"
#include "P1BeamPlan.h"
#include "P1DepthBranch.h"
#include "P1DepthSearch.h"
#include "p1_alt_profile.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <initializer_list>

// Shared live and archive profile construction. Version 10 distinguishes the
// adaptive early-dominance schedule from version 9's full 144,000-call
// tournament, despite their equal maximum request budgets. Older profiles
// remain fingerprint-recognizable; version 9 is exportable but archive-only.
namespace p1_depth_profile {

enum class Mode : uint8_t { Unknown, Bench, Obd2 };

inline const char *mode_name(Mode mode) {
    return mode == Mode::Bench ? "bench" :
           mode == Mode::Obd2 ? "obd2" : "unknown";
}

inline cem_session::Profile make_profile(
        const p1_depth_app::Config &selected,
        const p1_shuffle::Shuffle &shuffle) {
    cem_session::Profile profile{};
    std::snprintf(profile.id, sizeof(profile.id), "%s",
                  p1_depth_app::ProfileId);
    profile.platform = cem_session::Platform::P1;
    profile.connection = selected.obd2 ?
        cem_session::Connection::Obd2 : cem_session::Connection::Bench;
    const bool legacy_spacing_and_calls =
        selected.legacy_profile || selected.legacy_beam_profile ||
        selected.legacy_v7_tree_profile;
    profile.version = selected.legacy_profile ? 3 :
        selected.legacy_beam_profile ? 5 :
        selected.legacy_v7_tree_profile ? 7 :
        selected.legacy_v8_tree_profile ? 8 : 10;
    profile.bitrate = 500000;
    profile.request_id = p1_alt::RequestId;
    profile.reply_id = 3;
    profile.timing_resolution_hz = 80000000;
    if (legacy_spacing_and_calls) {
        profile.rank_spacing_us =
            selected.rank_pacing == p1_depth_app::RankPacing::Auto ? 0 :
            selected.rank_pacing == p1_depth_app::RankPacing::Fast ?
            p1_depth_app::LegacyFastSpacingUs :
            p1_depth_app::LegacyRankSpacingUs;
        profile.sweep_spacing_us =
            selected.rank_pacing == p1_depth_app::RankPacing::Safe ?
            p1_depth_app::LegacyRankSpacingUs :
            p1_depth_app::LegacyFastSpacingUs;
    } else {
        profile.rank_spacing_us =
            selected.rank_pacing == p1_depth_app::RankPacing::Auto ? 0 :
            selected.rank_pacing == p1_depth_app::RankPacing::Turbo ?
            p1_depth_app::TurboRankSpacingUs :
            selected.rank_pacing == p1_depth_app::RankPacing::Fast ?
            p1_depth_app::FastSweepSpacingUs :
            p1_depth_app::RankSpacingUs;
        profile.sweep_spacing_us =
            selected.rank_pacing == p1_depth_app::RankPacing::Safe ?
            p1_depth_app::SafeSweepSpacingUs :
            selected.rank_pacing == p1_depth_app::RankPacing::Fast ?
            p1_depth_app::FastSweepSpacingUs :
            p1_depth_app::TurboSweepSpacingUs;
    }
    const uint32_t calls_per_pos = legacy_spacing_and_calls ?
        p1_depth_app::LegacyRankCallsPerPosition :
        selected.legacy_v8_tree_profile ?
            p1_depth_progressive::ProfileFingerprintCallsPerPosition :
            p1_depth_app::RankCallsPerPosition;
    profile.max_rank_requests = (selected.legacy_profile ? 6u :
        selected.legacy_beam_profile ? 14u : 26u) *
        calls_per_pos + 65u;
    profile.max_sweep_requests = selected.legacy_profile ?
        p1_depth_app::MaxSuffixSlice + 66u :
        selected.legacy_beam_profile ?
            p1_beam::Width * p1_depth::suffixSpace(2) + 66u :
            p1_beam::Width * p1_beam::Width *
                p1_depth::suffixSpace(2) + 66u;
    profile.startup_attempts = selected.obd2 ? 1 : 3;
    profile.rank_policy = static_cast<uint8_t>(
        40u + selected.requested_depth +
        4u * static_cast<uint8_t>(selected.rank_pacing));
    profile.shuffle = shuffle;
    return profile;
}

// Version-6 P1B7 records remain recognizable for status and export, but their
// partial rank evidence is read-only under the v7/v8 decision policy.
inline bool previous_tree_profile(
        const p1_depth_journal::Record &record) {
    if (!p1_depth_journal::valid(record) ||
        p1_depth_journal::branch_mode(record.requested_depth) ||
        std::strcmp(record.profile_id, p1_depth_app::ProfileId))
        return false;
    const uint8_t pacing =
        p1_depth_journal::pacing_value(record.requested_depth);
    if (pacing > 2) return false;
    p1_depth_app::Config selected{};
    selected.requested_depth =
        p1_depth_journal::depth_value(record.requested_depth);
    selected.rank_pacing = static_cast<p1_depth_app::RankPacing>(pacing);
    for (bool legacy_v7 : {true, false}) {
        selected.legacy_v7_tree_profile = legacy_v7;
        selected.legacy_v8_tree_profile = !legacy_v7;
        for (bool obd2 : {false, true}) {
            selected.obd2 = obd2;
            auto profile = make_profile(selected, record.shuffle);
            profile.version = 6;
            if (record.profile_fingerprint ==
                cem_session::profile_fingerprint(profile)) return true;
        }
    }
    return false;
}

inline bool previous_v9_tree_profile(
        const p1_depth_journal::Record &record) {
    if (!p1_depth_journal::valid(record) ||
        p1_depth_journal::branch_mode(record.requested_depth) ||
        std::strcmp(record.profile_id, p1_depth_app::ProfileId))
        return false;
    const uint8_t pacing =
        p1_depth_journal::pacing_value(record.requested_depth);
    if (pacing > 3) return false;
    p1_depth_app::Config selected{};
    selected.requested_depth =
        p1_depth_journal::depth_value(record.requested_depth);
    selected.rank_pacing = static_cast<p1_depth_app::RankPacing>(pacing);
    for (bool obd2 : {false, true}) {
        selected.obd2 = obd2;
        auto profile = make_profile(selected, record.shuffle);
        profile.version = 9;
        if (record.profile_fingerprint ==
            cem_session::profile_fingerprint(profile)) return true;
    }
    return false;
}

inline cem_session::Profile make_branch_profile(
        const p1_depth_app::BranchConfig &selected,
        const p1_shuffle::Shuffle &shuffle) {
    auto profile = make_profile(selected.search, shuffle);
    std::snprintf(profile.id, sizeof(profile.id), "%s",
                  p1_depth_app::BranchProfileId);
    profile.version = 4;
    profile.max_rank_requests = 65u;
    profile.max_sweep_requests = selected.search.legacy_profile ?
        p1_depth_app::MaxSuffixSlice + 66u :
        p1_beam::Width * p1_depth::suffixSpace(2) + 66u;
    profile.rank_policy = static_cast<uint8_t>(
        60u + selected.depth +
        4u * static_cast<uint8_t>(selected.search.rank_pacing));
    return profile;
}

inline Mode checkpoint_mode(const p1_depth_journal::Record &record) {
    if (!p1_depth_journal::valid(record)) return Mode::Unknown;
    const bool branch =
        p1_depth_journal::branch_mode(record.requested_depth);
    if (std::strcmp(record.profile_id, branch ?
            p1_depth_app::BranchProfileId :
            p1_depth_app::ProfileId) != 0) return Mode::Unknown;
    const uint8_t pacing =
        p1_depth_journal::pacing_value(record.requested_depth);
    bool matches[2]{};
    for (unsigned index = 0; index < 2; ++index) {
        p1_depth_app::Config selected{};
        selected.obd2 = index == 1;
        selected.requested_depth =
            p1_depth_journal::depth_value(record.requested_depth);
        selected.rank_pacing = static_cast<p1_depth_app::RankPacing>(pacing);
        if (branch) {
            p1_depth_app::BranchConfig branch_selected{};
            branch_selected.search = selected;
            branch_selected.depth = record.active_depth;
            branch_selected.prefix = {record.prefix[0], record.prefix[1],
                static_cast<uint8_t>(record.active_depth == 3 ?
                    record.rank_position : 0)};
            for (unsigned variant = 0; variant < 3; ++variant) {
                if (variant > 0 && pacing > 2) continue;
                branch_selected.search.legacy_profile = variant == 1;
                branch_selected.search.legacy_v7_tree_profile = variant == 2;
                const uint32_t base = cem_session::profile_fingerprint(
                    make_branch_profile(branch_selected, record.shuffle));
                matches[index] |= record.profile_fingerprint ==
                    p1_depth_branch::fingerprint(base, record.rank_seed,
                        record.score_crc, record.part, record.module_id,
                        branch_selected.depth, branch_selected.prefix,
                        record.shuffle);
            }
        } else {
            for (unsigned profile_version = 0;
                 profile_version < 6; ++profile_version) {
                if (profile_version > 0 && profile_version < 4 &&
                    pacing > 2) continue;
                selected.legacy_profile = profile_version == 1;
                selected.legacy_beam_profile = profile_version == 2;
                selected.legacy_v7_tree_profile = profile_version == 3;
                selected.legacy_v8_tree_profile = profile_version == 4;
                auto profile = make_profile(selected, record.shuffle);
                if (profile_version == 5)
                    profile.version = 9; // Full tournament, archive-only.
                matches[index] |= record.profile_fingerprint ==
                    cem_session::profile_fingerprint(profile);
                if (profile_version == 3 || profile_version == 4) {
                    profile.version = 6; // Previous P1B7: read-only.
                    matches[index] |= record.profile_fingerprint ==
                        cem_session::profile_fingerprint(profile);
                }
            }
        }
    }
    if (matches[0] == matches[1]) return Mode::Unknown;
    return matches[0] ? Mode::Bench : Mode::Obd2;
}

inline bool checkpoint_resumable(
        const p1_depth_journal::Record &record) {
    if (checkpoint_mode(record) == Mode::Unknown ||
        previous_tree_profile(record) ||
        previous_v9_tree_profile(record)) return false;
    if (p1_depth_journal::branch_mode(record.requested_depth))
        return record.phase == p1_depth_journal::Phase::Sweep ||
               record.phase == p1_depth_journal::Phase::Incomplete;
    return record.phase == p1_depth_journal::Phase::Rank ||
           record.phase == p1_depth_journal::Phase::Sweep ||
           record.phase == p1_depth_journal::Phase::Incomplete;
}

} // namespace p1_depth_profile
