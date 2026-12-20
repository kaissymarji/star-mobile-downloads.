// SPDX-License-Identifier: GPL-3.0-only
#include "P1SearchCheckpoint.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace p1 {
namespace {

constexpr double LlrScale = 1000000.0;

uint8_t ordinal(uint8_t bcd) {
    return static_cast<uint8_t>((bcd >> 4) * 10 + (bcd & 0x0f));
}

bool validOrder(const std::array<uint8_t, SearchCandidates> &order) {
    bool seen[SearchCandidates] = {};
    for (uint8_t value : order) {
        if (value >= SearchCandidates || seen[value]) return false;
        seen[value] = true;
    }
    return true;
}

bool inRange(double value, double minimum, double maximum) {
    return std::isfinite(value) && value >= minimum && value <= maximum;
}

} // namespace

bool searchToCheckpoint(const SearchState &search, Checkpoint &checkpoint) {
    const bool active = search.phase == SearchPhase::Rank ||
        search.phase == SearchPhase::Validate || search.phase == SearchPhase::Sweep;
    if (search.version != 1 || search.position > 4 || search.rngState == 0 ||
        !validOrder(search.rankOrder) ||
        (active && (search.pairReady || search.pairFirstDone ||
                    search.pairMissing != 0)) || search.validationPairs > 65535 ||
        !inRange(search.validationLogRatio, -1e12, 1e12) ||
        !Search::isBcd(search.reference) ||
        !Search::isBcd(search.validationCandidate) ||
        !Search::isBcd(search.validationReference)) return false;
    for (uint8_t value : search.pin)
        if (!Search::isBcd(value)) return false;
    if (search.phase == SearchPhase::Rank) {
        if (search.position >= 4 || search.rankBlock != 0 ||
            search.blockCount != 0 || search.blockCursor != 0) return false;
    } else if (search.phase == SearchPhase::Validate) {
        if (search.position >= 4) return false;
    } else if (search.phase == SearchPhase::Sweep) {
        if (search.position != 4 || search.sweepSeed == 0 ||
            search.sweepNextIndex > 10000) return false;
    } else if (search.phase != SearchPhase::Found &&
               search.phase != SearchPhase::Exhausted &&
               search.phase != SearchPhase::Inconclusive &&
               search.phase != SearchPhase::Error) return false;

    Checkpoint candidate = checkpoint;
    switch (search.phase) {
    case SearchPhase::Rank: candidate.stage = Stage::Rank; break;
    case SearchPhase::Validate: candidate.stage = Stage::Backtrack; break;
    case SearchPhase::Sweep: candidate.stage = Stage::Sweep; break;
    case SearchPhase::Found: candidate.stage = Stage::Complete; break;
    case SearchPhase::Exhausted: candidate.stage = Stage::Exhausted; break;
    default: candidate.stage = Stage::Error; break;
    }
    candidate.verified = search.phase == SearchPhase::Found;
    candidate.position = search.position;
    candidate.rankRound = search.rankRound;
    candidate.nextCandidate = search.phase == SearchPhase::Validate ?
        ordinal(search.validationReference) : 0;
    candidate.lockedMask = search.position >= 4 ? 0x0f :
        static_cast<uint8_t>((1u << search.position) - 1u);
    candidate.rankReference = ordinal(search.reference);
    candidate.validationCandidate = ordinal(search.validationCandidate);
    candidate.validationPairs = static_cast<uint16_t>(search.validationPairs);
    candidate.validationLlr = static_cast<int64_t>(
        std::llround(search.validationLogRatio * LlrScale));
    candidate.validationPass = search.position < 4 ?
        search.backtrackPass[search.position] : 0;
    candidate.validationCursor = search.position < 4 ?
        search.backtrackCursor[search.position] : 0;
    candidate.backtrackDepth = search.position >= 4 ? 3 : search.position;
    candidate.rngState = search.rngState;
    candidate.backtrackCursor = search.backtrackCursor;
    candidate.backtrackPass = search.backtrackPass;
    candidate.sweepSeed = search.sweepSeed;
    candidate.sweepNextIndex = search.sweepNextIndex;
    candidate.inFlightSweepIndex = NoSweepIndex;
    candidate.attempts = search.probes;
    candidate.pin = search.pin;
    candidate.rankOrder = search.rankOrder;
    for (std::size_t depth = 0; depth < SearchDepth; ++depth)
        if (validOrder(search.backtrackOrder[depth]))
            candidate.backtrackOrder[depth] = search.backtrackOrder[depth];

    for (std::size_t i = 0; i < SearchCandidates; ++i) {
        const uint32_t count = search.rankCounts[i];
        if (count > MaxRankPairsPerCandidate ||
            !inRange(search.rankSums[i], -1000.0 * count, 1000.0 * count) ||
            !inRange(search.rankSumSquares[i], 0, 1000000.0 * count))
            return false;
        const double sumTicks = search.rankSums[i] * 10.0;
        const double squaresUnits = search.rankSumSquares[i] / 4.0;
        if (!inRange(sumTicks, std::numeric_limits<int32_t>::min(),
                     std::numeric_limits<int32_t>::max()) ||
            !inRange(squaresUnits, 0, std::numeric_limits<uint32_t>::max()))
            return false;
        candidate.rankDeltaSumTicks100ns[i] = static_cast<int32_t>(std::llround(sumTicks));
        candidate.rankSumSquares4Us2[i] = static_cast<uint32_t>(std::llround(squaresUnits));
        candidate.rankSamples[i] = static_cast<uint16_t>(count);
    }
    if (!validCheckpoint(candidate)) return false;
    checkpoint = candidate;
    return true;
}

bool searchFromCheckpoint(const Checkpoint &checkpoint, const SearchConfig &config,
                          SearchState &search) {
    if (!validCheckpoint(checkpoint) || !config.valid() ||
        checkpoint.attempts > config.maxProbes ||
        checkpoint.rankRound > config.rankRoundCount ||
        checkpoint.rngState == 0 || checkpoint.inFlightSweepIndex != NoSweepIndex)
        return false;
    SearchState restored;
    switch (checkpoint.stage) {
    case Stage::Rank: restored.phase = SearchPhase::Rank; break;
    case Stage::Backtrack: restored.phase = SearchPhase::Validate; break;
    case Stage::Sweep: restored.phase = SearchPhase::Sweep; break;
    case Stage::Complete: restored.phase = SearchPhase::Found; break;
    case Stage::Exhausted: restored.phase = SearchPhase::Exhausted; break;
    default: return false;
    }
    if (restored.phase == SearchPhase::Rank && checkpoint.rankRound >= config.rankRoundCount)
        return false;
    if (restored.phase == SearchPhase::Sweep && checkpoint.sweepSeed == 0)
        return false;
    restored.rngState = checkpoint.rngState;
    restored.probes = checkpoint.attempts;
    restored.position = checkpoint.position;
    restored.pin = checkpoint.pin;
    restored.reference = Search::bcdFromOrdinal(checkpoint.rankReference);
    restored.rankRound = checkpoint.rankRound;
    restored.activeCount = config.rankCandidateCounts[
        checkpoint.rankRound < config.rankRoundCount ? checkpoint.rankRound :
        config.rankRoundCount - 1];
    restored.rankOrder = checkpoint.rankOrder;
    restored.backtrackOrder = checkpoint.backtrackOrder;
    restored.backtrackCursor = checkpoint.backtrackCursor;
    restored.backtrackPass = checkpoint.backtrackPass;
    restored.validationCandidate = Search::bcdFromOrdinal(checkpoint.validationCandidate);
    if (checkpoint.nextCandidate >= SearchCandidates) return false;
    restored.validationReference = Search::bcdFromOrdinal(checkpoint.nextCandidate);
    restored.validationPairs = checkpoint.validationPairs;
    restored.validationLogRatio = checkpoint.validationLlr / LlrScale;
    restored.sweepSeed = checkpoint.sweepSeed;
    restored.sweepNextIndex = checkpoint.sweepNextIndex;
    for (std::size_t i = 0; i < SearchCandidates; ++i) {
        restored.rankSums[i] = checkpoint.rankDeltaSumTicks100ns[i] / 10.0;
        restored.rankSumSquares[i] = checkpoint.rankSumSquares4Us2[i] * 4.0;
        restored.rankCounts[i] = checkpoint.rankSamples[i];
        restored.rankPairs += checkpoint.rankSamples[i];
    }
    search = restored;
    return true;
}

} // namespace p1
