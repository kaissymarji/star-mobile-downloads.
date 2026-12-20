// SPDX-License-Identifier: GPL-3.0-only
#include "P1Shuffle.h"
#include "p1_alt_rank.hpp"

#include <array>
#include <cstdint>
#include <cstdio>

namespace {

int ordinal(uint8_t bcd) {
    const int hi = bcd >> 4;
    const int lo = bcd & 15;
    return hi < 10 && lo < 10 ? hi * 10 + lo : -1;
}

bool first_round(uint32_t part, uint64_t seed,
                 const p1_shuffle::Shuffle *override_shuffle = nullptr) {
    const auto selected = p1_shuffle::select(part, override_shuffle);
    p1_alt::Engine engine(part, selected.shuffle, seed);
    if (engine.state().phase != p1_alt::Phase::Rank) return false;
    const unsigned active_wire = 2u + selected.shuffle[0];
    for (unsigned block = 0; block < 10; ++block) {
        std::array<uint8_t, 100> seen{};
        for (unsigned candidate = 0; candidate < 100; ++candidate) {
            p1_alt::Trial a{}, b{};
            if (!engine.next(a) || !a.timed ||
                a.frame[0] != 0x50 || a.frame[1] != 0xbe ||
                !engine.observe({true, true, false, 5000}) ||
                !engine.next(b) || !b.timed ||
                b.frame[0] != 0x50 || b.frame[1] != 0xbe) return false;
            for (unsigned i = 2; i < 8; ++i)
                if (i != active_wire && a.frame[i] != b.frame[i]) return false;
            if (p1::Search::stuffCount(p1_alt::RequestId, a.frame.data(), 8) !=
                p1::Search::stuffCount(p1_alt::RequestId, b.frame.data(), 8))
                return false;
            const uint8_t value = a.frame[active_wire] != 0 ?
                a.frame[active_wire] : b.frame[active_wire];
            const int index = ordinal(value);
            if (index < 0 || seen[static_cast<unsigned>(index)]++) return false;
            if (!engine.observe({true, true, false, 5000})) return false;
        }
        for (uint8_t count : seen)
            if (count != 1) return false;
    }
    return engine.state().phase == p1_alt::Phase::Rank &&
           engine.state().round == 1 && engine.state().position == 0 &&
           engine.state().probes == 2000;
}

} // namespace

int main() {
    for (uint64_t seed : {1ULL, 42ULL, 0x12345678ULL}) {
        if (!first_round(1u, seed, &p1_shuffle::Shuffled245031)) return 1;
        if (!first_round(2u, seed)) return 2;
    }
    std::puts("P1 first-round shuffled/identity matched pairs: OK");
    return 0;
}
