// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace p1_pacing {

enum class Mode : uint8_t { Auto, Turbo, Fast, Safe };
enum class Tier : uint8_t { Safe = 0, Fast = 1, Turbo = 2 };

// Inter-trial delay; timing pairs apply a tier only between completed probes.
// The search worker must calibrate paired CAN + RMT capture on each physical
// P1 CEM before using a tier above Safe. These values make no speed claim.
constexpr uint32_t delay_us(Tier tier) {
    return tier == Tier::Turbo ? 0 :
           tier == Tier::Fast ? 1000 : 5000;
}

constexpr const char *name(Tier tier) {
    return tier == Tier::Turbo ? "turbo" :
           tier == Tier::Fast ? "fast" : "safe";
}

constexpr const char *name(Mode mode) {
    return mode == Mode::Auto ? "auto" :
           mode == Mode::Turbo ? "turbo" :
           mode == Mode::Fast ? "fast" : "safe";
}

struct Selection {
    Mode requested = Mode::Auto;
    Tier active = Tier::Safe;
    Tier ceiling = Tier::Safe;
    bool calibrated = false;
    uint32_t fallbacks = 0;

    constexpr Tier target() const {
        if (requested == Mode::Auto) return ceiling;
        const Tier desired = requested == Mode::Turbo ? Tier::Turbo :
                             requested == Mode::Fast ? Tier::Fast : Tier::Safe;
        return static_cast<uint8_t>(desired) <= static_cast<uint8_t>(ceiling) ?
               desired : ceiling;
    }

    // Called once the same CEM passes bounded Safe→Fast→Turbo live cohorts.
    void finish_calibration(Tier fastest_clean) {
        ceiling = fastest_clean;
        calibrated = true;
        active = target();
        fallbacks = 0;
    }

    // Idle requests are preferences for the next live calibration. A running
    // search can change only to a tier already proven on this session.
    bool select(Mode mode, bool running) {
        const Tier desired = mode == Mode::Turbo ? Tier::Turbo :
                             mode == Mode::Fast ? Tier::Fast : Tier::Safe;
        if (running && mode != Mode::Auto &&
            static_cast<uint8_t>(desired) > static_cast<uint8_t>(ceiling))
            return false;
        requested = mode;
        active = calibrated ? target() : Tier::Safe;
        return true;
    }

    // Call only at a complete candidate/reference pair boundary. A dropped
    // CAN frame or timing capture never counts as rank evidence.
    void fault() {
        ++fallbacks;
        if (active == Tier::Turbo) ceiling = Tier::Fast;
        else if (active == Tier::Fast) ceiling = Tier::Safe;
        else ceiling = Tier::Safe;
        active = target();
    }
};

} // namespace p1_pacing
