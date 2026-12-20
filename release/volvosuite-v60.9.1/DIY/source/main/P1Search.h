// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace p1 {

// This engine has no CAN, USB, FRAM, logging, or part-number dependency.
// The caller must supply an independently calibrated one-request-at-a-time
// timing probe. A positive authorization status is the only success signal.
constexpr std::size_t SearchCandidates = 100;
constexpr std::size_t SearchDepth = 4;
constexpr uint32_t SearchRequestId = 0x000ffffe;

enum class SearchPhase : uint8_t {
    Rank, Validate, Sweep, Found, Exhausted, Cancelled, Inconclusive, Error
};

struct ProbeResult {
    bool authorized = false;
    bool latencyValid = false;
    double latencyUs = 0;
    // False for missing/ambiguous CAN status, even if a timing edge exists.
    // Sweep advances only after a valid negative or positive status reply.
    bool replyValid = true;
};

using ProbeCallback = ProbeResult (*)(void *context, const uint8_t payload[8]);
using CancelCallback = bool (*)(void *context);

struct SearchProgress {
    SearchPhase phase = SearchPhase::Rank;
    uint8_t position = 0; // B0..B3; 4 is the B4/B5 status sweep.
    uint8_t round = 0;
    uint8_t roundCount = 0;
    uint8_t activeCandidates = 0;
    uint32_t roundPairs = 0;
    uint32_t validationPairs = 0;
    uint32_t sweepIndex = 0;
    uint32_t candidatesChecked = 0;
    uint64_t probes = 0;
    uint64_t probeBudget = 0;
    // Never includes a trial, recovered byte, prefix, or PIN.
};

using ProgressCallback = void (*)(void *context, const SearchProgress &progress);

struct SearchConfig {
    std::array<uint8_t, 5> rankCandidateCounts{{100, 90, 50, 20, 5}};
    std::array<uint16_t, 5> rankBlocks{{100, 400, 1000, 2000, 5000}};
    uint8_t rankRoundCount = 5;
    uint16_t maxFillerAttempts = 1000;
    uint8_t maxMissingPairs = 3;
    uint16_t minValidationPairs = 200;
    uint32_t maxValidationPairs = 25000;
    uint8_t retryTopCandidates = 20;
    double effectUs = 1.9;
    double pairSdUs = 26.4;
    // An isolated embedded timing fault cannot poison a durable rank moment.
    // Outliers are retried as missing pairs, then fail closed.
    double maxPairedDeltaUs = 1000;
    double falseAccept = 1e-5;
    double falseReject = 0.01;
    uint64_t maxProbes = 2500000;
    uint32_t progressEveryProbes = 1000;
    // Deliberately no 6-sigma early lock. Every accepted byte must pass
    // independent paired sequential validation; only positive status wins.
    bool valid() const;
};

// POD-like state: copy or serialize all fields at a safe boundary. In
// particular, pair payloads and the RNG state make mid-pair restoration exact.
// The FRAM adapter may instead checkpoint completed rank rounds and replay an
// interrupted round. It must not advance a cursor past an unprobed candidate.
struct SearchState {
    uint32_t version = 1;
    SearchPhase phase = SearchPhase::Rank;
    uint64_t rngState = 1;
    uint64_t probes = 0;
    uint32_t candidatesChecked = 0;
    uint8_t position = 0;
    std::array<uint8_t, 6> pin{}; // Secret: do not log or serialize unprotected.

    uint8_t reference = 0;
    uint8_t rankRound = 0;
    uint16_t rankBlock = 0;
    uint8_t activeCount = 100;
    uint8_t blockCount = 0;
    uint8_t blockCursor = 0;
    std::array<uint8_t, SearchCandidates> rankOrder{};
    std::array<uint8_t, SearchCandidates> blockOrder{};
    std::array<double, SearchCandidates> rankSums{};
    std::array<double, SearchCandidates> rankSumSquares{};
    std::array<uint32_t, SearchCandidates> rankCounts{};
    uint32_t rankPairs = 0;

    // Each completed depth keeps its full order for validation/backtracking.
    std::array<std::array<uint8_t, SearchCandidates>, SearchDepth> backtrackOrder{};
    std::array<uint8_t, SearchDepth> backtrackCursor{};
    std::array<uint8_t, SearchDepth> backtrackPass{};
    uint8_t validationCandidate = 0;
    uint8_t validationReference = 0;
    uint32_t validationPairs = 0;
    double validationLogRatio = 0;

    // A shuffled complete B4/B5 permutation is reproducible from sweepSeed.
    uint64_t sweepSeed = 0;
    uint32_t sweepNextIndex = 0;

    // One in-flight matched pair. Both CAN payloads share exactly the same
    // suffix and have the same stuffed-bit count.
    bool pairReady = false;
    bool pairFirstDone = false;
    uint8_t pairMissing = 0;
    uint8_t pairCandidate = 0;
    bool pairCandidateFirst = true;
    bool firstLatencyValid = false;
    double firstLatencyUs = 0;
    std::array<uint8_t, 8> candidatePayload{};
    std::array<uint8_t, 8> referencePayload{};
};

class Search {
public:
    explicit Search(SearchConfig config = SearchConfig{}, uint64_t seed = 1);
    Search(SearchConfig config, const SearchState &restored);

    const SearchState &state() const { return state_; }
    SearchState &state() { return state_; }
    SearchProgress progress() const;
    // Executes at most one hardware probe. Cancellation leaves state intact
    // so the caller can resume at the same candidate/pair.
    SearchPhase step(ProbeCallback probe, void *probeContext,
                     CancelCallback cancelled = nullptr, void *cancelContext = nullptr,
                     ProgressCallback progress = nullptr, void *progressContext = nullptr);

    static uint8_t bcdFromOrdinal(uint8_t ordinal);
    static bool isBcd(uint8_t value);
    static int stuffCount(uint32_t canId, const uint8_t *payload, std::size_t length);
    static bool matchedPair(const uint8_t *prefix, uint8_t prefixLength,
                            uint8_t candidate, uint8_t reference,
                            uint64_t &rngState, uint16_t maxAttempts,
                            uint8_t candidatePayload[8], uint8_t referencePayload[8]);

private:
    SearchConfig config_;
    SearchState state_;
    std::array<uint16_t, 10000> sweepOrder_{};

    static uint32_t random32(uint64_t &state);
    static uint32_t randomBelow(uint64_t &state, uint32_t bound);
    void resetRank();
    bool chooseReference();
    void makeBlock();
    void finishRound();
    void beginValidation();
    void nextValidation();
    void finishValidation(bool accepted);
    void makeSweepOrder();
    void beginSweep();
    bool preparePair();
    void completePair(double candidateUs, double referenceUs);
    void notify(ProgressCallback callback, void *context, bool force) const;
};

} // namespace p1
