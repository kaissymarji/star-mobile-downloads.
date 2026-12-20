// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace p1_adapt {

// Four requests in ABBA or BAAB order. One A and one B occur in each
// first/second slot, and a linear per-request drift cancels in A minus B.
constexpr double abba_difference_us(uint16_t t0, uint16_t t1,
                                    uint16_t t2, uint16_t t3,
                                    bool a_first) {
    const int32_t a = a_first ? static_cast<int32_t>(t0) + t3 :
                                static_cast<int32_t>(t1) + t2;
    const int32_t b = a_first ? static_cast<int32_t>(t1) + t2 :
                                static_cast<int32_t>(t0) + t3;
    return (a - b) / 160.0; // Two A-B observations at 80 MHz.
}

// Diagnostic first-versus-second order effect; candidate identity cancels.
constexpr double abba_order_bias_us(uint16_t t0, uint16_t t1,
                                    uint16_t t2, uint16_t t3) {
    return (static_cast<int32_t>(t0) - t1 +
            static_cast<int32_t>(t2) - t3) / 160.0;
}

constexpr uint32_t max_trial_budget() {
    constexpr uint32_t control = 128u * 4u;
    constexpr uint32_t tier1 = 99u * 50u * 4u * 2u;
    constexpr uint32_t tier2 = 90u * 200u * 4u * 2u;
    constexpr uint32_t tier3 = 50u * 500u * 4u * 2u;
    constexpr uint32_t heldout = 5000u * 4u;
    return control + tier1 + tier2 + tier3 + heldout;
}

static_assert(abba_difference_us(10000, 9920, 9940, 10060, true) == 1.25);
static_assert(abba_difference_us(9900, 10020, 10040, 9960, false) == 1.25);
static_assert(abba_difference_us(10160, 9900, 10060, 10000, true) == 1.25);
static_assert(max_trial_budget() == 404112);

} // namespace p1_adapt
