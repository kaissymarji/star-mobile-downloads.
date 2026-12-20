// SPDX-License-Identifier: GPL-3.0-only
#include "../main/P1PrefixSweep.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

int main() {
    using namespace p1_prefix_sweep;
    constexpr Prefix prefix{{0x12, 0x34, 0x56}};
    static_assert(valid_prefix(prefix));
    static_assert(!valid_prefix(Prefix{{0x12, 0x3a, 0x56}}));
    static_assert(MaxCandidates == 1000000u);
    static_assert(MaxAuthorizationRequests == 1000002u);

    std::vector<uint8_t> seen(p1_alt::SweepSize, 0);
    for (uint32_t index = 0; index < p1_alt::SweepSize; ++index) {
        const p1_alt::Pin logical = candidate(prefix, index);
        if (logical[0] != prefix[0] || logical[1] != prefix[1] ||
            logical[2] != prefix[2] || suffix_index(logical) != index ||
            seen[index]++) return 1;
        for (uint32_t part : {1u, 2u}) {
            const auto *override_shuffle = part == 2u ?
                &p1_shuffle::Shuffled245031 : nullptr;
            const p1_shuffle::Selection selected =
                p1_shuffle::select(part, override_shuffle);
            if (!selected.valid) return 2;
            const p1_alt::Pin wire = p1_alt::toWire(logical,
                                                   selected.shuffle);
            if (p1_alt::toLogical(wire, selected.shuffle) != logical)
                return 3;
        }
    }
    for (uint8_t visits : seen)
        if (visits != 1) return 4;
    if (suffix_index(p1_alt::Pin{{0, 0, 0, 0x0a, 0, 0}}) !=
        p1_alt::SweepSize) return 5;
    std::puts("P1 prefix sweep: 1,000,000 unique B3/B4/B5 values per order");
    return 0;
}
