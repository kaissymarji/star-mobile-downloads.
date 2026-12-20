// SPDX-License-Identifier: GPL-3.0-only
#include "../main/P1AdaptiveMath.h"

#include <cassert>

int main() {
    using p1_adapt::abba_difference_us;
    using p1_adapt::abba_order_bias_us;
    // A is 100 ticks slower than B. A linear +20-tick/request drift cancels.
    assert(abba_difference_us(10000, 9920, 9940, 10060, true) == 1.25);
    assert(abba_difference_us(9900, 10020, 10040, 9960, false) == 1.25);
    // First-request refractory bias of 160 ticks also cancels.
    assert(abba_difference_us(10160, 9900, 10060, 10000, true) == 1.25);
    assert(abba_order_bias_us(10160, 9900, 10060, 10000) > 0);
    // Same-byte control must have zero candidate difference.
    assert(abba_difference_us(10000, 10000, 10000, 10000, true) == 0);
    static_assert(p1_adapt::max_trial_budget() == 404112);
}
