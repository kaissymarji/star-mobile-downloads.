#include "CemFingerprintPolicy.h"

#include <cassert>
#include <cstring>
#include <iostream>

int main() {
    constexpr p2::Frame first_frame{3, true, 8,
        {0x50, 0x96, 0x00, 0x00, 0x05, 0x52, 0x41, 0x63}};
    constexpr p2::Frame different_frame{3, true, 8,
        {0x50, 0x96, 0x00, 0x00, 0x07, 0x54, 0x25, 0x10}};
    constexpr auto first = cem_serial_probe::parse(first_frame);
    constexpr auto different = cem_serial_probe::parse(different_frame);
    constexpr auto repeated = cem_fingerprint::assess(first, first, true);
    static_assert(repeated.repeated && repeated.part_rechecked,
                  "two clean equal reads and part recheck permit ID1");
    assert(std::strcmp(repeated.candidate, "000005524163") == 0);
    assert(std::strcmp(repeated.token, "ID1000005524163") == 0);
    assert(cem_fingerprint::token_valid(repeated.token));
    assert(cem_fingerprint::resume_match(repeated.token, repeated));

    const auto unstable = cem_fingerprint::assess(first, different, true);
    assert(unstable.first_valid && !unstable.repeated &&
           !unstable.token[0]);
    assert(!cem_fingerprint::resume_match(repeated.token, unstable));
    const auto no_part = cem_fingerprint::assess(first, first, false);
    assert(no_part.repeated && !no_part.part_rechecked &&
           !no_part.token[0]);
    assert(!cem_fingerprint::resume_match(repeated.token, no_part));
    auto missing = first_frame;
    missing.data[1] = 0x97;
    const auto absent = cem_fingerprint::assess(
            first, cem_serial_probe::parse(missing), true);
    assert(absent.first_valid && !absent.repeated && !absent.token[0]);
    assert(!cem_fingerprint::token_valid("ID1000000000000"));
    assert(!cem_fingerprint::token_valid("SN1000005524163"));
    assert(!cem_fingerprint::token_valid("ID1000005524163Z"));
    std::cout << "CEM ID1 fingerprint: repeat/part/mismatch/fallback OK\n";
}
