// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "Journal.h"

#include <cstring>

namespace cem {

// Uses an existing persisted field; the 48-byte FRAM slot format is unchanged.
// Legacy Uncertain records have error=0 and require explicit manual replay.
constexpr uint16_t AutoReplayEligibleError = 0xA001u;

enum class RecoveryAction : uint8_t {
    None,
    MarkUncertainAndReplay,
    Replay,
    MarkError
};

constexpr RecoveryAction recoveryDecision(State state, bool armed,
                                          bool liveVinMatches, uint32_t inFlight,
                                          uint32_t next, bool replayUsed,
                                          uint16_t error) {
    if (!armed || !liveVinMatches || inFlight == NoIndex || inFlight != next) {
        return RecoveryAction::None;
    }
    if (state == State::InFlight) {
        return replayUsed ? RecoveryAction::MarkError :
                            RecoveryAction::MarkUncertainAndReplay;
    }
    if (state == State::Uncertain) {
        return replayUsed ? RecoveryAction::MarkError :
                error == AutoReplayEligibleError ?
                RecoveryAction::Replay : RecoveryAction::None;
    }
    return RecoveryAction::None;
}

// Called only after a fresh CEM F190 read. Never infer module identity from a
// cached VIN or from FRAM alone. A used replay is a hard stop, including when
// power failed between committing InFlight and transmitting the replay key.
inline RecoveryAction recoveryAction(const Record &record, bool armed,
                                     const char *liveVin) {
    const bool liveVinMatches = liveVin && validVin(liveVin) &&
                                std::strcmp(record.vin, liveVin) == 0;
    return recoveryDecision(record.state, armed, liveVinMatches,
                            record.inFlight, record.next,
                            record.replayUsed, record.error);
}

} // namespace cem
