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
#include <limits>

namespace p2 {
namespace {

bool validProfileId(const std::array<char, 17>& id) {
  bool terminated = false;
  unsigned length = 0;
  for (char value : id) {
    if (value == 0) { terminated = true; continue; }
    if (terminated || !((value >= 'A' && value <= 'Z') ||
        (value >= '0' && value <= '9') || value == '-' || value == '_'))
      return false;
    ++length;
  }
  return terminated && length != 0 && length < id.size();
}

bool validConfig(const Config& c, const Shuffle& shuffle) {
  if (c.profileSamples == 0 || c.calculatedBytes < 1 ||
      c.calculatedBytes > 4 || c.roundCount == 0 || c.roundCount > 7 ||
      c.rounds[0].range != 100 || c.rounds[c.roundCount - 1].range != 2 ||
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
  std::array<bool, kPinLength> seen{};
  for (uint8_t value : shuffle) {
    if (value >= kPinLength || seen[value]) return false;
    seen[value] = true;
  }
  return true;
}

uint32_t fingerprint(const Config& c, const Shuffle& shuffle) {
  // FNV-1a over logical fields rather than padding bytes in Config.
  uint32_t hash = 2166136261u;
  const auto mix = [&hash](uint32_t value) {
    for (uint8_t i = 0; i < 4; ++i) {
      hash = (hash ^ (value & 0xffu)) * 16777619u;
      value >>= 8;
    }
  };
  mix(kBoundCheckpointMagic);
  mix(kUnlockRequestId);
  mix(kUnlockReplyId);
  mix(kCemHighSpeedId);
  mix(c.profileSamples);
  mix(c.calculatedBytes);
  mix(c.roundCount);
  mix(c.replyTimeoutMs);
  mix(c.verifyTimeoutMs);
  mix(static_cast<uint8_t>(c.averageDeltaMin));
  mix(static_cast<uint8_t>(c.averageDeltaMax));
  for (uint8_t i = 0; i < c.roundCount; ++i) {
    mix(c.rounds[i].range);
    mix(c.rounds[i].samples);
  }
  for (uint8_t value : shuffle) mix(value);
  return hash;
}

void resetOrder(Checkpoint& s) {
  for (uint8_t i = 0; i < 100; ++i) s.candidateOrder[i] = toBcd(i);
  s.weightedGapScores.fill(0);
  s.nextCandidate = 0;
  s.round = 0;
}

uint64_t bruteTotal(uint8_t calculatedBytes) {
  uint64_t total = 1;
  for (uint8_t i = calculatedBytes; i < kPinLength; ++i) total *= 100;
  return total;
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
            const Pin& candidate, uint64_t bruteIndex, uint64_t total) {
  Progress p;
  p.phase = phase;
  p.position = s.position;
  p.round = s.round;
  p.attempts = s.attempts;
  p.bruteIndex = bruteIndex;
  p.bruteTotal = total;
  p.candidate = candidate;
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
  // The abstract search frame does not enforce IDE or DLC. Hardware adapters
  // validate the 29-bit, eight-byte CEM reply before passing it to Search.
  return reply.id == kUnlockReplyId &&
         reply.data[0] == kCemHighSpeedId && reply.data[1] == 0xb9;
}

bool isUnlockSuccess(const CanFrame& reply) {
  return isPairedReply(reply) && reply.data[2] == 0x00;
}

AttemptKind classifyExchange(const Exchange& exchange) {
  if (exchange.status != ExchangeStatus::Ok || exchange.maxGapUs == 0) {
    return AttemptKind::TransportError;
  }
  if (!isPairedReply(exchange.reply)) return AttemptKind::NonPairedReply;
  if (exchange.reply.data[2] == 0x00) return AttemptKind::Accepted;
  // Only 50 B9 02 is a documented PIN rejection. Unknown paired statuses
  // must stop the helper without consuming a rank sample or suffix offset.
  return exchange.reply.data[2] == 0x02 ? AttemptKind::Rejected :
                                         AttemptKind::NonPairedReply;
}

Pin makeTimingCandidate(const Pin& prefix, uint8_t position,
                        uint8_t value, uint8_t adjacentDecimal,
                        uint16_t sample, uint8_t range,
                        RandomSource& random) {
  Pin candidate = prefix;
  if (position > 3) return candidate;
  candidate[position] = value;
  candidate[position + 1] = toBcd(adjacentDecimal);
  candidate[position + 2] = range < 100
      ? static_cast<uint8_t>(random.next(100, 255))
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
               const ModuleBinding& binding)
    : port_(port), random_(random), observer_(observer),
      config_(config), shuffle_(shuffle), binding_(binding) {}

Result Search::run() { return runWithStore(nullptr); }
Result Search::run(CheckpointStore& store) { return runWithStore(&store); }

Result Search::runWithStore(CheckpointStore* store) {
  Checkpoint s;
  if (!validConfig(config_, shuffle_)) return resultFrom(s, ResultStatus::InvalidConfig);
  const uint32_t expectedFingerprint = fingerprint(config_, shuffle_);
  if (store) {
    const ModuleIdentity empty{};
    if (binding_.identity == empty || !binding_.livePart ||
        !binding_.sessionId || !validProfileId(binding_.profileId)) {
      return resultFrom(s, ResultStatus::InvalidConfig);
    }
    const LoadStatus loaded = store->load(s);
    if (loaded == LoadStatus::Corrupt || loaded == LoadStatus::Unavailable)
      return resultFrom(s, ResultStatus::CheckpointError);
    if (loaded == LoadStatus::Loaded) {
      if (s.magic != kBoundCheckpointMagic ||
          s.configFingerprint != expectedFingerprint ||
          s.moduleIdentity != binding_.identity ||
          s.livePart != binding_.livePart ||
          s.sessionId != binding_.sessionId ||
          s.profileId != binding_.profileId ||
          s.position > config_.calculatedBytes || s.round >= config_.roundCount ||
          s.nextCandidate > 100 ||
          static_cast<uint8_t>(s.stage) > static_cast<uint8_t>(CheckpointStage::Complete)) {
        return resultFrom(s, ResultStatus::CheckpointError);
      }
      if (s.stage != CheckpointStage::Complete &&
          !binding_.deviceUnique && !binding_.resumeConfirmed) {
        return resultFrom(s, ResultStatus::ResumeConfirmationRequired);
      }
    } else {
      s = Checkpoint{};
      s.configFingerprint = expectedFingerprint;
      s.moduleIdentity = binding_.identity;
      s.livePart = binding_.livePart;
      s.sessionId = binding_.sessionId;
      s.profileId = binding_.profileId;
      if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
    }
  } else {
    s.configFingerprint = expectedFingerprint;
  }

  for (;;) {
    switch (s.stage) {
      case CheckpointStage::Profile: {
        // Profile is intentionally restarted if interrupted. Its 1000-sample
        // duration is bounded and no partial mean can be mistaken for a full one.
        uint64_t sumUs = 0;
        for (uint16_t i = 0; i < config_.profileSamples; ++i) {
          Pin candidate{};
          for (uint8_t& value : candidate) {
            value = toBcd(static_cast<uint8_t>(random_.next(0, 99)));
          }
          if (!before(observer_, s, Phase::Profile, candidate, 0, 0)) {
            return resultFrom(s, ResultStatus::Stopped);
          }
          const Exchange x = port_.exchange(makeUnlockRequest(candidate, shuffle_),
                                            kTimingWindowUs, config_.replyTimeoutMs);
          ++s.attempts;
          const AttemptKind kind = classifyExchange(x);
          if (kind == AttemptKind::TransportError || kind == AttemptKind::NonPairedReply) {
            return resultFrom(s, ResultStatus::TransportError);
          }
          sumUs += x.maxGapUs;
        }
        s.profileAverageUs = static_cast<uint32_t>(sumUs / config_.profileSamples);
        s.histogramMinUs = s.profileAverageUs / 2;
        s.histogramMaxUs = s.profileAverageUs + s.histogramMinUs;
        if (s.histogramMaxUs <= s.histogramMinUs) {
          return resultFrom(s, ResultStatus::TransportError);
        }
        s.pin.fill(0);
        s.position = 0;
        s.stage = CheckpointStage::Rank;
        resetOrder(s);
        if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
        break;
      }
      case CheckpointStage::Rank: {
        if (s.position >= config_.calculatedBytes) {
          s.stage = CheckpointStage::BruteForce;
          s.bruteIndex = 0;
          if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
          break;
        }
        const Round round = config_.rounds[s.round];
        while (s.nextCandidate < round.range) {
          const uint8_t value = s.candidateOrder[s.nextCandidate];
          uint64_t score = 0;
          for (uint8_t adjacent = 0; adjacent < 100; ++adjacent) {
            for (uint16_t sample = 0; sample < round.samples; ++sample) {
              const Pin candidate = makeTimingCandidate(s.pin, s.position,
                    value, adjacent, sample, round.range, random_);
              if (!before(observer_, s, Phase::Rank, candidate, 0, 0)) {
                return resultFrom(s, ResultStatus::Stopped);
              }
              const Exchange x = port_.exchange(makeUnlockRequest(candidate, shuffle_),
                                                kTimingWindowUs, config_.replyTimeoutMs);
              ++s.attempts;
              const AttemptKind kind = classifyExchange(x);
              if (kind == AttemptKind::TransportError || kind == AttemptKind::NonPairedReply) {
                return resultFrom(s, ResultStatus::TransportError);
              }
              score += std::max(s.histogramMinUs,
                                std::min(x.maxGapUs, s.histogramMaxUs - 1));
            }
          }
          s.weightedGapScores[s.nextCandidate] = score;
          ++s.nextCandidate;
          if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
        }
        rankByWeightedGap(s.candidateOrder, s.weightedGapScores, round.range);
        s.weightedGapScores.fill(0);
        s.nextCandidate = 0;
        if (++s.round == config_.roundCount) {
          s.pin[s.position] = s.candidateOrder[0];
          ++s.position;
          resetOrder(s);
        }
        if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
        break;
      }
      case CheckpointStage::BruteForce: {
        const uint64_t total = bruteTotal(config_.calculatedBytes);
        if (s.bruteIndex == total) {
          s.stage = CheckpointStage::Complete;
          s.terminalStatus = ResultStatus::Exhausted;
          if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
          return resultFrom(s, ResultStatus::Exhausted);
        }
        // The state loaded at this point was saved before this exact index.
        // A power cut after CAN TX but before save can only replay this PIN.
        const Pin candidate = makeBruteCandidate(s.pin, config_.calculatedBytes,
                                                 s.bruteIndex);
        if (!before(observer_, s, Phase::BruteForce, candidate,
                    s.bruteIndex, total)) {
          return resultFrom(s, ResultStatus::Stopped);
        }
        const Exchange x = port_.exchange(makeUnlockRequest(candidate, shuffle_),
                                          kTimingWindowUs, config_.replyTimeoutMs);
        ++s.attempts;
        const AttemptKind kind = classifyExchange(x);
        if (kind == AttemptKind::TransportError || kind == AttemptKind::NonPairedReply) {
          return resultFrom(s, ResultStatus::TransportError);
        }
        if (kind == AttemptKind::Accepted) {
          s.pin = toWireOrder(candidate, shuffle_);
          s.stage = CheckpointStage::Verify;
        } else {
          ++s.bruteIndex;
        }
        if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
        break;
      }
      case CheckpointStage::Verify: {
        if (!before(observer_, s, Phase::Verify, s.pin, s.bruteIndex,
                    bruteTotal(config_.calculatedBytes))) {
          return resultFrom(s, ResultStatus::Stopped);
        }
        const Exchange x = port_.exchange(wireRequest(s.pin),
                                          kTimingWindowUs, config_.verifyTimeoutMs);
        ++s.attempts;
        const AttemptKind kind = classifyExchange(x);
        if (kind == AttemptKind::TransportError || kind == AttemptKind::NonPairedReply) {
          return resultFrom(s, ResultStatus::TransportError);
        }
        s.terminalStatus = kind == AttemptKind::Accepted
            ? ResultStatus::Verified : ResultStatus::VerificationFailed;
        s.stage = CheckpointStage::Complete;
        if (!saveState(store, s)) return resultFrom(s, ResultStatus::CheckpointError);
        return resultFrom(s, s.terminalStatus);
      }
      case CheckpointStage::Complete:
        return resultFrom(s, s.terminalStatus);
    }
  }
}

} // namespace p2
