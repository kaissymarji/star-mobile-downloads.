// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <string>

namespace v200p2 {

inline bool valid_checkpoint_token(const std::string &value,
                                   std::size_t exact_length = 0) {
    if (value.empty() || value.size() > 17 ||
        (exact_length && value.size() != exact_length)) return false;
    for (char c : value)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) return false;
    return true;
}

// The journal adds .a/.b to this base. The tuple is part of the filename
// as well as the CRC-protected record, so equal-part physical modules and
// independent search sessions cannot share a default checkpoint.
inline std::string scoped_checkpoint_path(const std::string &root,
        uint32_t live_part, const std::string &module_label,
        uint32_t session_id, const std::string &profile_id) {
    if (root.empty() || !live_part || !session_id ||
        !valid_checkpoint_token(module_label, 17) ||
        !valid_checkpoint_token(profile_id)) return {};
    return root + "\\checkpoint-p2-" + std::to_string(live_part) + "-" +
           module_label + "-" + profile_id + "-" +
           std::to_string(session_id);
}

} // namespace v200p2
