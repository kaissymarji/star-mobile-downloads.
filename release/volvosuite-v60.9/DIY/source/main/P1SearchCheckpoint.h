// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1FramJournal.h"
#include "P1Search.h"

namespace p1 {

// The caller fills part, moduleLabel, configFingerprint and activeElapsedUs in
// the journal record before calling this function. It succeeds only at a
// completed rank-round boundary, a completed validation pair, a sweep request
// boundary, or a terminal state. A failed save must leave the old FRAM record.
bool searchToCheckpoint(const SearchState &search, Checkpoint &checkpoint);

// The caller must verify the live physical unit and config fingerprint first.
// This rebuilds the next request from the durable cursor. No request is
// skipped; a crash before the FRAM commit may replay the in-flight request.
bool searchFromCheckpoint(const Checkpoint &checkpoint, const SearchConfig &config,
                          SearchState &search);

} // namespace p1
