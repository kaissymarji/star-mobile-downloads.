// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p1_protocol.hpp"

#include "nvs.h"

#include <cstdint>

namespace p1_vault {

struct Record {
    uint32_t part = 0;
    char module_label[18]{};
    uint32_t session_id = 0;
    char profile_id[17]{};
    p1_wire::Pin pin{};
    uint64_t saved_uptime_us = 0;
    uint64_t saved_unix_sec = 0; // Zero when no trustworthy wall clock exists.
};

// New PNV2 keys bind the live part, physical label, session and profile.
// Older PNV1 entries remain read-only candidates for live PIN authorization;
// a PNV1 entry can never be silently rewritten as a bound PNV2 record.
// Hash collisions fail closed because every full identity field is in the blob.
bool save(nvs_handle_t pins, const Record &record);
bool load(nvs_handle_t pins, uint32_t part, const char module_label[18],
          Record *record);
bool load_bound(nvs_handle_t pins, uint32_t part,
                const char module_label[18], uint32_t session_id,
                const char profile_id[17], Record *record);
// Enumerate validated legacy records for a live part without requiring the
// operator's printed label to match the label used when the PIN was saved.
// A caller must still prove the candidate PIN against the connected CEM.
bool load_by_part(nvs_handle_t pins, uint32_t part, uint32_t ordinal,
                  Record *record);

} // namespace p1_vault
