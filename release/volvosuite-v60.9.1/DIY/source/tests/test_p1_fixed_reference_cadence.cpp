// SPDX-License-Identifier: GPL-3.0-only
#include "P1MatchedFiller.h"

#include <array>
#include <cassert>
#include <cstdio>

// The v57 filler builder runs between two CAN trials. Count the candidate-
// dependent search work; a fixed reference candidate gets a zero-step match
// on every round and therefore a distinct inter-trial cadence.
static unsigned matching_steps(uint8_t candidate,
        const std::array<uint8_t, 6> &tail, int target,
        const p1_shuffle::Shuffle &shuffle) {
    p1_alt::Pin pin{};
    pin[0] = candidate;
    for (unsigned i = 1; i < 6; ++i) pin[i] = tail[i];
    unsigned cur = ((pin[4] >> 4) * 10u + (pin[4] & 15u)) * 100u +
        (pin[5] >> 4) * 10u + (pin[5] & 15u);
    for (unsigned step = 0; step < 128u; ++step) {
        pin[4] = p1_alt::bcd(cur / 100u);
        pin[5] = p1_alt::bcd(cur % 100u);
        if (p1_matched_filler::frame_stuff_count(pin, shuffle) == target)
            return step;
        cur += 7919u;
        if (cur >= 10000u) cur -= 10000u;
    }
    return 128u;
}

int main() {
    constexpr auto shuffle = p1_shuffle::Shuffled245031;
    uint32_t rng = 0x9e3779b9u;
    unsigned zero55 = 0, zero01 = 0, fallback01 = 0;
    uint64_t sum55 = 0, sum01 = 0;
    for (unsigned round = 0; round < 640u; ++round) {
        std::array<uint8_t, 6> tail{};
        for (auto &byte : tail)
            byte = p1_alt::bcd(
                p1_matched_filler::next_xorshift32(rng) % 100u);
        p1_alt::Pin reference{};
        reference[0] = 0x55u;
        for (unsigned i = 1; i < 6u; ++i) reference[i] = tail[i];
        const int target = p1_matched_filler::frame_stuff_count(
            reference, shuffle);
        const unsigned s55 = matching_steps(0x55u, tail, target, shuffle);
        const unsigned s01 = matching_steps(0x01u, tail, target, shuffle);
        zero55 += s55 == 0u;
        zero01 += s01 == 0u;
        fallback01 += s01 == 128u;
        sum55 += s55;
        sum01 += s01;
    }
    std::printf("fixed-reference filler search: B0=55 zero-step %u/640, "
                "mean steps %.2f; B0=01 zero-step %u/640, mean steps %.2f, fallback %u/640\n",
                zero55, static_cast<double>(sum55) / 640.0,
                zero01, static_cast<double>(sum01) / 640.0,
                fallback01);
    assert(zero55 == 640u && sum55 == 0u);
    assert(zero01 < 640u && sum01 > 0u);
}
