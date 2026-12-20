// SPDX-License-Identifier: GPL-3.0-only
#include "P1Shuffle.h"
#include "p1_alt_rank.hpp"

#include <cstdio>

int main() {
    const auto selected = p1_shuffle::select(
        1u, &p1_shuffle::Shuffled245031);
    p1_alt::Engine first(1u, selected.shuffle, 42);
    if (first.state().phase != p1_alt::Phase::Rank ||
        first.state().position != 0 || first.state().probes != 0 ||
        first.state().sweepIndex != 0) return 1;
    p1_alt::Trial first_trial{};
    if (!first.next(first_trial) || !first_trial.timed ||
        first_trial.frame[0] != 0x50 || first_trial.frame[1] != 0xbe) return 2;
    if (!first.observe({true, true, false, 5000}) ||
        first.state().probes != 1) return 3;
    p1_alt::Trial second_trial{};
    if (!first.next(second_trial) || !second_trial.timed) return 4;
    // Both members of a matched pair differ only in the active logical byte,
    // which maps to wire B2 under the explicit byte-order override.
    for (unsigned byte = 2; byte < 8; ++byte)
        if (byte != 4 && first_trial.frame[byte] != second_trial.frame[byte])
            return 5;
    if (!first.observe({true, true, false, 5020}) ||
        first.state().probes != 2) return 6;

    // A new session reconstructs the engine from scratch, with no journal or
    // prior cursor involved. An unlisted nonzero part is also eligible.
    p1_alt::Engine fresh(1u, selected.shuffle, 99);
    if (fresh.state().phase != p1_alt::Phase::Rank ||
        fresh.state().position != 0 || fresh.state().round != 0 ||
        fresh.state().probes != 0 || fresh.state().sweepIndex != 0 ||
        fresh.state().pending) return 7;
    p1_alt::Engine unlisted(2u, p1_shuffle::select(2u).shuffle);
    if (unlisted.state().phase != p1_alt::Phase::Rank) return 8;
    p1_alt::Engine invalid(0, p1_shuffle::Identity);
    if (invalid.state().phase != p1_alt::Phase::Fault) return 9;

    p1_alt::Trial bad_trial{};
    if (!fresh.next(bad_trial) ||
        fresh.observe({true, false, false, 0}) ||
        fresh.state().phase != p1_alt::Phase::Fault) return 10;
    std::puts("P1 RAM engine fresh start and matched pair: OK");
    return 0;
}
