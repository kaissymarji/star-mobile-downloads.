// SPDX-License-Identifier: GPL-3.0-only
// P1 logical crack order and complete three-byte sweep geometry.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace p1_alt {

using Pin = std::array<uint8_t, 6>;
using Request = std::array<uint8_t, 8>;

// The original volvo-cem-cracker uses crack-order -> transmitted-byte index.
// Selectable for any live nonzero P1 part; the engine contains no
// part-number allowlist or gate.
constexpr Pin ShuffledOrder245031{{2, 4, 5, 0, 3, 1}};
constexpr Pin IdentityShuffle{{0, 1, 2, 3, 4, 5}};
constexpr uint32_t RequestId = 0x000ffffe;
constexpr uint32_t SweepSize = 1000000;
constexpr std::size_t CalculatedBytes = 3;
constexpr std::size_t SweepBytes = 3;
constexpr std::array<uint8_t, 7> RankRanges{{100, 50, 25, 12, 6, 3, 2}};
constexpr std::array<uint16_t, 7> RankSamples{{10, 20, 50, 100, 200, 300, 400}};

constexpr uint8_t bcd(unsigned value) {
    return static_cast<uint8_t>(((value / 10) << 4) | (value % 10));
}

constexpr bool validShuffle(const Pin &shuffle) {
    uint8_t seen = 0;
    for (uint8_t index : shuffle) {
        if (index >= 6 || (seen & (1u << index))) return false;
        seen = static_cast<uint8_t>(seen | (1u << index));
    }
    return seen == 0x3f;
}

// A logical crack-order PIN is NOT a user-facing PIN. The user-facing PIN is
// in wire order B0..B5. Raw rank filler may be non-BCD, exactly as in the
// original source, so this function deliberately does not validate BCD.
constexpr Pin toWire(const Pin &logical, const Pin &shuffle) {
    Pin wire{};
    for (std::size_t i = 0; i < 6; ++i) wire[shuffle[i]] = logical[i];
    return wire;
}

constexpr Pin toLogical(const Pin &wire, const Pin &shuffle) {
    Pin logical{};
    for (std::size_t i = 0; i < 6; ++i) logical[i] = wire[shuffle[i]];
    return logical;
}

constexpr Request request(const Pin &logical, const Pin &shuffle) {
    const Pin wire = toWire(logical, shuffle);
    return {{0x50, 0xbe, wire[0], wire[1], wire[2], wire[3], wire[4], wire[5]}};
}

// Same little-endian base-100 sweep as the original Teensy: logical byte 3
// changes fastest, followed by bytes 4 and 5. The wire mapping is separate.
constexpr Pin sweepLogical(Pin rankedPrefix, uint32_t index) {
    rankedPrefix[3] = bcd(index % 100);
    rankedPrefix[4] = bcd((index / 100) % 100);
    rankedPrefix[5] = bcd((index / 10000) % 100);
    return rankedPrefix;
}

// Production sweep: a passive B3 timing order changes only which outer
// 10,000-candidate block is tried first. Every B3/B4/B5 tuple remains reachable.
constexpr Pin sweepLogical(Pin rankedPrefix, uint32_t index,
                           const std::array<uint8_t, 100> &b3Order) {
    rankedPrefix[3] = b3Order[index / 10000u];
    rankedPrefix[4] = bcd(index % 100u);
    rankedPrefix[5] = bcd((index / 100u) % 100u);
    return rankedPrefix;
}

static_assert(validShuffle(ShuffledOrder245031));
static_assert(validShuffle(IdentityShuffle));
static_assert(CalculatedBytes + SweepBytes == 6);

} // namespace p1_alt
