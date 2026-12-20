// SPDX-License-Identifier: GPL-3.0-only
// End-to-end, hardware-free P2 search simulation. The port scores the bytes
// actually transmitted on CAN, so a logical/wire shuffle error cannot be
// hidden by looking only at the Search observer's candidate.
#include "p2_search.h"

#include <array>
#include <cstdio>
#include <cstring>

namespace {

int failures = 0;
void check(bool condition, const char* scenario, const char* requirement) {
  if (!condition) {
    std::fprintf(stderr, "FAIL %s: %s\n", scenario, requirement);
    ++failures;
  }
}

p2::Config shortProfile() {
  p2::Config config;
  config.profileSamples = 1;
  config.roundCount = 1;
  config.rounds[0] = {100, 1};
  config.thirdByteMinMarginNs = 100;
  return config;
}

p2::ModuleBinding module(uint32_t livePart, uint8_t token,
                         bool manualShuffle) {
  p2::ModuleBinding binding;
  binding.identity.fill(token);
  binding.livePart = livePart;
  binding.sessionId = static_cast<uint32_t>(token) + 1u;
  std::memcpy(binding.profileId.data(), p2::kP2ProfileId,
              sizeof(p2::kP2ProfileId));
  binding.manualShuffle = manualShuffle;
  binding.resumeConfirmed = true;
  return binding;
}

class Journal final : public p2::CheckpointStore {
 public:
  p2::Checkpoint state{};
  bool hasState = false;
  bool sawVerification = false;
  bool sawB0Scores = false;
  uint32_t b0First = 0;
  uint32_t b0Second = 0;
  uint32_t decoyFirst = 0;
  uint32_t decoySecond = 0;
  unsigned writes = 0;
  p2::LoadStatus load(p2::Checkpoint& out) override {
    if (!hasState) return p2::LoadStatus::Empty;
    out = state;
    return p2::LoadStatus::Loaded;
  }
  bool save(const p2::Checkpoint& in) override {
    if (in.stage == p2::CheckpointStage::Rank && in.position == 0 &&
        in.rankPass == 1 && in.nextCandidate == 100) {
      b0First = in.firstPassScores[15];
      decoyFirst = in.firstPassScores[16];
      for (uint8_t i = 0; i < 100; ++i) {
        if (in.candidateOrder[i] == 0x15)
          b0Second = static_cast<uint32_t>(in.weightedGapScores[i]);
        if (in.candidateOrder[i] == 0x16)
          decoySecond = static_cast<uint32_t>(in.weightedGapScores[i]);
      }
      sawB0Scores = true;
    }
    state = in;
    hasState = true;
    sawVerification |= in.stage == p2::CheckpointStage::Verify;
    ++writes;
    return true;
  }
};

class Random final : public p2::RandomSource {
 public:
  uint32_t cursor = 0;
  uint32_t next(uint32_t low, uint32_t high) override {
    return low + (cursor++ * 37u + 11u) % (high - low);
  }
};

class Monitor final : public p2::Observer {
 public:
  p2::Progress current{};
  unsigned bruteCalls = 0;
  unsigned verifyCalls = 0;
  unsigned maxBruteCalls = 8;
  bool sawSecondRankPosition = false;
  bool sawThirdRankPosition = false;
  bool beforeAttempt(const p2::Progress& progress) override {
    current = progress;
    if (progress.phase == p2::Phase::Rank) {
      sawSecondRankPosition |= progress.position == 1;
      sawThirdRankPosition |= progress.position == 2;
    }
    if (progress.phase == p2::Phase::BruteForce &&
        ++bruteCalls > maxBruteCalls)
      return false; // A wrong prefix cannot turn the test into a long sweep.
    if (progress.phase == p2::Phase::Verify) ++verifyCalls;
    return true;
  }
};

class PhysicalModule final : public p2::TimingCanPort {
 public:
  PhysicalModule(Monitor& monitor, const p2::Shuffle& shuffle,
                 const p2::Pin& crackPin, bool weakThird)
      : monitor_(monitor), shuffle_(shuffle), crackPin_(crackPin),
        wirePin_(p2::toWireOrder(crackPin, shuffle)), weakThird_(weakThird) {}

  unsigned rankTrials = 0;
  unsigned bruteTrials = 0;
  unsigned verificationTrials = 0;
  bool injectSinglePositive = false;
  bool failFirstVerification = false;
  bool parentDiversityHazard = false;
  bool sawCorrectWireOrder = false;
  p2::Exchange exchange(const p2::CanFrame& request, uint32_t,
                        uint32_t) override {
    p2::Exchange result;
    result.status = p2::ExchangeStatus::Ok;
    result.maxGapUs = 100;
    result.gapNs = 100000;
    result.reply.id = p2::kUnlockReplyId;
    result.reply.extended = true;
    result.reply.data[0] = p2::kCemHighSpeedId;
    result.reply.data[1] = 0xb9;
    result.reply.data[2] = 0x02;
    if (request.id != p2::kUnlockRequestId || !request.extended ||
        request.data[0] != p2::kCemHighSpeedId || request.data[1] != 0xbe) {
      result.status = p2::ExchangeStatus::CanUnavailable;
      return result;
    }
    switch (monitor_.current.phase) {
      case p2::Phase::Profile:
        break;
      case p2::Phase::Rank: {
        ++rankTrials;
        const uint8_t position = monitor_.current.position;
        const uint8_t transmitted = request.data[2 + shuffle_[position]];
        bool prefixMatches = true;
        for (uint8_t i = 0; i < position; ++i)
          prefixMatches &= request.data[2 + shuffle_[i]] == crackPin_[i];
        if (position == 0) {
          // The true byte is #2 in pass one, then #1 in pass two. Combined
          // scoring must promote it above the decoy without exact-#1 gating.
          if (transmitted == crackPin_[0])
            result.gapNs += rankTrials <= 10000 ? 900u : 1000u;
          if (transmitted == 0x16)
            result.gapNs += parentDiversityHazard ? 1100u :
                (rankTrials <= 10000 ? 1100u : 600u);
        } else if (position == 1 && prefixMatches &&
                   transmitted == crackPin_[1]) {
          result.gapNs += parentDiversityHazard ? 100u : 1000u;
        } else if (position == 2 && transmitted == crackPin_[2]) {
          // Strong scenarios certify one B2 child. Weak scenarios still have
          // useful ordering evidence below the confidence threshold: the
          // modern plan must try its measured Top-K before depth-two fallback.
          result.gapNs += weakThird_ ? 50u : 1000u;
        }
        break;
      }
      case p2::Phase::BruteForce: {
        ++bruteTrials;
        bool equal = true;
        for (uint8_t i = 0; i < p2::kPinLength; ++i)
          equal &= request.data[2 + i] == wirePin_[i];
        sawCorrectWireOrder |= equal;
        if (equal || (injectSinglePositive && bruteTrials == 1))
          result.reply.data[2] = 0;
        break;
      }
      case p2::Phase::Verify: {
        ++verificationTrials;
        if (failFirstVerification && verificationTrials == 1) {
          result.status = p2::ExchangeStatus::CanUnavailable;
          return result;
        }
        bool equal = true;
        for (uint8_t i = 0; i < p2::kPinLength; ++i)
          equal &= request.data[2 + i] == wirePin_[i];
        if (equal) result.reply.data[2] = 0;
        result.timingCaptured = false;
        result.gapNs = 0;
        result.maxGapUs = 0;
        break;
      }
    }
    return result;
  }

 private:
  Monitor& monitor_;
  p2::Shuffle shuffle_;
  p2::Pin crackPin_;
  p2::Pin wirePin_;
  bool weakThird_;
};

void runModule(const char* name, uint32_t part, uint8_t token,
               const p2::Shuffle& shuffle, bool weakThird,
               bool spuriousPositive, bool faultOnVerify) {
  const p2::Pin target{{0x15, 0x23, weakThird ? uint8_t{0x01} : uint8_t{0x42},
                        weakThird ? uint8_t{0x00} : uint8_t{0x01},
                        0x00, weakThird ? uint8_t{0x01} : uint8_t{0x00}}};
  const auto selected = module(part, token, shuffle != p2::kP2HShuffle);
  Journal journal;
  Random random;
  Monitor monitor;
  PhysicalModule physical(monitor, shuffle, target, weakThird);
  physical.injectSinglePositive = spuriousPositive;
  physical.failFirstVerification = faultOnVerify;
  p2::Search search(physical, random, monitor, shortProfile(), shuffle,
                    selected);
  p2::Result result = search.run(journal);
  if (faultOnVerify) {
    check(result.status == p2::ResultStatus::TransportError &&
              journal.state.stage == p2::CheckpointStage::Verify,
          name, "verification CAN fault preserves the exact pending state");
    Monitor retryMonitor;
    PhysicalModule retry(retryMonitor, shuffle, target, weakThird);
    p2::Search resumed(retry, random, retryMonitor, shortProfile(), shuffle,
                       selected);
    result = resumed.run(journal);
    check(retry.verificationTrials == 2 && retry.bruteTrials == 0, name,
          "same-module retry directly verifies without replaying ranking");
  }
  check(result.status == p2::ResultStatus::Verified, name,
        "two-pass rank and on-chip suffix sweep recover a verified PIN");
  check(result.pinInWireOrder == p2::toWireOrder(target, shuffle), name,
        "verified PIN and transmitted bytes honor the selected shuffle");
  check(journal.state.livePart == part &&
            journal.state.moduleIdentity == selected.identity &&
            journal.state.sessionId == selected.sessionId &&
            journal.state.profileId == selected.profileId &&
            journal.state.shuffle == shuffle,
        name, "journal binds electronic part, module, session, and profile");
  check(journal.state.rankDepth == 3 &&
            journal.state.rankThirdWeak == weakThird,
        name, "strong B2 certifies depth three while weak B2 keeps Top-K first");
  check(journal.state.rankBeamCount > 1 &&
            monitor.sawSecondRankPosition && monitor.sawThirdRankPosition,
        name, "two-pass Top-K alternatives reach each rank position");
  check(journal.sawB0Scores && journal.b0First < journal.decoyFirst &&
            journal.b0Second > journal.decoySecond &&
            journal.b0First + journal.b0Second >
                journal.decoyFirst + journal.decoySecond &&
            journal.state.rankBeam[0][0] == target[0] &&
            journal.state.rankBeam[0][1] == target[1],
        name, "combined two-pass score restores a pass-one #2 leader");
  check(journal.sawVerification && journal.writes > 10, name,
        "accepted candidate and rank state were checkpointed");
  if (!faultOnVerify) {
    check(physical.sawCorrectWireOrder, name,
          "physical module received the exact expected wire-order PIN");
    check(physical.verificationTrials == (spuriousPositive ? 3u : 2u), name,
          "unconfirmed positive is rejected and real PIN needs two positives");
  }
  std::printf("%s: part=%u rank=%u brute=%u depth=%u verified=%u\n", name,
              part, physical.rankTrials, physical.bruteTrials,
              journal.state.rankDepth,
              faultOnVerify ? 2u : physical.verificationTrials);

  // A completed journal must not be silently loaded by another physical
  // module, even when its electronic part happens to be the same.
  auto other = selected;
  other.identity[0] ^= 1u;
  Monitor wrongMonitor;
  PhysicalModule wrong(wrongMonitor, shuffle, target, weakThird);
  p2::Search crossed(wrong, random, wrongMonitor, shortProfile(), shuffle,
                     other);
  check(crossed.run(journal).status == p2::ResultStatus::CheckpointError &&
            wrong.rankTrials == 0,
        name, "module identity mismatch rejects cross-module resume");
}

void testParentDiversity() {
  const char* name = "B0-parent-diversity";
  const p2::Pin target{{0x15, 0x23, 0x01, 0x00, 0x00, 0x00}};
  const auto selected = module(42u, 44u, false);
  Journal journal;
  Random random;
  Monitor monitor;
  monitor.maxBruteCalls = 0;
  PhysicalModule physical(monitor, p2::kP2HShuffle, target, true);
  physical.parentDiversityHazard = true;
  p2::Search search(physical, random, monitor, shortProfile(),
                    p2::kP2HShuffle, selected);
  const auto result = search.run(journal);
  bool trueParentRetained = false;
  for (uint8_t i = 0; i < journal.state.rankBeamCount; ++i)
    trueParentRetained |= journal.state.rankBeam[i][0] == target[0] &&
                          journal.state.rankBeam[i][1] == target[1];
  check(result.status == p2::ResultStatus::Stopped &&
            journal.state.stage == p2::CheckpointStage::BruteForce &&
            journal.state.rankDepth == 3 && journal.state.rankThirdWeak &&
            journal.sawB0Scores &&
            journal.b0First < journal.decoyFirst &&
            journal.b0Second < journal.decoySecond &&
            journal.state.rankBeamCount == 3 && trueParentRetained,
        name, "weak-B2 Top-K retains a B0 runner-up with a real B1 signal");
}

} // namespace

int main() {
  runModule("default-order", 1u, 11u, p2::kP2HShuffle,
            false, false, false);
  runModule("manual-order", 12345678u, 22u,
            p2::Shuffle{{5, 2, 1, 4, 0, 3}},
            false, true, false);
  runModule("verify-retry", 4294967295u, 33u,
            p2::Shuffle{{0, 1, 2, 3, 4, 5}},
            false, false, true);
  testParentDiversity();
  return failures ? 1 : 0;
}
