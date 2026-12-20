// SPDX-License-Identifier: GPL-3.0-only
#include "P1DepthPolicy.h"

#include <array>
#include <cassert>
#include <limits>

int main() {
    std::array<p1_depth::CandidateEvidence, 5> page{};
    assert(!p1_depth::completeEvidence(page));
    for (auto &row : page) {
        row.completed_blocks = p1_depth::Blocks;
        row.block_mean_us = {{0.1, -0.2, 0.3, -0.4}};
    }
    assert(p1_depth::completeEvidence(page));
    page[3].completed_blocks = p1_depth::Blocks - 1;
    assert(!p1_depth::completeEvidence(page));
    page[3].completed_blocks = p1_depth::Blocks;
    page[2].block_mean_us[1] =
        std::numeric_limits<double>::quiet_NaN();
    assert(!p1_depth::completeEvidence(page));
}
