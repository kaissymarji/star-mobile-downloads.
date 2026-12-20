// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "Journal.h"

#include <stdint.h>

namespace cem {

// Turbo is P3-only. Its value is deliberately distinct from the two legacy
// modes so a rollback to older firmware interprets it as Safe.
enum class SearchMode : uint8_t { Safe = 0, Fast = 1, Turbo = 2 };

// P3's requested policy is separate from the active checkpoint mode. Legacy
// "mode" commands remain manual Safe/Fast/Turbo selections.
enum class P3PacingRequest : uint8_t { Auto = 0, Safe = 1, Manual = 2 };

constexpr P3PacingRequest p3PacingFromStored(uint8_t value) {
    return value == 1 ? P3PacingRequest::Safe :
           value == 2 ? P3PacingRequest::Manual : P3PacingRequest::Auto;
}

constexpr const char *p3PacingName(P3PacingRequest value) {
    return value == P3PacingRequest::Safe ? "safe" :
           value == P3PacingRequest::Manual ? "manual" : "auto";
}

// Count only complete candidates with exact 7F 27 35 rejection, a valid next
// seed, and unchanged TWAI error counters. A failed tier is capped for this
// physical VIN/run; no uncertain candidate is advanced by this policy.
struct P3AutoPacing {
    static constexpr uint16_t CleanTrialsPerTier = 64;
    SearchMode ceiling = SearchMode::Turbo;
    uint16_t clean = 0;

    void reset() { ceiling = SearchMode::Turbo; clean = 0; }

    SearchMode exactRejection(SearchMode active) {
        if (active >= ceiling) return active;
        if (++clean < CleanTrialsPerTier) return active;
        clean = 0;
        return active == SearchMode::Safe ? SearchMode::Fast :
               active == SearchMode::Fast ? SearchMode::Turbo : active;
    }

    SearchMode busFault(SearchMode active) {
        clean = 0;
        if (active == SearchMode::Turbo) {
            ceiling = SearchMode::Fast;
            return SearchMode::Fast;
        }
        ceiling = SearchMode::Safe;
        return SearchMode::Safe;
    }
};

constexpr uint32_t P3TurboWindow = 16u;

constexpr SearchMode modeFromStored(uint8_t value) {
    return value == 2 ? SearchMode::Turbo :
           value == 1 ? SearchMode::Fast : SearchMode::Safe;
}

constexpr uint8_t storedMode(SearchMode mode) {
    return static_cast<uint8_t>(mode);
}

constexpr const char *modeName(SearchMode mode) {
    return mode == SearchMode::Turbo ? "turbo" :
           mode == SearchMode::Fast ? "fast" : "safe";
}

constexpr uint32_t checkpointWindow(SearchMode mode) {
    return mode == SearchMode::Turbo ? P3TurboWindow : 1u;
}

constexpr bool turboBoundary(uint32_t durableNext, uint32_t next) {
    return next >= durableNext && next - durableNext >= P3TurboWindow;
}

constexpr bool mustCommitRejection(SearchMode mode, bool replayRequested,
                                   bool replayUsed) {
    // A confirmed replay rejection must clear the durable replayUsed bit now.
    return mode == SearchMode::Safe || replayRequested || replayUsed;
}

// Call only after an exact 27 02 / 7F 27 35 rejection. In Fast mode the
// updated record stays in RAM until the next candidate's pre-key commit.
// A power loss in that interval reloads the previous InFlight record and may
// repeat only the candidate just rejected; no untried candidate is skipped.
constexpr bool advanceAfterRejection(Record &record, uint32_t candidate) {
    if (record.state != State::InFlight || record.inFlight != candidate ||
        candidate >= 16777216u) return false;
    record.state = State::Searching;
    record.next = candidate + 1;
    record.last = candidate;
    record.inFlight = NoIndex;
    record.replayUsed = false;
    record.error = 0;
    return true;
}

} // namespace cem
