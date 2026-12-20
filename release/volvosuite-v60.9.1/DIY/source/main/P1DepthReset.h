// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1BeamPlan.h"
#include "P1FramOwner.h"

#include <cstdint>
#include <cstring>

// Only the exact, idle P1S5 session can be discarded. The P1S5 journal and
// beam/tree sidecar occupy P1-only FRAM ranges; the P2 journal and NVS PIN
// vault are outside these ranges.
namespace p1_depth_reset {

enum class Code : uint8_t {
    Ok, Busy, Missing, Mismatch, FoundProtected, StorageUnavailable,
    WriteFailed
};

inline Code clear(p2::FramBytes &fram, p1_depth_journal::Journal &journal,
                  p1_beam::Store &beam, p1_tree::Store &tree,
                  uint32_t part, const char *module_id, uint32_t session_id,
                  const char *profile_id, uint32_t fingerprint,
                  bool workers_idle) {
    if (!workers_idle) return Code::Busy;
    if (!part || !session_id || !fingerprint ||
        !p1_depth_journal::valid_token(module_id, 18) ||
        !p1_depth_journal::valid_token(profile_id, 17))
        return Code::Mismatch;
    const auto owner = p1_fram_owner::inspect(fram);
    if (owner == p1_fram_owner::Kind::Unavailable)
        return Code::StorageUnavailable;
    if (owner == p1_fram_owner::Kind::Empty) return Code::Missing;
    if (owner != p1_fram_owner::Kind::S5) return Code::Mismatch;
    p1_depth_journal::Record saved{};
    const auto loaded = journal.load(saved);
    if (loaded == p1_depth_journal::LoadStatus::Unavailable)
        return Code::StorageUnavailable;
    if (loaded == p1_depth_journal::LoadStatus::Empty)
        return Code::Missing;
    if (loaded != p1_depth_journal::LoadStatus::Loaded ||
        saved.part != part || saved.session_id != session_id ||
        saved.profile_fingerprint != fingerprint ||
        std::strcmp(saved.module_id, module_id) ||
        std::strcmp(saved.profile_id, profile_id))
        return Code::Mismatch;
    if (saved.phase == p1_depth_journal::Phase::Found)
        return Code::FoundProtected;
    // Invalidate the journal first. If power fails before the sidecar clears,
    // no stale plan can become a resumable checkpoint.
    if (!journal.clear() || !beam.clear() || !tree.clear())
        return Code::WriteFailed;
    return Code::Ok;
}

inline const char *name(Code code) {
    switch (code) {
        case Code::Ok: return "";
        case Code::Busy: return "p1_depth_reset_busy";
        case Code::Missing: return "p1_depth_checkpoint_missing";
        case Code::Mismatch: return "p1_depth_checkpoint_mismatch";
        case Code::FoundProtected: return "p1_depth_verified_pin_protected";
        case Code::StorageUnavailable: return "p1_depth_storage_unavailable";
        case Code::WriteFailed: return "p1_depth_reset_write_failed";
    }
    return "p1_depth_reset_unknown_error";
}

} // namespace p1_depth_reset
