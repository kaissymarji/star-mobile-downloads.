// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p1_alt_profile.hpp"

#include <array>
#include <cstdint>

namespace p1_prefix_sweep {

using Prefix = std::array<uint8_t, 3>; // Logical B0..B2, already BCD encoded.

constexpr bool valid_bcd(uint8_t value) {
    return (value >> 4u) <= 9u && (value & 0x0fu) <= 9u;
}

constexpr bool valid_prefix(const Prefix &prefix) {
    for (uint8_t byte : prefix)
        if (!valid_bcd(byte)) return false;
    return true;
}

// The same complete B3-fastest, then B4, then B5 order as the original
// p1_alt::sweepLogical() path. No rank estimate or known suffix is embedded.
constexpr p1_alt::Pin candidate(const Prefix &prefix, uint32_t index) {
    p1_alt::Pin logical{};
    if (index >= p1_alt::SweepSize || !valid_prefix(prefix)) return logical;
    logical[0] = prefix[0];
    logical[1] = prefix[1];
    logical[2] = prefix[2];
    return p1_alt::sweepLogical(logical, index);
}

constexpr uint32_t suffix_index(const p1_alt::Pin &logical) {
    if (!valid_bcd(logical[3]) || !valid_bcd(logical[4]) ||
        !valid_bcd(logical[5])) return p1_alt::SweepSize;
    const auto ordinal = [](uint8_t byte) constexpr {
        return static_cast<uint32_t>((byte >> 4u) * 10u + (byte & 0x0fu));
    };
    return ordinal(logical[3]) + 100u * ordinal(logical[4]) +
           10000u * ordinal(logical[5]);
}

static_assert(valid_prefix(Prefix{{0x00, 0x54, 0x99}}));
static_assert(!valid_prefix(Prefix{{0x00, 0x1a, 0x99}}));
static_assert(suffix_index(candidate(Prefix{{0x12, 0x34, 0x56}}, 0)) == 0);
static_assert(suffix_index(candidate(Prefix{{0x12, 0x34, 0x56}}, 393003)) ==
              393003);
static_assert(suffix_index(candidate(Prefix{{0x12, 0x34, 0x56}}, 999999)) ==
              999999);

} // namespace p1_prefix_sweep
