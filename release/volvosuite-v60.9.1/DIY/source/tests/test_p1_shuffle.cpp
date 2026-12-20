// SPDX-License-Identifier: GPL-3.0-only
#include "P1Shuffle.h"

#include <cstdio>

int main() {
    using namespace p1_shuffle;
    for (uint32_t part : {1u, 2u, 7654321u, 23456789u,
                          UINT32_MAX}) {
        const Selection selected = select(part);
        if (!selected.valid || selected.known_part || selected.overridden ||
            selected.shuffle != Identity) return 1;
    }
    for (uint32_t part : {8690719u, 8690720u, 8690721u, 8690722u,
            30765471u, 30728906u, 30765015u, 31254317u,
            31254903u}) {
        const Selection selected = select(part);
        if (!selected.valid || !selected.known_part ||
            selected.shuffle != Identity) return 4;
    }
    for (uint32_t part : {31327215u, 31254749u, 31296881u}) {
        const Selection selected = select(part);
        if (!selected.valid || !selected.known_part ||
            selected.shuffle != Shuffled245031) return 5;
    }
    const Shuffle custom{{5, 2, 1, 4, 0, 3}};
    const Selection overridden = select(1u, &custom);
    if (!overridden.valid || overridden.known_part || !overridden.overridden ||
        overridden.shuffle != custom) return 2;
    const Shuffle invalid{{0, 1, 2, 3, 4, 4}};
    if (valid(invalid) || select(2u, &invalid).valid) return 3;
    std::puts("P1 non-gating part-table shuffle selection: OK");
    return 0;
}
