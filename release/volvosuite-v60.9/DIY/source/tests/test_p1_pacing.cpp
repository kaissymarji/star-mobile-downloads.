// SPDX-License-Identifier: GPL-3.0-only
#include "P1Pacing.h"

#include <cstdio>

int main() {
    p1_pacing::Selection state;
    if (state.active != p1_pacing::Tier::Safe || state.calibrated ||
        p1_pacing::delay_us(state.active) != 5000) return 1;
    if (!state.select(p1_pacing::Mode::Turbo, false) ||
        state.active != p1_pacing::Tier::Safe) return 2;
    state.finish_calibration(p1_pacing::Tier::Turbo);
    if (state.active != p1_pacing::Tier::Turbo ||
        p1_pacing::delay_us(state.active) != 0) return 3;
    state.fault();
    if (state.ceiling != p1_pacing::Tier::Fast ||
        state.active != p1_pacing::Tier::Fast || state.fallbacks != 1) return 4;
    if (state.select(p1_pacing::Mode::Turbo, true)) return 5;
    if (!state.select(p1_pacing::Mode::Safe, true) ||
        state.active != p1_pacing::Tier::Safe) return 6;
    if (!state.select(p1_pacing::Mode::Auto, true) ||
        state.active != p1_pacing::Tier::Fast) return 7;
    state.fault();
    if (state.active != p1_pacing::Tier::Safe ||
        state.ceiling != p1_pacing::Tier::Safe) return 8;
    std::puts("P1 live pacing policy: OK");
    return 0;
}
