// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstring>

namespace p1_memory_identity {

struct Labels {
    char current[18]{};
    char credential[18]{};
    bool supplied = false;
    bool credential_differs = false;
};

inline bool valid_label(const char *value) {
    if (!value) return false;
    std::size_t length = 0;
    while (length < 18 && value[length]) ++length;
    if (!length || length > 17) return false;
    for (std::size_t i = 0; i < length; ++i) {
        const char c = value[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) return false;
    }
    return true;
}

// A PIN may be recalled from a different same-part CEM. Its saved label is
// credential provenance and must never become the identity of this read.
inline bool select(const char *requested_current, const char *generated_current,
                   const char *credential_origin, Labels *out) {
    if (!out) return false;
    const bool supplied = requested_current && requested_current[0];
    const char *current = supplied ? requested_current : generated_current;
    if (!valid_label(current) ||
        (credential_origin && credential_origin[0] &&
         !valid_label(credential_origin))) return false;
    *out = Labels{};
    std::memcpy(out->current, current, std::strlen(current) + 1);
    if (credential_origin && credential_origin[0])
        std::memcpy(out->credential, credential_origin,
                    std::strlen(credential_origin) + 1);
    out->supplied = supplied;
    out->credential_differs = out->credential[0] &&
        std::strcmp(out->current, out->credential) != 0;
    return true;
}

} // namespace p1_memory_identity
