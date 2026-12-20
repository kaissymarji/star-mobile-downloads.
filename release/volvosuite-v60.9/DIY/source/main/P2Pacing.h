// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace p2_pacing {

// Calibrated P2 transport tiers. Timed Profile/Rank and untimed Brute calibrate
// independently so a module that rejects 0 us Rank can still run Fast/Medium
// RMT Rank instead of dropping to a 10 ms OS delay.
constexpr uint8_t BrutePhase = 2;
constexpr uint32_t SafeSpacingUs = 2500;
constexpr uint32_t LegacySafeSpacingUs = 10000;
constexpr uint32_t FastSpacingUs = 1000;
constexpr uint32_t FastRankSpacingUs = 350;
constexpr uint32_t MediumRankSpacingUs = 50;
constexpr uint32_t TurboSpacingUs = 0;
// The acceptance-only brute path does not wait for an RMT idle event. These
// spacings are selected only after a live, paired CAN-only cohort passes.
constexpr uint32_t FastCanOnlySpacingUs = 800;
constexpr uint32_t TurboCanOnlySpacingUs = 350;
constexpr uint32_t UltraCanOnlySpacingUs = 0;
constexpr uint32_t SafeRmtIdleNs = 2000000;
constexpr uint32_t FastRmtIdleNs = 1000000;
constexpr uint32_t MediumRmtIdleNs = 750000;
constexpr uint32_t TurboRmtIdleNs = 500000;

inline bool canSelectTier(int8_t requested, int8_t healthy,
                          bool workerRunning) {
    // Idle requests are only preferences for the next live calibration.
    // A running worker may switch only to a tier already proven on this CEM.
    return !workerRunning || requested < 0 || requested <= healthy;
}

inline uint32_t spacingUs(bool fastBruteSelected, uint8_t phase,
                          bool turboProfile = false) {
    if (turboProfile && phase <= BrutePhase) return TurboSpacingUs;
    return fastBruteSelected && phase == BrutePhase ?
           FastSpacingUs : SafeSpacingUs;
}

inline uint32_t rmtIdleNs(uint8_t phase, bool turboProfile) {
    return turboProfile && phase <= BrutePhase ?
           TurboRmtIdleNs : SafeRmtIdleNs;
}

inline uint32_t rankSpacingUs(int8_t tier, bool turboProfile = false) {
    if (turboProfile || tier >= 2) return TurboSpacingUs;
    if (tier == 1) return FastRankSpacingUs;
    return SafeSpacingUs;
}

inline uint32_t rankRmtIdleNs(int8_t tier, bool turboProfile = false) {
    if (turboProfile || tier >= 2) return TurboRmtIdleNs;
    if (tier == 1) return FastRmtIdleNs;
    return SafeRmtIdleNs;
}

} // namespace p2_pacing
