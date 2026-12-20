/* SPDX-License-Identifier: GPL-3.0 */
/*
 * P2 CEM timing-search algorithm, derived from p2_teensy_no_dump.ino.
 * Copyright (C) 2020, 2021 Vitaly Mayatskikh <v.mayatskih@gmail.com>
 *               2020 Christian Molson <christian@cmolabs.org>
 *               2020 Mark Dapoz <md@dapoz.ca>
 *               2026 Rick Hale Parker RickParker22@gmail.com
 *
 * This work is licensed under the GNU GPL, version 3.
 */
#ifndef P2_SEARCH_H
#define P2_SEARCH_H

#include <array>
#include <cstddef>
#include <cstdint>

namespace p2 {

constexpr std::size_t kPinLength = 6;
constexpr uint32_t kP2HCanBitrate = 500000;
constexpr uint32_t kUnlockRequestId = 0x000ffffe;
constexpr uint32_t kUnlockReplyId = 0x00000003;
constexpr uint8_t kCemHighSpeedId = 0x50;
constexpr uint32_t kTimingWindowUs = 2000;

using Pin = std::array<uint8_t, kPinLength>;
using Shuffle = std::array<uint8_t, kPinLength>;
using ModuleIdentity = std::array<uint8_t, 17>;
constexpr uint32_t kLegacyCheckpointMagic = 0x50324831u; // P2H1.
constexpr uint32_t kBoundCheckpointMagic = 0x50324832u;  // P2H2.
constexpr char kHostProfileId[] = "P2-V200-HOST-V2";

struct ModuleBinding {
  ModuleIdentity identity{}; // Stable VIN/serial or caller-assigned module token.
  uint32_t livePart = 0; // Fresh electronic part, never an allowlist.
  uint32_t sessionId = 0; // Reused only for the same physical-module resume.
  std::array<char, 17> profileId{};
  bool deviceUnique = false; // True only if read from this physical CEM.
  bool resumeConfirmed = false; // User confirmed same CEM after reconnect.
};

struct CanFrame {
  uint32_t id = 0;
  bool extended = false;
  std::array<uint8_t, 8> data{};
};

enum class ExchangeStatus : uint8_t {
  Ok,               // Timing and a CAN reply were captured.
  TimingUnavailable, // RXD edge-gap measurement could not be made.
  CanUnavailable,    // Send failed or the reply timed out.
};

struct Exchange {
  ExchangeStatus status = ExchangeStatus::CanUnavailable;
  uint32_t maxGapUs = 0; // Maximum inter-edge gap in the 2 ms RXD window.
  CanFrame reply{};
};

// The adapter sends the request on high-speed CAN, measures RXD timing, then
// returns the paired reply frame. It must exclude TX echo and stale replies.
// This library validates the reply ID, service and status again before use.
class TimingCanPort {
 public:
  virtual ~TimingCanPort() = default;
  virtual Exchange exchange(const CanFrame& request,
                            uint32_t timingWindowUs,
                            uint32_t replyTimeoutMs) = 0;
};

// Same inclusive/exclusive bounds as Arduino random(low, high).
class RandomSource {
 public:
  virtual ~RandomSource() = default;
  virtual uint32_t next(uint32_t lowInclusive,
                        uint32_t highExclusive) = 0;
};

enum class Phase : uint8_t { Profile, Rank, BruteForce, Verify };
struct Progress {
  Phase phase = Phase::Profile;
  uint8_t position = 0;
  uint8_t round = 0;
  uint64_t attempts = 0;
  uint64_t bruteIndex = 0;
  uint64_t bruteTotal = 0;
  Pin candidate{}; // In crack order, not wire order.
};

class Observer {
 public:
  virtual ~Observer() = default;
  // Return false to stop. Called before each exchange, including verification.
  virtual bool beforeAttempt(const Progress& progress) = 0;
};

struct Round {
  uint8_t range = 0;     // Number of current candidates retained.
  uint16_t samples = 0;  // Samples for each of 100 adjacent-byte values.
};

// The default schedule and histogram bounds match the Teensy implementation.
// A custom schedule is useful for deterministic offline tests, not validated
// for PIN recovery on a physical CEM.
struct Config {
  uint16_t profileSamples = 1000;
  uint8_t calculatedBytes = 3;
  std::array<Round, 7> rounds{{
      {100, 10}, {50, 20}, {25, 50}, {12, 100},
      {6, 200}, {3, 300}, {2, 400}}};
  uint8_t roundCount = 7;
  uint32_t replyTimeoutMs = 1000;
  uint32_t verifyTimeoutMs = 10;
  int8_t averageDeltaMin = -8;
  int8_t averageDeltaMax = 12;
};

enum class ResultStatus : uint8_t {
  Verified,
  Exhausted,
  VerificationFailed,
  Stopped,
  TransportError,
  CheckpointError,
  ResumeConfirmationRequired,
  InvalidConfig,
};

struct Result {
  ResultStatus status = ResultStatus::InvalidConfig;
  Pin pinInWireOrder{};
  uint64_t attempts = 0;
  uint32_t profileAverageUs = 0;
  uint32_t histogramMinUs = 0;
  uint32_t histogramMaxUs = 0; // Exclusive.
};

constexpr Shuffle kP2HShuffle{{3, 1, 5, 0, 2, 4}};

uint8_t toBcd(uint8_t decimal);
bool isBcd(uint8_t value);
CanFrame makeUnlockRequest(const Pin& pinInCrackOrder,
                           const Shuffle& shuffle = kP2HShuffle);
Pin toWireOrder(const Pin& pinInCrackOrder,
                const Shuffle& shuffle = kP2HShuffle);
bool isPairedReply(const CanFrame& reply);
bool isUnlockSuccess(const CanFrame& reply);

enum class AttemptKind : uint8_t {
  TransportError, NonPairedReply, Rejected, Accepted
};
AttemptKind classifyExchange(const Exchange& exchange);

Pin makeTimingCandidate(const Pin& prefix, uint8_t position,
                        uint8_t value, uint8_t adjacentDecimal,
                        uint16_t sample, uint8_t range,
                        RandomSource& random);
Pin makeBruteCandidate(const Pin& prefix, uint8_t calculatedBytes,
                       uint64_t index);
void rankByWeightedGap(std::array<uint8_t, 100>& candidates,
                       const std::array<uint64_t, 100>& scores,
                       uint8_t range);

enum class CheckpointStage : uint8_t {
  Profile, Rank, BruteForce, Verify, Complete
};

// Plain data for the caller to journal atomically, with CRC and two slots.
// Ranking checkpoints are saved at candidate boundaries: a sudden power cut
// can repeat the interrupted candidate but cannot skip an unmeasured one.
// Brute-force checkpoints are saved before every attempt.
struct Checkpoint {
  uint32_t magic = kBoundCheckpointMagic;
  uint32_t configFingerprint = 0;
  ModuleIdentity moduleIdentity{};
  uint32_t livePart = 0;
  uint32_t sessionId = 0;
  std::array<char, 17> profileId{};
  CheckpointStage stage = CheckpointStage::Profile;
  uint8_t position = 0;
  uint8_t round = 0;
  uint8_t nextCandidate = 0;
  uint64_t attempts = 0;
  uint64_t bruteIndex = 0;
  uint32_t profileAverageUs = 0;
  uint32_t histogramMinUs = 0;
  uint32_t histogramMaxUs = 0;
  Pin pin{}; // Crack order during ranking; wire order after success.
  ResultStatus terminalStatus = ResultStatus::InvalidConfig;
  std::array<uint8_t, 100> candidateOrder{};
  std::array<uint64_t, 100> weightedGapScores{};
};

// Unavailable means the FRAM read itself failed. It must never be treated as
// an empty journal or authorize a new checkpoint write.
enum class LoadStatus : uint8_t { Empty, Loaded, Corrupt, Unavailable };
class CheckpointStore {
 public:
  virtual ~CheckpointStore() = default;
  virtual LoadStatus load(Checkpoint& state) = 0;
  virtual bool save(const Checkpoint& state) = 0;
};

class Search {
 public:
  Search(TimingCanPort& port, RandomSource& random, Observer& observer,
         const Config& config = Config{},
         const Shuffle& shuffle = kP2HShuffle,
         const ModuleBinding& binding = ModuleBinding{});
  Result run();
  Result run(CheckpointStore& store);

 private:
  Result runWithStore(CheckpointStore* store);
  TimingCanPort& port_;
  RandomSource& random_;
  Observer& observer_;
  Config config_;
  Shuffle shuffle_;
  ModuleBinding binding_;
};

} // namespace p2
#endif // P2_SEARCH_H
