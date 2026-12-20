// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <cstdint>

namespace p1_shuffle {

using Shuffle = std::array<uint8_t, 6>;

// Logical crack byte -> wire byte in the 50 BE authorization request.
constexpr Shuffle Identity{{0, 1, 2, 3, 4, 5}};
constexpr Shuffle Shuffled245031{{2, 4, 5, 0, 3, 1}};

constexpr bool valid(const Shuffle &shuffle) {
    uint8_t seen = 0;
    for (uint8_t index : shuffle) {
        if (index >= 6 || (seen & (1u << index))) return false;
        seen = static_cast<uint8_t>(seen | (1u << index));
    }
    return seen == 0x3f;
}

constexpr bool same(const Shuffle &a, const Shuffle &b) {
    for (unsigned i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) return false;
    return true;
}

struct Selection {
    Shuffle shuffle = Identity;
    bool known_part = false;
    bool overridden = false;
    bool valid = true;
};

// The original cracker's 500 kbps P1 entries specify two known permutations.
// This table chooses an order, never search eligibility. An unlisted nonzero
// part remains fully usable with the identity default or a manual override.
constexpr Selection select(uint32_t part,
                           const Shuffle *override_shuffle = nullptr) {
    Selection result{};
    switch (part) {
        case 8690719u: case 8690720u: case 8690721u: case 8690722u:
        case 30765471u: case 30728906u: case 30765015u:
        case 31254317u: case 31254903u:
            result.known_part = true;
            break;
        case 31327215u: case 31254749u: case 31296881u:
            result.known_part = true;
            result.shuffle = Shuffled245031;
            break;
        default: break;
    }
    if (override_shuffle) {
        result.overridden = true;
        result.valid = valid(*override_shuffle);
        if (result.valid) result.shuffle = *override_shuffle;
    }
    return result;
}

static_assert(valid(Identity) && valid(Shuffled245031));
static_assert(same(select(1).shuffle, Identity));
static_assert(same(select(1, &Shuffled245031).shuffle, Shuffled245031));

} // namespace p1_shuffle
