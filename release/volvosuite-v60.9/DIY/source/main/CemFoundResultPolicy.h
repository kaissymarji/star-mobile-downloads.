// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "CemPhysicalBindingPolicy.h"

#include <cstdint>
#include <string_view>

// A just-completed, double-positive session result remains retrievable after
// checked FF C8 releases CAN. That release clears live Identify evidence.
// A committed, release-verified Found record is a saved result even after
// reboot. A newly identified different CEM must not be given that PIN as its
// own. Live identity confirmation is a separate, stricter claim.
namespace cem_found_result {

constexpr bool reveal_saved_id1(bool live_identified, bool live_matches) {
    return !live_identified || live_matches;
}

constexpr bool live_confirmed(bool live_identified, bool live_matches) {
    return live_identified && live_matches;
}

// A restored Found record is saved evidence. It becomes the canonical
// current-module result only after a fresh, repeated ID1 match. A manual
// label and a shared part number cannot bind it to a newly connected CEM.
// A result produced in this running firmware session remains visible after
// checked bus release, which clears the bench Identify flag.
constexpr bool current_result_visible(bool hydrated_from_storage,
                                      bool matching_live_fingerprint) {
    return !hydrated_from_storage || matching_live_fingerprint;
}

// A PIN still in RAM may be shown as a saved session result after checked
// exit. Once another CEM is identified, the session may represent that live
// CEM only if the observed ID1 and electronic part match exactly.
constexpr bool ram_pin_matches_current(bool live_identified,
        uint32_t saved_part, uint32_t observed_part,
        std::string_view saved_fingerprint, bool repeated,
        std::string_view observed_fingerprint) {
    if (!live_identified) return true;
    return saved_part && saved_part == observed_part && repeated &&
        cem_physical_binding::fingerprint_token_valid(saved_fingerprint) &&
        saved_fingerprint == observed_fingerprint;
}

struct DepthBinding {
    uint32_t part = 0;
    std::string_view module;
    uint32_t session = 0;
    std::string_view profile;
    uint32_t profile_fingerprint = 0;
};

// A Found depth sidecar may authorize a memory read only when its complete
// durable tuple matches the in-memory result and a fresh repeated live ID1.
// A manual label cannot establish physical identity for this automatic handoff.
constexpr bool depth_memory_handoff_matches(const DepthBinding &found,
        const DepthBinding &saved, uint32_t observed_part,
        bool repeated, std::string_view observed_fingerprint) {
    return found.part && found.part == observed_part &&
        found.part == saved.part && found.session &&
        found.session == saved.session && found.profile_fingerprint &&
        found.profile_fingerprint == saved.profile_fingerprint &&
        !found.profile.empty() && found.profile == saved.profile &&
        cem_physical_binding::fingerprint_token_valid(found.module) &&
        found.module == saved.module && repeated &&
        found.module == observed_fingerprint;
}

} // namespace cem_found_result
