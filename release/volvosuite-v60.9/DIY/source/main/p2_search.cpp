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
#include "p2_search.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace p2 {
namespace {

constexpr uint64_t kStrongThirdLeaderFlag = 1ULL << 62;
constexpr uint64_t kStrongThirdRunnerFlag = 1ULL << 61;
constexpr unsigned kBeamPriorityShift = 61;
constexpr uint64_t kBeamRawScoreMask = (1ULL << 61) - 1ULL;
// Changes only the modern weak-B2 sweep plan.  Mixing this into the modern
// fingerprint prevents a pre-fix depth-two checkpoint from silently resuming
// under the Top-K-then-exhaustive policy.  Legacy v7 fingerprints are kept
// byte-for-byte compatible below.
constexpr uint32_t kWeakThirdTopKPlanVersion = 1u;

bool validProfileId(const std::array<char, 17>& id) {
  bool ended = false;
  unsigned length = 0;
  for (char value : id) {
    if (!value) { ended = true; continue; }
    if (ended || !((value >= 'A' && value <= 'Z') ||
                   (value >= '0' && value <= '9') ||
                   value == '-' || value == '_')) return false;
    ++length;
  }
  return ended && length > 0 && length < id.size();
}

bool validConfig(const Config& c, const Shuffle& shuffle) {
  if (c.profileSamples == 0 || c.calculatedBytes < 2 ||
      c.calculatedBytes > 3 || c.roundCount == 0 || c.roundCount > 7 ||
      c.topK == 0 || c.topK > 3 || c.bruteSaveInterval == 0 ||
      c.rounds[0].range != 100 ||
      c.rounds[c.roundCount - 1].range < c.topK ||
      c.averageDeltaMin >= c.averageDeltaMax ||
      c.replyTimeoutMs == 0 || c.verifyTimeoutMs == 0) {
    return false;
  }
  for (uint8_t i = 0; i < c.roundCount; ++i) {
    if (c.rounds[i].range < 2 || c.rounds[i].range > 100 ||
        c.rounds[i].samples == 0 ||
        (i > 0 && c.rounds[i].range > c.rounds[i - 1].range)) {
      return false;
    }
  }
  return valid_shuffle(shuffle);
}

uint32_t fingerprint(const Config& c, const Shuffle& shuffle,
                     PacingProfile pacing, ConnectionMode mode) {
  // FNV-1a over logical fields rather than padding bytes in Config.
  uint32_t hash = 2166136261u;
  const auto mix = [&hash](uint32_t value) {
    for (uint8_t i = 0; i < 4; ++i) {
      hash = (hash ^ (value & 0xffu)) * 16777619u;
      value >>= 8;
    }
  };
  mix(c.driftAwareB2 ? kP2FingerprintSchemaVersion :
                        kP2LegacyFingerprintSchemaVersion);
  if (c.driftAwareB2) {
    mix(0x5032544bu); // "P2TK": weak third byte tries measured Top-K first.
    mix(kWeakThirdTopKPlanVersion);
  }
  mix(c.profileSamples);
  mix(c.calculatedBytes);
  mix(c.roundCount);
  mix(c.topK);
  mix(c.thirdByteMinMarginNs);
  mix(c.replyTimeoutMs);
  mix(c.verifyTimeoutMs);
  mix(static_cast<uint8_t>(c.averageDeltaMin));
  mix(static_cast<uint8_t>(c.averageDeltaMax));
  for (uint8_t i = 0; i < c.roundCount; ++i) {
    mix(c.rounds[i].range);
    mix(c.rounds[i].samples);
  }
  for (uint8_t value : shuffle) mix(value);
  mix(static_cast<uint8_t>(mode));
  // The schema version separates new dynamic-module sessions from legacy
  // part-salted fingerprints. Turbo also binds its capture profile.
  if (pacing == PacingProfile::Turbo0us500usIdle) {
    mix(0x50325430u); // P2T0
    mix(0u);           // added spacing in microseconds
    mix(500000u);      // RMT idle in nanoseconds
  }
  return hash;
}

void resetOrder(Checkpoint& s) {
  for (uint8_t i = 0; i < 100; ++i) s.candidateOrder[i] = toBcd(i);
  s.weightedGapScores.fill(0);
  s.firstPassScores.fill(0);
  s.nextCandidate = 0;
  s.rankPass = 0;
  s.round = 0;
}

void shuffleOrder(Checkpoint& s, uint8_t range, RandomSource& random) {
  // Independently permute each pass so time drift does not always favor the
  // same BCD values. The order is journalled before the first trial.
  for (uint8_t i = range; i > 1; --i) {
    const uint8_t j = static_cast<uint8_t>(random.next(0, i) % i);
    std::swap(s.candidateOrder[i - 1], s.candidateOrder[j]);
  }
}

uint8_t adjacentAt(uint8_t ordinal, uint8_t value, uint8_t pass,
                   uint8_t round) {
  // 37 is coprime to 100: this visits every adjacent BCD value once, in a
  // different order for each candidate/pass while remaining resume-stable.
  const uint16_t offset = static_cast<uint16_t>(value) * 13u +
                          static_cast<uint16_t>(pass) * 43u +
                          static_cast<uint16_t>(round) * 19u;
  return static_cast<uint8_t>((37u * ordinal + offset) % 100u);
}

uint8_t bcdDecimal(uint8_t bcd) {
  return static_cast<uint8_t>((bcd >> 4) * 10 + (bcd & 0x0f));
}

bool validOrder(const std::array<uint8_t, 100>& order, uint8_t range) {
  std::array<bool, 100> seen{};
  for (uint8_t i = 0; i < range; ++i) {
    if (!isBcd(order[i])) return false;
    const uint8_t value = bcdDecimal(order[i]);
    if (seen[value]) return false;
    seen[value] = true;
  }
  return true;
}

uint32_t gapNs(const Exchange& x) {
  return x.gapNs ? x.gapNs : x.maxGapUs * 1000u;
}

uint32_t trimmedMeanNs(std::array<uint32_t, 100> adjacentMeans) {
  // Each adjacent BCD value gets equal weight; the top/bottom 10 values are
  // dropped so rare housekeeping gaps cannot dominate a candidate score.
  std::sort(adjacentMeans.begin(), adjacentMeans.end());
  uint64_t sum = 0;
  for (uint8_t i = 10; i < 90; ++i) sum += adjacentMeans[i];
  return static_cast<uint32_t>(sum / 80u);
}

// The final production round has three B2 finalists. Sample it as ten short
// interleaved blocks per finalist, rather than one long candidate-wide block.
// The completed block scores fit in the existing checkpoint's otherwise
// unused weightedGapScores cells, so the v6 FRAM record layout is unchanged.
constexpr uint8_t kDriftBlocks = 10;
constexpr uint8_t kDriftAdjacentsPerBlock = 10;
constexpr uint8_t kDriftBlockScoreOffset = 3;
constexpr uint8_t kDriftPriorScoreOffset = 63;
constexpr uint8_t kDriftSigmaSlot = 66;
constexpr uint8_t kProgressiveBlocks = 10;
static_assert(kDriftSigmaSlot < 100);

bool progressiveSweepMode(const Config& c) {
  return c.driftAwareB2 && c.roundCount > 1u;
}

bool driftAwareFinalRound(const Config& c, const Checkpoint& s) {
  return c.driftAwareB2 && s.position == 2 &&
         s.round + 1u == c.roundCount &&
         c.rounds[s.round].range == 3 && c.topK == 3;
}

uint8_t driftBlockScoreIndex(uint8_t pass, uint8_t block, uint8_t slot) {
  return static_cast<uint8_t>(kDriftBlockScoreOffset +
      pass * kDriftBlocks * 3u + block * 3u + slot);
}

// Exact CAN 2.0B extended-frame (29-bit ID 0x000FFFFE, DLC 8) bit-stuffing
// calculator and single-frame equal-stuffing filler solver. Matching frame
// stuffing across all candidates in a shuffled sweep eliminates on-wire frame
// length bias (e.g. high-stuffing BCD bytes such as 0x34/0x80/0x00 vs 0x15).
constexpr uint16_t kCanCrcPoly = 0x4599u;
constexpr uint16_t canCrcBit(uint16_t crc, uint8_t bit) {
  const bool fb = (((crc >> 14) & 1u) ^ bit) != 0;
  crc = static_cast<uint16_t>((crc << 1) & 0x7fffu);
  return fb ? static_cast<uint16_t>(crc ^ kCanCrcPoly) : crc;
}

constexpr std::array<uint16_t, 256> makeCanCrc15Table() {
  std::array<uint16_t, 256> table{};
  for (unsigned byte = 0; byte < 256; ++byte) {
    uint16_t crc = 0;
    for (int bit = 7; bit >= 0; --bit)
      crc = canCrcBit(crc, static_cast<uint8_t>((byte >> bit) & 1u));
    table[byte] = crc;
  }
  return table;
}

constexpr auto kCanCrc15Table = makeCanCrc15Table();

inline uint16_t canCrcByte(uint16_t crc, uint8_t data) {
  const uint8_t idx = static_cast<uint8_t>(((crc >> 7) ^ data) & 0xffu);
  return static_cast<uint16_t>(((crc << 8) & 0x7fffu) ^ kCanCrc15Table[idx]);
}

constexpr uint64_t kUnlockHeader39 =
    ((static_cast<uint64_t>((kUnlockRequestId >> 18) & 0x7ffu)) << 27) |
    (3ULL << 25) |
    ((static_cast<uint64_t>(kUnlockRequestId & 0x3ffffu)) << 7) | 8ULL;

uint16_t unlockHeaderInitialCrc() {
  uint16_t crc = 0;
  for (int bit = 38; bit >= 32; --bit)
    crc = canCrcBit(crc, static_cast<uint8_t>((kUnlockHeader39 >> bit) & 1u));
  crc = canCrcByte(crc, static_cast<uint8_t>((kUnlockHeader39 >> 24) & 0xffu));
  crc = canCrcByte(crc, static_cast<uint8_t>((kUnlockHeader39 >> 16) & 0xffu));
  crc = canCrcByte(crc, static_cast<uint8_t>((kUnlockHeader39 >> 8) & 0xffu));
  crc = canCrcByte(crc, static_cast<uint8_t>(kUnlockHeader39 & 0xffu));
  return crc;
}

int unlockFrameStuffCount(const std::array<uint8_t, 8>& payload) {
  static const uint16_t kHdrCrc = unlockHeaderInitialCrc();
  uint16_t crc = kHdrCrc;
  uint64_t data64 = 0;
  for (uint8_t b : payload) {
    crc = canCrcByte(crc, b);
    data64 = (data64 << 8) | b;
  }
  int last = -1;
  int run = 0;
  int inserted = 0;
  const auto feed = [&](uint64_t word, int width) {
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
  feed(kUnlockHeader39, 39);
  feed(data64, 64);
  feed(crc, 15);
  return inserted;
}

int pinStuffCount(const Pin& crackPin, const Shuffle& shuffle) {
  std::array<uint8_t, 8> payload{};
  payload[0] = kCemHighSpeedId;
  payload[1] = 0xbe;
  for (std::size_t i = 0; i < kPinLength; ++i)
    payload[2 + shuffle[i]] = crackPin[i];
  return unlockFrameStuffCount(payload);
}

int sweepTargetStuff(const Pin& prefix, uint8_t position, uint8_t adjBcd,
                     const Shuffle& shuffle) {
  if (position > 3) return 9;
  Pin probe = prefix;
  probe[position] = 0x00;
  probe[position + 1] = adjBcd;
  probe[position + 2] = 0xaa;
  for (uint8_t k = static_cast<uint8_t>(position + 3u); k < kPinLength; ++k)
    probe[k] = (k & 1u) ? 0x55u : 0xaau;
  const int zeroStuff = pinStuffCount(probe, shuffle);
  return std::max(9, std::min(14, zeroStuff));
}

Pin makeEqualStuffTimingCandidate(const Pin& prefix, uint8_t position,
                                  uint8_t value, uint8_t adjacentDecimal,
                                  uint32_t sweepOrdinal, int targetStuff,
                                  const Shuffle& shuffle) {
  static constexpr std::array<uint8_t, 8> kTailPatterns{{
      0x55u, 0xaau, 0x00u, 0xffu, 0x0fu, 0xf0u, 0x33u, 0xccu}};
  Pin best = prefix;
  if (position > 3) return best;
  const uint8_t adjBcd = toBcd(adjacentDecimal);
  best[position] = value;
  best[position + 1] = adjBcd;
  int bestDiff = 999;
  const uint32_t phase = sweepOrdinal * 17u + adjacentDecimal * 7u;
  for (unsigned step = 0; step < 64u; ++step) {
    Pin trial = prefix;
    trial[position] = value;
    trial[position + 1] = adjBcd;
    // Always keep position + 2 non-BCD (0xA0..0xFF) so the comparator halts at
    // position + 2 and can never trigger an unintended random-tail unlock.
    trial[position + 2] = static_cast<uint8_t>(
        0xa0u + ((phase + step * 37u) % 96u));
    if (position + 3u < kPinLength)
      trial[position + 3u] = static_cast<uint8_t>(
          kTailPatterns[(phase + step) & 7u] ^ ((step * 29u) & 0xffu));
    if (position + 4u < kPinLength)
      trial[position + 4u] = kTailPatterns[((phase >> 1u) + (step >> 2u)) & 7u];
    if (position + 5u < kPinLength)
      trial[position + 5u] = kTailPatterns[((phase >> 2u) + (step >> 3u)) & 7u];
    const int diff = std::abs(pinStuffCount(trial, shuffle) - targetStuff);
    if (diff < bestDiff) {
      best = trial;
      bestDiff = diff;
      if (diff == 0) break;
    }
  }
  return best;
}

// Fixed-point 10 ns progressive residual encoding inside existing v6 FRAM
// Checkpoint arrays (firstPassScores[100] and weightedGapScores[100]).
constexpr int32_t kMeanBias10Ns = 32768;
constexpr int64_t kSumBias10Ns = 1LL << 30;
constexpr uint32_t kNsScoreOffset = 500000000u;

uint16_t encodeMean16(int32_t mean10Ns) {
  const int32_t biased = mean10Ns + kMeanBias10Ns;
  if (biased <= 1) return 1u;
  if (biased >= 65535) return 65535u;
  return static_cast<uint16_t>(biased);
}

int32_t decodeMean16(uint32_t encoded16) {
  if (encoded16 == 0u) return 0;
  return static_cast<int32_t>(encoded16 & 0xffffu) - kMeanBias10Ns;
}

uint64_t packProgressiveScore(int64_t curSum10Ns, uint16_t curCnt,
                              uint16_t priorCnt) {
  const int64_t clamped = std::max<int64_t>(
      -(kSumBias10Ns - 1), std::min<int64_t>(kSumBias10Ns - 1, curSum10Ns));
  const uint32_t low = static_cast<uint32_t>(clamped + kSumBias10Ns);
  return static_cast<uint64_t>(low) |
         (static_cast<uint64_t>(curCnt) << 32) |
         (static_cast<uint64_t>(priorCnt) << 48);
}

void unpackProgressiveScore(uint64_t packed, int64_t& curSum10Ns,
                            uint16_t& curCnt, uint16_t& priorCnt) {
  const uint32_t low = static_cast<uint32_t>(packed & 0xffffffffULL);
  curSum10Ns = static_cast<int64_t>(low) - kSumBias10Ns;
  curCnt = static_cast<uint16_t>((packed >> 32) & 0xffffULL);
  priorCnt = static_cast<uint16_t>((packed >> 48) & 0xffffULL);
}

void initProgressiveOrder(Checkpoint& s) {
  for (uint8_t i = 0; i < 100; ++i) s.candidateOrder[i] = toBcd(i);
  s.firstPassScores.fill(static_cast<uint32_t>(kMeanBias10Ns) << 16);
  s.weightedGapScores.fill(packProgressiveScore(0, 0, 0));
  s.nextCandidate = 0;
  s.rankPass = 0;
  s.round = 0;
}

uint32_t loadSavedSigmaFrameNs(const Checkpoint& s) {
  for (uint8_t dec = 0; dec < 100; ++dec) {
    if (s.firstPassScores[dec] == 0u && s.weightedGapScores[dec] >= 200u &&
        s.weightedGapScores[dec] <= 100000u) {
      return static_cast<uint32_t>(s.weightedGapScores[dec]);
    }
  }
  return 6000u;
}

void sortUint32Asc(uint32_t* vals, uint8_t count) {
  for (uint8_t i = 1; i < count; ++i) {
    const uint32_t cur = vals[i];
    uint8_t j = i;
    while (j > 0 && vals[j - 1] > cur) {
      vals[j] = vals[j - 1];
      --j;
    }
    vals[j] = cur;
  }
}

void sortInt64Asc(int64_t* vals, uint8_t count) {
  for (uint8_t i = 1; i < count; ++i) {
    const int64_t cur = vals[i];
    uint8_t j = i;
    while (j > 0 && vals[j - 1] > cur) {
      vals[j] = vals[j - 1];
      --j;
    }
    vals[j] = cur;
  }
}

constexpr uint32_t kB3PreorderTagMask = 0xffff0000u;
constexpr uint32_t kB3PreorderTagValue = 0xb35a0000u;

bool hasValidB3Preorder(const std::array<uint32_t, 100>& firstPassScores) {
  std::array<bool, 100> seen{};
  for (uint8_t i = 0; i < 100u; ++i) {
    if ((firstPassScores[i] & kB3PreorderTagMask) != kB3PreorderTagValue)
      return false;
    const uint8_t bcd = static_cast<uint8_t>(firstPassScores[i] & 0xffu);
    if (!isBcd(bcd)) return false;
    const uint8_t dec = bcdDecimal(bcd);
    if (seen[dec]) return false;
    seen[dec] = true;
  }
  return true;
}

uint32_t b3PreorderSweepsPerPass(const Config& c) {
  if (!progressiveSweepMode(c)) return 0u;
  return std::max<uint32_t>(40u, std::min<uint32_t>(
      160u, static_cast<uint32_t>(c.rounds[0].samples) * 40u));
}

// Per-sweep residual estimator (integer nanoseconds):
//   - Rejects positive CEM timer ISR spikes (+20..+90 us above sweep median)
//     without truncating normal Gaussian upper tails on small-N sweeps.
//   - Soft-Winsorizes rare broadband outliers at 4.0 * madSd and centers on
//     the clean sweep mean so thermal/oscillator drift cancels across the sweep.
void accumulateSweepResiduals10Ns(const uint8_t* sweepPermBcd,
                                  const uint32_t* sweepGapsNs,
                                  uint8_t count,
                                  uint32_t priorSigmaNs,
                                  std::array<int32_t, 100>& blockSum10Ns,
                                  std::array<uint16_t, 100>& blockCnt) {
  if (count == 0 || count > 100) return;
  std::array<uint32_t, 100> sorted{};
  for (uint8_t i = 0; i < count; ++i) sorted[i] = sweepGapsNs[i];
  sortUint32Asc(sorted.data(), count);
  const int64_t med = (count & 1u) ?
      static_cast<int64_t>(sorted[count / 2u]) :
      (static_cast<int64_t>(sorted[count / 2u - 1u]) +
       static_cast<int64_t>(sorted[count / 2u])) / 2;

  int64_t madSd = priorSigmaNs >= 500u ? static_cast<int64_t>(priorSigmaNs) : 7000;
  if (count >= 10u) {
    std::array<uint32_t, 100> absDev{};
    for (uint8_t i = 0; i < count; ++i) {
      const int64_t d = static_cast<int64_t>(sweepGapsNs[i]) - med;
      absDev[i] = static_cast<uint32_t>(d < 0 ? -d : d);
    }
    sortUint32Asc(absDev.data(), count);
    const int64_t rawMad = (count & 1u) ?
        static_cast<int64_t>(absDev[count / 2u]) :
        (static_cast<int64_t>(absDev[count / 2u - 1u]) +
         static_cast<int64_t>(absDev[count / 2u])) / 2;
    madSd = std::max<int64_t>(600, (rawMad * 14826LL) / 10000LL);
  }

  const int64_t posSpikeCut = std::max<int64_t>(14000, (madSd * 27LL) / 10LL);
  const int64_t winCut = std::max<int64_t>(12000, (madSd * 26LL) / 10LL);
  std::array<int64_t, 100> cleanVals{};
  std::array<bool, 100> spiked{};
  int64_t cleanSum = 0;
  uint8_t cleanN = 0;
  for (uint8_t i = 0; i < count; ++i) {
    const int64_t d = static_cast<int64_t>(sweepGapsNs[i]) - med;
    if (count >= 4u && d > posSpikeCut) {
      spiked[i] = true;
      continue;
    }
    const int64_t cl = med + std::max(-winCut, std::min(winCut, d));
    cleanVals[i] = cl;
    cleanSum += cl;
    ++cleanN;
  }
  if (cleanN >= std::max<uint8_t>(2u, static_cast<uint8_t>((count * 2u) / 3u))) {
    const int64_t base = cleanSum / cleanN;
    for (uint8_t i = 0; i < count; ++i) {
      if (spiked[i]) continue;
      const int64_t res = cleanVals[i] - base;
      const uint8_t dec = bcdDecimal(sweepPermBcd[i]);
      blockSum10Ns[dec] += static_cast<int32_t>((res >= 0 ? res + 5 : res - 5) / 10);
      ++blockCnt[dec];
    }
    return;
  }

  std::array<int64_t, 100> clipped{};
  int64_t wsum = 0;
  for (uint8_t i = 0; i < count; ++i) {
    int64_t d = static_cast<int64_t>(sweepGapsNs[i]) - med;
    d = std::max(-winCut, std::min(winCut, d));
    clipped[i] = med + d;
    wsum += clipped[i];
  }
  const int64_t rmean = wsum / count;
  for (uint8_t i = 0; i < count; ++i) {
    const int64_t res = clipped[i] - rmean;
    const uint8_t dec = bcdDecimal(sweepPermBcd[i]);
    blockSum10Ns[dec] += static_cast<int32_t>((res >= 0 ? res + 5 : res - 5) / 10);
    ++blockCnt[dec];
  }
}


void finishDriftPass(Checkpoint& s, uint8_t pass) {
  // candidateOrder is reversed between passes, but each pass stores block
  // scores by its own candidate slot. The first-pass array is keyed by BCD.
  for (uint8_t slot = 0; slot < 3; ++slot) {
    uint64_t sum = 0;
    for (uint8_t block = 0; block < kDriftBlocks; ++block)
      sum += s.weightedGapScores[driftBlockScoreIndex(pass, block, slot)];
    const uint32_t score = static_cast<uint32_t>(sum / kDriftBlocks);
    if (pass == 0) s.firstPassScores[bcdDecimal(s.candidateOrder[slot])] = score;
    else s.weightedGapScores[slot] = score;
  }
}

uint64_t fullRankTrials(const Config& config) {
  uint64_t total = 0;
  for (uint8_t i = 0; i < config.roundCount; ++i)
    total += static_cast<uint64_t>(config.rounds[i].range) * 100u *
             config.rounds[i].samples;
  return total;
}

struct RankedValue {
  uint8_t value = 0;
  uint64_t combined = 0;
  uint32_t first = 0;
  uint32_t second = 0;
};

void sortRankedDesc(std::array<RankedValue, 100>& ranked, uint8_t range) {
  for (uint8_t i = 1; i < range; ++i) {
    const RankedValue item = ranked[i];
    uint8_t j = i;
    while (j > 0 && ranked[j - 1].combined < item.combined) {
      ranked[j] = ranked[j - 1];
      --j;
    }
    ranked[j] = item;
  }
}

std::array<RankedValue, 100> combinedOrder(const Checkpoint& s,
                                           uint8_t range) {
  std::array<RankedValue, 100> ranked{};
  for (uint8_t i = 0; i < range; ++i) {
    const uint8_t value = s.candidateOrder[i];
    ranked[i] = {value,
                 s.firstPassScores[bcdDecimal(value)] + s.weightedGapScores[i],
                 s.firstPassScores[bcdDecimal(value)],
                 static_cast<uint32_t>(s.weightedGapScores[i])};
  }
  sortRankedDesc(ranked, range);
  return ranked;
}

// Lower-bulk [20th, 75th] inter-quantile standard-error estimator in ns
// across candidate means (combined / 2), immune to 1..3 elevated signal bytes.
uint32_t bulkSeIqrNs(const std::array<RankedValue, 100>& ranked,
                     uint8_t range) {
  if (range < 6u) return 40u;
  std::array<int64_t, 100> means{};
  for (uint8_t i = 0; i < range; ++i)
    means[i] = static_cast<int64_t>(ranked[i].combined / 2ULL);
  sortInt64Asc(means.data(), range);
  const int64_t q20 = means[(range * 20u) / 100u];
  const int64_t q75 = means[(range * 75u) / 100u];
  const int64_t span = std::max<int64_t>(0, q75 - q20);
  return static_cast<uint32_t>(
      std::max<int64_t>(40, (span * 10000LL) / 15161LL));
}

bool inPassTopK(const RankedValue& value,
                const std::array<RankedValue, 100>& ranked,
                uint8_t range, uint8_t topK) {
  uint8_t firstAbove = 0;
  uint8_t secondAbove = 0;
  for (uint8_t i = 0; i < range; ++i) {
    if (ranked[i].first > value.first) ++firstAbove;
    if (ranked[i].second > value.second) ++secondAbove;
  }
  return firstAbove < topK && secondAbove < topK;
}

// SNR-gated early-dominance skip: requires cumulative leader to be in Top-2 of
// both current-round passes AND exceed both the configured physical margin and
// >= 3.6 sigma (vs #2) / >= 4.5 sigma (vs bulk median) using the live Round-0
// calibrated CEM noise floor. Never fires on broadband noise spikes.
bool earlyDominantLeader(const Config& config, const Checkpoint& s,
                         const std::array<RankedValue, 100>& ranked,
                         uint8_t range, uint32_t cumSeNs) {
  if (!progressiveSweepMode(config) || s.round < 1u ||
      s.round + 2u >= config.roundCount)
    return false;
  const uint8_t finalRange = config.rounds[config.roundCount - 1u].range;
  if (range <= finalRange || range < 3u) return false;
  if (!inPassTopK(ranked[0], ranked, range, 2u)) return false;
  const uint64_t leadMeanNs = (ranked[0].combined > ranked[1].combined) ?
      (ranked[0].combined - ranked[1].combined) / 2ULL : 0ULL;
  const uint64_t medianRestCombined = ranked[std::min<uint8_t>(
      static_cast<uint8_t>(range - 1u), static_cast<uint8_t>(2u + (range - 2u) / 2u))].combined;
  const uint64_t elevMeanNs = (ranked[0].combined > medianRestCombined) ?
      (ranked[0].combined - medianRestCombined) / 2ULL : 0ULL;
  // Account for SE(A - B) = sqrt(2) * cumSeNs: require #1 in both passes,
  // >= 3.5 * cumSeNs lead over #2, and >= 4.5 * cumSeNs elevation over bulk.
  const uint64_t minLeadNs = std::max<uint64_t>(
      (6ULL * config.thirdByteMinMarginNs) / 5ULL,
      (35ULL * cumSeNs) / 10ULL);
  const uint64_t minElevNs = std::max<uint64_t>(
      (8ULL * config.thirdByteMinMarginNs) / 5ULL,
      (45ULL * cumSeNs) / 10ULL);
  return leadMeanNs >= minLeadNs && elevMeanNs >= minElevNs;
}

// SNR-gated single-child B0/B1 lock: locks a sole child for this parent ONLY
// when it leads #1 in BOTH passes AND exceeds #2 by >= 3.6 * cumSeNs (~2.55
// sigma of the pairwise difference), retaining Top-3 whenever noisy/ambiguous.
bool soleDominantParentLeader(const Config& config, const Checkpoint& s,
                              const std::array<RankedValue, 100>& ranked,
                              uint8_t range, uint32_t cumSeNs) {
  if (!progressiveSweepMode(config) || s.position >= 2u || range < 2u)
    return false;
  if (!inPassTopK(ranked[0], ranked, range, 1u)) return false;
  const uint64_t leadMeanNs = (ranked[0].combined > ranked[1].combined) ?
      (ranked[0].combined - ranked[1].combined) / 2ULL : 0ULL;
  const uint64_t minLeadNs = std::max<uint64_t>(
      (7ULL * config.thirdByteMinMarginNs) / 5ULL,
      (36ULL * cumSeNs) / 10ULL);
  return leadMeanNs >= minLeadNs;
}

bool stableDriftBlocks(const Checkpoint& s,
                       const std::array<uint8_t, 100>& secondPassOrder,
                       const RankedValue& leader,
                       const RankedValue& runner) {
  uint8_t leaderSecondSlot = 3, runnerSecondSlot = 3;
  for (uint8_t slot = 0; slot < 3; ++slot) {
    if (secondPassOrder[slot] == leader.value) leaderSecondSlot = slot;
    if (secondPassOrder[slot] == runner.value) runnerSecondSlot = slot;
  }
  if (leaderSecondSlot == 3 || runnerSecondSlot == 3) return false;
  std::array<int64_t, kDriftBlocks * 2u> allDiffs{};
  uint8_t totalWins = 0;
  for (uint8_t pass = 0; pass < 2; ++pass) {
    const uint8_t leaderSlot = pass == 0 ?
        static_cast<uint8_t>(2u - leaderSecondSlot) : leaderSecondSlot;
    const uint8_t runnerSlot = pass == 0 ?
        static_cast<uint8_t>(2u - runnerSecondSlot) : runnerSecondSlot;
    uint8_t wins = 0;
    int64_t passSum = 0;
    for (uint8_t block = 0; block < kDriftBlocks; ++block) {
      const uint64_t lead = s.weightedGapScores[
          driftBlockScoreIndex(pass, block, leaderSlot)];
      const uint64_t rival = s.weightedGapScores[
          driftBlockScoreIndex(pass, block, runnerSlot)];
      if (!lead || !rival) return false;
      const int64_t diff = static_cast<int64_t>(lead) -
                           static_cast<int64_t>(rival);
      allDiffs[pass * kDriftBlocks + block] = diff;
      passSum += diff;
      if (diff > 0) ++wins;
    }
    // Reject single-block or single-pass housekeeping bursts: leader must have
    // positive mean and >= 3/10 block wins in each independently reversed pass.
    if (wins < 3u || passSum <= 0) return false;
    totalWins = static_cast<uint8_t>(totalWins + wins);
  }
  std::sort(allDiffs.begin(), allDiffs.end());
  // Require >= 10/20 wins and positive 20-block median across both passes.
  return totalWins >= 10u &&
         (allDiffs[kDriftBlocks - 1u] + allDiffs[kDriftBlocks] > 0);
}

void insertBeam(Checkpoint& s, const Pin& pin, uint64_t score,
                uint8_t topK) {
  uint8_t at = s.nextBeamCount;
  if (at < topK) ++s.nextBeamCount;
  else if (score <= s.nextBeamScores[topK - 1]) return;
  else at = topK - 1;
  while (at > 0 && score > s.nextBeamScores[at - 1]) {
    s.nextBeam[at] = s.nextBeam[at - 1];
    s.nextBeamScores[at] = s.nextBeamScores[at - 1];
    --at;
  }
  s.nextBeam[at] = pin;
  s.nextBeamScores[at] = score;
}

bool sameRankParent(const Pin& a, const Pin& b, uint8_t position) {
  for (uint8_t i = 0; i < position; ++i)
    if (a[i] != b[i]) return false;
  return true;
}

void insertBeamDiverse(Checkpoint& s, const Pin& child, uint64_t score,
                       uint8_t topK) {
  if (s.nextBeamCount < topK) {
    insertBeam(s, child, score, topK);
    return;
  }
  const uint64_t childTier = score >> kBeamPriorityShift;
  bool parentRepresented = false;
  for (uint8_t i = 0; i < s.nextBeamCount; ++i)
    parentRepresented |= sameRankParent(s.nextBeam[i], child, s.position);
  uint8_t victim = topK;
  for (uint8_t i = 0; i < s.nextBeamCount; ++i) {
    const uint64_t slotTier = s.nextBeamScores[i] >> kBeamPriorityShift;
    // Higher-tier strong-B2 children are never displaced by flat-noise decoy
    // parents, while a strong-B2 child can always replace a lower-tier slot.
    if (slotTier > childTier) continue;
    if (slotTier < childTier) {
      if (victim == topK || s.nextBeamScores[i] < s.nextBeamScores[victim])
        victim = i;
      continue;
    }
    uint8_t siblings = 0;
    for (uint8_t j = 0; j < s.nextBeamCount; ++j) {
      if ((s.nextBeamScores[j] >> kBeamPriorityShift) == slotTier)
        siblings += sameRankParent(s.nextBeam[i], s.nextBeam[j], s.position);
    }
    const bool canReplace = siblings > 1 ||
        sameRankParent(s.nextBeam[i], child, s.position);
    if (canReplace &&
        (victim == topK || s.nextBeamScores[i] < s.nextBeamScores[victim]))
      victim = i;
  }
  if (victim == topK ||
      (parentRepresented &&
       (s.nextBeamScores[victim] >> kBeamPriorityShift) == childTier &&
       score <= s.nextBeamScores[victim])) return;
  for (uint8_t i = victim + 1; i < s.nextBeamCount; ++i) {
    s.nextBeam[i - 1] = s.nextBeam[i];
    s.nextBeamScores[i - 1] = s.nextBeamScores[i];
  }
  --s.nextBeamCount;
  insertBeam(s, child, score, topK);
}

uint64_t bruteTotal(uint8_t calculatedBytes) {
  uint64_t total = 1;
  for (uint8_t i = calculatedBytes; i < kPinLength; ++i) total *= 100;
  return total;
}

bool collapseWeakThirdBeamToDepthTwo(Checkpoint& state) {
  if (!state.rankThirdWeak || state.rankDepth != 3u ||
      state.rankBeamCount == 0u) {
    return false;
  }

  std::array<Pin, 3> parents{};
  std::array<uint64_t, 3> parentScores{};
  uint8_t parentCount = 0;
  for (uint8_t child = 0; child < state.rankBeamCount; ++child) {
    bool duplicate = false;
    for (uint8_t parent = 0; parent < parentCount; ++parent) {
      duplicate |= state.rankBeam[child][0] == parents[parent][0] &&
                   state.rankBeam[child][1] == parents[parent][1];
    }
    if (duplicate) continue;

    parents[parentCount] = state.rankBeam[child];
    for (uint8_t byte = 2; byte < kPinLength; ++byte)
      parents[parentCount][byte] = 0;
    parentScores[parentCount] = state.rankBeamScores[child];
    ++parentCount;
  }
  if (parentCount == 0u) return false;

  state.rankBeam = parents;
  state.rankBeamScores = parentScores;
  state.rankBeamCount = parentCount;
  state.nextBeam = {};
  state.nextBeamScores = {};
  state.nextBeamCount = 0;
  state.rankDepth = 2;
  state.position = 2;
  state.bruteIndex = 0;
  state.pin = {};
  state.verifyAcceptCount = 0;
  state.verifyOrigin = CheckpointStage::BruteForce;
  state.terminalStatus = ResultStatus::InvalidConfig;
  state.firstPassScores = {};
  state.stage = CheckpointStage::BruteForce;
  return true;
}

bool validResumeBeam(const Checkpoint& state, const Config& config) {
  if (state.rankDepth < 2 || state.rankDepth > config.calculatedBytes ||
      state.rankBeamCount > config.topK) return false;
  const bool sweeping = state.stage == CheckpointStage::BruteForce ||
      (state.stage == CheckpointStage::Verify &&
       state.verifyOrigin == CheckpointStage::BruteForce);
  const bool ranking = state.stage == CheckpointStage::Rank;
  if (!sweeping && !ranking) return true;
  if (!state.rankBeamCount) return false;
  const uint8_t prefixBytes = ranking ? state.position : state.rankDepth;
  if (prefixBytes > state.rankDepth) return false;
  for (uint8_t i = 0; i < state.rankBeamCount; ++i) {
    for (uint8_t b = 0; b < prefixBytes; ++b)
      if (!isBcd(state.rankBeam[i][b])) return false;
    for (uint8_t earlier = 0; earlier < i; ++earlier) {
      bool same = true;
      for (uint8_t b = 0; b < prefixBytes; ++b)
        same &= state.rankBeam[i][b] == state.rankBeam[earlier][b];
      if (same) return false;
    }
  }
  if (ranking) {
    const uint8_t childBytes = static_cast<uint8_t>(state.position + 1u);
    for (uint8_t i = 0; i < state.nextBeamCount; ++i) {
      for (uint8_t b = 0; b < childBytes; ++b)
        if (!isBcd(state.nextBeam[i][b])) return false;
      // A child may only come from a parent whose rank completed before the
      // saved parent cursor. Otherwise a forged but CRC-valid archive can
      // replace the next sweep with a prefix this session never measured.
      bool measuredParent = false;
      for (uint8_t parent = 0; parent < state.rankParent; ++parent) {
        bool same = true;
        for (uint8_t b = 0; b < state.position; ++b)
          same &= state.nextBeam[i][b] == state.rankBeam[parent][b];
        measuredParent |= same;
      }
      if (!measuredParent) return false;
      for (uint8_t earlier = 0; earlier < i; ++earlier) {
        bool same = true;
        for (uint8_t b = 0; b < childBytes; ++b)
          same &= state.nextBeam[i][b] == state.nextBeam[earlier][b];
        if (same) return false;
      }
    }
  }
  if (sweeping) {
    const uint64_t total = bruteTotal(state.rankDepth) *
                           state.rankBeamCount;
    // Brute may resume at exactly total to commit exhaustion. A pending
    // positive must still refer to an actual suffix candidate.
    if (state.bruteIndex > total ||
        (state.stage == CheckpointStage::Verify &&
         state.bruteIndex == total)) return false;
  }
  return true;
}

bool saveState(CheckpointStore* store, const Checkpoint& state) {
  return !store || store->save(state);
}

Result resultFrom(const Checkpoint& s, ResultStatus status) {
  Result r;
  r.status = status;
  r.attempts = s.attempts;
  r.profileAverageUs = s.profileAverageUs;
  r.histogramMinUs = s.histogramMinUs;
  r.histogramMaxUs = s.histogramMaxUs;
  if (status == ResultStatus::Verified) r.pinInWireOrder = s.pin;
  return r;
}

bool before(Observer& observer, const Checkpoint& s, Phase phase,
            const Pin& candidate, uint64_t bruteIndex, uint64_t total,
            const Shuffle& shuffle, const Config& config,
            uint8_t calculatedBytes,
            uint8_t rankConfPct, uint64_t rankRemainingSamples) {
  Progress p;
  p.phase = phase;
  p.position = s.position;
  p.round = s.round;
  p.attempts = s.attempts;
  p.bruteIndex = bruteIndex;
  const bool selectedSweep = phase == Phase::BruteForce ||
      (phase == Phase::Verify &&
       s.verifyOrigin == CheckpointStage::BruteForce);
  p.bruteTotal = selectedSweep ? total : 0;
  p.rankDepth = selectedSweep ? s.rankDepth : 0;
  p.beamCount = selectedSweep ? s.rankBeamCount : 0;
  p.thirdByteFallback = selectedSweep && s.rankThirdWeak;
  p.rankRemainingSamples = rankRemainingSamples;
  p.rankTotalSamples = fullRankTrials(config) * 2u *
      (1u + static_cast<uint64_t>(config.topK) *
                (config.calculatedBytes - 1u));
  p.candidate = candidate;
  p.rankConfPct = phase == Phase::Rank ? rankConfPct : 0;
  p.displayPin = phase == Phase::Verify ? candidate :
                 toWireOrder(candidate, shuffle);
  if (phase != Phase::Profile) {
    for (uint8_t i = 0; i < std::min(s.position, calculatedBytes); ++i)
      p.lockedMask |= static_cast<uint8_t>(1u << shuffle[i]);
    if (phase == Phase::Rank && s.position < kPinLength) {
      p.activeMask = static_cast<uint8_t>(1u << shuffle[s.position]);
    } else if (phase == Phase::BruteForce || phase == Phase::Verify) {
      for (uint8_t i = calculatedBytes; i < kPinLength; ++i)
        p.activeMask |= static_cast<uint8_t>(1u << shuffle[i]);
    }
  }
  return observer.beforeAttempt(p);
}

CanFrame wireRequest(const Pin& wirePin) {
  CanFrame request;
  request.id = kUnlockRequestId;
  request.extended = true;
  request.data[0] = kCemHighSpeedId;
  request.data[1] = 0xbe;
  std::copy(wirePin.begin(), wirePin.end(), request.data.begin() + 2);
  return request;
}

} // namespace

uint64_t remainingRankTrials(const Config& config, const Checkpoint& state,
                             uint8_t adjacent, uint16_t sample) {
  const uint32_t b3Sweeps = b3PreorderSweepsPerPass(config);
  const uint64_t b3Total = static_cast<uint64_t>(b3Sweeps) * 200ULL;
  const uint64_t perParent = fullRankTrials(config) * 2u;
  if (state.stage == CheckpointStage::Profile)
    return perParent *
        (1u + static_cast<uint64_t>(config.topK) *
                  (config.calculatedBytes - 1u)) + b3Total;
  if (state.stage != CheckpointStage::Rank ||
      state.round >= config.roundCount) return 0;
  if (state.position == config.calculatedBytes) {
    if (b3Sweeps == 0u || state.rankDepth != 3u) return 0;
    const uint64_t passTotal = static_cast<uint64_t>(b3Sweeps) * 100ULL;
    const uint32_t baseSweeps =
        (static_cast<uint32_t>(std::min<uint8_t>(state.nextCandidate, 100u)) *
         b3Sweeps) / 100u;
    const uint64_t done = static_cast<uint64_t>(baseSweeps + sample) * 100ULL +
                          std::min<uint8_t>(adjacent, 100u);
    uint64_t rem = passTotal - std::min(done, passTotal);
    if (state.rankPass == 0u) rem += passTotal;
    return rem;
  }
  if (state.position > config.calculatedBytes) return 0;
  uint64_t remaining = perParent *
      (static_cast<uint64_t>(config.topK) *
           (config.calculatedBytes - state.position - 1u) +
       (state.rankBeamCount > state.rankParent
            ? state.rankBeamCount - state.rankParent - 1u : 0u));
  for (uint8_t i = state.round + 1; i < config.roundCount; ++i)
    remaining += 2u * static_cast<uint64_t>(config.rounds[i].range) * 100u *
                 config.rounds[i].samples;
  const Round current = config.rounds[state.round];
  const uint64_t roundTotal = static_cast<uint64_t>(current.range) * 100u *
                              current.samples;
  const bool interleaved = driftAwareFinalRound(config, state);
  const bool progressive = progressiveSweepMode(config) && !interleaved;
  uint64_t done = 0;
  if (progressive) {
    const uint32_t totalSweeps = 100u * current.samples;
    const uint32_t baseSweeps =
        (static_cast<uint32_t>(std::min(state.nextCandidate, current.range)) *
         totalSweeps) / current.range;
    done = static_cast<uint64_t>(baseSweeps + sample) * current.range +
           std::min<uint8_t>(adjacent, current.range);
  } else {
    const uint8_t cursorLimit = interleaved ?
        static_cast<uint8_t>(current.range * kDriftBlocks) : current.range;
    const uint8_t adjacentLimit = interleaved ? kDriftAdjacentsPerBlock : 100;
    done =
        static_cast<uint64_t>(std::min(state.nextCandidate, cursorLimit)) *
            adjacentLimit * current.samples +
        static_cast<uint64_t>(std::min(adjacent, adjacentLimit)) *
            current.samples +
        std::min<uint16_t>(sample, current.samples);
  }
  remaining += roundTotal - std::min(done, roundTotal);
  if (state.rankPass == 0) remaining += roundTotal;
  return remaining + b3Total;
}

bool valid_resume_checkpoint(const Checkpoint& s, const Config& config) {
  const bool interleaved = s.stage == CheckpointStage::Rank &&
      s.round < config.roundCount && driftAwareFinalRound(config, s);
  const uint8_t cursorLimit = s.round < config.roundCount ?
      static_cast<uint8_t>(config.rounds[s.round].range *
          (interleaved ? kDriftBlocks : 1u)) : 0;
  return s.position <= config.calculatedBytes &&
      s.round < config.roundCount && s.nextCandidate <= 100 &&
      (s.stage != CheckpointStage::Rank ||
       (s.rankDepth == config.calculatedBytes &&
        s.nextCandidate <= cursorLimit &&
        validOrder(s.candidateOrder, config.rounds[s.round].range))) &&
      ((s.stage != CheckpointStage::Rank &&
        s.stage != CheckpointStage::BruteForce) ||
       (s.profileAverageUs != 0 &&
        s.histogramMaxUs > s.histogramMinUs &&
        s.profileAverageUs >= s.histogramMinUs)) &&
      s.rankPass <= 1 && s.rankBeamCount <= config.topK &&
      s.nextBeamCount <= config.topK &&
      (s.stage != CheckpointStage::Rank ||
       (s.rankBeamCount != 0 && s.rankParent < s.rankBeamCount)) &&
      (s.stage != CheckpointStage::BruteForce || s.rankBeamCount != 0) &&
      (s.rankDepth == 2 || s.rankDepth == 3) &&
      validResumeBeam(s, config) && s.verifyAcceptCount <= 2 &&
      static_cast<uint8_t>(s.verifyOrigin) <=
          static_cast<uint8_t>(CheckpointStage::BruteForce) &&
      static_cast<uint8_t>(s.stage) <=
          static_cast<uint8_t>(CheckpointStage::Complete);
}

const char* rank_profile_id(RankProfile profile) {
  switch (profile) {
    case RankProfile::Robust: return kP2RobustProfileId;
    case RankProfile::LegacyStandard: return kP2LegacyProfileId;
    case RankProfile::LegacyRobust: return kP2LegacyRobustProfileId;
    default: return kP2ProfileId;
  }
}

bool rank_profile_from_id(const char* id, RankProfile* profile) {
  if (!id || !profile) return false;
  if (std::strcmp(id, kP2ProfileId) == 0) {
    *profile = RankProfile::Standard;
    return true;
  }
  if (std::strcmp(id, kP2RobustProfileId) == 0) {
    *profile = RankProfile::Robust;
    return true;
  }
  if (std::strcmp(id, kP2LegacyProfileId) == 0) {
    *profile = RankProfile::LegacyStandard;
    return true;
  }
  if (std::strcmp(id, kP2LegacyRobustProfileId) == 0) {
    *profile = RankProfile::LegacyRobust;
    return true;
  }
  return false;
}

Config rank_profile_config(RankProfile profile) {
  Config config{};
  if (rank_profile_legacy(profile)) {
    // Preserve exact v7 parameters and FNV-1a fingerprints so existing S3/R3
    // checkpoints and encrypted DPAPI archives remain resumable.
    config.driftAwareB2 = false;
    config.profileSamples = 1000;
    config.thirdByteMinMarginNs = 500;
    config.rounds = {{{100, 10}, {50, 20}, {25, 50}, {12, 100},
                      {6, 200}, {3, 300}, {3, 400}}};
    if (rank_profile_robust(profile)) {
      config.rounds = {{{100, 20}, {50, 40}, {25, 100}, {12, 200},
                        {6, 400}, {3, 600}, {3, 800}}};
      config.thirdByteMinMarginNs = 750;
      config.verifyTimeoutMs = 20;
    }
    return config;
  }
  config.driftAwareB2 = true;
  if (rank_profile_robust(profile)) {
    config.profileSamples = 180;
    config.rounds = {{{100, 4}, {56, 5}, {28, 6}, {14, 8},
                      {7, 10}, {4, 14}, {3, 32}}};
    config.thirdByteMinMarginNs = 165;
    config.verifyTimeoutMs = 20;
  }
  return config;
}

uint32_t checkpoint_fingerprint(const Config& config, const Shuffle& shuffle,
                                PacingProfile pacing, ConnectionMode mode) {
  return fingerprint(config, shuffle, pacing, mode);
}

uint8_t toBcd(uint8_t decimal) {
  return static_cast<uint8_t>(((decimal / 10) << 4) | (decimal % 10));
}

bool isBcd(uint8_t value) {
  return (value >> 4) <= 9 && (value & 0xf) <= 9;
}

Pin toWireOrder(const Pin& crackPin, const Shuffle& shuffle) {
  Pin wire{};
  for (std::size_t i = 0; i < kPinLength; ++i) {
    wire[shuffle[i]] = crackPin[i];
  }
  return wire;
}

CanFrame makeUnlockRequest(const Pin& crackPin, const Shuffle& shuffle) {
  return wireRequest(toWireOrder(crackPin, shuffle));
}

bool isPairedReply(const CanFrame& reply) {
  // Reject a standard-ID frame even if its numeric ID and payload match.
  // Hardware adapters also validate the eight-byte DLC before passing it
  // to Search; this abstract frame does not carry a DLC field.
  return reply.extended && reply.id == kUnlockReplyId &&
         reply.data[0] == kCemHighSpeedId && reply.data[1] == 0xb9;
}

bool isUnlockSuccess(const CanFrame& reply) {
  return isPairedReply(reply) && reply.data[2] == 0x00;
}

AttemptKind classifyExchange(const Exchange& exchange) {
  if (exchange.status == ExchangeStatus::CanUnavailable)
    return AttemptKind::TransportError;
  // A positive paired frame is actionable even if the optional RMT sample
  // failed. It still needs two independent direct confirmation exchanges.
  if (isUnlockSuccess(exchange.reply)) return AttemptKind::Accepted;
  if (exchange.status != ExchangeStatus::Ok ||
      (exchange.timingCaptured && gapNs(exchange) == 0)) {
    return AttemptKind::TransportError;
  }
  if (!isPairedReply(exchange.reply)) return AttemptKind::NonPairedReply;
  // P2 CEM-H rejects with 50 B9 02; P2 CEM-L can reject with 50 B9 FF.
  // Unknown statuses or nonzero tail bytes must not advance the search.
  const uint8_t status = exchange.reply.data[2];
  if (status != 0x02 && status != 0xff) return AttemptKind::NonPairedReply;
  for (unsigned i = 3; i < 8; ++i) {
    if (exchange.reply.data[i] != 0) return AttemptKind::NonPairedReply;
  }
  return AttemptKind::Rejected;
}

Pin makeTimingCandidate(const Pin& prefix, uint8_t position,
                        uint8_t value, uint8_t adjacentDecimal,
                        uint16_t sample, uint8_t range,
                        RandomSource& random) {
  (void)random;
  Pin candidate = prefix;
  if (position > 3) return candidate;
  candidate[position] = value;
  candidate[position + 1] = toBcd(adjacentDecimal);
  candidate[position + 2] = range < 100
      ? static_cast<uint8_t>(0xa0u | ((sample + adjacentDecimal) & 0x0fu))
      : toBcd(static_cast<uint8_t>(sample % 100));
  return candidate;
}

Pin makeBruteCandidate(const Pin& prefix, uint8_t calculatedBytes,
                       uint64_t index) {
  Pin candidate = prefix;
  for (uint8_t i = calculatedBytes; i < kPinLength; ++i) {
    candidate[i] = toBcd(static_cast<uint8_t>(index % 100));
    index /= 100;
  }
  return candidate;
}

void rankByWeightedGap(std::array<uint8_t, 100>& candidates,
                       const std::array<uint64_t, 100>& scores,
                       uint8_t range) {
  // Stable insertion sort resolves equal scores by the previous round's order.
  // The Teensy qsort comparator had undefined tie ordering and could overflow.
  std::array<uint64_t, 100> orderedScores = scores;
  for (uint8_t i = 1; i < range; ++i) {
    const uint8_t candidate = candidates[i];
    const uint64_t score = orderedScores[i];
    uint8_t j = i;
    while (j > 0 && orderedScores[j - 1] < score) {
      candidates[j] = candidates[j - 1];
      orderedScores[j] = orderedScores[j - 1];
      --j;
    }
    candidates[j] = candidate;
    orderedScores[j] = score;
  }
}

Search::Search(TimingCanPort& port, RandomSource& random, Observer& observer,
               const Config& config, const Shuffle& shuffle,
               const ModuleBinding& binding, uint32_t checkpoint_magic,
               PacingProfile pacing)
    : port_(port), random_(random), observer_(observer),
      config_(config), shuffle_(shuffle), binding_(binding),
      checkpoint_magic_(checkpoint_magic), pacing_(pacing) {}

Result Search::run() { return runWithStore(nullptr); }
Result Search::run(CheckpointStore& store) { return runWithStore(&store); }

Result Search::runWithStore(CheckpointStore* store) {
  Checkpoint s;
  if (!validConfig(config_, shuffle_)) return resultFrom(s, ResultStatus::InvalidConfig);
  const bool turboMagic = checkpoint_magic_ == kP2HTurboCheckpointMagic ||
                          checkpoint_magic_ == kP2LTurboCheckpointMagic;
  const bool turboPacing = pacing_ == PacingProfile::Turbo0us500usIdle;
  if ((pacing_ != PacingProfile::Safe10ms && !turboPacing) ||
      turboMagic != turboPacing)
    return resultFrom(s, ResultStatus::InvalidConfig);
  const uint32_t expectedFingerprint =
      checkpoint_fingerprint(config_, shuffle_, pacing_,
                             binding_.connectionMode);
  if (store) {
    const ModuleIdentity empty{};
    RankProfile boundProfile{};
    if (binding_.identity == empty || !binding_.livePart ||
        !binding_.sessionId || !validProfileId(binding_.profileId) ||
        !rank_profile_from_id(binding_.profileId.data(), &boundProfile) ||
        config_.driftAwareB2 == rank_profile_legacy(boundProfile)) {
      return resultFrom(s, ResultStatus::InvalidConfig);
    }
    if (binding_.connectionMode != ConnectionMode::Bench &&
        binding_.connectionMode != ConnectionMode::Obd2)
      return resultFrom(s, ResultStatus::InvalidConfig);
    const LoadStatus loaded = store->load(s);
    if (loaded == LoadStatus::Corrupt || loaded == LoadStatus::Unavailable)
      return resultFrom(s, ResultStatus::CheckpointError);
    if (loaded == LoadStatus::Loaded) {
      if (s.magic != checkpoint_magic_ ||
          s.configFingerprint != expectedFingerprint ||
          s.moduleIdentity != binding_.identity ||
          s.livePart != binding_.livePart ||
          s.sessionId != binding_.sessionId ||
          s.profileId != binding_.profileId ||
          s.manualCemType != binding_.manualCemType ||
          s.connectionMode != binding_.connectionMode ||
          s.shuffle != shuffle_ ||
          s.manualShuffle != binding_.manualShuffle ||
          !valid_resume_checkpoint(s, config_)) {
        return resultFrom(s, ResultStatus::CheckpointError);
      }
      if (s.stage != CheckpointStage::Complete &&
          !binding_.deviceUnique && !binding_.resumeConfirmed) {
        return resultFrom(s, ResultStatus::ResumeConfirmationRequired);
      }
      if (s.stage == CheckpointStage::Verify && s.verifyAcceptCount) {
        // A positive observed before a power cut or USB reconnect cannot be
        // combined with one reply from the newly connected physical CEM.
        // Require two fresh direct authorizations in this worker session.
        s.verifyAcceptCount = 0;
        if (!saveState(store, s))
          return resultFrom(s, ResultStatus::CheckpointError);
      }
    } else {
      s = Checkpoint{};
      s.magic = checkpoint_magic_;
      s.configFingerprint = expectedFingerprint;
      s.moduleIdentity = binding_.identity;
      s.livePart = binding_.livePart;
      s.sessionId = binding_.sessionId;
      s.profileId = binding_.profileId;
      s.manualCemType = binding_.manualCemType;
      s.connectionMode = binding_.connectionMode;
      s.shuffle = shuffle_;
      s.manualShuffle = binding_.manualShuffle;
      s.rankDepth = config_.calculatedBytes;
      if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
    }
  } else {
    s.configFingerprint = expectedFingerprint;
    s.shuffle = shuffle_;
    s.manualShuffle = binding_.manualShuffle;
    s.rankDepth = config_.calculatedBytes;
  }

  for (;;) {
    switch (s.stage) {
      case CheckpointStage::Profile: {
        // Profile is restarted if interrupted so no partial mean can be
        // mistaken for a full histogram baseline.
        uint64_t sumNs = 0;
        for (uint16_t i = 0; i < config_.profileSamples; ++i) {
          Pin candidate{};
          for (uint8_t& value : candidate) {
            value = toBcd(static_cast<uint8_t>(random_.next(0, 99)));
          }
          if (!before(observer_, s, Phase::Profile, candidate, 0, 0,
                      shuffle_, config_, config_.calculatedBytes, 0,
                      remainingRankTrials(config_, s))) {
            return resultFrom(s, ResultStatus::Stopped);
          }
          const Exchange x = port_.exchange(makeUnlockRequest(candidate, shuffle_),
                                            kTimingWindowUs, config_.replyTimeoutMs);
          ++s.attempts;
          const AttemptKind kind = classifyExchange(x);
          if (kind == AttemptKind::TransportError || kind == AttemptKind::NonPairedReply) {
            if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
            return resultFrom(s, ResultStatus::TransportError);
          }
          if (kind == AttemptKind::Accepted) {
            s.pin = toWireOrder(candidate, shuffle_);
            s.verifyOrigin = CheckpointStage::Profile;
            s.verifyAcceptCount = 0;
            s.stage = CheckpointStage::Verify;
            if (!saveState(store, s))
              return resultFrom(s, ResultStatus::CheckpointError);
            break;
          }
          sumNs += gapNs(x);
        }
        if (s.stage == CheckpointStage::Verify) break;
        s.profileAverageUs = static_cast<uint32_t>(
            sumNs / (static_cast<uint64_t>(config_.profileSamples) * 1000u));
        s.histogramMinUs = s.profileAverageUs / 2;
        s.histogramMaxUs = s.profileAverageUs + s.histogramMinUs;
        if (s.histogramMaxUs <= s.histogramMinUs) {
          return resultFrom(s, ResultStatus::TransportError);
        }
        s.pin.fill(0);
        s.position = 0;
        s.rankParent = 0;
        s.rankBeamCount = 1;
        s.rankBeam[0] = Pin{};
        s.rankBeamScores.fill(0);
        s.nextBeamCount = 0;
        s.rankThirdWeak = false;
        s.stage = CheckpointStage::Rank;
        if (progressiveSweepMode(config_)) initProgressiveOrder(s);
        else resetOrder(s);
        shuffleOrder(s, config_.rounds[0].range, random_);
        if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
        break;
      }
      case CheckpointStage::Rank: {
        if (s.position >= config_.calculatedBytes) {
          const uint32_t b3Sweeps = (s.position == config_.calculatedBytes &&
              s.rankDepth == 3u && s.rankBeamCount > 0u) ?
              b3PreorderSweepsPerPass(config_) : 0u;
          if (b3Sweeps == 0u) {
            s.stage = CheckpointStage::BruteForce;
            s.bruteIndex = 0;
            if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
            break;
          }
          // Fast passive B3 (4th byte) equal-stuffing timing pre-order for rankBeam[0].
          // Orders the 100 outer 10,000-suffix blocks in BruteForce by measured B3
          // timing without pruning any candidate (all 1,000,000 suffixes remain reachable).
          s.pin = s.rankBeam[0];
          const uint8_t cursorStep = 10u; // 10 checkpoints across 100 candidates
          while (s.nextCandidate < 100u) {
            const uint8_t nextCursor = std::min<uint8_t>(
                100u, static_cast<uint8_t>(s.nextCandidate + cursorStep));
            const uint32_t swStart =
                (static_cast<uint32_t>(s.nextCandidate) * b3Sweeps) / 100u;
            const uint32_t swEnd =
                (static_cast<uint32_t>(nextCursor) * b3Sweeps) / 100u;
            const uint16_t sweepsThisChunk = static_cast<uint16_t>(swEnd - swStart);

            std::array<int32_t, 100> blockSum10Ns{};
            std::array<uint16_t, 100> blockCnt{};
            std::array<uint8_t, 100> sweepPerm{};
            std::array<uint32_t, 100> sweepGapsNs{};

            for (uint16_t sw = 0; sw < sweepsThisChunk; ++sw) {
              const uint32_t globalSweep = swStart + sw;
              const uint8_t adjDec = static_cast<uint8_t>(
                  (37u * globalSweep + s.rankPass * 43u + 11u) % 100u);
              const int targetStuff = sweepTargetStuff(
                  s.pin, 3u, toBcd(adjDec), shuffle_);
              for (uint8_t i = 0; i < 100u; ++i) sweepPerm[i] = s.candidateOrder[i];
              for (uint8_t i = 100u; i > 1u; --i) {
                const uint8_t j = static_cast<uint8_t>(random_.next(0, i) % i);
                std::swap(sweepPerm[i - 1], sweepPerm[j]);
              }
              const uint8_t confPct = static_cast<uint8_t>(std::min<uint32_t>(
                  99u, (s.rankPass * 100u + s.nextCandidate) / 2u));
              for (uint8_t idx = 0; idx < 100u; ++idx) {
                const Pin candidate = makeEqualStuffTimingCandidate(
                    s.pin, 3u, sweepPerm[idx], adjDec,
                    globalSweep, targetStuff, shuffle_);
                if (!before(observer_, s, Phase::Rank, candidate, 0, 0,
                            shuffle_, config_, config_.calculatedBytes,
                            confPct,
                            remainingRankTrials(config_, s, idx, sw))) {
                  return resultFrom(s, ResultStatus::Stopped);
                }
                const Exchange x = port_.exchange(
                    makeUnlockRequest(candidate, shuffle_),
                    kTimingWindowUs, config_.replyTimeoutMs);
                ++s.attempts;
                const AttemptKind kind = classifyExchange(x);
                if (kind == AttemptKind::TransportError ||
                    kind == AttemptKind::NonPairedReply) {
                  if (!saveState(store, s))
                    return resultFrom(s, ResultStatus::CheckpointError);
                  return resultFrom(s, ResultStatus::TransportError);
                }
                if (kind == AttemptKind::Accepted) {
                  s.pin = toWireOrder(candidate, shuffle_);
                  s.verifyOrigin = CheckpointStage::Rank;
                  s.verifyAcceptCount = 0;
                  s.stage = CheckpointStage::Verify;
                  if (!saveState(store, s))
                    return resultFrom(s, ResultStatus::CheckpointError);
                  break;
                }
                sweepGapsNs[idx] = gapNs(x);
              }
              if (s.stage == CheckpointStage::Verify) break;
              accumulateSweepResiduals10Ns(sweepPerm.data(), sweepGapsNs.data(),
                                           100u, 0u, blockSum10Ns, blockCnt);
            }
            if (s.stage == CheckpointStage::Verify) break;
            for (uint8_t i = 0; i < 100u; ++i) {
              const uint8_t dec = bcdDecimal(s.candidateOrder[i]);
              int64_t curSum = 0;
              uint16_t curCnt = 0, priorCnt = 0;
              unpackProgressiveScore(s.weightedGapScores[dec],
                                     curSum, curCnt, priorCnt);
              curSum += blockSum10Ns[dec];
              curCnt = static_cast<uint16_t>(std::min<uint32_t>(
                  65535u, static_cast<uint32_t>(curCnt) + blockCnt[dec]));
              s.weightedGapScores[dec] = packProgressiveScore(curSum, curCnt, priorCnt);
            }
            s.nextCandidate = nextCursor;
            if (!saveState(store, s))
              return resultFrom(s, ResultStatus::CheckpointError);
          }
          if (s.stage == CheckpointStage::Verify) break;
          if (s.rankPass == 0u) {
            for (uint8_t i = 0; i < 100u; ++i) {
              const uint8_t dec = bcdDecimal(s.candidateOrder[i]);
              int64_t curSum0 = 0;
              uint16_t curCnt0 = 0, priorCnt = 0;
              unpackProgressiveScore(s.weightedGapScores[dec],
                                     curSum0, curCnt0, priorCnt);
              const int32_t pass0Mean10Ns = curCnt0 ?
                  static_cast<int32_t>(curSum0 / curCnt0) : 0;
              s.firstPassScores[dec] = static_cast<uint32_t>(encodeMean16(pass0Mean10Ns));
              s.weightedGapScores[dec] = packProgressiveScore(0, 0, 0);
            }
            s.rankPass = 1u;
            s.nextCandidate = 0u;
            shuffleOrder(s, 100u, random_);
            if (!saveState(store, s))
              return resultFrom(s, ResultStatus::CheckpointError);
            break;
          }
          std::array<RankedValue, 100> b3Ranked{};
          for (uint8_t i = 0; i < 100u; ++i) {
            const uint8_t bcd = s.candidateOrder[i];
            const uint8_t dec = bcdDecimal(bcd);
            const int32_t pass0Mean10Ns = decodeMean16(s.firstPassScores[dec] & 0xffffu);
            int64_t curSum1 = 0;
            uint16_t curCnt1 = 0, priorCnt = 0;
            unpackProgressiveScore(s.weightedGapScores[dec], curSum1, curCnt1, priorCnt);
            const int32_t pass1Mean10Ns = curCnt1 ?
                static_cast<int32_t>(curSum1 / curCnt1) : 0;
            const int32_t cum10Ns = (pass0Mean10Ns + pass1Mean10Ns) / 2;
            const uint32_t fNs = static_cast<uint32_t>(
                static_cast<int64_t>(kNsScoreOffset) + pass0Mean10Ns * 10LL);
            const uint32_t sNs = static_cast<uint32_t>(
                static_cast<int64_t>(kNsScoreOffset) + pass1Mean10Ns * 10LL);
            const uint64_t c2Ns = static_cast<uint64_t>(
                2LL * static_cast<int64_t>(kNsScoreOffset) + cum10Ns * 20LL);
            b3Ranked[i] = {bcd, c2Ns, fNs, sNs};
          }
          sortRankedDesc(b3Ranked, 100u);
          for (uint8_t i = 0; i < 100u; ++i) {
            s.firstPassScores[i] =
                kB3PreorderTagValue | static_cast<uint32_t>(b3Ranked[i].value);
          }
          s.stage = CheckpointStage::BruteForce;
          s.bruteIndex = 0;
          if (!saveState(store, s))
            return resultFrom(s, ResultStatus::CheckpointError);
          break;
        }
        s.pin = s.rankBeam[s.rankParent];
        const Round round = config_.rounds[s.round];
        const bool interleaved = driftAwareFinalRound(config_, s);
        const bool progressive = progressiveSweepMode(config_) && !interleaved;

        if (progressive) {
          const uint32_t totalSweeps = 100u * round.samples;
          const uint8_t cursorStep = std::max<uint8_t>(
              1u, static_cast<uint8_t>((round.range + kProgressiveBlocks - 1u) /
                                       kProgressiveBlocks));
          while (s.nextCandidate < round.range) {
            const uint8_t nextCursor = std::min<uint8_t>(
                round.range, static_cast<uint8_t>(s.nextCandidate + cursorStep));
            const uint32_t swStart =
                (static_cast<uint32_t>(s.nextCandidate) * totalSweeps) /
                round.range;
            const uint32_t swEnd =
                (static_cast<uint32_t>(nextCursor) * totalSweeps) /
                round.range;
            const uint16_t sweepsThisChunk =
                static_cast<uint16_t>(swEnd - swStart);

            std::array<int32_t, 100> blockSum10Ns{};
            std::array<uint16_t, 100> blockCnt{};
            std::array<uint8_t, 100> sweepPerm{};
            std::array<uint32_t, 100> sweepGapsNs{};

            for (uint16_t sw = 0; sw < sweepsThisChunk; ++sw) {
              const uint32_t globalSweep = swStart + sw;
              const uint8_t adjDec = static_cast<uint8_t>(
                  (37u * globalSweep + s.round * 19u + s.rankPass * 43u) % 100u);
              const int targetStuff = sweepTargetStuff(
                  s.pin, s.position, toBcd(adjDec), shuffle_);

              for (uint8_t i = 0; i < round.range; ++i)
                sweepPerm[i] = s.candidateOrder[i];
              for (uint8_t i = round.range; i > 1; --i) {
                const uint8_t j = static_cast<uint8_t>(random_.next(0, i) % i);
                std::swap(sweepPerm[i - 1], sweepPerm[j]);
              }

              const uint8_t confPct = static_cast<uint8_t>(std::min<uint64_t>(
                  99ULL,
                  ((static_cast<uint64_t>(s.round * 2u + s.rankPass) *
                        round.range + s.nextCandidate) * 100ULL) /
                      (static_cast<uint64_t>(config_.roundCount) * 2ULL *
                       round.range)));

              for (uint8_t idx = 0; idx < round.range; ++idx) {
                const Pin candidate = makeEqualStuffTimingCandidate(
                    s.pin, s.position, sweepPerm[idx], adjDec,
                    globalSweep, targetStuff, shuffle_);
                if (!before(observer_, s, Phase::Rank, candidate, 0, 0,
                            shuffle_, config_, config_.calculatedBytes,
                            confPct,
                            remainingRankTrials(config_, s, idx, sw))) {
                  return resultFrom(s, ResultStatus::Stopped);
                }
                const Exchange x = port_.exchange(
                    makeUnlockRequest(candidate, shuffle_),
                    kTimingWindowUs, config_.replyTimeoutMs);
                ++s.attempts;
                const AttemptKind kind = classifyExchange(x);
                if (kind == AttemptKind::TransportError ||
                    kind == AttemptKind::NonPairedReply) {
                  if (!saveState(store, s))
                    return resultFrom(s, ResultStatus::CheckpointError);
                  return resultFrom(s, ResultStatus::TransportError);
                }
                if (kind == AttemptKind::Accepted) {
                  s.pin = toWireOrder(candidate, shuffle_);
                  s.verifyOrigin = CheckpointStage::Rank;
                  s.verifyAcceptCount = 0;
                  s.stage = CheckpointStage::Verify;
                  if (!saveState(store, s))
                    return resultFrom(s, ResultStatus::CheckpointError);
                  break;
                }
                sweepGapsNs[idx] = gapNs(x);
              }
              if (s.stage == CheckpointStage::Verify) break;
              const uint32_t priorSig = s.round > 0u ? loadSavedSigmaFrameNs(s) : 0u;
              accumulateSweepResiduals10Ns(sweepPerm.data(), sweepGapsNs.data(),
                                           round.range, priorSig, blockSum10Ns, blockCnt);
            }
            if (s.stage == CheckpointStage::Verify) break;

            for (uint8_t i = 0; i < round.range; ++i) {
              const uint8_t dec = bcdDecimal(s.candidateOrder[i]);
              int64_t curSum = 0;
              uint16_t curCnt = 0, priorCnt = 0;
              unpackProgressiveScore(s.weightedGapScores[dec],
                                     curSum, curCnt, priorCnt);
              curSum += blockSum10Ns[dec];
              const uint32_t nextCnt =
                  static_cast<uint32_t>(curCnt) + blockCnt[dec];
              curCnt = static_cast<uint16_t>(std::min<uint32_t>(65535u, nextCnt));
              s.weightedGapScores[dec] =
                  packProgressiveScore(curSum, curCnt, priorCnt);
            }
            s.nextCandidate = nextCursor;
            if (!saveState(store, s))
              return resultFrom(s, ResultStatus::CheckpointError);
          }
          if (s.stage == CheckpointStage::Verify) break;
          if (s.rankPass == 0) {
            for (uint8_t i = 0; i < round.range; ++i) {
              const uint8_t dec = bcdDecimal(s.candidateOrder[i]);
              int64_t curSum0 = 0;
              uint16_t curCnt0 = 0, priorCnt = 0;
              unpackProgressiveScore(s.weightedGapScores[dec],
                                     curSum0, curCnt0, priorCnt);
              const int32_t priorMean10Ns =
                  decodeMean16(s.firstPassScores[dec] >> 16);
              const int32_t pass0Mean10Ns = curCnt0 ?
                  static_cast<int32_t>(curSum0 / curCnt0) : 0;
              s.firstPassScores[dec] =
                  (static_cast<uint32_t>(encodeMean16(priorMean10Ns)) << 16) |
                  static_cast<uint32_t>(encodeMean16(pass0Mean10Ns));
              s.weightedGapScores[dec] = packProgressiveScore(0, 0, priorCnt);
            }
            s.rankPass = 1;
            s.nextCandidate = 0;
            if (!saveState(store, s))
              return resultFrom(s, ResultStatus::CheckpointError);
            break;
          }

          // Finish Pass 1 of progressive sweep-centered round: compute per-pass
          // and cumulative multi-round scores for all active survivors.
          std::array<RankedValue, 100> ranked{};
          std::array<int32_t, 100> newCumMean10Ns{};
          std::array<uint32_t, 100> newCumCnt{};
          for (uint8_t i = 0; i < round.range; ++i) {
            const uint8_t bcd = s.candidateOrder[i];
            const uint8_t dec = bcdDecimal(bcd);
            const int32_t priorMean10Ns =
                decodeMean16(s.firstPassScores[dec] >> 16);
            const int32_t pass0Mean10Ns =
                decodeMean16(s.firstPassScores[dec] & 0xffffu);
            int64_t curSum1 = 0;
            uint16_t curCnt1 = 0, priorCnt = 0;
            unpackProgressiveScore(s.weightedGapScores[dec],
                                   curSum1, curCnt1, priorCnt);
            const int32_t pass1Mean10Ns = curCnt1 ?
                static_cast<int32_t>(curSum1 / curCnt1) : 0;
            const uint32_t pass0Weight = curCnt1 ?
                static_cast<uint32_t>(curCnt1) :
                static_cast<uint32_t>(100u * round.samples);
            const uint32_t totCnt =
                static_cast<uint32_t>(priorCnt) + pass0Weight + curCnt1;
            const int64_t totSum10Ns =
                static_cast<int64_t>(priorMean10Ns) * priorCnt +
                static_cast<int64_t>(pass0Mean10Ns) * pass0Weight + curSum1;
            const int32_t cum10Ns = totCnt ?
                static_cast<int32_t>(totSum10Ns / totCnt) : 0;
            newCumMean10Ns[dec] = cum10Ns;
            newCumCnt[dec] = totCnt;

            const uint32_t firstNs = static_cast<uint32_t>(
                static_cast<int64_t>(kNsScoreOffset) +
                static_cast<int64_t>(pass0Mean10Ns) * 10LL);
            const uint32_t secondNs = static_cast<uint32_t>(
                static_cast<int64_t>(kNsScoreOffset) +
                static_cast<int64_t>(pass1Mean10Ns) * 10LL);
            const uint64_t combined2Ns = static_cast<uint64_t>(
                2LL * static_cast<int64_t>(kNsScoreOffset) +
                static_cast<int64_t>(cum10Ns) * 20LL);
            ranked[i] = {bcd, combined2Ns, firstNs, secondNs};
          }
          sortRankedDesc(ranked, round.range);
          for (uint8_t i = 0; i < round.range; ++i)
            s.candidateOrder[i] = ranked[i].value;

          uint32_t sigmaFrameNs = 6000u;
          if (s.round == 0) {
            const uint32_t se0Ns = bulkSeIqrNs(ranked, round.range);
            const uint32_t medCnt =
                std::max<uint32_t>(1u, newCumCnt[bcdDecimal(ranked[round.range / 2u].value)]);
            sigmaFrameNs = std::max<uint32_t>(
                400u, std::min<uint32_t>(
                    60000u, static_cast<uint32_t>(
                        se0Ns * std::sqrt(static_cast<double>(medCnt)))));
          } else {
            sigmaFrameNs = loadSavedSigmaFrameNs(s);
          }
          const uint32_t leaderCnt =
              std::max<uint32_t>(1u, newCumCnt[bcdDecimal(ranked[0].value)]);
          const uint32_t cumSeNs = std::max<uint32_t>(
              35u, static_cast<uint32_t>(
                  sigmaFrameNs / std::sqrt(static_cast<double>(leaderCnt))));

          if (s.round + 1u == config_.roundCount) {
            const uint64_t margin2Ns = round.range > 1u ?
                (ranked[0].combined > ranked[1].combined ?
                    ranked[0].combined - ranked[1].combined : 0ULL) : 0ULL;
            const uint64_t minStrong2Ns = std::max<uint64_t>(
                2ULL * config_.thirdByteMinMarginNs,
                (80ULL * cumSeNs) / 10ULL);
            const bool strong = margin2Ns >= minStrong2Ns &&
                inPassTopK(ranked[0], ranked, round.range, 2u);
            const uint8_t selectLimit =
                soleDominantParentLeader(config_, s, ranked, round.range, cumSeNs) ?
                    uint8_t{1} : std::min(config_.topK, round.range);
            const auto tagB2Score = [&](uint64_t rawScore, uint8_t ordinal) {
              if (s.position != 2 || !strong)
                return rawScore & kBeamRawScoreMask;
              return (rawScore & kBeamRawScoreMask) |
                  (ordinal == 0 ? kStrongThirdLeaderFlag :
                                  kStrongThirdRunnerFlag);
            };
            bool selectedThisParent = false;
            const bool retainWeakThirdTopK = config_.driftAwareB2 &&
                s.position == 2u && !strong;
            for (uint8_t i = 0; i < selectLimit; ++i) {
              const bool nearTie = ranked[0].combined - ranked[i].combined <=
                  2ULL * config_.thirdByteMinMarginNs;
              if (!retainWeakThirdTopK &&
                  !inPassTopK(ranked[i], ranked, round.range, config_.topK) &&
                  !nearTie)
                continue;
              Pin child = s.rankBeam[s.rankParent];
              child[s.position] = ranked[i].value;
              const uint64_t rawScore =
                  (s.rankBeamScores[s.rankParent] & kBeamRawScoreMask) +
                  ranked[i].combined;
              insertBeamDiverse(s, child, tagB2Score(rawScore, i), config_.topK);
              selectedThisParent = true;
            }
            if (!selectedThisParent) {
              for (uint8_t i = 0; i < config_.topK && i < round.range; ++i) {
                Pin child = s.rankBeam[s.rankParent];
                child[s.position] = ranked[i].value;
                const uint64_t rawScore =
                    (s.rankBeamScores[s.rankParent] & kBeamRawScoreMask) +
                    ranked[i].combined;
                insertBeamDiverse(s, child, rawScore & kBeamRawScoreMask,
                                  config_.topK);
              }
            }
            // Physics-aware B1 early parent lock: on a sequential CEM byte
            // comparator, only the true B0 parent can produce a high-SNR multi-pass
            // B1 timing step. When parent 0 (B0's #1 leader) produces a strong
            // sole-dominant B1 winner, skip testing flat-noise decoy B0 parents.
            const bool certifiedB1ParentLock =
                s.position == 1u && s.rankParent == 0u && selectLimit == 1u &&
                (ranked[0].combined > ranked[1].combined) &&
                ((ranked[0].combined - ranked[1].combined) / 2ULL >=
                 std::max<uint64_t>((7ULL * config_.thirdByteMinMarginNs) / 5ULL,
                                    (38ULL * cumSeNs) / 10ULL));
            if (certifiedB1ParentLock) s.rankParent = s.rankBeamCount;
            else ++s.rankParent;
            if (s.rankParent >= s.rankBeamCount) {
              ++s.position;
              s.rankParent = 0;
              if (s.position == 3) {
                bool anyStrongThird = false;
                for (uint8_t i = 0; i < s.nextBeamCount; ++i) {
                  if ((s.nextBeamScores[i] & kStrongThirdLeaderFlag) != 0)
                    anyStrongThird = true;
                  s.nextBeamScores[i] &= kBeamRawScoreMask;
                }
                s.rankThirdWeak = !anyStrongThird;
              }
              if (s.position == 3 && s.rankThirdWeak &&
                  !config_.driftAwareB2) {
                s.position = 2;
                s.rankDepth = 2;
              } else {
                s.rankBeam = s.nextBeam;
                s.rankBeamScores = s.nextBeamScores;
                s.rankBeamCount = s.nextBeamCount;
              }
              s.nextBeamCount = 0;
              s.nextBeamScores.fill(0);
              if (s.position >= s.rankDepth)
                s.stage = CheckpointStage::BruteForce;
            }
            initProgressiveOrder(s);
            shuffleOrder(s, config_.rounds[0].range, random_);
          } else {
            const uint8_t nextRound =
                earlyDominantLeader(config_, s, ranked, round.range, cumSeNs) ?
                    static_cast<uint8_t>(config_.roundCount - 1u) :
                    static_cast<uint8_t>(s.round + 1u);
            const uint8_t nextRange = config_.rounds[nextRound].range;
            Checkpoint nextPreview = s;
            nextPreview.round = nextRound;
            int64_t survMeanSum10Ns = 0;
            for (uint8_t i = 0; i < nextRange; ++i)
              survMeanSum10Ns += newCumMean10Ns[bcdDecimal(ranked[i].value)];
            const int32_t survBase10Ns = nextRange ?
                static_cast<int32_t>(survMeanSum10Ns / nextRange) : 0;

            if (driftAwareFinalRound(config_, nextPreview)) {
              // Entering 10-block interleaved final B2 round: preserve the 3
              // finalists' zero-centered prior scores in slots 63..65 and sigma in 66.
              std::array<uint8_t, 3> sorted3{{
                  ranked[0].value, ranked[1].value, ranked[2].value}};
              std::sort(sorted3.begin(), sorted3.end());
              s.firstPassScores.fill(0);
              s.weightedGapScores.fill(0);
              for (uint8_t k = 0; k < 3; ++k) {
                const uint8_t dec = bcdDecimal(sorted3[k]);
                const uint16_t cnt16 = static_cast<uint16_t>(
                    std::min<uint32_t>(65535u, newCumCnt[dec]));
                s.weightedGapScores[kDriftPriorScoreOffset + k] =
                    (static_cast<uint64_t>(cnt16) << 32) |
                    static_cast<uint64_t>(encodeMean16(newCumMean10Ns[dec] - survBase10Ns));
              }
              s.weightedGapScores[kDriftSigmaSlot] = sigmaFrameNs;
            } else {
              s.firstPassScores.fill(0);
              s.weightedGapScores.fill(sigmaFrameNs);
              for (uint8_t i = 0; i < nextRange; ++i) {
                const uint8_t dec = bcdDecimal(ranked[i].value);
                s.firstPassScores[dec] =
                    static_cast<uint32_t>(encodeMean16(newCumMean10Ns[dec] - survBase10Ns)) << 16;
                s.weightedGapScores[dec] = packProgressiveScore(
                    0, 0, static_cast<uint16_t>(
                        std::min<uint32_t>(65535u, newCumCnt[dec])));
              }
            }
            s.round = nextRound;
            s.rankPass = 0;
            s.nextCandidate = 0;
            shuffleOrder(s, nextRange, random_);
          }
          if (!saveState(store, s))
            return resultFrom(s, ResultStatus::CheckpointError);
          break;
        }

        // 10-block sweep-interleaved final B2 round (v8): within each of the
        // 10 drift blocks (3 cursor steps per block, cursorLimit = 30), measure
        // all 3 finalists together in shuffled equal-stuffing 3-frame sweeps
        // with per-sweep baseline centering and ISR-spike rejection.
        if (interleaved) {
          const uint8_t cursorLimit =
              static_cast<uint8_t>(round.range * kDriftBlocks);
          const uint32_t sweepsPerBlock = 10u * round.samples;
          const uint32_t sigmaNs =
              (s.weightedGapScores[kDriftSigmaSlot] >= 200ULL &&
               s.weightedGapScores[kDriftSigmaSlot] <= 100000ULL) ?
                  static_cast<uint32_t>(s.weightedGapScores[kDriftSigmaSlot]) :
                  6000u;
          while (s.nextCandidate < cursorLimit) {
            const uint8_t block =
                static_cast<uint8_t>(s.nextCandidate / round.range);
            const uint8_t sub =
                static_cast<uint8_t>(s.nextCandidate % round.range);
            std::array<int64_t, 3> slotSumNs{};
            std::array<uint32_t, 3> slotCnt{};
            if (sub > 0u) {
              for (uint8_t sl = 0; sl < 3u; ++sl) {
                const uint64_t raw = s.weightedGapScores[
                    driftBlockScoreIndex(s.rankPass, block, sl)];
                slotCnt[sl] = static_cast<uint32_t>(raw >> 32);
                slotSumNs[sl] = raw == 0ULL ? 0LL :
                    (static_cast<int64_t>(raw & 0xffffffffULL) -
                     static_cast<int64_t>(kNsScoreOffset));
              }
            }
            const uint32_t subStart =
                (static_cast<uint32_t>(sub) * sweepsPerBlock) / 3u;
            const uint32_t subEnd =
                (static_cast<uint32_t>(sub + 1u) * sweepsPerBlock) / 3u;
            const uint32_t sweepsInSub = subEnd - subStart;

            for (uint32_t sw = 0; sw < sweepsInSub; ++sw) {
              const uint32_t globalSweep =
                  static_cast<uint32_t>(block) * sweepsPerBlock + subStart + sw;
              const uint8_t adjDec = static_cast<uint8_t>(
                  (37u * globalSweep + s.rankPass * 43u + s.round * 19u) % 100u);
              const int targetStuff = sweepTargetStuff(
                  s.pin, s.position, toBcd(adjDec), shuffle_);
              std::array<uint8_t, 3> slotPerm{{
                  static_cast<uint8_t>((block + s.rankPass) % 3u),
                  static_cast<uint8_t>((block + s.rankPass + 1u) % 3u),
                  static_cast<uint8_t>((block + s.rankPass + 2u) % 3u)}};
              for (uint8_t i = 3; i > 1; --i) {
                const uint8_t j = static_cast<uint8_t>(random_.next(0, i) % i);
                std::swap(slotPerm[i - 1], slotPerm[j]);
              }
              std::array<int64_t, 3> gNs{};
              for (uint8_t idx = 0; idx < 3u; ++idx) {
                const uint8_t sl = slotPerm[idx];
                const Pin candidate = makeEqualStuffTimingCandidate(
                    s.pin, s.position, s.candidateOrder[sl], adjDec,
                    globalSweep, targetStuff, shuffle_);
                const uint32_t trialInStep = sw * 3u + idx;
                const uint8_t estOrd = static_cast<uint8_t>(std::min<uint32_t>(
                    kDriftAdjacentsPerBlock - 1u,
                    trialInStep / std::max<uint16_t>(1u, round.samples)));
                const uint16_t estSample = static_cast<uint16_t>(
                    trialInStep % std::max<uint16_t>(1u, round.samples));
                if (!before(observer_, s, Phase::Rank, candidate, 0, 0,
                            shuffle_, config_, config_.calculatedBytes,
                            static_cast<uint8_t>(std::min<uint64_t>(99,
                              ((s.round * 2u + s.rankPass) * cursorLimit +
                               s.nextCandidate) * 100ULL /
                              (config_.roundCount * 2ULL * cursorLimit))),
                            remainingRankTrials(config_, s, estOrd, estSample))) {
                  return resultFrom(s, ResultStatus::Stopped);
                }
                const Exchange x = port_.exchange(
                    makeUnlockRequest(candidate, shuffle_),
                    kTimingWindowUs, config_.replyTimeoutMs);
                ++s.attempts;
                const AttemptKind kind = classifyExchange(x);
                if (kind == AttemptKind::TransportError ||
                    kind == AttemptKind::NonPairedReply) {
                  if (!saveState(store, s))
                    return resultFrom(s, ResultStatus::CheckpointError);
                  return resultFrom(s, ResultStatus::TransportError);
                }
                if (kind == AttemptKind::Accepted) {
                  s.pin = toWireOrder(candidate, shuffle_);
                  s.verifyOrigin = CheckpointStage::Rank;
                  s.verifyAcceptCount = 0;
                  s.stage = CheckpointStage::Verify;
                  if (!saveState(store, s))
                    return resultFrom(s, ResultStatus::CheckpointError);
                  break;
                }
                gNs[idx] = static_cast<int64_t>(gapNs(x));
              }
              if (s.stage == CheckpointStage::Verify) break;

              const int64_t lo = std::min(gNs[0], std::min(gNs[1], gNs[2]));
              const int64_t hi = std::max(gNs[0], std::max(gNs[1], gNs[2]));
              const int64_t med = gNs[0] + gNs[1] + gNs[2] - lo - hi;
              const int64_t posSpikeCut = std::max<int64_t>(
                  14000, (static_cast<int64_t>(sigmaNs) * 27LL) / 10LL);
              const int64_t winCut = std::max<int64_t>(
                  12000, (static_cast<int64_t>(sigmaNs) * 26LL) / 10LL);
              int64_t cleanSum = 0;
              uint8_t cleanN = 0;
              std::array<int64_t, 3> cl{};
              std::array<bool, 3> spk{};
              for (uint8_t idx = 0; idx < 3u; ++idx) {
                const int64_t d = gNs[idx] - med;
                if (d > posSpikeCut) { spk[idx] = true; continue; }
                cl[idx] = med + std::max(-winCut, std::min(winCut, d));
                cleanSum += cl[idx];
                ++cleanN;
              }
              if (cleanN >= 2u) {
                const int64_t base = cleanSum / cleanN;
                for (uint8_t idx = 0; idx < 3u; ++idx) {
                  if (spk[idx]) continue;
                  const uint8_t sl = slotPerm[idx];
                  slotSumNs[sl] += (cl[idx] - base);
                  ++slotCnt[sl];
                }
              }
            }
            if (s.stage == CheckpointStage::Verify) break;

            for (uint8_t sl = 0; sl < 3u; ++sl) {
              const uint8_t idx = driftBlockScoreIndex(s.rankPass, block, sl);
              if (sub + 1u < 3u) {
                const int64_t clampedSum = std::max<int64_t>(
                    -400000000LL, std::min<int64_t>(400000000LL, slotSumNs[sl]));
                s.weightedGapScores[idx] =
                    (static_cast<uint64_t>(slotCnt[sl]) << 32) |
                    static_cast<uint64_t>(static_cast<int64_t>(kNsScoreOffset) +
                                          clampedSum);
              } else {
                const int64_t meanRes = slotCnt[sl] ?
                    (slotSumNs[sl] / static_cast<int64_t>(slotCnt[sl])) : 0LL;
                const int64_t clampedMean = std::max<int64_t>(
                    -400000000LL, std::min<int64_t>(400000000LL, meanRes));
                s.weightedGapScores[idx] = static_cast<uint64_t>(
                    static_cast<int64_t>(kNsScoreOffset) + clampedMean);
              }
            }
            ++s.nextCandidate;
            if (!saveState(store, s))
              return resultFrom(s, ResultStatus::CheckpointError);
          }
        } else {
          // Legacy v7 (S3/R3) resume and 1-round offline test configs.
          const uint8_t cursorLimit = round.range;
          while (s.nextCandidate < cursorLimit) {
            const uint8_t value = s.candidateOrder[s.nextCandidate];
            std::array<uint32_t, 100> adjacentMeans{};
            for (uint8_t ordinal = 0; ordinal < 100u; ++ordinal) {
              const uint8_t adjacent =
                  adjacentAt(ordinal, value, s.rankPass, s.round);
              uint64_t adjacentSumNs = 0;
              for (uint16_t sample = 0; sample < round.samples; ++sample) {
                const Pin candidate = makeTimingCandidate(
                    s.pin, s.position, value, adjacent, sample, round.range,
                    random_);
                if (!before(observer_, s, Phase::Rank, candidate, 0, 0,
                            shuffle_, config_, config_.calculatedBytes,
                            static_cast<uint8_t>(std::min<uint64_t>(99,
                              (s.round * 2u + s.rankPass) * 100u /
                                  (config_.roundCount * 2u))),
                            remainingRankTrials(config_, s, ordinal, sample))) {
                  return resultFrom(s, ResultStatus::Stopped);
                }
                const Exchange x = port_.exchange(
                    makeUnlockRequest(candidate, shuffle_),
                    kTimingWindowUs, config_.replyTimeoutMs);
                ++s.attempts;
                const AttemptKind kind = classifyExchange(x);
                if (kind == AttemptKind::TransportError ||
                    kind == AttemptKind::NonPairedReply) {
                  if (!saveState(store, s))
                    return resultFrom(s, ResultStatus::CheckpointError);
                  return resultFrom(s, ResultStatus::TransportError);
                }
                if (kind == AttemptKind::Accepted) {
                  s.pin = toWireOrder(candidate, shuffle_);
                  s.verifyOrigin = CheckpointStage::Rank;
                  s.verifyAcceptCount = 0;
                  s.stage = CheckpointStage::Verify;
                  if (!saveState(store, s))
                    return resultFrom(s, ResultStatus::CheckpointError);
                  break;
                }
                const uint32_t clipped = std::max(s.histogramMinUs * 1000u,
                    std::min(gapNs(x), s.histogramMaxUs * 1000u - 1u));
                adjacentSumNs += clipped;
              }
              if (s.stage == CheckpointStage::Verify) break;
              adjacentMeans[adjacent] = static_cast<uint32_t>(
                  adjacentSumNs / round.samples);
            }
            if (s.stage == CheckpointStage::Verify) break;
            const uint32_t score = trimmedMeanNs(adjacentMeans);
            if (s.rankPass == 0)
              s.firstPassScores[bcdDecimal(value)] = score;
            else
              s.weightedGapScores[s.nextCandidate] = score;
            ++s.nextCandidate;
            if (!saveState(store, s))
              return resultFrom(s, ResultStatus::CheckpointError);
          }
        }
        if (s.stage == CheckpointStage::Verify) break;
        if (s.rankPass == 0) {
          if (interleaved) finishDriftPass(s, 0);
          s.rankPass = 1;
          s.nextCandidate = 0;
          std::reverse(s.candidateOrder.begin(),
                       s.candidateOrder.begin() + round.range);
          if (!saveState(store, s))
            return resultFrom(s, ResultStatus::CheckpointError);
          break;
        }
        if (interleaved) finishDriftPass(s, 1);
        auto ranked = combinedOrder(s, round.range);
        const auto secondPassOrder = s.candidateOrder;

        uint32_t finalB2CumSeNs = 0;
        if (interleaved && progressiveSweepMode(config_) &&
            s.weightedGapScores[kDriftSigmaSlot] != 0ULL) {
          // Blend Round-6 interleaved scores with cumulative Rounds 0..5 scores.
          std::array<uint8_t, 3> sorted3{{
              s.candidateOrder[0], s.candidateOrder[1], s.candidateOrder[2]}};
          std::sort(sorted3.begin(), sorted3.end());
          int64_t r6MeanSum = 0;
          for (uint8_t i = 0; i < 3; ++i)
            r6MeanSum += static_cast<int64_t>(ranked[i].combined / 2ULL);
          const int64_t r6BaseNs = r6MeanSum / 3LL;
          const uint32_t r6Cnt = static_cast<uint32_t>(200u * round.samples);
          uint32_t maxTotCnt = r6Cnt;

          for (uint8_t i = 0; i < 3; ++i) {
            uint8_t kIdx = 0;
            for (uint8_t k = 0; k < 3; ++k)
              if (sorted3[k] == ranked[i].value) kIdx = k;
            const uint64_t priorPacked =
                s.weightedGapScores[kDriftPriorScoreOffset + kIdx];
            const uint32_t priorCnt = static_cast<uint32_t>(priorPacked >> 32);
            const int32_t priorMean10Ns =
                decodeMean16(static_cast<uint32_t>(priorPacked & 0xffffULL));
            const int64_t r6ResNs =
                static_cast<int64_t>(ranked[i].combined / 2ULL) - r6BaseNs;
            const uint32_t totCnt = priorCnt + r6Cnt;
            maxTotCnt = std::max(maxTotCnt, totCnt);
            const int64_t totNs =
                (static_cast<int64_t>(priorMean10Ns) * 10LL * priorCnt +
                 r6ResNs * r6Cnt) / std::max<uint32_t>(1u, totCnt);
            ranked[i].combined = static_cast<uint64_t>(
                2LL * static_cast<int64_t>(kNsScoreOffset) + totNs * 2LL);
          }
          sortRankedDesc(ranked, 3);
          const uint32_t sigmaFrameNs =
              static_cast<uint32_t>(s.weightedGapScores[kDriftSigmaSlot]);
          finalB2CumSeNs = std::max<uint32_t>(
              35u, static_cast<uint32_t>(
                  sigmaFrameNs / std::sqrt(static_cast<double>(maxTotCnt))));
        }

        for (uint8_t i = 0; i < round.range; ++i)
          s.candidateOrder[i] = ranked[i].value;
        if (s.round + 1u == config_.roundCount) {
          const uint64_t margin = round.range > 1u
              ? (ranked[0].combined > ranked[1].combined
                     ? ranked[0].combined - ranked[1].combined : 0ULL) : 0ULL;
          const uint64_t marginVs3 = round.range > 2u
              ? (ranked[0].combined > ranked[2].combined
                     ? ranked[0].combined - ranked[2].combined : 0ULL) : 0ULL;
          const uint64_t minMargin = std::max<uint64_t>(
              2ULL * config_.thirdByteMinMarginNs,
              (22ULL * finalB2CumSeNs) / 10ULL);
          const uint64_t minMarginVs3 = std::max<uint64_t>(
              (11ULL * config_.thirdByteMinMarginNs) / 5ULL,
              (30ULL * finalB2CumSeNs) / 10ULL);
          const bool strongVs2 = margin >= minMargin &&
              (interleaved ?
                  (inPassTopK(ranked[0], ranked, round.range, 2) &&
                   stableDriftBlocks(s, secondPassOrder, ranked[0], ranked[1])) :
                  inPassTopK(ranked[0], ranked, round.range, config_.topK));
          const bool strongPairVs3 = interleaved && round.range >= 3u &&
              marginVs3 >= minMarginVs3 &&
              inPassTopK(ranked[0], ranked, round.range, 3) &&
              stableDriftBlocks(s, secondPassOrder, ranked[0], ranked[2]);
          const bool strong = strongVs2 || strongPairVs3;
          if (!config_.driftAwareB2 && s.position == 2 && !strong)
            s.rankThirdWeak = true;
          const bool soleB2Winner = interleaved && strongVs2 &&
              progressiveSweepMode(config_) &&
              margin >= std::max<uint64_t>(
                  2ULL * config_.thirdByteMinMarginNs,
                  (32ULL * finalB2CumSeNs) / 10ULL);
          const uint8_t selectLimit = soleB2Winner ?
              uint8_t{1} : std::min(config_.topK, round.range);
          const auto tagB2Score = [&](uint64_t rawScore, uint8_t ordinal) {
            if (!config_.driftAwareB2 || s.position != 2 || !strong)
              return rawScore & kBeamRawScoreMask;
            return (rawScore & kBeamRawScoreMask) |
                (ordinal == 0 ? kStrongThirdLeaderFlag :
                                kStrongThirdRunnerFlag);
          };
          bool selectedThisParent = false;
          const bool retainWeakThirdTopK = config_.driftAwareB2 &&
              s.position == 2u && !strong;
          for (uint8_t i = 0; i < selectLimit; ++i) {
            const bool nearTie = ranked[0].combined - ranked[i].combined <=
                2u * config_.thirdByteMinMarginNs;
            if (!retainWeakThirdTopK &&
                !inPassTopK(ranked[i], ranked, round.range, config_.topK) &&
                !nearTie)
              continue;
            Pin child = s.rankBeam[s.rankParent];
            child[s.position] = ranked[i].value;
            const uint64_t rawScore =
                (s.rankBeamScores[s.rankParent] & kBeamRawScoreMask) +
                ranked[i].combined;
            insertBeamDiverse(s, child, tagB2Score(rawScore, i), config_.topK);
            selectedThisParent = true;
          }
          if (!selectedThisParent) {
            for (uint8_t i = 0; i < config_.topK && i < round.range; ++i) {
              Pin child = s.rankBeam[s.rankParent];
              child[s.position] = ranked[i].value;
              const uint64_t rawScore =
                  (s.rankBeamScores[s.rankParent] & kBeamRawScoreMask) +
                  ranked[i].combined;
              insertBeamDiverse(s, child, rawScore & kBeamRawScoreMask,
                                config_.topK);
            }
            if (!config_.driftAwareB2 && s.position == 2)
              s.rankThirdWeak = true;
          }
          if (soleB2Winner && s.rankParent == 0u)
            s.rankParent = s.rankBeamCount;
          else
            ++s.rankParent;
          if (s.rankParent >= s.rankBeamCount) {
            ++s.position;
            s.rankParent = 0;
            if (s.position == 3 && config_.driftAwareB2) {
              bool anyStrongThird = false;
              uint8_t strongCount = 0;
              std::array<Pin, 3> strongPins{};
              std::array<uint64_t, 3> strongScores{};
              for (uint8_t i = 0; i < s.nextBeamCount; ++i) {
                const uint64_t sc = s.nextBeamScores[i];
                if ((sc & kStrongThirdLeaderFlag) != 0)
                  anyStrongThird = true;
                if ((sc & (kStrongThirdLeaderFlag | kStrongThirdRunnerFlag)) != 0) {
                  strongPins[strongCount] = s.nextBeam[i];
                  strongScores[strongCount] = sc & kBeamRawScoreMask;
                  ++strongCount;
                }
                s.nextBeamScores[i] &= kBeamRawScoreMask;
              }
              s.rankThirdWeak = !anyStrongThird;
              // In progressive sweep mode, drop flat-noise decoy B2 parents once
              // >= 1 certified strong B2 prefix exists so bruteTotal is 1M (not 3M).
              if (anyStrongThird && progressiveSweepMode(config_) && strongCount > 0u) {
                s.nextBeam = strongPins;
                s.nextBeamScores = strongScores;
                s.nextBeamCount = strongCount;
              }
            }
            if (s.position == 3 && s.rankThirdWeak &&
                !config_.driftAwareB2) {
              s.position = 2;
              s.rankDepth = 2;
            } else {
              s.rankBeam = s.nextBeam;
              s.rankBeamScores = s.nextBeamScores;
              s.rankBeamCount = s.nextBeamCount;
            }
            s.nextBeamCount = 0;
            s.nextBeamScores.fill(0);
            if (s.position >= s.rankDepth &&
                !(s.position == 3u && s.rankDepth == 3u &&
                  b3PreorderSweepsPerPass(config_) > 0u)) {
              s.stage = CheckpointStage::BruteForce;
            }
          }
          if (progressiveSweepMode(config_)) initProgressiveOrder(s);
          else resetOrder(s);
          shuffleOrder(s, config_.rounds[0].range, random_);
        } else {
          ++s.round;
          s.rankPass = 0;
          s.nextCandidate = 0;
          s.weightedGapScores.fill(0);
          s.firstPassScores.fill(0);
          shuffleOrder(s, config_.rounds[s.round].range, random_);
        }
        if (!saveState(store, s))
          return resultFrom(s, ResultStatus::CheckpointError);
        break;
      }
      case CheckpointStage::BruteForce: {
        const uint64_t perPrefix = bruteTotal(s.rankDepth);
        const uint64_t total = perPrefix * s.rankBeamCount;
        if (s.bruteIndex == total) {
          // A weak third-byte signal is useful ordering evidence, not proof.
          // Try every measured B2 Top-K branch first (at most 3M candidates),
          // then preserve completeness for arbitrary P2 modules by collapsing
          // those children to unique B0/B1 parents and continuing depth two.
          if (config_.driftAwareB2 &&
              collapseWeakThirdBeamToDepthTwo(s)) {
            if (!saveState(store, s))
              return resultFrom(s, ResultStatus::CheckpointError);
            break;
          }
          s.stage = CheckpointStage::Complete;
          s.terminalStatus = ResultStatus::Exhausted;
          if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
          return resultFrom(s, ResultStatus::Exhausted);
        }
        // The state loaded at this point was saved before this exact index.
        // A power cut after CAN TX but before save can only replay bounded
        // already-rejected PINs; explicit Stop commits the exact next index.
        const uint8_t prefixIndex = static_cast<uint8_t>(s.bruteIndex / perPrefix);
        const uint64_t suffixIndex = s.bruteIndex % perPrefix;
        Pin candidate{};
        if (s.rankDepth == 3u && prefixIndex == 0u &&
            hasValidB3Preorder(s.firstPassScores)) {
          candidate = s.rankBeam[0];
          candidate[3] = static_cast<uint8_t>(
              s.firstPassScores[suffixIndex / 10000ULL] & 0xffu);
          candidate[4] = toBcd(static_cast<uint8_t>((suffixIndex / 100ULL) % 100ULL));
          candidate[5] = toBcd(static_cast<uint8_t>(suffixIndex % 100ULL));
        } else {
          candidate = makeBruteCandidate(s.rankBeam[prefixIndex],
                                         s.rankDepth,
                                         suffixIndex);
        }
        if (!before(observer_, s, Phase::BruteForce, candidate,
                    s.bruteIndex, total, shuffle_, config_, s.rankDepth,
                    0, 0)) {
          if (!saveState(store, s))
            return resultFrom(s, ResultStatus::CheckpointError);
          return resultFrom(s, ResultStatus::Stopped);
        }
        const Exchange x = port_.exchange(makeUnlockRequest(candidate, shuffle_),
                                          kTimingWindowUs, config_.replyTimeoutMs);
        ++s.attempts;
        const AttemptKind kind = classifyExchange(x);
        if (kind == AttemptKind::TransportError || kind == AttemptKind::NonPairedReply) {
          if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
          return resultFrom(s, ResultStatus::TransportError);
        }
        if (kind == AttemptKind::Accepted) {
          s.pin = toWireOrder(candidate, shuffle_);
          s.stage = CheckpointStage::Verify;
          s.verifyOrigin = CheckpointStage::BruteForce;
          s.verifyAcceptCount = 0;
        } else {
          ++s.bruteIndex;
        }
        if ((s.bruteIndex % config_.bruteSaveInterval) == 0u ||
            s.stage == CheckpointStage::Verify) {
          if (!saveState(store, s))
            return resultFrom(s, ResultStatus::CheckpointError);
        }
        break;
      }
      case CheckpointStage::Verify: {
        if (!before(observer_, s, Phase::Verify, s.pin, s.bruteIndex,
                    bruteTotal(s.rankDepth) * s.rankBeamCount, shuffle_,
                    config_, s.rankDepth, 0, 0)) {
          return resultFrom(s, ResultStatus::Stopped);
        }
        const Exchange x = port_.exchange(wireRequest(s.pin),
                                          kTimingWindowUs, config_.verifyTimeoutMs);
        ++s.attempts;
        const AttemptKind kind = classifyExchange(x);
        if (kind == AttemptKind::TransportError || kind == AttemptKind::NonPairedReply) {
          if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
          return resultFrom(s, ResultStatus::TransportError);
        }
        if (kind == AttemptKind::Accepted) {
          ++s.verifyAcceptCount;
          if (s.verifyAcceptCount == 2) {
            s.terminalStatus = ResultStatus::Verified;
            s.stage = CheckpointStage::Complete;
          }
        } else {
          if (s.verifyOrigin == CheckpointStage::BruteForce) {
            // A lone positive is not a recovered PIN. Continue with the next
            // suffix candidate, preserving the unverified event in attempts.
            ++s.bruteIndex;
            s.verifyAcceptCount = 0;
            s.stage = CheckpointStage::BruteForce;
          } else {
            // Rank/profile cannot score a trial whose reply was positive but
            // did not confirm. Stop explicitly instead of dropping it.
            s.terminalStatus = ResultStatus::VerificationFailed;
            s.stage = CheckpointStage::Complete;
          }
        }
        if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
        if (s.stage == CheckpointStage::Complete)
          return resultFrom(s, s.terminalStatus);
        break;
      }
      case CheckpointStage::Complete:
        return resultFrom(s, s.terminalStatus);
    }
  }
}

} // namespace p2
