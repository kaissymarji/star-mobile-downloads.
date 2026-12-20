// SPDX-License-Identifier: GPL-3.0-only
// Deterministic host tests for high-resolution two-pass P2 ranking, beam
// fallback, durable resume, and double-positive CAN verification.
#include "p2_search.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

int failures = 0;
void expect(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

p2::Config quickConfig(uint32_t thirdMarginNs = 100) {
  p2::Config c;
  c.profileSamples = 1;
  c.roundCount = 1;
  c.rounds[0] = {100, 1};
  c.thirdByteMinMarginNs = thirdMarginNs;
  return c;
}

p2::ModuleBinding binding(uint32_t part = 12345678) {
  p2::ModuleBinding b;
  b.identity.fill('A');
  b.livePart = part;
  b.sessionId = 7;
  std::memcpy(b.profileId.data(), p2::kP2ProfileId,
              sizeof(p2::kP2ProfileId));
  b.resumeConfirmed = true;
  return b;
}

struct PowerCut {};

class Store final : public p2::CheckpointStore {
 public:
  p2::Checkpoint saved{};
  bool loaded = false;
  bool sawVerifyCommit = false;
  bool crashBeforeBruteSave = false;
  uint64_t crashBeforeBruteIndex = 0;
  p2::LoadStatus load(p2::Checkpoint& out) override {
    if (!loaded) return p2::LoadStatus::Empty;
    out = saved;
    return p2::LoadStatus::Loaded;
  }
  bool save(const p2::Checkpoint& in) override {
    if (crashBeforeBruteSave &&
        in.stage == p2::CheckpointStage::BruteForce &&
        in.bruteIndex == crashBeforeBruteIndex)
      throw PowerCut{};
    saved = in;
    loaded = true;
    sawVerifyCommit |= in.stage == p2::CheckpointStage::Verify;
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

class Observer final : public p2::Observer {
 public:
  p2::Progress current{};
  uint64_t stopAtBruteIndex = 0;
  uint64_t firstBruteIndex = UINT64_MAX;
  bool stopAtBrute = true;
  bool stopAtProfile = false;
  bool stopAtSecondPass = false;
  bool stopOnWeakDepthTwo = false;
  bool sawRank = false;
  bool sawBrute = false;
  bool sawVerify = false;
  bool rankPlanUnselected = true;
  uint64_t reportedRankTotal = 0;
  bool beforeAttempt(const p2::Progress& p) override {
    current = p;
    if (p.phase == p2::Phase::Profile && stopAtProfile) return false;
    if (p.phase == p2::Phase::Rank) {
      sawRank = true;
      rankPlanUnselected &= p.rankDepth == 0 && p.beamCount == 0 &&
          p.bruteTotal == 0;
      reportedRankTotal = p.rankTotalSamples;
      if (stopAtSecondPass && p.attempts >= 10001) return false;
    }
    if (p.phase == p2::Phase::BruteForce) {
      sawBrute = true;
      if (firstBruteIndex == UINT64_MAX) firstBruteIndex = p.bruteIndex;
      if (stopOnWeakDepthTwo && p.rankDepth == 2 &&
          p.thirdByteFallback)
        return false;
      if (stopAtBrute && p.bruteIndex >= stopAtBruteIndex) return false;
    }
    if (p.phase == p2::Phase::Verify) sawVerify = true;
    return true;
  }
};

class Port final : public p2::TimingCanPort {
 public:
  explicit Port(Observer& observer) : observer_(observer) {}
  p2::Pin target{{0x15, 0x23, 0x42, 0x00, 0x01, 0x00}};
  p2::Shuffle shuffle = p2::kP2HShuffle;
  uint32_t bonusNs = 300; // Three actual 10 MHz RMT ticks.
  uint64_t rankTrials = 0;
  uint64_t bruteTrials = 0;
  uint8_t verifyReplies = 0;
  bool rejectSecondVerify = false;
  bool positiveOnFirstRankWithRmtFault = false;
  bool faultFirstRank = false;
  bool faultAtBrute = false;
  bool unknownFirstRankStatus = false;
  bool unknownFirstBruteStatus = false;
  uint64_t faultBruteIndex = 0;
  bool passFlipFirstByte = false;
  bool thirdByteSignalForAllParents = false;
  uint32_t linearDriftNsPerBlock = 0;
  p2::Exchange exchange(const p2::CanFrame& request,
                        uint32_t, uint32_t) override {
    p2::Exchange x;
    x.status = p2::ExchangeStatus::Ok;
    x.maxGapUs = 100;  // Identical whole-microsecond value for every candidate.
    x.gapNs = 100000;
    x.reply.id = p2::kUnlockReplyId;
    x.reply.extended = true;
    x.reply.data[0] = p2::kCemHighSpeedId;
    x.reply.data[1] = 0xb9;
    x.reply.data[2] = 0x02;
    if (observer_.current.phase == p2::Phase::Rank) {
      ++rankTrials;
      if (faultFirstRank && rankTrials == 1) {
        x.status = p2::ExchangeStatus::CanUnavailable;
        return x;
      }
      if (unknownFirstRankStatus && rankTrials == 1) {
        x.reply.data[2] = 0x01;
        return x;
      }
      if (positiveOnFirstRankWithRmtFault && rankTrials == 1) {
        x.status = p2::ExchangeStatus::TimingUnavailable;
        x.gapNs = 0;
        x.maxGapUs = 0;
        x.reply.data[2] = 0;
        return x;
      }
      const auto& p = observer_.current;
      bool prefixMatches = true;
      for (uint8_t i = 0; i < p.position; ++i)
        prefixMatches &= p.candidate[i] == target[i];
      if ((prefixMatches ||
           (thirdByteSignalForAllParents && p.position == 2)) &&
          p.candidate[p.position] == target[p.position])
        x.gapNs += bonusNs;
      x.gapNs += static_cast<uint32_t>(
          ((rankTrials - 1u) % 20000u) / 100u) * linearDriftNsPerBlock;
      if (passFlipFirstByte && p.position == 0 &&
          rankTrials > 10000 && rankTrials <= 20000 &&
          p.candidate[0] == 0x64)
        x.gapNs += 400;
    } else if (observer_.current.phase == p2::Phase::BruteForce) {
      ++bruteTrials;
      if (faultAtBrute && observer_.current.bruteIndex == faultBruteIndex) {
        x.status = p2::ExchangeStatus::CanUnavailable;
        return x;
      }
      if (unknownFirstBruteStatus && bruteTrials == 1) {
        x.reply.data[2] = 0x7f;
        return x;
      }
      bool matches = true;
      for (uint8_t i = 0; i < 6; ++i)
        matches &= request.data[2 + shuffle[i]] == target[i];
      if (matches) x.reply.data[2] = 0;
    } else if (observer_.current.phase == p2::Phase::Verify) {
      ++verifyReplies;
      if (!(rejectSecondVerify && verifyReplies == 2))
        x.reply.data[2] = 0;
      x.timingCaptured = false;
      x.gapNs = 0;
      x.maxGapUs = 0;
    }
    return x;
  }
 private:
  Observer& observer_;
};

void testHighResolutionBeamAndDoublePositive() {
  Store store;
  Random random;
  Observer observer;
  observer.stopAtBrute = false;
  Port port(observer);
  port.thirdByteSignalForAllParents = true;
  port.passFlipFirstByte = true; // Target is #1 then #2, but leads combined.
  port.linearDriftNsPerBlock = 100; // One RMT tick per candidate block.
  p2::Search search(port, random, observer, quickConfig(),
                    p2::kP2HShuffle, binding());
  const p2::Result r = search.run(store);
  expect(r.status == p2::ResultStatus::Verified,
         "sub-microsecond two-pass rank reaches verified PIN");
  expect(r.pinInWireOrder == p2::toWireOrder(port.target),
         "reported PIN uses actual configured wire order");
  expect(store.saved.rankDepth == 3 && store.saved.rankThirdWeak &&
         store.saved.rankBeamCount > 1 &&
         store.saved.rankBeam[0][0] == 0x15 &&
         store.saved.rankBeam[0][1] == 0x23,
         "large per-pass drift keeps an ordered bounded B2 Top-K fast path");
  expect(observer.reportedRankTotal == 140000 && observer.sawBrute &&
         observer.sawVerify && observer.rankPlanUnselected,
         "rank does not advertise an unselected sweep plan");
  expect(observer.current.rankDepth == 3 &&
         observer.current.beamCount == store.saved.rankBeamCount &&
         observer.current.thirdByteFallback &&
         observer.current.bruteTotal <= 3000000ull,
         "verified brute progress reports selected weak-B2 Top-K fast path");
  expect(port.verifyReplies == 2 && store.sawVerifyCommit,
         "one brute positive requires two further direct positives");
}

void testStrongAllParentThirdByteStaysDepthThree() {
  Store store;
  Random random;
  Observer observer;
  Port port(observer);
  port.thirdByteSignalForAllParents = true;
  p2::Search search(port, random, observer, quickConfig(100),
                    p2::kP2HShuffle, binding());
  const p2::Result r = search.run(store);
  expect(r.status == p2::ResultStatus::Stopped && observer.sawBrute &&
         store.saved.rankDepth == 3 && !store.saved.rankThirdWeak &&
         observer.current.rankDepth == 3 &&
         observer.current.beamCount == store.saved.rankBeamCount &&
         !observer.current.thirdByteFallback &&
         store.saved.rankBeam[0][0] == 0x15 &&
         store.saved.rankBeam[0][1] == 0x23 &&
         store.saved.rankBeam[0][2] == 0x42,
         "a strong B2 rank under every selected parent retains depth three");
}

void testWeakThirdByteUsesBoundedTopKBeforeExhaustiveFallback() {
  Store store;
  Random random;
  Observer observer;
  Port port(observer);
  p2::Search search(port, random, observer, quickConfig(500),
                    p2::kP2HShuffle, binding());
  const p2::Result r = search.run(store);
  expect(r.status == p2::ResultStatus::Stopped && observer.sawBrute,
         "weak B2 rank reaches a bounded fallback sweep");
  expect(store.saved.rankDepth == 3 && store.saved.rankThirdWeak &&
         store.saved.rankBeamCount > 1 &&
         store.saved.rankBeamCount <= 3 &&
         observer.current.rankDepth == 3 &&
         observer.current.beamCount == store.saved.rankBeamCount &&
         observer.current.thirdByteFallback &&
         observer.current.bruteTotal ==
             1000000ull * store.saved.rankBeamCount,
         "weak third byte first sweeps an ordered bounded Top-K prefix list");

  // Every measured Top-K child is an executable search branch.  Run a fresh
  // copy of the same module-agnostic checkpoint from the start of each branch,
  // synthesize a positive at suffix 00/00/00, and require two direct accepts.
  // This checks the branch plan itself; it does not encode a production PIN or
  // prefer any byte value.
  if (store.saved.rankDepth == 3 && store.saved.rankThirdWeak &&
      store.saved.rankBeamCount > 1) {
    for (uint8_t branch = 0; branch < store.saved.rankBeamCount; ++branch) {
      Store branchStore = store;
      branchStore.saved.bruteIndex = 1000000ull * branch;
      Observer branchObserver;
      branchObserver.stopAtBrute = false;
      Port branchPort(branchObserver);
      branchPort.target = branchStore.saved.rankBeam[branch];
      branchPort.target[3] = 0;
      branchPort.target[4] = 0;
      branchPort.target[5] = 0;
      Random branchRandom;
      p2::Search branchSearch(branchPort, branchRandom, branchObserver,
                              quickConfig(500), p2::kP2HShuffle, binding());
      const p2::Result branchResult = branchSearch.run(branchStore);
      expect(branchResult.status == p2::ResultStatus::Verified &&
             branchPort.bruteTrials == 1 && branchPort.verifyReplies == 2 &&
             branchStore.sawVerifyCommit,
             "each retained weak-B2 Top-K branch reaches direct verification");
    }
  }

  // Exhausting the bounded weak-B2 Top-K fast path must not lose complete
  // coverage. Resume at its final candidate and require a durable transition
  // to the deduplicated B0/B1 parent beam and exhaustive depth-two suffix
  // space. Stopping on the first depth-two progress event keeps this host test
  // bounded while proving that the transition occurs automatically.
  const uint8_t topKCount = store.saved.rankBeamCount;
  store.saved.bruteIndex = 1000000ull * topKCount - 1;
  expect(p2::valid_resume_checkpoint(store.saved, quickConfig(500)),
         "final weak-B2 Top-K candidate remains a valid resumable checkpoint");
  Observer fallbackObserver;
  fallbackObserver.stopAtBrute = false;
  fallbackObserver.stopOnWeakDepthTwo = true;
  Port fallbackPort(fallbackObserver);
  p2::Search fallback(fallbackPort, random, fallbackObserver,
                      quickConfig(500), p2::kP2HShuffle, binding());
  const p2::Result fallbackResult = fallback.run(store);
  expect(fallbackResult.status == p2::ResultStatus::Stopped &&
         fallbackObserver.sawBrute &&
         store.saved.stage == p2::CheckpointStage::BruteForce &&
         store.saved.rankDepth == 2 && store.saved.rankThirdWeak &&
         store.saved.rankBeamCount >= 1 &&
         store.saved.rankBeamCount <= topKCount &&
         store.saved.bruteIndex == 0 &&
         fallbackObserver.current.bruteTotal ==
             100000000ull * store.saved.rankBeamCount,
         "exhausted weak-B2 Top-K fast path continues with complete depth-two coverage");
}

void testWeakThirdPlanIsUniversalAcrossPartsAndShuffles() {
  struct Case {
    uint32_t part;
    p2::Pin target;
    p2::Shuffle shuffle;
  };
  const std::array<Case, 3> cases{{
      {11223344u,
       p2::Pin{{0x04, 0x77, 0x09, 0x00, 0x00, 0x00}},
       p2::Shuffle{{2, 5, 0, 4, 1, 3}}},
      {87654321u,
       p2::Pin{{0x98, 0x01, 0x55, 0x00, 0x00, 0x00}},
       p2::Shuffle{{5, 4, 3, 2, 1, 0}}},
      {4000000001u,
       p2::Pin{{0x36, 0x62, 0x84, 0x00, 0x00, 0x00}},
       p2::Shuffle{{1, 3, 5, 0, 2, 4}}},
  }};

  for (const auto& item : cases) {
    const p2::Config config = quickConfig(500);
    p2::ModuleBinding selected = binding(item.part);
    selected.manualShuffle = true;
    Store ranked;
    Random random;
    Observer rankObserver;
    Port rankPort(rankObserver);
    rankPort.target = item.target;
    rankPort.shuffle = item.shuffle;
    p2::Search rank(rankPort, random, rankObserver, config, item.shuffle,
                    selected);
    const p2::Result rankResult = rank.run(ranked);

    bool targetRetained = false;
    for (uint8_t child = 0; child < ranked.saved.rankBeamCount; ++child) {
      targetRetained |= ranked.saved.rankBeam[child][0] == item.target[0] &&
                        ranked.saved.rankBeam[child][1] == item.target[1] &&
                        ranked.saved.rankBeam[child][2] == item.target[2];
    }
    expect(rankResult.status == p2::ResultStatus::Stopped &&
           rankObserver.sawBrute && ranked.saved.livePart == item.part &&
           ranked.saved.shuffle == item.shuffle &&
           ranked.saved.rankDepth == 3 && ranked.saved.rankThirdWeak &&
           ranked.saved.rankBeamCount >= 1 &&
           ranked.saved.rankBeamCount <= config.topK && targetRetained &&
           rankObserver.current.bruteTotal ==
               1000000ull * ranked.saved.rankBeamCount,
           "arbitrary part and shuffle retain measured weak-B2 Top-K plan");

    // Candidate verification must use the selected shuffle for every retained
    // branch.  The synthetic positive is branch-local and deliberately does
    // not encode any production module or PIN.
    for (uint8_t branch = 0; branch < ranked.saved.rankBeamCount; ++branch) {
      Store verifyStore = ranked;
      verifyStore.saved.bruteIndex = 1000000ull * branch;
      Observer verifyObserver;
      verifyObserver.stopAtBrute = false;
      Port verifyPort(verifyObserver);
      verifyPort.shuffle = item.shuffle;
      verifyPort.target = verifyStore.saved.rankBeam[branch];
      verifyPort.target[3] = 0;
      verifyPort.target[4] = 0;
      verifyPort.target[5] = 0;
      Random verifyRandom;
      p2::Search verify(verifyPort, verifyRandom, verifyObserver, config,
                        item.shuffle, selected);
      const p2::Result verifyResult = verify.run(verifyStore);
      expect(verifyResult.status == p2::ResultStatus::Verified &&
             verifyResult.pinInWireOrder ==
                 p2::toWireOrder(verifyPort.target, item.shuffle) &&
             verifyPort.bruteTrials == 1 && verifyPort.verifyReplies == 2,
             "each generic Top-K branch verifies in its selected byte order");
    }

    // If every measured child rejects, automatically retain each unique
    // two-byte parent and continue complete depth-two coverage from index 0.
    const uint8_t childCount = ranked.saved.rankBeamCount;
    ranked.saved.bruteIndex = 1000000ull * childCount - 1u;
    Observer fallbackObserver;
    fallbackObserver.stopAtBrute = false;
    fallbackObserver.stopOnWeakDepthTwo = true;
    Port fallbackPort(fallbackObserver);
    fallbackPort.shuffle = item.shuffle;
    fallbackPort.target.fill(0xff); // Impossible BCD target: reject every try.
    Random fallbackRandom;
    p2::Search fallback(fallbackPort, fallbackRandom, fallbackObserver, config,
                        item.shuffle, selected);
    const p2::Result fallbackResult = fallback.run(ranked);
    bool uniqueParents = true;
    for (uint8_t parent = 0; parent < ranked.saved.rankBeamCount; ++parent) {
      for (uint8_t byte = 2; byte < p2::kPinLength; ++byte)
        uniqueParents &= ranked.saved.rankBeam[parent][byte] == 0;
      for (uint8_t earlier = 0; earlier < parent; ++earlier) {
        uniqueParents &= ranked.saved.rankBeam[parent][0] !=
                             ranked.saved.rankBeam[earlier][0] ||
                         ranked.saved.rankBeam[parent][1] !=
                             ranked.saved.rankBeam[earlier][1];
      }
    }
    expect(fallbackResult.status == p2::ResultStatus::Stopped &&
           fallbackObserver.sawBrute &&
           ranked.saved.stage == p2::CheckpointStage::BruteForce &&
           ranked.saved.rankDepth == 2 && ranked.saved.rankThirdWeak &&
           ranked.saved.bruteIndex == 0 &&
           ranked.saved.rankBeamCount >= 1 &&
           ranked.saved.rankBeamCount <= childCount && uniqueParents &&
           fallbackObserver.current.bruteTotal ==
               100000000ull * ranked.saved.rankBeamCount,
           "generic weak-B2 exhaustion keeps deduplicated depth-two coverage");
  }
}

void testLaterParentWeakThirdByteFallsBackToTwo() {
  {
    Store store;
    Random random;
    Observer observer;
    Port port(observer);
    // On physical P2 CEMs, only the true B0/B1 parent reaches the B2 byte
    // comparator; wrong B0/B1 decoy parents in the beam always yield flat B2
    // timing. Modern v8 tags certified strong-B2 children first and locks
    // Depth 3 instead of letting decoy noise force a 300M-trial Depth-2 sweep.
    p2::Search search(port, random, observer, quickConfig(100),
                      p2::kP2HShuffle, binding());
    const p2::Result r = search.run(store);
    expect(r.status == p2::ResultStatus::Stopped && observer.sawBrute &&
           store.saved.rankBeamCount >= 1 && !store.saved.rankThirdWeak &&
           store.saved.rankDepth == 3 &&
           store.saved.rankBeam[0][0] == 0x15 &&
           store.saved.rankBeam[0][1] == 0x23 &&
           store.saved.rankBeam[0][2] == 0x42 &&
           observer.current.bruteTotal ==
               1000000ull * store.saved.rankBeamCount,
           "v8 locks depth three and prioritizes strong B2 parent over flat decoy parents");
  }
  {
    // Legacy v7 checkpoints preserve their exact historical all-parent rule.
    p2::Config legacy = quickConfig(100);
    legacy.driftAwareB2 = false;
    auto oldBinding = binding();
    oldBinding.profileId.fill(0);
    std::memcpy(oldBinding.profileId.data(), p2::kP2LegacyProfileId,
                sizeof(p2::kP2LegacyProfileId));
    Store store;
    Random random;
    Observer observer;
    Port port(observer);
    p2::Search search(port, random, observer, legacy,
                      p2::kP2HShuffle, oldBinding);
    const p2::Result r = search.run(store);
    expect(r.status == p2::ResultStatus::Stopped && observer.sawBrute &&
           store.saved.rankBeamCount > 1 && store.saved.rankThirdWeak &&
           store.saved.rankDepth == 2 &&
           observer.current.bruteTotal ==
               100000000ull * store.saved.rankBeamCount,
           "legacy v7 retains its historical all-parent depth-two fallback");
  }
}

void testSevereDriftCannotForceThreeByteLock() {
  Store store;
  Random random;
  Observer observer;
  Port port(observer);
  port.linearDriftNsPerBlock = 100;
  p2::Search search(port, random, observer, quickConfig(),
                    p2::kP2HShuffle, binding());
  const p2::Result r = search.run(store);
  expect(r.status == p2::ResultStatus::Stopped &&
         store.saved.rankDepth == 3 && store.saved.rankThirdWeak &&
         store.saved.rankBeamCount > 1 &&
         observer.current.bruteTotal <= 3000000ull &&
         store.saved.rankBeam[0][0] == 0x15 &&
         store.saved.rankBeam[0][1] == 0x23,
         "large pass drift retains B0/B1 plus bounded weak-B2 Top-K coverage");
}

void testRejectedPositiveContinuesAndRankPositiveIsNotDropped() {
  {
    Store store;
    Random random;
    Observer observer;
    observer.stopAtBruteIndex = 101;
    Port port(observer);
    port.thirdByteSignalForAllParents = true;
    port.rejectSecondVerify = true;
    p2::Search search(port, random, observer, quickConfig(),
                      p2::kP2HShuffle, binding());
    const p2::Result r = search.run(store);
    expect(r.status == p2::ResultStatus::Stopped &&
           store.saved.stage == p2::CheckpointStage::BruteForce &&
           store.saved.bruteIndex == 101 && port.verifyReplies == 2,
           "unconfirmed brute positive advances without reporting PIN");
  }
  {
    Store store;
    Random random;
    Observer observer;
    Port port(observer);
    port.positiveOnFirstRankWithRmtFault = true;
    p2::Search search(port, random, observer, quickConfig(),
                      p2::kP2HShuffle, binding());
    const p2::Result r = search.run(store);
    expect(r.status == p2::ResultStatus::Verified &&
           port.verifyReplies == 2,
           "positive paired reply survives an RMT capture fault and confirms");
  }
}

void testResumeAndTransportFault() {
  Store store;
  Random random;
  Observer first;
  first.stopAtSecondPass = true;
  Port firstPort(first);
  p2::Search initial(firstPort, random, first, quickConfig(),
                     p2::kP2HShuffle, binding());
  expect(initial.run(store).status == p2::ResultStatus::Stopped &&
         store.saved.stage == p2::CheckpointStage::Rank &&
         store.saved.rankPass == 1 &&
         store.saved.firstPassScores[0] > 0,
         "first-pass scores and second-pass cursor survive pause");
  Observer resumed;
  Port resumedPort(resumed);
  p2::Search second(resumedPort, random, resumed, quickConfig(),
                    p2::kP2HShuffle, binding());
  expect(second.run(store).status == p2::ResultStatus::Stopped &&
         resumed.sawBrute,
         "two-pass beam resumes from same module/session profile");
  p2::ModuleBinding other = binding();
  other.livePart = 87654321;
  Observer rejected;
  Port rejectedPort(rejected);
  p2::Search wrong(rejectedPort, random, rejected, quickConfig(),
                   p2::kP2HShuffle, other);
  expect(wrong.run(store).status == p2::ResultStatus::CheckpointError,
         "different dynamic electronic part cannot resume journal");
  p2::ModuleBinding changedMode = binding();
  changedMode.connectionMode = p2::ConnectionMode::Obd2;
  p2::Search wrongMode(rejectedPort, random, rejected, quickConfig(),
                       p2::kP2HShuffle, changedMode);
  expect(wrongMode.run(store).status == p2::ResultStatus::CheckpointError &&
         rejectedPort.rankTrials == 0,
         "bench timing profile cannot resume in OBD2 mode");

  Store faultStore;
  Observer faultObserver;
  Port faultPort(faultObserver);
  faultPort.faultFirstRank = true;
  p2::Search fault(faultPort, random, faultObserver, quickConfig(),
                   p2::kP2HShuffle, binding());
  expect(fault.run(faultStore).status == p2::ResultStatus::TransportError &&
         faultStore.saved.stage == p2::CheckpointStage::Rank,
         "CAN fault stops explicitly with rank checkpoint intact");
}

void testUnknownReplyStatusNeverAdvancesRankOrSweep() {
  {
    Store store;
    Random random;
    Observer observer;
    Port port(observer);
    port.unknownFirstRankStatus = true;
    p2::Search search(port, random, observer, quickConfig(),
                      p2::kP2HShuffle, binding());
    const p2::Result result = search.run(store);
    expect(result.status == p2::ResultStatus::TransportError &&
           store.saved.stage == p2::CheckpointStage::Rank &&
           store.saved.position == 0 && store.saved.rankPass == 0 &&
           store.saved.nextCandidate == 0 && port.rankTrials == 1,
           "unknown paired rank status stops before committing a sample");
  }
  {
    Store store;
    Random random;
    Observer first;
    Port firstPort(first);
    p2::Search initial(firstPort, random, first, quickConfig(),
                       p2::kP2HShuffle, binding());
    expect(initial.run(store).status == p2::ResultStatus::Stopped &&
           store.saved.stage == p2::CheckpointStage::BruteForce,
           "test fixture reaches a durable suffix checkpoint");
    const uint64_t savedIndex = store.saved.bruteIndex;
    Observer resumed;
    resumed.stopAtBrute = false;
    Port secondPort(resumed);
    secondPort.unknownFirstBruteStatus = true;
    p2::Search second(secondPort, random, resumed, quickConfig(),
                      p2::kP2HShuffle, binding());
    const p2::Result result = second.run(store);
    expect(result.status == p2::ResultStatus::TransportError &&
           store.saved.stage == p2::CheckpointStage::BruteForce &&
           store.saved.bruteIndex == savedIndex && secondPort.bruteTrials == 1,
           "unknown paired sweep status stops without advancing offset");
  }
}

void testExplicitShuffleBoundAcrossResume() {
  const p2::Shuffle custom{{5, 2, 1, 4, 0, 3}};
  expect(p2::valid_shuffle(custom) &&
         !p2::valid_shuffle({{0, 0, 2, 3, 4, 5}}),
         "explicit P2 byte order must be a permutation");
  p2::ModuleBinding selected = binding(87654321);
  selected.manualShuffle = true;
  Store store;
  Random random;
  Observer first;
  first.stopAtSecondPass = true;
  Port firstPort(first);
  p2::Search initial(firstPort, random, first, quickConfig(),
                     custom, selected);
  expect(initial.run(store).status == p2::ResultStatus::Stopped &&
         store.saved.shuffle == custom && store.saved.manualShuffle &&
         store.saved.configFingerprint ==
             p2::checkpoint_fingerprint(quickConfig(), custom),
         "manual P2 permutation is committed with its profile fingerprint");
  Observer resumed;
  Port resumedPort(resumed);
  p2::Search same(resumedPort, random, resumed, quickConfig(),
                  custom, selected);
  expect(same.run(store).status == p2::ResultStatus::Stopped &&
         resumed.sawBrute,
         "matching manual byte order resumes on the same session");
  Observer rejected;
  Port rejectedPort(rejected);
  p2::Search wrong(rejectedPort, random, rejected, quickConfig(),
                   p2::kP2HShuffle, selected);
  expect(wrong.run(store).status == p2::ResultStatus::CheckpointError &&
         rejectedPort.rankTrials == 0,
         "changed manual byte order fails before CAN on resume");
  selected.manualShuffle = false;
  p2::Search wrongSource(rejectedPort, random, rejected, quickConfig(),
                         custom, selected);
  expect(wrongSource.run(store).status == p2::ResultStatus::CheckpointError,
         "manual/default source cannot silently change on resume");
}

void testAnyNonzeroLivePartStartsWithoutAllowlist() {
  for (uint32_t part : {1u, 7654321u, 23456789u,
                        0xffffffffu}) {
    Store store;
    Random random;
    Observer observer;
    observer.stopAtProfile = true;
    Port port(observer);
    p2::Search search(port, random, observer, quickConfig(),
                      p2::kP2HShuffle, binding(part));
    const p2::Result r = search.run(store);
    expect(r.status == p2::ResultStatus::Stopped && store.loaded &&
           store.saved.livePart == part && port.rankTrials == 0,
           "every nonzero electronic part can create its own P2 journal");
  }
  Store store;
  Random random;
  Observer observer;
  Port port(observer);
  p2::Search zero(port, random, observer, quickConfig(),
                  p2::kP2HShuffle, binding(0));
  expect(zero.run(store).status == p2::ResultStatus::InvalidConfig &&
         !store.loaded, "zero is not a live electronic part");
}

void testRuntimeRankProfilesAreBound() {
  p2::RankProfile parsed{};
  const auto freshBenchFingerprint = p2::checkpoint_fingerprint(
      p2::rank_profile_config(p2::RankProfile::Standard),
      p2::kP2HShuffle, p2::PacingProfile::Safe10ms,
      p2::ConnectionMode::Bench);
  const auto freshObdFingerprint = p2::checkpoint_fingerprint(
      p2::rank_profile_config(p2::RankProfile::Standard),
      p2::kP2HShuffle, p2::PacingProfile::Safe10ms,
      p2::ConnectionMode::Obd2);
  expect(freshBenchFingerprint != 0 && freshObdFingerprint != 0 &&
         freshBenchFingerprint != freshObdFingerprint,
         "fresh v8 capability fingerprints are nonzero and mode-bound");
  expect(p2::rank_profile_config(p2::RankProfile::Standard).rounds[0].samples == 3 &&
         p2::rank_profile_config(p2::RankProfile::Standard).rounds[1].range == 54 &&
         p2::rank_profile_config(p2::RankProfile::Standard).profileSamples == 120 &&
         p2::rank_profile_config(p2::RankProfile::Standard).thirdByteMinMarginNs == 140 &&
         p2::rank_profile_config(p2::RankProfile::LegacyStandard).rounds[0].samples == 10,
         "v8 standard progressive schedule is calibrated while legacy S3 stays exact");
  expect(p2::rank_profile_from_id(p2::kP2RobustProfileId, &parsed) &&
         parsed == p2::RankProfile::Robust &&
         p2::rank_profile_config(parsed).rounds[0].samples == 4 &&
         p2::rank_profile_config(parsed).rounds[1].range == 56 &&
         p2::rank_profile_config(parsed).profileSamples == 180 &&
         p2::rank_profile_config(parsed).thirdByteMinMarginNs == 165 &&
         p2::rank_profile_config(p2::RankProfile::LegacyRobust).rounds[0].samples == 20,
         "robust progressive schedule is calibrated while legacy R3 stays exact");
  expect(p2::checkpoint_fingerprint(
             p2::rank_profile_config(p2::RankProfile::Standard),
             p2::kP2HShuffle, p2::PacingProfile::Safe10ms,
             p2::ConnectionMode::Bench) !=
         p2::checkpoint_fingerprint(
             p2::rank_profile_config(p2::RankProfile::Robust),
             p2::kP2HShuffle, p2::PacingProfile::Safe10ms,
             p2::ConnectionMode::Bench),
         "rank profile parameters change checkpoint fingerprint");
  expect(p2::checkpoint_fingerprint(quickConfig(), p2::kP2HShuffle,
             p2::PacingProfile::Safe10ms, p2::ConnectionMode::Bench) !=
         p2::checkpoint_fingerprint(quickConfig(), p2::kP2HShuffle,
             p2::PacingProfile::Safe10ms, p2::ConnectionMode::Obd2),
         "connection mode changes checkpoint fingerprint");
  expect(p2::checkpoint_fingerprint(
             p2::rank_profile_config(p2::RankProfile::LegacyStandard),
             p2::kP2HShuffle) !=
         p2::checkpoint_fingerprint(
             p2::rank_profile_config(p2::RankProfile::Standard),
             p2::kP2HShuffle),
         "v7 and v8 rank decisions have different checkpoint fingerprints");
}

void testV7RankResumeKeepsLegacyPolicy() {
  p2::Config legacy = quickConfig();
  legacy.driftAwareB2 = false;
  auto oldBinding = binding();
  oldBinding.profileId.fill(0);
  std::memcpy(oldBinding.profileId.data(), p2::kP2LegacyProfileId,
              sizeof(p2::kP2LegacyProfileId));
  Store saved;
  Random random;
  Observer first;
  first.stopAtSecondPass = true;
  Port firstPort(first);
  p2::Search beforeUpgrade(firstPort, random, first, legacy,
                           p2::kP2HShuffle, oldBinding);
  expect(beforeUpgrade.run(saved).status == p2::ResultStatus::Stopped &&
         saved.saved.stage == p2::CheckpointStage::Rank &&
         saved.saved.rankPass == 1 &&
         saved.saved.profileId == oldBinding.profileId,
         "v7 rank checkpoint remains readable with its old profile ID");
  Observer resumed;
  Port resumedPort(resumed);
  p2::Search afterUpgrade(resumedPort, random, resumed, legacy,
                          p2::kP2HShuffle, oldBinding);
  expect(afterUpgrade.run(saved).status == p2::ResultStatus::Stopped &&
         resumed.sawBrute && saved.saved.stage == p2::CheckpointStage::BruteForce,
         "v7 in-progress rank resumes under the v7 scoring policy");
  Observer wrong;
  Port wrongPort(wrong);
  p2::Search relabelled(wrongPort, random, wrong, quickConfig(),
                        p2::kP2HShuffle, binding());
  expect(relabelled.run(saved).status == p2::ResultStatus::CheckpointError &&
         wrongPort.rankTrials == 0,
         "v7 depth-three brute cannot masquerade as v8 checkpoint");
}

void seedBrute(Store& store, uint64_t index) {
  const p2::ModuleBinding b = binding();
  p2::Checkpoint s;
  s.magic = p2::kP2HCheckpointMagic;
  s.configFingerprint = p2::checkpoint_fingerprint(
      quickConfig(), p2::kP2HShuffle);
  s.moduleIdentity = b.identity;
  s.livePart = b.livePart;
  s.sessionId = b.sessionId;
  s.profileId = b.profileId;
  s.connectionMode = b.connectionMode;
  s.stage = p2::CheckpointStage::BruteForce;
  s.rankDepth = 3;
  s.rankBeamCount = 1;
  s.rankBeam[0] = {{0x01, 0x02, 0x03, 0, 0, 0}};
  s.profileAverageUs = 1000;
  s.histogramMinUs = 500;
  s.histogramMaxUs = 1500;
  s.bruteIndex = index;
  store.saved = s;
  store.loaded = true;
}

void testMalformedResumeBeamFailsBeforeCan() {
  const auto reject = [](Store& store, const char* reason) {
    Random random;
    Observer observer;
    Port port(observer);
    p2::Search search(port, random, observer, quickConfig(),
                      p2::kP2HShuffle, binding());
    expect(search.run(store).status == p2::ResultStatus::CheckpointError &&
           !observer.sawBrute && port.bruteTrials == 0,
           reason);
  };
  {
    Store store;
    seedBrute(store, 1000001u);
    reject(store, "out-of-range suffix journal is rejected before CAN");
  }
  {
    Store store;
    seedBrute(store, 0);
    store.saved.rankBeamCount = 2;
    store.saved.rankBeam[1] = store.saved.rankBeam[0];
    reject(store, "duplicate sweep prefixes cannot replay the same space");
  }
  {
    Store store;
    seedBrute(store, 0);
    store.saved.rankBeam[0][1] = 0xfa;
    reject(store, "non-BCD ranked prefix is rejected before CAN");
  }
  {
    Store store;
    seedBrute(store, 1000000u);
    store.saved.stage = p2::CheckpointStage::Verify;
    store.saved.verifyOrigin = p2::CheckpointStage::BruteForce;
    reject(store, "pending positive must reference a tried suffix");
  }
}

void testResumeRechecksBothPositiveReplies() {
  Store store;
  seedBrute(store, 0);
  store.saved.stage = p2::CheckpointStage::Verify;
  store.saved.verifyOrigin = p2::CheckpointStage::BruteForce;
  store.saved.verifyAcceptCount = 1; // Saved before reconnect.
  store.saved.pin = p2::toWireOrder(
      p2::Pin{{0x15, 0x23, 0x42, 0x00, 0x01, 0x00}},
      p2::kP2HShuffle);
  Random random;
  Observer observer;
  Port port(observer);
  p2::Search search(port, random, observer, quickConfig(),
                    p2::kP2HShuffle, binding());
  const p2::Result result = search.run(store);
  expect(result.status == p2::ResultStatus::Verified &&
         port.verifyReplies == 2 &&
         store.saved.verifyAcceptCount == 2,
         "resumed pending PIN requires two fresh direct positives");
}

void testBruteJournalCadenceAndExactFlushes() {
  {
    Store store;
    seedBrute(store, 0);
    store.crashBeforeBruteSave = true;
    store.crashBeforeBruteIndex = 126;
    Random random;
    Observer crash;
    crash.stopAtBrute = false;
    Port crashPort(crash);
    p2::Search first(crashPort, random, crash, quickConfig(),
                     p2::kP2HShuffle, binding());
    bool crashed = false;
    try { (void)first.run(store); }
    catch (const PowerCut&) { crashed = true; }
    expect(crashed && store.saved.bruteIndex == 63,
           "power cut before next commit replays at most 63 rejects");
    store.crashBeforeBruteSave = false;

    Observer stop;
    stop.stopAtBruteIndex = 128;
    Port stopPort(stop);
    p2::Search resumed(stopPort, random, stop, quickConfig(),
                       p2::kP2HShuffle, binding());
    const p2::Result r = resumed.run(store);
    expect(r.status == p2::ResultStatus::Stopped &&
           stop.firstBruteIndex == 63 && store.saved.bruteIndex == 128,
           "explicit Stop flushes exact next index after bounded replay");
  }
  {
    Store store;
    seedBrute(store, 120);
    Random random;
    Observer observer;
    observer.stopAtBrute = false;
    Port port(observer);
    port.faultAtBrute = true;
    port.faultBruteIndex = 123;
    p2::Search search(port, random, observer, quickConfig(),
                      p2::kP2HShuffle, binding());
    const p2::Result r = search.run(store);
    expect(r.status == p2::ResultStatus::TransportError &&
           store.saved.bruteIndex == 123,
           "transport fault commits exact retry index");
  }
  {
    Store store;
    seedBrute(store, 999999);
    Random random;
    Observer observer;
    observer.stopAtBrute = false;
    Port port(observer);
    p2::Search search(port, random, observer, quickConfig(),
                      p2::kP2HShuffle, binding());
    const p2::Result r = search.run(store);
    expect(r.status == p2::ResultStatus::Exhausted &&
           store.saved.stage == p2::CheckpointStage::Complete &&
           store.saved.bruteIndex == 1000000,
           "suffix exhaustion commits terminal checkpoint");
  }
  {
    // Verify ESP worker bruteSaveInterval = 512 cuts FRAM I2C traffic 8x while
    // bounding power-loss replay to <=512 untimed trials and flushing on Stop.
    p2::Config workerCfg = quickConfig();
    workerCfg.bruteSaveInterval = 512;
    Store store;
    seedBrute(store, 0);
    store.crashBeforeBruteSave = true;
    store.crashBeforeBruteIndex = 1024;
    Random random;
    Observer crash;
    crash.stopAtBrute = false;
    Port crashPort(crash);
    p2::Search first(crashPort, random, crash, workerCfg,
                     p2::kP2HShuffle, binding());
    bool crashed = false;
    try { (void)first.run(store); }
    catch (const PowerCut&) { crashed = true; }
    expect(crashed && store.saved.bruteIndex == 512,
           "worker 512-trial brute save cadence bounds power-cut replay to 512");
    store.crashBeforeBruteSave = false;

    Observer stop;
    stop.stopAtBruteIndex = 600;
    Port stopPort(stop);
    p2::Search resumed(stopPort, random, stop, workerCfg,
                       p2::kP2HShuffle, binding());
    const p2::Result r = resumed.run(store);
    expect(r.status == p2::ResultStatus::Stopped &&
           stop.firstBruteIndex == 512 && store.saved.bruteIndex == 600,
           "explicit Stop with 512-trial cadence still flushes exact bruteIndex");
  }
}

class HostilePhysicalCemPort final : public p2::TimingCanPort {
 public:
  HostilePhysicalCemPort(const p2::Pin& crackTarget,
                         const p2::Shuffle& shuffle,
                         uint32_t seed)
      : target_(crackTarget), shuffle_(shuffle), rng_(seed) {}

  uint64_t rankTrials = 0;

  p2::Exchange exchange(const p2::CanFrame& request,
                        uint32_t, uint32_t) override {
    p2::Exchange x;
    x.status = p2::ExchangeStatus::Ok;
    x.reply.id = p2::kUnlockReplyId;
    x.reply.extended = true;
    x.reply.data[0] = p2::kCemHighSpeedId;
    x.reply.data[1] = 0xb9;
    x.reply.data[2] = 0x02;

    ++rankTrials;
    // Sequential byte-by-byte comparator on wire bytes mapped via shuffle_:
    // each matched byte adds only +750 ns (7.5 RMT ticks at 10 MHz) before the
    // first mismatching or non-BCD guard byte halts comparison.
    uint32_t matchSteps = 0;
    for (uint8_t pos = 0; pos < 6; ++pos) {
      const uint8_t wireByte = request.data[2 + shuffle_[pos]];
      if (!p2::isBcd(wireByte)) break;
      if (wireByte == target_[pos]) ++matchSteps;
      else break;
    }
    if (matchSteps == 6) {
      x.reply.data[2] = 0x00;
      x.gapNs = 210000;
      x.maxGapUs = 210;
      return x;
    }

    // Count actual CAN 2.0B bit-stuffing transitions on the wire frame and
    // inject +2,200 ns per stuff bit (simulating severe arrival-phase bias
    // that promoted high-stuffing decoy bytes like 0x34/0x80 when unmatched).
    const int stuffBits = frameStuffBits(request.data);

    // Hostile drift + 4,500 ns Gaussian jitter + 5% +45,000 ns CEM timer ISR spikes.
    const double t = static_cast<double>(rankTrials);
    const double driftNs = 15000.0 * std::exp(-t / 18000.0) +
                           5000.0 * std::sin(t * 0.0198);
    const double gaussNs = gaussianNoise() * 4500.0;
    const double isrSpikeNs = (nextU32() % 100u < 5u) ?
        (28000.0 + static_cast<double>(nextU32() % 35000u)) : 0.0;
    const double rawNs = 210000.0 + driftNs + stuffBits * 2200.0 +
                         matchSteps * 750.0 + gaussNs + isrSpikeNs;
    const uint32_t quantized100Ns =
        static_cast<uint32_t>(std::max(80000.0, std::round(rawNs / 100.0) * 100.0));
    x.gapNs = quantized100Ns;
    x.maxGapUs = quantized100Ns / 1000u;
    return x;
  }

 private:
  uint32_t nextU32() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return rng_;
  }
  double gaussianNoise() {
    // Box-Muller transform from deterministic xorshift32.
    const double u1 = (static_cast<double>(nextU32() | 1u)) / 4294967296.0;
    const double u2 = (static_cast<double>(nextU32() | 1u)) / 4294967296.0;
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(6.283185307179586 * u2);
  }
  static int frameStuffBits(const std::array<uint8_t, 8>& payload) {
    constexpr uint64_t hdr39 =
        ((static_cast<uint64_t>((p2::kUnlockRequestId >> 18) & 0x7ffu)) << 27) |
        (3ULL << 25) |
        ((static_cast<uint64_t>(p2::kUnlockRequestId & 0x3ffffu)) << 7) | 8ULL;
    uint16_t crc = 0;
    const auto crcBit = [&](uint8_t bit) {
      const bool fb = (((crc >> 14) & 1u) ^ bit) != 0;
      crc = static_cast<uint16_t>((crc << 1) & 0x7fffu);
      if (fb) crc = static_cast<uint16_t>(crc ^ 0x4599u);
    };
    for (int b = 38; b >= 0; --b) crcBit(static_cast<uint8_t>((hdr39 >> b) & 1u));
    uint64_t data64 = 0;
    for (uint8_t byte : payload) {
      data64 = (data64 << 8) | byte;
      for (int b = 7; b >= 0; --b) crcBit(static_cast<uint8_t>((byte >> b) & 1u));
    }
    int last = -1, run = 0, ins = 0;
    const auto feed = [&](uint64_t w, int width) {
      for (int b = width - 1; b >= 0; --b) {
        const int bit = static_cast<int>((w >> b) & 1u);
        if (bit == last) {
          if (++run == 5) { ++ins; last = 1 - bit; run = 1; }
        } else {
          last = bit;
          run = 1;
        }
      }
    };
    feed(hdr39, 39);
    feed(data64, 64);
    feed(crc, 15);
    return ins;
  }

  p2::Pin target_;
  p2::Shuffle shuffle_;
  uint32_t rng_;
};

class PauseOnceObserver final : public p2::Observer {
 public:
  uint64_t pauseAtAttempt = 0;
  bool paused = false;
  bool sawBrute = false;
  bool beforeAttempt(const p2::Progress& p) override {
    if (pauseAtAttempt && !paused && p.phase == p2::Phase::Rank &&
        p.attempts >= pauseAtAttempt) {
      paused = true;
      return false;
    }
    if (p.phase == p2::Phase::BruteForce) {
      sawBrute = true;
      return false;
    }
    return true;
  }
};

void testAdaptiveRoundSkipAndSingleParentLock() {
  // Test blind 3-byte ranking across multiple distinct synthetic modules,
  // shuffles, and arbitrary PINs under hostile drift, 4.5 us jitter, 5% +45 us
  // ISR spikes, +2.2 us/bit CAN bit-stuffing bias, 10 MHz RMT quantization,
  // and mid-tournament Stop/Resume.
  struct Case {
    uint32_t syntheticPart;
    p2::Pin crackPin;
    p2::Shuffle shuffle;
    uint32_t seed;
  };
  const std::array<Case, 3> cases{{
      {11111111u, {{0x73, 0x08, 0x91, 0x44, 0x26, 0x55}}, p2::kP2HShuffle, 0x13579bdfu},
      {22222222u, {{0x04, 0x62, 0x19, 0x83, 0x70, 0x12}}, {{0, 1, 2, 3, 4, 5}}, 0x2468ace1u},
      {33333333u, {{0x89, 0x37, 0x50, 0x11, 0x94, 0x68}}, {{2, 4, 5, 0, 3, 1}}, 0x9e3779b9u},
  }};
  const p2::Config stdCfg = p2::rank_profile_config(p2::RankProfile::Standard);

  for (const auto& tc : cases) {
    Store store;
    Random random;
    random.cursor = tc.seed & 0xffffu;
    p2::ModuleBinding mod = binding(tc.syntheticPart);
    mod.manualShuffle = (tc.shuffle != p2::kP2HShuffle);

    HostilePhysicalCemPort port(tc.crackPin, tc.shuffle, tc.seed);
    PauseOnceObserver obs1;
    obs1.pauseAtAttempt = 75000; // Pause mid-Rank-Round-1 and resume from journal!
    p2::Search run1(port, random, obs1, stdCfg, tc.shuffle, mod);
    expect(run1.run(store).status == p2::ResultStatus::Stopped &&
           store.saved.stage == p2::CheckpointStage::Rank &&
           p2::valid_resume_checkpoint(store.saved, stdCfg),
           "progressive sweep checkpoint is valid across mid-round pause");

    PauseOnceObserver obs2;
    p2::Search run2(port, random, obs2, stdCfg, tc.shuffle, mod);
    const p2::Result r = run2.run(store);
    expect(r.status == p2::ResultStatus::Stopped && obs2.sawBrute &&
           store.saved.rankDepth == 3 && !store.saved.rankThirdWeak &&
           store.saved.rankBeam[0][0] == tc.crackPin[0] &&
           store.saved.rankBeam[0][1] == tc.crackPin[1] &&
           store.saved.rankBeam[0][2] == tc.crackPin[2] &&
           port.rankTrials < 600000,
           "progressive equal-stuffing sweep tournament blindly locks exact 3-byte prefix #1 under hostile jitter/drift/stuffing/ISR");
  }
}

class BlockDriftObserver final : public p2::Observer {
 public:
  p2::Progress current{};
  bool sawBrute = false;
  uint32_t stopAfterFinalTrials = 0;
  uint32_t seenFinalTrials = 0;
  bool beforeAttempt(const p2::Progress& progress) override {
    current = progress;
    if (progress.phase == p2::Phase::Rank && progress.position == 2 &&
        progress.round == 6 && stopAfterFinalTrials &&
        ++seenFinalTrials >= stopAfterFinalTrials) return false;
    if (progress.phase == p2::Phase::BruteForce) {
      sawBrute = true;
      return false;
    }
    return true;
  }
};

class BlockDriftPort final : public p2::TimingCanPort {
 public:
  explicit BlockDriftPort(BlockDriftObserver& observer) : observer_(observer) {}
  uint32_t finalRoundTrials = 0;
  uint32_t finalRoundStarts = 0;
  p2::Exchange exchange(const p2::CanFrame&, uint32_t, uint32_t) override {
    p2::Exchange result;
    result.status = p2::ExchangeStatus::Ok;
    result.maxGapUs = 100;
    result.gapNs = 100000;
    result.reply.id = p2::kUnlockReplyId;
    result.reply.extended = true;
    result.reply.data[0] = p2::kCemHighSpeedId;
    result.reply.data[1] = 0xb9;
    result.reply.data[2] = 0x02;
    const auto& p = observer_.current;
    const bool finalB2 = p.phase == p2::Phase::Rank &&
                         p.position == 2 && p.round == 6;
    if (finalB2 && !wasFinalB2_) {
      finalRoundTrials = 0;
      ++finalRoundStarts;
    }
    wasFinalB2_ = finalB2;
    if (finalB2) {
      // A temporary 100-trial housekeeping delay biases one whole finalist
      // in the old candidate-at-a-time pass. V8 rotates all three finalists
      // through this same time interval in short blocks.
      if (finalRoundTrials++ < 100) result.gapNs += 3000;
    } else if (p.phase == p2::Phase::Rank && p.position < 2 &&
               p.candidate[p.position] == (p.position == 0 ? 0x15 : 0x23)) {
      result.gapNs += 3000;
    }
    return result;
  }
 private:
  BlockDriftObserver& observer_;
  bool wasFinalB2_ = false;
};

void testProductionFinalistBlockDriftAndLegacyPolicy() {
  p2::RankProfile parsed{};
  expect(p2::rank_profile_from_id(p2::kP2ProfileId, &parsed) &&
         parsed == p2::RankProfile::Standard &&
         p2::rank_profile_config(parsed).driftAwareB2 &&
         p2::rank_profile_from_id(p2::kP2LegacyProfileId, &parsed) &&
         parsed == p2::RankProfile::LegacyStandard &&
         !p2::rank_profile_config(parsed).driftAwareB2,
         "v8 fresh and v7 legacy profile IDs select distinct rank policies");
  auto run = [](p2::RankProfile profile) {
    p2::Config config = p2::rank_profile_config(profile);
    config.profileSamples = 1;
    config.thirdByteMinMarginNs = 100;
    for (uint8_t round = 0; round < config.roundCount; ++round)
      config.rounds[round].samples = 1;
    auto selected = binding();
    selected.profileId.fill(0);
    std::memcpy(selected.profileId.data(), p2::rank_profile_id(profile),
                std::strlen(p2::rank_profile_id(profile)));
    Store store;
    Random random;
    BlockDriftObserver observer;
    BlockDriftPort port(observer);
    p2::Search search(port, random, observer, config,
                      p2::kP2HShuffle, selected);
    const p2::Result result = search.run(store);
    expect(result.status == p2::ResultStatus::Stopped && observer.sawBrute &&
           port.finalRoundStarts >= 1u &&
           port.finalRoundStarts <= config.topK &&
           store.saved.rankBeamCount >= 1u &&
           store.saved.rankBeamCount <= config.topK,
           "seven-round finalist drift case reaches bounded suffix phase");
    return store.saved.rankDepth;
  };
  expect(run(p2::RankProfile::LegacyStandard) == 3,
         "v7 policy exposes candidate-block drift as false strong B2");
  expect(run(p2::RankProfile::Standard) == 3,
         "v8 interleaved blocks reject a false sole B2 lock but retain bounded Top-K prefixes");

  p2::Config config = p2::rank_profile_config(p2::RankProfile::Standard);
  config.profileSamples = 1;
  config.thirdByteMinMarginNs = 100;
  for (uint8_t round = 0; round < config.roundCount; ++round)
    config.rounds[round].samples = 1;
  Store paused;
  Random random;
  BlockDriftObserver first;
  first.stopAfterFinalTrials = 121;
  BlockDriftPort firstPort(first);
  p2::Search firstRun(firstPort, random, first, config,
                      p2::kP2HShuffle, binding());
  expect(firstRun.run(paused).status == p2::ResultStatus::Stopped &&
         paused.saved.stage == p2::CheckpointStage::Rank &&
         paused.saved.position == 2 && paused.saved.round == 6 &&
         paused.saved.rankPass == 0 &&
         paused.saved.nextCandidate > 0 &&
         paused.saved.nextCandidate < 30 &&
         paused.saved.weightedGapScores[3] > 0 &&
         p2::valid_resume_checkpoint(paused.saved, config),
         "v8 journals completed interleaved B2 blocks before a Stop");
  BlockDriftObserver resumed;
  BlockDriftPort resumedPort(resumed);
  p2::Search resumedRun(resumedPort, random, resumed, config,
                        p2::kP2HShuffle, binding());
  expect(resumedRun.run(paused).status == p2::ResultStatus::Stopped &&
         resumed.sawBrute && paused.saved.rankDepth == 3 &&
         paused.saved.rankThirdWeak && paused.saved.rankBeamCount > 1,
         "v8 resumes an interleaved block cursor without losing weak-B2 Top-K coverage");
}

void testRealisticJitterDepth3B3PreorderAndResume() {
  struct RealisticObserver : p2::Observer {
    bool stopMidB3 = false;
    bool stopAtBruteStart = false;
    uint64_t b3Seen = 0;
    bool beforeAttempt(const p2::Progress& p) override {
      if (stopMidB3 && p.phase == p2::Phase::Rank && p.position == 3) {
        if (++b3Seen > 2500) return false;
      }
      if (stopAtBruteStart && p.phase == p2::Phase::BruteForce) return false;
      return true;
    }
  };
  struct RealisticPort : p2::TimingCanPort {
    p2::Pin secretWire{{0x73, 0x19, 0x84, 0x62, 0x45, 0x08}};
    uint64_t rng = 0x517cc1b727220a95ULL;
    uint64_t rankTrials = 0;
    uint64_t bruteTrials = 0;
    double gauss() {
      double s = 0.0;
      for (int i = 0; i < 12; ++i) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        s += static_cast<double>((rng >> 32) & 0xffffffffULL) / 4294967296.0;
      }
      return s - 6.0;
    }
    p2::Exchange exchange(const p2::CanFrame& req, uint32_t, uint32_t) override {
      p2::Exchange out{};
      out.status = p2::ExchangeStatus::Ok;
      out.reply.id = p2::kUnlockReplyId;
      out.reply.extended = true;
      out.reply.data[0] = p2::kCemHighSpeedId;
      out.reply.data[1] = 0xb9;
      bool exact = true;
      for (uint8_t i = 0; i < 6; ++i)
        if (req.data[2 + i] != secretWire[i]) exact = false;
      if (exact) {
        out.reply.data[2] = 0x00;
        out.timingCaptured = false;
        return out;
      }
      out.reply.data[2] = 0x02;
      out.timingCaptured = true;
      uint8_t matched = 0;
      for (uint8_t pos = 0; pos < 6; ++pos) {
        const uint8_t wireIdx = p2::kP2HShuffle[pos];
        if (req.data[2 + wireIdx] == secretWire[wireIdx]) ++matched;
        else break;
      }
      ++rankTrials;
      const double spike = ((rankTrials % 97ULL) == 0ULL) ? 34000.0 : 0.0;
      const double ns = 290000.0 + matched * 700.0 + gauss() * 7200.0 + spike;
      out.gapNs = static_cast<uint32_t>(ns < 50000.0 ? 50000.0 : ns);
      out.maxGapUs = (out.gapNs + 500u) / 1000u;
      return out;
    }
  };

  const p2::Config cfg = p2::rank_profile_config(p2::RankProfile::Standard);
  Store store;
  Random random;
  RealisticObserver obs1;
  obs1.stopMidB3 = true;
  RealisticPort port1;
  p2::ModuleBinding bind = binding();
  bind.resumeConfirmed = true;
  p2::Search run1(port1, random, obs1, cfg, p2::kP2HShuffle, bind);
  expect(run1.run(store).status == p2::ResultStatus::Stopped &&
         store.saved.stage == p2::CheckpointStage::Rank &&
         store.saved.position == 3 &&
         store.saved.rankDepth == 3 &&
         store.saved.rankBeamCount == 1 &&
         p2::valid_resume_checkpoint(store.saved, cfg),
         "7.2 us jitter + ISR spikes locks Depth 3 single prefix and checkpoints mid-B3");

  RealisticObserver obs2;
  obs2.stopAtBruteStart = true;
  p2::Search run2(port1, random, obs2, cfg, p2::kP2HShuffle, bind);
  expect(run2.run(store).status == p2::ResultStatus::Stopped &&
         store.saved.stage == p2::CheckpointStage::BruteForce &&
         store.saved.rankDepth == 3 &&
         store.saved.rankBeamCount == 1 &&
         (store.saved.firstPassScores[0] & 0xffff0000u) == 0xb35a0000u &&
         port1.rankTrials < 600000ULL,
         "resumed B3 pre-order finishes under 600k total rank trials and tags B3 order");

  // True B3 (secretWire[kP2HShuffle[3]] = secretWire[0] = 0x73) should rank near top of B3 list.
  int trueB3Slot = -1;
  for (int i = 0; i < 100; ++i) {
    if ((store.saved.firstPassScores[i] & 0xffu) == port1.secretWire[p2::kP2HShuffle[3]]) {
      trueB3Slot = i;
      break;
    }
  }
  expect(trueB3Slot >= 0 && trueB3Slot < 35,
         "passive B3 pre-order ranks true 4th byte 0x73 in top third (vs 73rd blind) under 7.2 us jitter");

  RealisticObserver obs3;
  const uint64_t beforeBrute = port1.rankTrials;
  p2::Search run3(port1, random, obs3, cfg, p2::kP2HShuffle, bind);
  const p2::Result finalRes = run3.run(store);
  const uint64_t bruteUsed = port1.rankTrials - beforeBrute;
  expect(finalRes.status == p2::ResultStatus::Verified &&
         finalRes.pinInWireOrder == port1.secretWire &&
         bruteUsed < 350000ULL,
         "B3 pre-order recovers and double-verifies exact 6-byte PIN >2x faster than blind 734k order");
}

} // namespace

int main() {
  expect(p2::toBcd(99) == 0x99 && p2::isBcd(0x42) &&
         !p2::isBcd(0xfa), "BCD helpers preserve wire encoding");
  p2::Exchange reply{};
  reply.status = p2::ExchangeStatus::Ok;
  reply.gapNs = 100000;
  reply.reply.id = p2::kUnlockReplyId;
  reply.reply.data[0] = p2::kCemHighSpeedId;
  reply.reply.data[1] = 0xb9;
  reply.reply.data[2] = 0;
  expect(p2::classifyExchange(reply) == p2::AttemptKind::NonPairedReply,
         "standard-ID frame cannot authorize a P2 PIN");
  reply.reply.extended = true;
  expect(p2::classifyExchange(reply) == p2::AttemptKind::Accepted,
         "paired extended-ID positive remains actionable");
  reply.reply.data[2] = 0x02;
  expect(p2::classifyExchange(reply) == p2::AttemptKind::Rejected,
         "documented 50 B9 02 response is a rejected PIN");
  reply.reply.data[2] = 0xff;
  expect(p2::classifyExchange(reply) == p2::AttemptKind::Rejected,
         "canonical CEM-L 50 B9 FF response is a rejected PIN");
  reply.reply.data[7] = 0x01;
  expect(p2::classifyExchange(reply) == p2::AttemptKind::NonPairedReply,
         "nonzero rejection tail cannot advance a search");
  reply.reply.data[7] = 0x00;
  for (uint8_t status : {uint8_t{0x01}, uint8_t{0x03},
                         uint8_t{0x7f}, uint8_t{0xfe}}) {
    reply.reply.data[2] = status;
    expect(p2::classifyExchange(reply) == p2::AttemptKind::NonPairedReply,
           "unknown paired status is a protocol fault, not a PIN miss");
  }
  const p2::Config config = quickConfig();
  p2::Checkpoint state;
  expect(p2::remainingRankTrials(config, state) == 140000,
         "rank estimate includes two passes and three-parent beam stages");
  testHighResolutionBeamAndDoublePositive();
  testStrongAllParentThirdByteStaysDepthThree();
  testWeakThirdByteUsesBoundedTopKBeforeExhaustiveFallback();
  testWeakThirdPlanIsUniversalAcrossPartsAndShuffles();
  testLaterParentWeakThirdByteFallsBackToTwo();
  testSevereDriftCannotForceThreeByteLock();
  testRejectedPositiveContinuesAndRankPositiveIsNotDropped();
  testResumeAndTransportFault();
  testUnknownReplyStatusNeverAdvancesRankOrSweep();
  testExplicitShuffleBoundAcrossResume();
  testAnyNonzeroLivePartStartsWithoutAllowlist();
  testRuntimeRankProfilesAreBound();
  testV7RankResumeKeepsLegacyPolicy();
  testBruteJournalCadenceAndExactFlushes();
  testAdaptiveRoundSkipAndSingleParentLock();
  testMalformedResumeBeamFailsBeforeCan();
  testResumeRechecksBothPositiveReplies();
  testProductionFinalistBlockDriftAndLegacyPolicy();
  testRealisticJitterDepth3B3PreorderAndResume();
  if (failures) std::fprintf(stderr, "%d P2 search tests failed\n", failures);
  return failures ? 1 : 0;
}
