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
constexpr uint32_t kP2FingerprintSchemaVersion = 8;
constexpr uint32_t kP2LegacyFingerprintSchemaVersion = 7;
constexpr char kP2ProfileId[] = "P2-COMBINED-S4";
constexpr char kP2RobustProfileId[] = "P2-COMBINED-R4";
// Existing v7 journals keep their original profile IDs and scoring policy.
// They are never silently presented as v8 drift-checked rank evidence.
constexpr char kP2LegacyProfileId[] = "P2-COMBINED-S3";
constexpr char kP2LegacyRobustProfileId[] = "P2-COMBINED-R3";
constexpr uint8_t kP2ProfileSchema =
    static_cast<uint8_t>(kP2FingerprintSchemaVersion);
constexpr uint32_t kP2HCanBitrate = 500000;
constexpr uint32_t kUnlockRequestId = 0x000ffffe;
constexpr uint32_t kUnlockReplyId = 0x00000003;
constexpr uint8_t kCemHighSpeedId = 0x50;
constexpr uint32_t kTimingWindowUs = 2000;

using Pin = std::array<uint8_t, kPinLength>;
using Shuffle = std::array<uint8_t, kPinLength>;
using ModuleIdentity = std::array<uint8_t, 17>;

enum class ConnectionMode : uint8_t { Unknown = 0, Bench = 1, Obd2 = 2 };
enum class RankProfile : uint8_t {
  Standard = 0, Robust = 1, LegacyStandard = 2, LegacyRobust = 3
};
constexpr bool rank_profile_robust(RankProfile profile) {
  return profile == RankProfile::Robust || profile == RankProfile::LegacyRobust;
}
constexpr bool rank_profile_legacy(RankProfile profile) {
  return profile == RankProfile::LegacyStandard ||
         profile == RankProfile::LegacyRobust;
}

// The original 500 kbit/s source uses this byte order for both named CEM
// variants. A live part number has no verified variant/byte-order marker;
// callers may select another permutation explicitly for their module.
constexpr Shuffle kP2HShuffle{{3, 1, 5, 0, 2, 4}};
constexpr Shuffle kP2LShuffle{{3, 1, 5, 0, 2, 4}};
constexpr bool valid_shuffle(const Shuffle& shuffle) {
  uint8_t seen = 0;
  for (uint8_t value : shuffle) {
    if (value >= kPinLength || (seen & (1u << value))) return false;
    seen = static_cast<uint8_t>(seen | (1u << value));
  }
  return seen == 0x3fu;
}

// Stored in the CRC-protected P2 checkpoint. The legacy value stays readable
// so a saved PIN can still be revealed after a firmware update.
constexpr uint32_t kLegacyCheckpointMagic = 0x50324831; // P2H1
constexpr uint32_t kP2HCheckpointMagic = 0x50324832; // P2H2
constexpr uint32_t kP2LCheckpointMagic = 0x50324C32; // P2L2
constexpr uint32_t kP2HTurboCheckpointMagic = 0x50324833; // P2H3
constexpr uint32_t kP2LTurboCheckpointMagic = 0x50324C33; // P2L3
enum class PacingProfile : uint8_t { Safe10ms, Turbo0us500usIdle };

struct ModuleBinding {
  ModuleIdentity identity{}; // Stable VIN/serial or caller-assigned module token.
  uint32_t livePart = 0; // Fresh electronic 0x8E reply, never an allowlist.
  uint32_t sessionId = 0; // Retained across an explicit same-module resume.
  std::array<char, 17> profileId{};
  bool manualCemType = false; // Explicit L/H choice; Auto has no variant marker.
  bool manualShuffle = false; // Explicit logical-to-wire permutation.
  bool deviceUnique = false; // True only if read from this physical CEM.
  bool resumeConfirmed = false; // User confirmed same CEM after reconnect.
  ConnectionMode connectionMode = ConnectionMode::Bench;
};

struct CanFrame {
  uint32_t id = 0;
  bool extended = false;
  std::array<uint8_t, 8> data{};
};

enum class ExchangeStatus : uint8_t {
  Ok,               // A paired CAN reply; timing is optional only when marked.
  TimingUnavailable, // RXD edge-gap measurement could not be made.
  CanUnavailable,    // Send failed or the reply timed out.
};

struct Exchange {
  ExchangeStatus status = ExchangeStatus::CanUnavailable;
  uint32_t maxGapUs = 0; // Maximum inter-edge gap in the 2 ms RXD window.
  uint32_t gapNs = 0; // Exact RMT gap; zero accepts legacy maxGapUs input.
  // Brute/verify may classify a paired CAN reply without arming RMT. Profile
  // and rank leave this true and still require a nonzero timing sample.
  bool timingCaptured = true;
  CanFrame reply{};
};

// The adapter sends the request on high-speed CAN and returns the paired reply
// frame. Profile/rank also measure RXD timing. It must exclude TX echo and
// stale replies. This library validates IDE, reply ID, service and status again.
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
  // Zero until the rank worker selects its actual sweep depth and beam.
  uint8_t rankDepth = 0;
  uint8_t beamCount = 0;
  bool thirdByteFallback = false;
  uint64_t rankRemainingSamples = 0; // Full-schedule upper bound from this trial.
  uint64_t rankTotalSamples = 0; // Upper bound across the configured beam.
  Pin candidate{}; // In crack order, not wire order.
  uint8_t lockedMask = 0; // Wire-order B0..B5, one bit per established byte.
  uint8_t activeMask = 0; // Wire-order bytes in the current timing/brute trial.
  Pin displayPin{};       // Wire-order live BCD candidate; ignore unmasked bytes.
  uint8_t rankConfPct = 0; // Conservative confidence/progress hint, 0..100.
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

// Each sample unit executes 100 adjacent-byte trials per pass across two
// independently randomized passes (200 RMT 10 MHz captures per sample unit).
// The right-sized v8 schedule gives 200..2400 captures per round (6800
// cumulative captures per finalist) with adaptive early-dominance round skip,
// cutting per-parent trials from 1.55M to <=83.8k while preserving 10-block
// interleaved B2 drift verification.
struct Config {
  uint16_t profileSamples = 120;
  uint8_t calculatedBytes = 3;
  std::array<Round, 7> rounds{{
      {100, 3}, {54, 4}, {26, 5}, {12, 6},
      {6, 8}, {4, 10}, {3, 24}}};
  uint8_t roundCount = 7;
  uint8_t topK = 3; // Beam width for alternate ranked prefixes.
  uint32_t thirdByteMinMarginNs = 140;
  // v8 interleaves final B2 finalist blocks and checks repeatability in both
  // passes. Old S3/R3 sessions retain their v7 fingerprint and rank policy.
  bool driftAwareB2 = true;
  uint32_t replyTimeoutMs = 1000;
  uint32_t verifyTimeoutMs = 10;
  int8_t averageDeltaMin = -8;
  int8_t averageDeltaMax = 12;
  // FRAM commit cadence during untimed BruteForce (excluded from fingerprint).
  // Explicit Stop, fault, positive verification, and exhaustion always flush.
  uint16_t bruteSaveInterval = 63;
};

const char* rank_profile_id(RankProfile profile);
bool rank_profile_from_id(const char* id, RankProfile* profile);
Config rank_profile_config(RankProfile profile);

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

// Includes the shuffle in the durable checkpoint identity.
uint32_t checkpoint_fingerprint(const Config& config, const Shuffle& shuffle,
                                PacingProfile pacing = PacingProfile::Safe10ms,
                                ConnectionMode mode = ConnectionMode::Bench);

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
// Brute-force checkpoints are saved every bruteSaveInterval rejected attempts
// and on Stop, fault, positive verification, or exhaustion.
struct Checkpoint {
  uint32_t magic = kLegacyCheckpointMagic;
  uint32_t configFingerprint = 0;
  ModuleIdentity moduleIdentity{};
  uint32_t livePart = 0;
  uint32_t sessionId = 0;
  std::array<char, 17> profileId{};
  bool releaseVerified = false; // Set only after checked FF C8/CAN/RMT teardown.
  bool manualCemType = false;
  Shuffle shuffle = kP2HShuffle;
  bool manualShuffle = false;
  ConnectionMode connectionMode = ConnectionMode::Unknown;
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
  // Active search time saved with the checkpoint. Older v1 journals do not
  // contain this field, so elapsedKnown remains false after migration.
  uint64_t activeElapsedUs = 0;
  bool elapsedKnown = false;
  std::array<uint8_t, 100> candidateOrder{};
  std::array<uint64_t, 100> weightedGapScores{};
  uint8_t rankPass = 0;
  uint8_t rankParent = 0;
  uint8_t rankBeamCount = 0;
  uint8_t nextBeamCount = 0;
  uint8_t rankDepth = 3;
  uint8_t verifyAcceptCount = 0;
  CheckpointStage verifyOrigin = CheckpointStage::BruteForce;
  bool rankThirdWeak = false;
  std::array<uint32_t, 100> firstPassScores{};
  std::array<Pin, 3> rankBeam{};
  std::array<Pin, 3> nextBeam{};
  std::array<uint64_t, 3> rankBeamScores{};
  std::array<uint64_t, 3> nextBeamScores{};
};

// Full-schedule rank samples still to run, including the current trial.
// Early lock can finish sooner. The optional offsets describe the current
// candidate's adjacent byte and sample; checkpoint callers leave them zero.
uint64_t remainingRankTrials(const Config& config, const Checkpoint& state,
                             uint8_t adjacent = 0, uint16_t sample = 0);

// Validate the cursor and selected-prefix geometry before a saved v6 record
// can replace another module's journal or be used by the search worker.
bool valid_resume_checkpoint(const Checkpoint& state, const Config& config);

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
         const ModuleBinding& binding = ModuleBinding{},
         uint32_t checkpoint_magic = kP2HCheckpointMagic,
         PacingProfile pacing = PacingProfile::Safe10ms);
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
  uint32_t checkpoint_magic_;
  PacingProfile pacing_;
};

} // namespace p2
#endif // P2_SEARCH_H
