// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace p1_all100_rank {
constexpr uint32_t trial_budget(unsigned candidates, unsigned passes,
                                unsigned blocks, unsigned duos) {
    return candidates * passes * blocks * duos * 4u;
}
constexpr unsigned cell_count(unsigned candidates, unsigned passes,
                              unsigned blocks) {
    return candidates * passes * blocks;
}
static_assert(trial_budget(100, 2, 2, 250) == 400000);
static_assert(cell_count(100, 2, 2) == 400);
} // namespace p1_all100_rank
