// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "protocol.hpp"

#include <cstddef>
#include <cstdint>

// Offline diagnostic only. The production P1 search keeps its proven wire
// order. This maps the original Teensy logical PIN order for comparison.
namespace p1_dual_metric {

constexpr uint8_t kTeensyShuffle[6] = {2, 4, 5, 0, 3, 1};

constexpr bool logical_to_wire_pin(const uint8_t logical[6], uint8_t wire[6]) {
    if (!logical || !wire) return false;
    for (unsigned i = 0; i < 6; ++i) {
        if ((logical[i] >> 4) > 9 || (logical[i] & 0x0f) > 9) return false;
    }
    for (unsigned i = 0; i < 6; ++i) wire[kTeensyShuffle[i]] = logical[i];
    return true;
}

struct LowToLow {
    uint32_t ticks = 0;
    uint16_t first_low_index = 0;
    uint16_t next_low_index = 0;
    uint16_t pairs = 0;
};

// A digitalRead loop records the largest interval between consecutive RXD
// dominant-low observations after CAN send. Its last observation in one low
// pulse is near that pulse's end, so RMT's intervening high duration is the
// closest deterministic proxy (subject to polling latency and phase).
// The gap index must be established separately from the same RMT capture.
// This is a sampled-signal proxy, not proof of a recoverable PIN leak.
constexpr bool reply_max_low_to_low(const p2::Pulse *pulses,
                                    std::size_t count, uint16_t gap_index,
                                    LowToLow *out) {
    if (!pulses || !out || count < 4 || gap_index >= count - 2) return false;
    LowToLow best{};
    std::size_t prior_low = count;
    uint32_t since_prior = 0;
    for (std::size_t i = static_cast<std::size_t>(gap_index) + 1;
         i < count; ++i) {
        if (!pulses[i].ticks) continue;
        if (!pulses[i].high) {
            if (prior_low != count) {
                ++best.pairs;
                if (since_prior > best.ticks) {
                    best.ticks = since_prior;
                    best.first_low_index = static_cast<uint16_t>(prior_low);
                    best.next_low_index = static_cast<uint16_t>(i);
                }
            }
            prior_low = i;
            since_prior = 0;
        } else if (prior_low != count) {
            since_prior += pulses[i].ticks;
        }
    }
    if (!best.pairs || !best.ticks) return false;
    *out = best;
    return true;
}

} // namespace p1_dual_metric
