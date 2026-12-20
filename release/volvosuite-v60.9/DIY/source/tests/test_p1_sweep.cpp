// SPDX-License-Identifier: GPL-3.0-only
#include "P1Shuffle.h"
#include "p1_alt_profile.hpp"

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

int ordinal(uint8_t bcd) {
    const int hi = bcd >> 4;
    const int lo = bcd & 15;
    return hi < 10 && lo < 10 ? hi * 10 + lo : -1;
}

bool exhaustive(uint32_t part,
                const p1_shuffle::Shuffle *override_shuffle = nullptr) {
    const p1_shuffle::Selection selected =
        p1_shuffle::select(part, override_shuffle);
    if (!selected.valid) return false;
    const p1_alt::Pin prefix{{0x12, 0x34, 0x56, 0, 0, 0}};
    std::array<uint8_t, 100> b3_order{};
    for (unsigned i = 0; i < b3_order.size(); ++i)
        b3_order[i] = p1_alt::bcd(99u - i); // Deliberately nonidentity.
    std::vector<uint8_t> seen(p1_alt::SweepSize, 0);
    for (uint32_t index = 0; index < p1_alt::SweepSize; ++index) {
        const p1_alt::Pin logical =
            p1_alt::sweepLogical(prefix, index, b3_order);
        const p1_alt::Pin wire = p1_alt::toWire(logical, selected.shuffle);
        const p1_alt::Pin round_trip = p1_alt::toLogical(wire, selected.shuffle);
        if (round_trip != logical || logical[0] != prefix[0] ||
            logical[1] != prefix[1] || logical[2] != prefix[2]) return false;
        const int a = ordinal(round_trip[3]);
        const int b = ordinal(round_trip[4]);
        const int c = ordinal(round_trip[5]);
        if (a < 0 || b < 0 || c < 0) return false;
        const uint32_t decoded = static_cast<uint32_t>(a * 10000 +
                                                       c * 100 + b);
        const uint32_t expected = static_cast<uint32_t>(
            ordinal(b3_order[index / 10000u]) * 10000u +
            ((index / 100u) % 100u) * 100u + index % 100u);
        if (decoded >= p1_alt::SweepSize || decoded != expected ||
            seen[decoded]++) return false;
    }
    for (uint8_t visits : seen)
        if (visits != 1) return false;
    return true;
}

} // namespace

int main() {
    if (!exhaustive(1u, &p1_shuffle::Shuffled245031)) return 1;
    if (!exhaustive(2u)) return 2;
    std::puts("P1 3+3 sweep: all 1,000,000 wire candidates reachable");
    return 0;
}
