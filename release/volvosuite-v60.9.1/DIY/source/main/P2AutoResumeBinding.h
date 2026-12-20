// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "CemFingerprintPolicy.h"

#include <cstddef>
#include <cstring>

namespace p2_auto_binding {

// NVS stores a NUL-terminated token of variable length. The apparent live
// 50 96 token is shorter than the older generated module labels; both must
// retain their exact bytes when an explicitly confirmed resume is armed.
inline std::size_t token_length(const char *token, std::size_t capacity) {
    if (!token || capacity < 2) return 0;
    for (std::size_t i = 0; i < capacity; ++i) {
        const char c = token[i];
        if (!c) return i;
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) return 0;
    }
    return 0; // Missing NUL terminator within the NVS field capacity.
}

inline bool valid_token(const char *token, std::size_t capacity) {
    return token_length(token, capacity) != 0;
}

inline bool valid_module(const char *module) {
    const std::size_t length = token_length(module, 18);
    if (length == 15 && cem_fingerprint::token_namespace(module))
        return cem_fingerprint::token_valid(module);
    return length == 17 && !cem_fingerprint::token_namespace(module);
}

template <std::size_t Capacity>
inline bool matches_nvs_string(const char *expected,
                               const char (&stored)[Capacity],
                               std::size_t stored_length) {
    const std::size_t length = token_length(expected, Capacity);
    return length && stored_length == length + 1 &&
           stored[length] == 0 &&
           std::memcmp(stored, expected, length) == 0;
}

} // namespace p2_auto_binding
