// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "CemSerialProbePolicy.h"

// 50 96 is an observed, repeatable bootloader fingerprint. Its relationship
// to the physical housing serial differs on tested P2 modules, so the ID1
// namespace deliberately makes no serial or global-uniqueness claim.
namespace cem_fingerprint {

struct Assessment {
    bool first_valid = false;
    bool repeated = false;
    bool part_rechecked = false;
    char candidate[13]{};
    char token[16]{}; // ID1 + 12 packed-BCD digits, NUL-terminated.
};

constexpr Assessment assess(const cem_serial_probe::Assessment &first,
                            const cem_serial_probe::Assessment &second,
                            bool same_part) {
    Assessment out{};
    if (!first.format_valid()) return out;
    out.first_valid = true;
    for (unsigned i = 0; i < 12; ++i)
        out.candidate[i] = first.digits[i];
    if (!second.format_valid()) return out;
    for (unsigned i = 0; i < 12; ++i)
        if (first.digits[i] != second.digits[i]) return out;
    out.repeated = true;
    out.part_rechecked = same_part;
    if (!same_part) return out;
    out.token[0] = 'I';
    out.token[1] = 'D';
    out.token[2] = '1';
    for (unsigned i = 0; i < 12; ++i)
        out.token[i + 3] = first.digits[i];
    return out;
}

constexpr bool token_namespace(const char *token) {
    return token && token[0] == 'I' && token[1] == 'D' &&
           token[2] == '1';
}

constexpr bool token_valid(const char *token) {
    if (!token_namespace(token)) return false;
    bool nonzero = false;
    for (unsigned i = 3; i < 15; ++i) {
        if (token[i] == 0) return false;
        if (token[i] < '0' || token[i] > '9') return false;
        nonzero = nonzero || token[i] != '0';
    }
    return nonzero && token[15] == 0;
}

constexpr bool resume_match(const char *saved, const Assessment &fresh) {
    if (!token_valid(saved) || !fresh.repeated || !fresh.part_rechecked)
        return false;
    for (unsigned i = 0; i < 15; ++i)
        if (saved[i] != fresh.token[i]) return false;
    return true;
}

} // namespace cem_fingerprint
