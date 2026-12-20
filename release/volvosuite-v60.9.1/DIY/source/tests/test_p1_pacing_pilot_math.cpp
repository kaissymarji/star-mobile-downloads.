#include "../main/P1PacingPilotMath.h"
#include "../main/P1AdaptiveMath.h"

#include <cassert>
#include <iostream>

using namespace p1_pace_pilot;

int main() {
    const p1_alt::Pin filler{{0, 0, 0x11, 0x22, 0x33, 0x44}};
    p1_alt::Pin a{}, b{};
    assert(logical_pair(0, {{0, 0}}, 15, 0, filler, &a, &b));
    assert(a[0] == 0x15 && b[0] == 0x00 && a[2] == b[2]);
    assert(logical_pair(1, {{0x15, 0}}, 54, 0, filler, &a, &b));
    assert(a[0] == 0x15 && b[0] == 0x15 &&
           a[1] == 0x54 && b[1] == 0x00);
    assert(logical_pair(2, {{0x15, 0x54}}, 1, 0, filler, &a, &b));
    assert(a[0] == 0x15 && a[1] == 0x54 && a[2] == 0x01);
    assert(b[0] == 0x15 && b[1] == 0x54 && b[2] == 0x00);
    assert(!logical_pair(2, {{0x15, 0xFA}}, 1, 0, filler, &a, &b));
    assert(!logical_pair(3, {{0x15, 0x54}}, 1, 0, filler, &a, &b));
    assert(!logical_pair(1, {{0x15, 0}}, 54, 54, filler, &a, &b));
    assert(!logical_pair(1, {{0x15, 0}}, 100, 0, filler, &a, &b));

    unsigned safe_first = 0, fast_first = 0;
    for (unsigned block = 0; block < 20; ++block) {
        const unsigned first = tier_at(block, 0);
        const unsigned second = tier_at(block, 1);
        assert(first != second);
        safe_first += first == 0;
        fast_first += first == 1;
    }
    assert(safe_first == 10 && fast_first == 10);
    assert(trial_budget(20, 250) == 40000);
    assert(p1_adapt::abba_difference_us(
               10000, 9920, 9940, 10060, true) == 1.25);
    std::cout << "P1 counterbalanced pacing pilot math: PASS\n";
}
