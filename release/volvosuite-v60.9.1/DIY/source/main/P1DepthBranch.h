// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1DepthJournal.h"

#include <array>
#include <cstdint>
#include <cstring>

// Pure branch identity policy. A branch is a separate P1S5 session, bound to
// a completed rank session and one explicit logical prefix. A part number is
// an electronic consistency check, never a part-number allowlist.
namespace p1_depth_branch {

constexpr char ProfileId[] = "P1-BRANCH-S1";

inline uint32_t fingerprint(uint32_t profile_base,
                            uint32_t origin_session,
                            uint32_t origin_fingerprint, uint32_t part,
                            const char *module, uint8_t depth,
                            const std::array<uint8_t, 3> &prefix,
                            const p1_shuffle::Shuffle &shuffle) {
    if (!profile_base || !origin_session || !origin_fingerprint || !part ||
        !p1_depth_journal::valid_token(module, 18) ||
        (depth != 2 && depth != 3) ||
        !p1_depth_journal::valid_bcd(prefix[0]) ||
        !p1_depth_journal::valid_bcd(prefix[1]) ||
        (depth == 3 && !p1_depth_journal::valid_bcd(prefix[2])) ||
        (depth == 2 && prefix[2] != 0) ||
        !p1_shuffle::valid(shuffle)) return 0;
    uint32_t hash = 2166136261u;
    const auto byte = [&](uint8_t value) {
        hash = (hash ^ value) * 16777619u;
    };
    const auto word = [&](uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            byte(static_cast<uint8_t>(value >> (8u * i)));
    };
    word(profile_base);
    word(origin_session);
    word(origin_fingerprint);
    word(part);
    for (unsigned i = 0; i < 18; ++i)
        byte(static_cast<uint8_t>(module[i]));
    byte(depth);
    for (unsigned i = 0; i < depth; ++i) byte(prefix[i]);
    for (uint8_t value : shuffle) byte(value);
    return hash ? hash : 1u;
}

inline bool origin_matches(const p1_depth_journal::Record &previous,
                           uint32_t origin_session,
                           uint32_t origin_fingerprint, uint32_t part,
                           const char *module,
                           const p1_shuffle::Shuffle &shuffle,
                           const char *origin_profile_id) {
    if (!p1_depth_journal::valid(previous) || !origin_session ||
        !origin_fingerprint || !part ||
        !p1_depth_journal::valid_token(module, 18) ||
        !origin_profile_id ||
        previous.part != part || previous.shuffle != shuffle ||
        std::strcmp(previous.module_id, module)) return false;
    if (p1_depth_journal::branch_mode(previous.requested_depth))
        return previous.phase == p1_depth_journal::Phase::Exhausted &&
               previous.next_suffix ==
                   p1_depth_journal::suffix_space(previous.active_depth) &&
               std::strcmp(previous.profile_id, ProfileId) == 0 &&
               previous.rank_seed == origin_session &&
               previous.score_crc == origin_fingerprint;
    return previous.session_id == origin_session &&
           previous.profile_fingerprint == origin_fingerprint &&
           std::strcmp(previous.profile_id, origin_profile_id) == 0 &&
           previous.completed_cells == p1_depth_journal::ScoreCells &&
           previous.phase == p1_depth_journal::Phase::Exhausted &&
           previous.next_suffix ==
               p1_depth_journal::suffix_space(previous.active_depth);
}

inline bool resume_matches(const p1_depth_journal::Record &saved,
                           uint32_t session, uint32_t fingerprint_value,
                           uint32_t origin_session,
                           uint32_t origin_fingerprint, uint32_t part,
                           const char *module, uint8_t depth,
                           const std::array<uint8_t, 3> &prefix,
                           const p1_shuffle::Shuffle &shuffle) {
    return p1_depth_journal::valid(saved) &&
        p1_depth_journal::valid_token(module, 18) &&
        p1_depth_journal::branch_mode(saved.requested_depth) &&
        (saved.phase == p1_depth_journal::Phase::Sweep ||
         saved.phase == p1_depth_journal::Phase::Incomplete) &&
        saved.session_id == session &&
        saved.profile_fingerprint == fingerprint_value &&
        saved.rank_seed == origin_session &&
        saved.score_crc == origin_fingerprint &&
        saved.part == part && !std::strcmp(saved.module_id, module) &&
        !std::strcmp(saved.profile_id, ProfileId) &&
        saved.active_depth == depth &&
        (depth != 2 || prefix[2] == 0) &&
        saved.prefix[0] == prefix[0] && saved.prefix[1] == prefix[1] &&
        saved.rank_position == (depth == 3 ? prefix[2] : 0) &&
        saved.shuffle == shuffle;
}

} // namespace p1_depth_branch
