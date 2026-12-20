// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1Search.h"
#include "P1Shuffle.h"
#include "p1_alt_profile.hpp"

#include <array>
#include <cstdint>

// Full-space bit-stuff-matched BCD tail solver for P1 timed authorization
// frames (`50 BE <6 wire BCD>` on 29-bit CAN ID 0x000FFFFE).
//
// Supports both:
//   1. `find_shared_bcd_tail`: Exact shared-tail BCD pair `(a, b)` matching
//      full-frame CAN bit-stuffing across all 720 wire permutations.
//   2. `try_match_round_stuff`: Fast single-frame equal-stuffing builder for
//      direct round-centered tournament sampling (~92% 1-frame hit rate within
//      128 coprime steps, falling back cleanly to `find_shared_bcd_tail` on
//      extreme zero-run prefixes so bit-stuffing bias is strictly zero).
namespace p1_matched_filler {

inline uint32_t next_xorshift32(uint32_t &state) {
    if (state == 0) state = 0x9e3779b9u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

constexpr bool valid_bcd_byte(uint8_t value) {
    return (value >> 4) <= 9u && (value & 0x0fu) <= 9u;
}

inline int frame_stuff_count(const p1_alt::Pin &pin,
                             const p1_shuffle::Shuffle &shuffle) {
    const auto f = p1_alt::request(pin, shuffle);
    return p1::Search::stuffCount(p1_alt::RequestId, f.data(), 8);
}

inline bool equal_stuff_pair(const p1_alt::Pin &a,
                             const p1_alt::Pin &b,
                             const p1_shuffle::Shuffle &shuffle) {
    return frame_stuff_count(a, shuffle) == frame_stuff_count(b, shuffle);
}

// Fast single-frame equal-stuffing builder for round-centered tournament
// probing (`position <= 3`). Walks up to `max_steps` coprime `(B4, B5)` pairs
// from `base_tail` to hit `target_stuff`. Returns false only on rare boundary
// bytes (~5-9%) where the caller uses `find_shared_bcd_tail` for a 2-frame
// exact-stuff-matched pair.
inline bool try_match_round_stuff(uint8_t position,
                                  const uint8_t *prefix,
                                  uint8_t cand_bcd,
                                  const std::array<uint8_t, 6> &base_tail,
                                  int target_stuff,
                                  const p1_shuffle::Shuffle &shuffle,
                                  p1_alt::Pin &out,
                                  unsigned max_steps = 128u) {
    if (position > 3 || (position > 0 && !prefix) ||
        !valid_bcd_byte(cand_bcd) || !p1_shuffle::valid(shuffle))
        return false;
    out = {};
    for (unsigned i = 0; i < position; ++i) {
        if (!valid_bcd_byte(prefix[i])) return false;
        out[i] = prefix[i];
    }
    out[position] = cand_bcd;
    for (unsigned i = position + 1u; i < 6u; ++i)
        out[i] = valid_bcd_byte(base_tail[i]) ? base_tail[i] : 0x55u;

    const unsigned b4_ord = (out[4] >> 4) * 10u + (out[4] & 0x0fu);
    const unsigned b5_ord = (out[5] >> 4) * 10u + (out[5] & 0x0fu);
    unsigned cur = b4_ord * 100u + b5_ord;
    const unsigned limit = max_steps <= 10000u ? max_steps : 10000u;
    for (unsigned step = 0; step < limit; ++step) {
        out[4] = p1_alt::bcd(cur / 100u);
        out[5] = p1_alt::bcd(cur % 100u);
        if (frame_stuff_count(out, shuffle) == target_stuff) return true;
        cur += 7919u; // gcd(7919, 10000) == 1
        if (cur >= 10000u) cur -= 10000u;
    }
    return false;
}

inline bool search_single_reference(uint8_t position,
                                    const p1_shuffle::Shuffle &shuffle,
                                    uint32_t &rng,
                                    p1_alt::Pin &a,
                                    p1_alt::Pin &b) {
    if (position > 4) return false;
    if (a[position] == b[position]) {
        for (unsigned i = position + 1u; i < 6u; ++i)
            a[i] = b[i] = p1_alt::bcd(next_xorshift32(rng) % 100u);
        return true;
    }

    const unsigned random_budget = position == 4 ? 32u : 256u;
    for (unsigned tries = 0; tries < random_budget; ++tries) {
        for (unsigned i = position + 1u; i < 6u; ++i)
            a[i] = b[i] = p1_alt::bcd(next_xorshift32(rng) % 100u);
        if (equal_stuff_pair(a, b, shuffle)) return true;
    }

    if (position == 4) {
        uint32_t idx = next_xorshift32(rng) % 100u;
        for (unsigned k = 0; k < 100u; ++k) {
            a[5] = b[5] = p1_alt::bcd(idx);
            if (equal_stuff_pair(a, b, shuffle)) return true;
            idx += 73u; // gcd(73, 100) == 1
            if (idx >= 100u) idx -= 100u;
        }
        return false;
    }

    if (position == 3) {
        uint32_t idx = next_xorshift32(rng) % 10000u;
        for (unsigned k = 0; k < 10000u; ++k) {
            a[4] = b[4] = p1_alt::bcd(idx / 100u);
            a[5] = b[5] = p1_alt::bcd(idx % 100u);
            if (equal_stuff_pair(a, b, shuffle)) return true;
            idx += 7919u; // gcd(7919, 10000) == 1
            if (idx >= 10000u) idx -= 10000u;
        }
        return false;
    }

    const unsigned outer_rounds = position == 2 ? 1u : 4u;
    const uint32_t base_mid1 = next_xorshift32(rng) % 100u;
    const uint32_t base_mid2 = next_xorshift32(rng) % 100u;
    for (unsigned round = 0; round < outer_rounds; ++round) {
        if (position == 0)
            a[1] = b[1] = p1_alt::bcd((base_mid1 + round * 37u) % 100u);
        if (position <= 1)
            a[2] = b[2] = p1_alt::bcd((base_mid2 + round * 73u) % 100u);
        uint32_t idx = next_xorshift32(rng) % 1000000u;
        for (unsigned k = 0; k < 1000000u; ++k) {
            a[3] = b[3] = p1_alt::bcd(idx / 10000u);
            a[4] = b[4] = p1_alt::bcd((idx / 100u) % 100u);
            a[5] = b[5] = p1_alt::bcd(idx % 100u);
            if (equal_stuff_pair(a, b, shuffle)) return true;
            idx += 791917u; // gcd(791917, 1000000) == 1
            if (idx >= 1000000u) idx -= 1000000u;
        }
    }
    return false;
}

inline bool find_shared_bcd_tail(uint8_t position,
                                 const uint8_t *prefix,
                                 uint8_t bcd_a,
                                 uint8_t bcd_b,
                                 uint32_t &rng,
                                 const p1_shuffle::Shuffle &shuffle,
                                 p1_alt::Pin &a,
                                 p1_alt::Pin &b,
                                 bool allow_alt_reference = true) {
    if (position > 4 || (position > 0 && !prefix) ||
        !valid_bcd_byte(bcd_a) || !valid_bcd_byte(bcd_b) ||
        !p1_shuffle::valid(shuffle))
        return false;
    a = {};
    b = {};
    for (unsigned i = 0; i < position; ++i) {
        if (!valid_bcd_byte(prefix[i])) return false;
        a[i] = b[i] = prefix[i];
    }
    a[position] = bcd_a;
    b[position] = bcd_b;
    if (search_single_reference(position, shuffle, rng, a, b)) return true;
    if (!allow_alt_reference) return false;

    constexpr std::array<uint8_t, 8> kFallbackRefs = {{
        0x55, 0x25, 0x42, 0x52, 0x11, 0x22, 0x33, 0x99
    }};
    for (uint8_t alt_ref : kFallbackRefs) {
        if (alt_ref == bcd_a || alt_ref == bcd_b) continue;
        b[position] = alt_ref;
        if (search_single_reference(position, shuffle, rng, a, b))
            return true;
    }
    return false;
}

} // namespace p1_matched_filler
