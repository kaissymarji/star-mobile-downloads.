// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "Journal.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace p1 {

// MB85RC256V: E2 ends at 0x40ff; P2 begins at 0x5000. P1 alone owns
// 0x4100..0x4fff. Neither existing journal format or address is changed.
constexpr uint16_t JournalSlot0 = 0x4100;
constexpr uint16_t JournalSlot1 = 0x4880;
constexpr uint16_t JournalSlotBytes = 0x0780;
constexpr uint16_t JournalEndExclusive = 0x5000;
constexpr uint32_t NoSweepIndex = 0xffffffffu;
constexpr std::size_t RankCandidates = 100;
constexpr uint16_t MaxRankPairsPerCandidate = 8500;
constexpr int32_t MaxPairDeltaTicks100ns = 10000; // +/-1000 us.
constexpr uint32_t MaxPairSquare4Us2 = 250000;    // 1000^2 / 4.

static_assert(JournalSlot0 >= 0x4100);
static_assert(JournalSlot0 + JournalSlotBytes == JournalSlot1);
static_assert(JournalSlot1 + JournalSlotBytes == JournalEndExclusive);
static_assert(JournalEndExclusive <= 0x8000);

enum class Stage : uint8_t {
    Idle = 0,
    Rank = 1,
    Sweep = 2,
    Verify = 3,
    Complete = 4,
    Exhausted = 5,
    Stopped = 6,
    Error = 7,
    Backtrack = 8,
};

struct Checkpoint {
    // A nonzero part and operator label bind an active checkpoint to the
    // live identify result. Equal part numbers alone cannot prove that two
    // physical CEMs are the same unit.
    uint32_t part = 0;
    char moduleLabel[18] = {};
    uint32_t configFingerprint = 0;
    Stage stage = Stage::Idle;
    uint8_t position = 0;       // 0..3 rank B0..B3; 4 for B4/B5 sweep.
    uint8_t rankRound = 0;
    uint16_t rankBlock = 0;      // Completed blocks in current round.
    uint8_t nextCandidate = 0;  // BCD ordinal 0..100 within this round.
    uint8_t lockedMask = 0;
    bool verified = false;
    uint8_t rankReference = 0;
    uint8_t validationPass = 0;
    uint8_t validationCursor = 0;
    uint8_t validationCandidate = 0;
    uint16_t validationPairs = 0;
    int64_t validationLlr = 0;  // Fixed-point log-likelihood score.
    uint8_t backtrackDepth = 0;
    uint64_t rngState = 0;
    std::array<uint8_t, 4> backtrackCursor{};
    std::array<uint8_t, 4> backtrackPass{};
    uint64_t sweepSeed = 0;  // Regenerates the B4/B5 permutation in RAM.
    uint32_t sweepNextIndex = 0;             // 0..10000, next durable pair.
    uint32_t inFlightSweepIndex = NoSweepIndex;
    uint64_t attempts = 0;
    uint64_t activeElapsedUs = 0;
    bool elapsedKnown = true;
    std::array<uint8_t, 6> pin{};            // Six BCD bytes, B0..B5.
    std::array<uint8_t, 4> rankLockStreak{};
    std::array<uint8_t, 4> rankConfidencePct{};
    // Exact bounded sums for 100 ns RMT paired deltas; squared deltas use
    // 4 us^2 units. With <=8500 pairs at <=1000 us each, both fit 32 bits.
    std::array<int32_t, RankCandidates> rankDeltaSumTicks100ns{};
    std::array<uint32_t, RankCandidates> rankSumSquares4Us2{};
    std::array<uint16_t, RankCandidates> rankSamples{};
    std::array<uint8_t, RankCandidates> rankOrder{};
    // Completed per-depth rankings for deterministic validation/backtracking.
    // The active rank's partial round is deliberately replayed on power loss.
    std::array<std::array<uint8_t, RankCandidates>, 4> backtrackOrder{};

    Checkpoint() {
        for (std::size_t i = 0; i < RankCandidates; ++i) {
            rankOrder[i] = static_cast<uint8_t>(i);
            for (auto &order : backtrackOrder)
                order[i] = static_cast<uint8_t>(i);
        }
    }
};

enum class LoadStatus : uint8_t { Empty, Loaded, Corrupt, IoError };

bool validCheckpoint(const Checkpoint &state);
bool matchesPart(const Checkpoint &state, uint32_t livePart);

class FramJournal {
public:
    explicit FramJournal(cem::ByteStore &bytes) : bytes_(bytes) {}
    LoadStatus load(Checkpoint &state);
    bool save(const Checkpoint &state);
    // Explicit fresh-start record. A newer Idle record supersedes old slots;
    // no P2/P3/E2 bytes are erased or reformatted.
    bool reset();

private:
    cem::ByteStore &bytes_;
    bool initialized_ = false;
    bool corrupt_ = false;
    bool explicitReset_ = false;
    int8_t activeSlot_ = -1;
    uint64_t generation_ = 0;
    uint32_t boundPart_ = 0;
};

} // namespace p1
