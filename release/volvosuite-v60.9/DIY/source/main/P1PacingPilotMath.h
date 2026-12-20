// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p1_alt_profile.hpp"

#include <array>
#include <cstdint>

namespace p1_pace_pilot {

// Blocks alternate Safe→Fast and Fast→Safe to balance slow drift.
constexpr unsigned tier_first(unsigned block) { return block & 1u; }
constexpr unsigned tier_at(unsigned block, unsigned order) {
    return order ? 1u - tier_first(block) : tier_first(block);
}
constexpr uint32_t trial_budget(unsigned blocks, unsigned duos_per_block) {
    return blocks * duos_per_block * 4u * 2u;
}

constexpr bool valid_prefix(unsigned position,
                            const std::array<uint8_t, 2> &prefix) {
    if (position > 2) return false;
    for (unsigned i = 0; i < position; ++i)
        if ((prefix[i] >> 4) > 9 || (prefix[i] & 15u) > 9)
            return false;
    return true;
}

constexpr bool logical_pair(unsigned position,
                            const std::array<uint8_t, 2> &prefix,
                            unsigned a_ordinal, unsigned b_ordinal,
                            const p1_alt::Pin &filler,
                            p1_alt::Pin *a, p1_alt::Pin *b) {
    if (!a || !b || !valid_prefix(position, prefix) ||
        a_ordinal > 99 || b_ordinal > 99 || a_ordinal == b_ordinal)
        return false;
    *a = filler;
    *b = filler;
    for (unsigned i = 0; i < position; ++i)
        (*a)[i] = (*b)[i] = prefix[i];
    (*a)[position] = p1_alt::bcd(a_ordinal);
    (*b)[position] = p1_alt::bcd(b_ordinal);
    return true;
}

static_assert(tier_at(0, 0) == 0 && tier_at(0, 1) == 1);
static_assert(tier_at(1, 0) == 1 && tier_at(1, 1) == 0);
static_assert(trial_budget(20, 250) == 40000);
static_assert(valid_prefix(2, {{0x15, 0x54}}));
static_assert(!valid_prefix(2, {{0x15, 0xFA}}));

} // namespace p1_pace_pilot
