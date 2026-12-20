// SPDX-License-Identifier: GPL-3.0-only
#include "P1MatchedFiller.h"
#include "P1B3PreorderPolicy.h"

#include <array>
#include <cassert>
#include <cstdio>

namespace {

uint32_t legacy_xorshift(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

bool legacy_1000_try_matched_pair(uint8_t position,
                                  const std::array<uint8_t, 2> &prefix,
                                  uint8_t candidate,
                                  uint32_t &rng,
                                  const p1_shuffle::Shuffle &shuffle) {
    p1_alt::Pin a{}, b{};
    for (unsigned i = 0; i < position; ++i) a[i] = b[i] = prefix[i];
    a[position] = p1_alt::bcd(candidate);
    b[position] = p1_alt::bcd(0);
    for (unsigned tries = 0; tries < 1000; ++tries) {
        for (unsigned i = position + 1u; i < 6; ++i)
            a[i] = b[i] = p1_alt::bcd(legacy_xorshift(rng) % 100u);
        const auto fa = p1_alt::request(a, shuffle);
        const auto fb = p1_alt::request(b, shuffle);
        if (p1::Search::stuffCount(p1_alt::RequestId, fa.data(), 8) ==
            p1::Search::stuffCount(p1_alt::RequestId, fb.data(), 8))
            return true;
    }
    return false;
}

void assert_valid_matched_pins(uint8_t position,
                               const uint8_t *prefix,
                               uint8_t expected_a,
                               const p1_shuffle::Shuffle &shuffle,
                               const p1_alt::Pin &a,
                               const p1_alt::Pin &b) {
    for (unsigned i = 0; i < 6; ++i) {
        assert(p1_matched_filler::valid_bcd_byte(a[i]));
        assert(p1_matched_filler::valid_bcd_byte(b[i]));
    }
    for (unsigned i = 0; i < position; ++i) {
        assert(a[i] == prefix[i] && b[i] == prefix[i]);
    }
    assert(a[position] == expected_a);
    for (unsigned i = position + 1u; i < 6; ++i) {
        assert(a[i] == b[i]);
    }
    const auto fa = p1_alt::request(a, shuffle);
    const auto fb = p1_alt::request(b, shuffle);
    assert(p1::Search::stuffCount(p1_alt::RequestId, fa.data(), 8) ==
           p1::Search::stuffCount(p1_alt::RequestId, fb.data(), 8));
}

} // namespace

int main() {
    // 1. Reproduce the EXACT v55 live COM14 B2 failure & deterministic Resume repeat,
    //    and prove p1_matched_filler::find_shared_bcd_tail succeeds 100% of the time!
    const std::array<uint8_t, 2> hard_prefix{{0x02, 0x04}};
    const uint32_t failing_seed = ((2u * 101u + 4u) * 1009u + 61u * 37u) | 1u;
    {
        uint32_t rng_run1 = failing_seed;
        uint32_t rng_resume = failing_seed;
        // Old 1,000-try loop fails on run 1 AND fails identically on Resume!
        assert(!legacy_1000_try_matched_pair(2, hard_prefix, 61, rng_run1, p1_shuffle::Identity));
        assert(!legacy_1000_try_matched_pair(2, hard_prefix, 61, rng_resume, p1_shuffle::Identity));

        // New solver succeeds on that exact seed and across 2,500 consecutive finalist duos!
        uint32_t rng_fixed = failing_seed;
        for (unsigned duo = 0; duo < 2500; ++duo) {
            p1_alt::Pin a{}, b{};
            assert(p1_matched_filler::find_shared_bcd_tail(
                2, hard_prefix.data(), p1_alt::bcd(61), p1_alt::bcd(0),
                rng_fixed, p1_shuffle::Identity, a, b, true));
            assert(b[2] == 0x00);
            assert_valid_matched_pins(2, hard_prefix.data(), p1_alt::bcd(61),
                                      p1_shuffle::Identity, a, b);
        }
    }

    // 2. Exhaustively verify ALL 990,000 (b0, b1, cand=1..99) B2 combinations under Identity
    //    and Shuffled245031 (1,980,000 total B2 combinations): zero failures allowed!
    for (const auto &shuf : {p1_shuffle::Identity, p1_shuffle::Shuffled245031}) {
        uint32_t rng = 0x5a5a5a5bu;
        for (unsigned b0 = 0; b0 < 100; ++b0) {
            for (unsigned b1 = 0; b1 < 100; ++b1) {
                const uint8_t pfx[2] = {p1_alt::bcd(b0), p1_alt::bcd(b1)};
                for (unsigned cand = 0; cand < 100; ++cand) {
                    p1_alt::Pin a{}, b{};
                    assert(p1_matched_filler::find_shared_bcd_tail(
                        2, pfx, p1_alt::bcd(cand), p1_alt::bcd(0),
                        rng, shuf, a, b, true));
                    assert_valid_matched_pins(2, pfx, p1_alt::bcd(cand), shuf, a, b);
                }
            }
        }
    }

    // 3. Verify B0, B1, B3, and B4 across adversarial bit-run prefixes and custom permutations!
    const std::array<p1_shuffle::Shuffle, 4> shuffles = {{
        p1_shuffle::Identity,
        p1_shuffle::Shuffled245031,
        {5, 2, 1, 4, 0, 3},
        {3, 1, 5, 0, 2, 4}
    }};
    const std::array<uint8_t, 8> adv = {{0x00, 0x04, 0x14, 0x34, 0x39, 0x55, 0x80, 0x99}};
    uint32_t rng = 0x13572469u;
    for (const auto &shuf : shuffles) {
        // B0
        for (unsigned cand = 0; cand < 100; ++cand) {
            p1_alt::Pin a{}, b{};
            assert(p1_matched_filler::find_shared_bcd_tail(
                0, nullptr, p1_alt::bcd(cand), 0x00, rng, shuf, a, b, true));
            assert_valid_matched_pins(0, nullptr, p1_alt::bcd(cand), shuf, a, b);
        }
        // B1
        for (uint8_t p0 : adv) {
            for (unsigned cand = 0; cand < 100; ++cand) {
                p1_alt::Pin a{}, b{};
                assert(p1_matched_filler::find_shared_bcd_tail(
                    1, &p0, p1_alt::bcd(cand), 0x00, rng, shuf, a, b, true));
                assert_valid_matched_pins(1, &p0, p1_alt::bcd(cand), shuf, a, b);
            }
        }
        // B3 (10,000-pair space)
        for (uint8_t p0 : adv) {
            for (uint8_t p1 : adv) {
                for (uint8_t p2 : adv) {
                    const uint8_t p3[3] = {p0, p1, p2};
                    for (unsigned cand : {0u, 4u, 39u, 55u, 56u, 61u, 85u, 96u, 99u}) {
                        p1_alt::Pin a{}, b{};
                        const uint8_t ref = p1_alt::bcd(cand == 0 ? 99u : 0u);
                        assert(p1_matched_filler::find_shared_bcd_tail(
                            3, p3, p1_alt::bcd(cand), ref, rng, shuf, a, b, true));
                        assert_valid_matched_pins(3, p3, p1_alt::bcd(cand), shuf, a, b);
                    }
                }
            }
        }
        // B4 (100-filler space where 0x00 alone has 0 matches on {00,00,00,14, cand=93}, rescued by alt_ref!)
        for (uint8_t p2 : {uint8_t(0x00), uint8_t(0x04), uint8_t(0x14)}) {
            for (uint8_t p3 : {uint8_t(0x00), uint8_t(0x04), uint8_t(0x14), uint8_t(0x80), uint8_t(0x99)}) {
                const uint8_t p4[4] = {0x00, 0x00, p2, p3};
                for (unsigned cand = 0; cand < 100; ++cand) {
                    p1_alt::Pin a{}, b{};
                    const uint8_t ref = p1_alt::bcd(cand == 0 ? 99u : 0u);
                    assert(p1_matched_filler::find_shared_bcd_tail(
                        4, p4, p1_alt::bcd(cand), ref, rng, shuf, a, b, true));
                    assert(a[4] != b[4]);
                    assert_valid_matched_pins(4, p4, p1_alt::bcd(cand), shuf, a, b);
                }
            }
        }
    }

    // 4. Verify legacy Search::matchedPair also succeeds on hard B2 prefix (0x02, 0x04, cand=0x61)!
    uint64_t srng = 1u;
    for (unsigned duo = 0; duo < 500; ++duo) {
        const uint8_t pfx[2] = {0x02, 0x04};
        uint8_t cp[8]{}, rp[8]{};
        assert(p1::Search::matchedPair(pfx, 2, 0x61, 0x00, srng, 1000, cp, rp));
        assert(p1::Search::stuffCount(p1::SearchRequestId, cp, 8) ==
               p1::Search::stuffCount(p1::SearchRequestId, rp, 8));
    }

    std::puts("P1 full-space coprime matched-filler solver (1.98M B2 exhaustive + hard COM14 seed repro + B0/B1/B3/B4): OK");
    return 0;
}
