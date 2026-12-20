// SPDX-License-Identifier: GPL-3.0-only
#include "P1Search.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>

namespace p1 {
namespace {

constexpr uint16_t CrcPolynomial = 0x4599;
constexpr uint8_t AuthPrefix[2] = {0x50, 0xbe};

constexpr uint16_t crcBitConst(uint16_t crc, uint8_t bit) {
    const bool feedback = (((crc >> 14) & 1u) ^ bit) != 0;
    crc = static_cast<uint16_t>((crc << 1) & 0x7fffu);
    return feedback ? static_cast<uint16_t>(crc ^ CrcPolynomial) : crc;
}

constexpr std::array<uint16_t, 256> makeCrc15ByteTable() {
    std::array<uint16_t, 256> table{};
    for (unsigned byte = 0; byte < 256; ++byte) {
        uint16_t crc = 0;
        for (int bit = 7; bit >= 0; --bit)
            crc = crcBitConst(crc, static_cast<uint8_t>((byte >> bit) & 1u));
        table[byte] = crc;
    }
    return table;
}

constexpr auto Crc15ByteTable = makeCrc15ByteTable();

inline uint16_t crcByte(uint16_t crc, uint8_t data) {
    const uint8_t idx = static_cast<uint8_t>(((crc >> 7) ^ data) & 0xffu);
    return static_cast<uint16_t>(((crc << 8) & 0x7fffu) ^ Crc15ByteTable[idx]);
}

bool terminal(SearchPhase phase) {
    return phase == SearchPhase::Found || phase == SearchPhase::Exhausted ||
           phase == SearchPhase::Cancelled || phase == SearchPhase::Inconclusive ||
           phase == SearchPhase::Error;
}

} // namespace

bool SearchConfig::valid() const {
    if (rankRoundCount == 0 || rankRoundCount > rankCandidateCounts.size() ||
        rankCandidateCounts[0] != 100 || maxFillerAttempts == 0 ||
        maxFillerAttempts > 6553 || minValidationPairs == 0 ||
        maxValidationPairs < minValidationPairs || retryTopCandidates > 100 ||
        effectUs <= 0 || pairSdUs <= 0 || maxPairedDeltaUs <= 0 ||
        !std::isfinite(effectUs) || !std::isfinite(pairSdUs) ||
        !std::isfinite(maxPairedDeltaUs) ||
        falseAccept <= 0 || falseAccept >= 0.5 ||
        falseReject <= 0 || falseReject >= 0.5 || maxProbes == 0 ||
        progressEveryProbes == 0)
        return false;
    for (uint8_t i = 0; i < rankRoundCount; ++i) {
        if (rankCandidateCounts[i] < 2 || rankBlocks[i] == 0)
            return false;
        if (i && rankCandidateCounts[i] >= rankCandidateCounts[i - 1])
            return false;
    }
    return true;
}

uint8_t Search::bcdFromOrdinal(uint8_t ordinal) {
    return static_cast<uint8_t>(((ordinal / 10) << 4) | (ordinal % 10));
}

bool Search::isBcd(uint8_t value) {
    return (value >> 4) <= 9 && (value & 0x0f) <= 9;
}

// Exact classical CAN 2.0B stuffing count from SOF through the CRC sequence,
// accelerated with a 256-entry constexpr CRC-15 byte table and packed words.
int Search::stuffCount(uint32_t canId, const uint8_t *payload, std::size_t length) {
    if (canId >= (1u << 29) || payload == nullptr || length > 8)
        return -1;
    // Fixed 39-bit extended CAN header:
    // SOF(1)=0 | baseId(11) | SRR,IDE(2)=3 | extId(18) | RTR,r1,r0(3)=0 | DLC(4)=length
    const uint64_t baseId = (canId >> 18) & 0x7ffu;
    const uint64_t extId = canId & 0x3ffffu;
    const uint64_t header39 =
        (baseId << 27) | (3ull << 25) | (extId << 7) | (uint64_t(length) & 0xfull);

    // Compute 15-bit CAN CRC: 7 header bits first, then 4 header bytes + `length` data bytes.
    uint16_t crc = 0;
    for (int bit = 38; bit >= 32; --bit)
        crc = crcBitConst(crc, static_cast<uint8_t>((header39 >> bit) & 1u));
    crc = crcByte(crc, static_cast<uint8_t>((header39 >> 24) & 0xffu));
    crc = crcByte(crc, static_cast<uint8_t>((header39 >> 16) & 0xffu));
    crc = crcByte(crc, static_cast<uint8_t>((header39 >> 8) & 0xffu));
    crc = crcByte(crc, static_cast<uint8_t>(header39 & 0xffu));
    for (std::size_t i = 0; i < length; ++i)
        crc = crcByte(crc, payload[i]);

    // Count bit stuffing transitions across header39, payload[0..length-1], and crc(15).
    int last = -1;
    int run = 0;
    int inserted = 0;
    auto feedWord = [&](uint64_t word, int width) {
        for (int bit = width - 1; bit >= 0; --bit) {
            const int b = static_cast<int>((word >> bit) & 1u);
            if (b == last) {
                if (++run == 5) {
                    ++inserted;
                    last = 1 - b;
                    run = 1;
                }
            } else {
                last = b;
                run = 1;
            }
        }
    };
    feedWord(header39, 39);
    if (length == 8) {
        uint64_t data64 = 0;
        for (unsigned i = 0; i < 8; ++i)
            data64 = (data64 << 8) | payload[i];
        feedWord(data64, 64);
    } else if (length > 0) {
        uint64_t dataW = 0;
        for (std::size_t i = 0; i < length; ++i)
            dataW = (dataW << 8) | payload[i];
        feedWord(dataW, static_cast<int>(length * 8));
    }
    feedWord(crc, 15);
    return inserted;
}

uint32_t Search::random32(uint64_t &state) {
    if (state == 0) state = 0x9e3779b97f4a7c15ull;
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return static_cast<uint32_t>((state * 2685821657736338717ull) >> 32);
}

uint32_t Search::randomBelow(uint64_t &state, uint32_t bound) {
    return bound ? static_cast<uint32_t>((uint64_t(random32(state)) * bound) >> 32) : 0;
}

bool Search::matchedPair(const uint8_t *prefix, uint8_t prefixLength,
                         uint8_t candidate, uint8_t reference,
                         uint64_t &rngState, uint16_t maxAttempts,
                         uint8_t candidatePayload[8], uint8_t referencePayload[8]) {
    if (prefixLength > 4 || (prefixLength && !prefix) || !isBcd(candidate) ||
        !isBcd(reference) || candidate == reference || maxAttempts == 0 ||
        !candidatePayload || !referencePayload)
        return false;
    for (uint8_t i = 0; i < prefixLength; ++i)
        if (!isBcd(prefix[i])) return false;
    const uint16_t random_budget = maxAttempts >= 1000 ? 256 : maxAttempts;
    candidatePayload[0] = referencePayload[0] = AuthPrefix[0];
    candidatePayload[1] = referencePayload[1] = AuthPrefix[1];
    for (uint8_t i = 0; i < prefixLength; ++i)
        candidatePayload[2 + i] = referencePayload[2 + i] = prefix[i];
    candidatePayload[2 + prefixLength] = candidate;
    referencePayload[2 + prefixLength] = reference;
    for (uint16_t attempt = 0; attempt < random_budget; ++attempt) {
        for (uint8_t i = static_cast<uint8_t>(3 + prefixLength); i < 8; ++i) {
            const uint8_t tail = bcdFromOrdinal(static_cast<uint8_t>(randomBelow(rngState, 100)));
            candidatePayload[i] = referencePayload[i] = tail;
        }
        if (stuffCount(SearchRequestId, candidatePayload, 8) ==
            stuffCount(SearchRequestId, referencePayload, 8))
            return true;
    }
    if (maxAttempts < 1000) return false;
    if (prefixLength == 4) {
        uint32_t idx = randomBelow(rngState, 100);
        for (unsigned k = 0; k < 100u; ++k) {
            candidatePayload[7] = referencePayload[7] = bcdFromOrdinal(static_cast<uint8_t>(idx));
            if (stuffCount(SearchRequestId, candidatePayload, 8) ==
                stuffCount(SearchRequestId, referencePayload, 8))
                return true;
            idx = (idx + 73u) % 100u;
        }
        return false;
    }
    if (prefixLength == 3) {
        uint32_t idx = randomBelow(rngState, 10000);
        for (unsigned k = 0; k < 10000u; ++k) {
            candidatePayload[6] = referencePayload[6] = bcdFromOrdinal(static_cast<uint8_t>(idx / 100u));
            candidatePayload[7] = referencePayload[7] = bcdFromOrdinal(static_cast<uint8_t>(idx % 100u));
            if (stuffCount(SearchRequestId, candidatePayload, 8) ==
                stuffCount(SearchRequestId, referencePayload, 8))
                return true;
            idx = (idx + 7919u) % 10000u;
        }
        return false;
    }
    for (uint8_t i = static_cast<uint8_t>(3 + prefixLength); i < 5; ++i)
        candidatePayload[i] = referencePayload[i] =
            bcdFromOrdinal(static_cast<uint8_t>(randomBelow(rngState, 100)));
    uint32_t idx = randomBelow(rngState, 1000000);
    for (unsigned k = 0; k < 1000000u; ++k) {
        candidatePayload[5] = referencePayload[5] = bcdFromOrdinal(static_cast<uint8_t>(idx / 10000u));
        candidatePayload[6] = referencePayload[6] = bcdFromOrdinal(static_cast<uint8_t>((idx / 100u) % 100u));
        candidatePayload[7] = referencePayload[7] = bcdFromOrdinal(static_cast<uint8_t>(idx % 100u));
        if (stuffCount(SearchRequestId, candidatePayload, 8) ==
            stuffCount(SearchRequestId, referencePayload, 8))
            return true;
        idx = (idx + 791917u) % 1000000u;
    }
    return false;
}

Search::Search(SearchConfig config, uint64_t seed) : config_(config) {
    state_.rngState = seed ? seed : 0x9e3779b97f4a7c15ull;
    if (!config_.valid()) state_.phase = SearchPhase::Error;
    else resetRank();
}

Search::Search(SearchConfig config, const SearchState &restored)
    : config_(config), state_(restored) {
    if (!config_.valid() || restored.version != 1 || restored.position > 4 ||
        restored.probes > config_.maxProbes || restored.rngState == 0 ||
        (restored.phase == SearchPhase::Rank &&
         (restored.position >= 4 || restored.rankRound >= config_.rankRoundCount ||
          restored.activeCount != config_.rankCandidateCounts[restored.rankRound] ||
          restored.blockCount > restored.activeCount ||
          restored.blockCursor > restored.blockCount)) ||
        (restored.phase == SearchPhase::Validate && restored.position >= 4) ||
        (restored.phase == SearchPhase::Sweep &&
         (restored.position != 4 || restored.sweepSeed == 0 ||
          restored.sweepNextIndex > 10000)))
        state_.phase = SearchPhase::Error;
    else if (state_.phase == SearchPhase::Sweep && state_.sweepSeed != 0)
        makeSweepOrder();
}

void Search::resetRank() {
    state_.phase = SearchPhase::Rank;
    state_.rankRound = 0;
    state_.rankBlock = 0;
    state_.activeCount = config_.rankCandidateCounts[0];
    state_.blockCount = 0;
    state_.blockCursor = 0;
    state_.rankPairs = 0;
    state_.pairReady = false;
    state_.pairFirstDone = false;
    state_.pairMissing = 0;
    state_.rankSums.fill(0);
    state_.rankSumSquares.fill(0);
    state_.rankCounts.fill(0);
    for (uint8_t i = 0; i < 100; ++i) state_.rankOrder[i] = i;
    if (!chooseReference()) state_.phase = SearchPhase::Inconclusive;
}

bool Search::chooseReference() {
    constexpr uint8_t proposed[] = {0x00, 0x11, 0x22, 0x33, 0x99};
    uint8_t first[8] = {}, second[8] = {};
    for (uint8_t reference : proposed) {
        bool allMatched = true;
        for (uint8_t ordinal = 0; ordinal < 100; ++ordinal) {
            const uint8_t candidate = bcdFromOrdinal(ordinal);
            if (candidate == reference) continue;
            if (!matchedPair(state_.pin.data(), state_.position, candidate, reference,
                             state_.rngState, config_.maxFillerAttempts, first, second)) {
                allMatched = false;
                break;
            }
        }
        if (allMatched) { state_.reference = reference; return true; }
    }
    return false;
}

void Search::makeBlock() {
    state_.blockCount = 0;
    for (uint8_t i = 0; i < state_.activeCount; ++i) {
        const uint8_t ordinal = state_.rankOrder[i];
        if (bcdFromOrdinal(ordinal) != state_.reference)
            state_.blockOrder[state_.blockCount++] = ordinal;
    }
    for (uint8_t i = state_.blockCount; i > 1; --i) {
        const uint8_t j = static_cast<uint8_t>(randomBelow(state_.rngState, i));
        std::swap(state_.blockOrder[i - 1], state_.blockOrder[j]);
    }
    state_.blockCursor = 0;
}

void Search::finishRound() {
    for (uint8_t i = 1; i < state_.activeCount; ++i) {
        const uint8_t ordinal = state_.rankOrder[i];
        const double score = bcdFromOrdinal(ordinal) == state_.reference ? 0.0 :
                             state_.rankSums[ordinal] / state_.rankCounts[ordinal];
        uint8_t j = i;
        while (j > 0) {
            const uint8_t previous = state_.rankOrder[j - 1];
            const double previousScore = bcdFromOrdinal(previous) == state_.reference ? 0.0 :
                state_.rankSums[previous] / state_.rankCounts[previous];
            if (previousScore >= score) break;
            state_.rankOrder[j] = previous;
            --j;
        }
        state_.rankOrder[j] = ordinal;
    }
    ++state_.rankRound;
    state_.rankBlock = 0;
    state_.blockCount = 0;
    state_.blockCursor = 0;
    if (state_.rankRound >= config_.rankRoundCount) {
        state_.backtrackOrder[state_.position] = state_.rankOrder;
        state_.backtrackCursor[state_.position] = 0;
        state_.backtrackPass[state_.position] = 0;
        beginValidation();
    } else {
        state_.activeCount = config_.rankCandidateCounts[state_.rankRound];
    }
}

void Search::beginValidation() {
    state_.phase = SearchPhase::Validate;
    nextValidation();
}

void Search::nextValidation() {
    while (true) {
        const uint8_t depth = state_.position;
        const uint8_t limit = state_.backtrackPass[depth] == 0 ? 100 :
            config_.retryTopCandidates;
        if (state_.backtrackCursor[depth] < limit) {
            const uint8_t ordinal = state_.backtrackOrder[depth]
                [state_.backtrackCursor[depth]];
            state_.validationCandidate = bcdFromOrdinal(ordinal);
            state_.validationReference = state_.validationCandidate == 0 ? 0x11 : 0x00;
            state_.validationPairs = 0;
            state_.validationLogRatio = 0;
            state_.pairReady = false;
            state_.pairFirstDone = false;
            state_.pairMissing = 0;
            state_.phase = SearchPhase::Validate;
            return;
        }
        if (state_.backtrackPass[depth] == 0 && config_.retryTopCandidates != 0) {
            state_.backtrackPass[depth] = 1;
            state_.backtrackCursor[depth] = 0;
            continue;
        }
        if (depth == 0) { state_.phase = SearchPhase::Exhausted; return; }
        --state_.position;
    }
}

void Search::finishValidation(bool accepted) {
    ++state_.candidatesChecked;
    ++state_.backtrackCursor[state_.position];
    state_.pairReady = false;
    state_.pairFirstDone = false;
    state_.pairMissing = 0;
    if (!accepted) { nextValidation(); return; }
    state_.pin[state_.position] = state_.validationCandidate;
    ++state_.position;
    if (state_.position == SearchDepth) beginSweep();
    else resetRank();
}

void Search::makeSweepOrder() {
    uint64_t rng = state_.sweepSeed;
    for (uint16_t i = 0; i < 10000; ++i) sweepOrder_[i] = i;
    for (uint32_t i = 10000; i > 1; --i) {
        const uint32_t j = randomBelow(rng, i);
        std::swap(sweepOrder_[i - 1], sweepOrder_[j]);
    }
}

void Search::beginSweep() {
    state_.phase = SearchPhase::Sweep;
    state_.sweepSeed = state_.rngState;
    state_.sweepNextIndex = 0;
    makeSweepOrder();
    uint64_t after = state_.sweepSeed;
    for (uint32_t i = 10000; i > 1; --i) (void)randomBelow(after, i);
    state_.rngState = after;
}

bool Search::preparePair() {
    const uint8_t candidate = state_.phase == SearchPhase::Rank ?
        bcdFromOrdinal(state_.blockOrder[state_.blockCursor]) : state_.validationCandidate;
    const uint8_t reference = state_.phase == SearchPhase::Rank ?
        state_.reference : state_.validationReference;
    state_.pairCandidate = candidate;
    const uint16_t attempts = state_.phase == SearchPhase::Rank ?
        static_cast<uint16_t>(config_.maxFillerAttempts * 10u) : config_.maxFillerAttempts;
    bool matched = matchedPair(state_.pin.data(), state_.position, candidate, reference,
        state_.rngState, attempts, state_.candidatePayload.data(),
        state_.referencePayload.data());
    if (!matched && state_.phase == SearchPhase::Validate) {
        constexpr uint8_t alternates[] = {0x11, 0x22, 0x99};
        for (uint8_t alternate : alternates) {
            if (alternate == candidate || alternate == reference) continue;
            if (matchedPair(state_.pin.data(), state_.position, candidate, alternate,
                            state_.rngState, attempts, state_.candidatePayload.data(),
                            state_.referencePayload.data())) {
                matched = true;
                break;
            }
        }
    }
    if (!matched) return false;
    state_.pairCandidateFirst = randomBelow(state_.rngState, 2) != 0;
    state_.pairReady = true;
    state_.pairFirstDone = false;
    return true;
}

void Search::completePair(double candidateUs, double referenceUs) {
    const double difference = candidateUs - referenceUs;
    state_.pairReady = false;
    state_.pairFirstDone = false;
    state_.pairMissing = 0;
    if (state_.phase == SearchPhase::Rank) {
        const uint8_t ordinal = state_.blockOrder[state_.blockCursor];
        state_.rankSums[ordinal] += difference;
        state_.rankSumSquares[ordinal] += difference * difference;
        ++state_.rankCounts[ordinal];
        ++state_.rankPairs;
        ++state_.blockCursor;
    } else {
        ++state_.validationPairs;
        const double delta = config_.effectUs;
        state_.validationLogRatio += delta * (difference - delta / 2) /
            (config_.pairSdUs * config_.pairSdUs);
        if (state_.validationPairs >= config_.minValidationPairs) {
            const double upper = std::log((1 - config_.falseReject) / config_.falseAccept);
            const double lower = std::log(config_.falseReject / (1 - config_.falseAccept));
            if (state_.validationLogRatio >= upper) { finishValidation(true); return; }
            if (state_.validationLogRatio <= lower) { finishValidation(false); return; }
        }
        if (state_.validationPairs >= config_.maxValidationPairs)
            finishValidation(false);
    }
}

SearchProgress Search::progress() const {
    SearchProgress result;
    result.phase = state_.phase;
    result.position = state_.position;
    result.round = state_.phase == SearchPhase::Rank ?
        static_cast<uint8_t>(state_.rankRound + 1) : 0;
    result.roundCount = config_.rankRoundCount;
    result.activeCandidates = state_.phase == SearchPhase::Rank ? state_.activeCount : 0;
    result.roundPairs = state_.rankPairs;
    result.validationPairs = state_.validationPairs;
    result.sweepIndex = state_.sweepNextIndex;
    result.candidatesChecked = state_.candidatesChecked;
    result.probes = state_.probes;
    result.probeBudget = config_.maxProbes;
    return result;
}

void Search::notify(ProgressCallback callback, void *context, bool force) const {
    if (callback && (force || state_.probes % config_.progressEveryProbes == 0))
        callback(context, progress());
}

SearchPhase Search::step(ProbeCallback probe, void *probeContext,
                         CancelCallback cancelled, void *cancelContext,
                         ProgressCallback progressCallback, void *progressContext) {
    if (terminal(state_.phase)) return state_.phase;
    if (!probe) { state_.phase = SearchPhase::Error; return state_.phase; }
    if (cancelled && cancelled(cancelContext)) {
        return SearchPhase::Cancelled;
    }
    if (state_.probes >= config_.maxProbes) {
        state_.phase = SearchPhase::Inconclusive;
        notify(progressCallback, progressContext, true);
        return state_.phase;
    }
    if (state_.phase == SearchPhase::Rank) {
        for (uint8_t transitions = 0; transitions <= config_.rankRoundCount; ++transitions) {
            if (state_.blockCount == 0) makeBlock();
            if (state_.blockCursor < state_.blockCount) break;
            ++state_.rankBlock;
            state_.blockCount = 0;
            if (state_.rankBlock >= config_.rankBlocks[state_.rankRound]) {
                finishRound();
                notify(progressCallback, progressContext, true);
                return state_.phase;
            }
        }
    }
    if (state_.phase == SearchPhase::Sweep) {
        if (state_.sweepNextIndex >= 10000) {
            state_.position = 3;
            nextValidation();
            notify(progressCallback, progressContext, true);
            return state_.phase;
        }
        const uint16_t ordinal = sweepOrder_[state_.sweepNextIndex];
        state_.pin[4] = bcdFromOrdinal(static_cast<uint8_t>(ordinal / 100));
        state_.pin[5] = bcdFromOrdinal(static_cast<uint8_t>(ordinal % 100));
        uint8_t payload[8] = {AuthPrefix[0], AuthPrefix[1]};
        std::memcpy(payload + 2, state_.pin.data(), 6);
        const ProbeResult result = probe(probeContext, payload);
        ++state_.probes;
        if (!result.replyValid) {
            if (result.authorized || state_.pairMissing >= config_.maxMissingPairs)
                state_.phase = SearchPhase::Inconclusive;
            else ++state_.pairMissing;
            notify(progressCallback, progressContext, terminal(state_.phase));
            return state_.phase;
        }
        state_.pairMissing = 0;
        ++state_.sweepNextIndex;
        if (result.authorized) state_.phase = SearchPhase::Found;
        notify(progressCallback, progressContext, terminal(state_.phase));
        return state_.phase;
    }
    if (state_.phase != SearchPhase::Rank && state_.phase != SearchPhase::Validate)
        return state_.phase;
    if (!state_.pairReady && !preparePair()) {
        state_.phase = SearchPhase::Inconclusive;
        notify(progressCallback, progressContext, true);
        return state_.phase;
    }
    const bool candidateNow = state_.pairFirstDone ? !state_.pairCandidateFirst :
        state_.pairCandidateFirst;
    const uint8_t *payload = candidateNow ? state_.candidatePayload.data() :
        state_.referencePayload.data();
    const ProbeResult result = probe(probeContext, payload);
    ++state_.probes;
    if (result.authorized && !result.replyValid) {
        state_.phase = SearchPhase::Inconclusive;
        notify(progressCallback, progressContext, true);
        return state_.phase;
    }
    if (result.authorized) {
        std::memcpy(state_.pin.data(), payload + 2, 6);
        state_.phase = SearchPhase::Found;
        notify(progressCallback, progressContext, true);
        return state_.phase;
    }
    if (result.replyValid && result.latencyValid && !std::isfinite(result.latencyUs)) {
        state_.phase = SearchPhase::Error;
        notify(progressCallback, progressContext, true);
        return state_.phase;
    }
    if (!state_.pairFirstDone) {
        state_.firstLatencyValid = result.replyValid && result.latencyValid;
        state_.firstLatencyUs = result.latencyUs;
        state_.pairFirstDone = true;
    } else {
        if (state_.firstLatencyValid && result.replyValid && result.latencyValid &&
            std::abs(state_.firstLatencyUs - result.latencyUs) <=
                config_.maxPairedDeltaUs) {
            const double candidateUs = state_.pairCandidateFirst ?
                state_.firstLatencyUs : result.latencyUs;
            const double referenceUs = state_.pairCandidateFirst ?
                result.latencyUs : state_.firstLatencyUs;
            completePair(candidateUs, referenceUs);
        } else {
            state_.pairReady = false;
            state_.pairFirstDone = false;
            if (state_.pairMissing >= config_.maxMissingPairs)
                state_.phase = SearchPhase::Inconclusive;
            else ++state_.pairMissing;
        }
    }
    notify(progressCallback, progressContext, terminal(state_.phase));
    return state_.phase;
}

} // namespace p1
