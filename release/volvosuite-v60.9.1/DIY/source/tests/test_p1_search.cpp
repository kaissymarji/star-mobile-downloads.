// SPDX-License-Identifier: GPL-3.0-only
#include "P1Search.h"
#include "P1SearchCheckpoint.h"

#include <array>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <type_traits>
#include <utility>
#include <vector>

#define CHECK(condition) do { if (!(condition)) std::abort(); } while (false)

namespace {

using p1::Search;
using p1::SearchPhase;

struct Oracle {
    std::array<uint8_t, 6> secret{{0x12, 0x34, 0x56, 0x78, 0x90, 0x12}};
    std::vector<std::array<uint8_t, 8>> frames;
    bool missing = false;
    bool nonFinite = false;
    bool allowAuthorization = true;
    bool invalidOnce = false;
    int invalidRemaining = 0;
};

p1::ProbeResult probe(void *context, const uint8_t payload[8]) {
    auto &oracle = *static_cast<Oracle *>(context);
    std::array<uint8_t, 8> frame{};
    std::memcpy(frame.data(), payload, 8);
    oracle.frames.push_back(frame);
    if (oracle.invalidOnce || oracle.invalidRemaining > 0) {
        oracle.invalidOnce = false;
        if (oracle.invalidRemaining > 0) --oracle.invalidRemaining;
        return {false, false, 0, false};
    }
    if (oracle.nonFinite)
        return {false, true, std::nan("")};
    if (oracle.missing)
        return {false, false, 0};
    int matched = 0;
    for (; matched < 6 && payload[matched + 2] == oracle.secret[matched]; ++matched) {}
    return {oracle.allowAuthorization && matched == 6, true,
            100.0 + (matched < 4 ? matched : 4) * 20.0};
}

bool cancel(void *context) { return *static_cast<bool *>(context); }

p1::SearchConfig quickConfig() {
    p1::SearchConfig config;
    config.rankRoundCount = 1;
    config.rankBlocks[0] = 1;
    config.minValidationPairs = 1;
    config.maxValidationPairs = 1;
    config.effectUs = 20;
    config.pairSdUs = 1;
    config.retryTopCandidates = 1;
    config.maxProbes = 30000;
    config.progressEveryProbes = 100;
    return config;
}

class MemoryFram final : public cem::ByteStore {
public:
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x8000, 0xff);
    bool read(uint16_t address, uint8_t *out, std::size_t length) override {
        if (static_cast<std::size_t>(address) + length > bytes.size()) return false;
        std::memcpy(out, bytes.data() + address, length);
        return true;
    }
    bool write(uint16_t address, const uint8_t *in, std::size_t length) override {
        if (static_cast<std::size_t>(address) + length > bytes.size()) return false;
        std::memcpy(bytes.data() + address, in, length);
        return true;
    }
};

p1::Checkpoint baseCheckpoint() {
    p1::Checkpoint checkpoint;
    checkpoint.part = 1u;
    std::memcpy(checkpoint.moduleLabel, "P1 test module", 15);
    checkpoint.configFingerprint = 0x12345678;
    return checkpoint;
}

void testStuffingAndPairs() {
    const uint8_t allZero[] = {0x50, 0xbe, 0, 0, 0, 0, 0, 0};
    const uint8_t mixed[] = {0x50, 0xbe, 0x12, 0x34, 0x56, 0x78, 0x90, 0x12};
    const uint8_t allNine[] = {0x50, 0xbe, 0x99, 0x99, 0x99, 0x99, 0x99, 0x99};
    CHECK(Search::stuffCount(p1::SearchRequestId, allZero, 8) == 17);
    CHECK(Search::stuffCount(p1::SearchRequestId, mixed, 8) == 9);
    CHECK(Search::stuffCount(p1::SearchRequestId, allNine, 8) == 7);
    // Independent Python can_stuffing.py outputs across varied BCD frames.
    constexpr std::array<std::pair<uint64_t, int>, 16> fixtures{{
        {0x50be472002370321ull, 11}, {0x50be218509146162ull, 8},
        {0x50be335081903643ull, 10}, {0x50be146802042417ull, 11},
        {0x50be710291183961ull, 9}, {0x50be949848739856ull, 7},
        {0x50be708516529826ull, 9}, {0x50be100279323641ull, 11},
        {0x50be486174785613ull, 8}, {0x50be465491965573ull, 8},
        {0x50be767407608226ull, 10}, {0x50be740729844137ull, 10},
        {0x50be006027421283ull, 13}, {0x50be456368633629ull, 7},
        {0x50be795729627751ull, 8}, {0x50be057381146730ull, 10},
    }};
    for (const auto &fixture : fixtures) {
        uint8_t payload[8] = {};
        for (unsigned i = 0; i < 8; ++i)
            payload[i] = static_cast<uint8_t>(fixture.first >> (56 - 8 * i));
        CHECK(Search::stuffCount(p1::SearchRequestId, payload, 8) == fixture.second);
    }
    uint64_t rng = 0x123456789abcdef0ull;
    for (uint8_t depth = 0; depth < 4; ++depth) {
        const uint8_t prefix[] = {0x12, 0x34, 0x56};
        for (uint8_t ordinal = 1; ordinal < 100; ++ordinal) {
            uint8_t candidate[8] = {}, reference[8] = {};
            CHECK(Search::matchedPair(prefix, depth, Search::bcdFromOrdinal(ordinal),
                                       0x00, rng, 1000, candidate, reference));
            for (uint8_t i = 0; i < depth; ++i)
                CHECK(candidate[2 + i] == prefix[i] && reference[2 + i] == prefix[i]);
            for (uint8_t i = depth + 3; i < 8; ++i)
                CHECK(candidate[i] == reference[i] && Search::isBcd(candidate[i]));
            CHECK(Search::stuffCount(p1::SearchRequestId, candidate, 8) ==
                   Search::stuffCount(p1::SearchRequestId, reference, 8));
        }
    }
}

void testFoundAndResume() {
    auto config = quickConfig();
    Oracle firstOracle;
    Search first(config, 123456);
    for (int i = 0; i < 15; ++i)
        CHECK(first.step(probe, &firstOracle) == SearchPhase::Rank);
    auto saved = first.state(); // Mid-pair snapshots retain both payloads.
    Oracle originalOracle;
    Oracle restoredOracle;
    Search restored(config, saved);
    for (int i = 0; i < 200; ++i) {
        const auto a = first.step(probe, &originalOracle);
        const auto b = restored.step(probe, &restoredOracle);
        CHECK(a == b);
        CHECK(originalOracle.frames.back() == restoredOracle.frames.back());
    }
    while (first.state().phase != SearchPhase::Found &&
           first.state().phase != SearchPhase::Inconclusive &&
           first.state().phase != SearchPhase::Exhausted)
        first.step(probe, &originalOracle);
    while (restored.state().phase != SearchPhase::Found &&
           restored.state().phase != SearchPhase::Inconclusive &&
           restored.state().phase != SearchPhase::Exhausted)
        restored.step(probe, &restoredOracle);
    CHECK(first.state().phase == SearchPhase::Found);
    CHECK(restored.state().phase == SearchPhase::Found);
    CHECK(first.state().pin == firstOracle.secret);
    CHECK(restored.state().pin == firstOracle.secret);
    CHECK(first.state().probes == restored.state().probes);
    CHECK(originalOracle.frames == restoredOracle.frames);
    CHECK(first.state().sweepNextIndex > 0);
}

void testCancellationAndFailures() {
    auto config = quickConfig();
    Oracle oracle;
    Search search(config, 22);
    bool cancelled = true;
    const auto before = search.state();
    CHECK(search.step(probe, &oracle, cancel, &cancelled) == SearchPhase::Cancelled);
    CHECK(search.state().phase == before.phase);
    CHECK(search.state().probes == before.probes);
    CHECK(oracle.frames.empty());
    cancelled = false;
    CHECK(search.step(probe, &oracle, cancel, &cancelled) == SearchPhase::Rank);
    Oracle bad;
    bad.nonFinite = true;
    Search invalid(config, 22);
    CHECK(invalid.step(probe, &bad) == SearchPhase::Error);
    Oracle missing;
    missing.missing = true;
    Search noReply(config, 22);
    for (int i = 0; i < 20 && noReply.state().phase == SearchPhase::Rank; ++i)
        noReply.step(probe, &missing);
    CHECK(noReply.state().phase == SearchPhase::Inconclusive);
    config.maxProbes = 1;
    Search budget(config, 22);
    CHECK(budget.step(probe, &oracle) == SearchPhase::Rank);
    CHECK(budget.step(probe, &oracle) == SearchPhase::Inconclusive);
}

void testRoundBoundaryFramReboot() {
    auto config = quickConfig();
    config.rankRoundCount = 2;
    config.rankCandidateCounts[1] = 5;
    config.rankBlocks[1] = 1;
    Oracle pilot;
    Search original(config, 998877);
    Search interrupted(config, 998877);
    auto unsafeCheckpoint = baseCheckpoint();
    interrupted.step(probe, &pilot);
    CHECK(!p1::searchToCheckpoint(interrupted.state(), unsafeCheckpoint));
    pilot.frames.clear();
    for (int i = 0; i < 1000 && original.state().rankRound == 0; ++i)
        original.step(probe, &pilot);
    CHECK(original.state().phase == SearchPhase::Rank);
    CHECK(original.state().rankRound == 1);
    CHECK(original.state().rankBlock == 0);
    CHECK(original.state().blockCount == 0);
    CHECK(!original.state().pairReady);
    MemoryFram memory;
    p1::FramJournal writer(memory);
    auto checkpoint = baseCheckpoint();
    CHECK(p1::searchToCheckpoint(original.state(), checkpoint));
    CHECK(writer.save(checkpoint));
    p1::FramJournal reader(memory);
    p1::Checkpoint loaded;
    CHECK(reader.load(loaded) == p1::LoadStatus::Loaded);
    CHECK(loaded.attempts == original.state().probes);
    p1::SearchState restoredState;
    CHECK(p1::searchFromCheckpoint(loaded, config, restoredState));
    Search rebooted(config, restoredState);
    Oracle oldOracle, newOracle;
    for (int i = 0; i < 30000 && original.state().phase != SearchPhase::Found; ++i) {
        const auto a = original.step(probe, &oldOracle);
        const auto b = rebooted.step(probe, &newOracle);
        CHECK(a == b);
        CHECK(oldOracle.frames == newOracle.frames); // No candidate skipped/reordered.
        CHECK(original.state().probes == rebooted.state().probes);
        CHECK(a != SearchPhase::Error && a != SearchPhase::Inconclusive &&
              a != SearchPhase::Exhausted);
    }
    CHECK(original.state().phase == SearchPhase::Found);
    CHECK(rebooted.state().phase == SearchPhase::Found);
    CHECK(rebooted.state().pin == oldOracle.secret);
}

void testSweepMissingStatusAndFramReboot() {
    auto config = quickConfig();
    p1::SearchState state;
    state.phase = SearchPhase::Sweep;
    state.position = 4;
    state.rngState = 445566;
    state.sweepSeed = 445566;
    state.pin = {{0x12, 0x34, 0x56, 0x78, 0, 0}};
    for (uint8_t i = 0; i < 100; ++i) {
        state.rankOrder[i] = i;
        for (auto &order : state.backtrackOrder) order[i] = i;
    }
    Search original(config, state);
    Oracle oldOracle;
    oldOracle.allowAuthorization = false;
    oldOracle.invalidOnce = true;
    CHECK(original.step(probe, &oldOracle) == SearchPhase::Sweep);
    CHECK(original.state().sweepNextIndex == 0);
    CHECK(original.step(probe, &oldOracle) == SearchPhase::Sweep);
    CHECK(original.state().sweepNextIndex == 1);
    CHECK(oldOracle.frames[0] == oldOracle.frames[1]);
    auto checkpoint = baseCheckpoint();
    CHECK(p1::searchToCheckpoint(original.state(), checkpoint));
    MemoryFram memory;
    p1::FramJournal journal(memory);
    CHECK(journal.save(checkpoint));
    p1::Checkpoint loaded;
    p1::FramJournal rebootJournal(memory);
    CHECK(rebootJournal.load(loaded) == p1::LoadStatus::Loaded);
    p1::SearchState restoredState;
    CHECK(p1::searchFromCheckpoint(loaded, config, restoredState));
    Search rebooted(config, restoredState);
    Oracle newOracle;
    newOracle.allowAuthorization = false;
    for (int i = 0; i < 300; ++i) {
        CHECK(original.step(probe, &oldOracle) == SearchPhase::Sweep);
        CHECK(rebooted.step(probe, &newOracle) == SearchPhase::Sweep);
        CHECK(oldOracle.frames.back() == newOracle.frames.back());
    }
    while (original.state().sweepNextIndex < 10000)
        CHECK(original.step(probe, &oldOracle) == SearchPhase::Sweep);
    std::set<uint16_t> endings;
    for (std::size_t i = 1; i < oldOracle.frames.size(); ++i) {
        const auto &frame = oldOracle.frames[i];
        endings.insert(static_cast<uint16_t>((frame[6] << 8) | frame[7]));
    }
    CHECK(endings.size() == 10000);
    CHECK(original.state().sweepNextIndex == 10000);

    Search repeatedlyMissing(config, state);
    Oracle noStatus;
    noStatus.invalidRemaining = config.maxMissingPairs + 1;
    for (int i = 0; i <= config.maxMissingPairs; ++i)
        repeatedlyMissing.step(probe, &noStatus);
    CHECK(repeatedlyMissing.state().phase == SearchPhase::Inconclusive);
    CHECK(repeatedlyMissing.state().sweepNextIndex == 0);
    CHECK(noStatus.frames.size() ==
          static_cast<std::size_t>(config.maxMissingPairs + 1));
    for (const auto &frame : noStatus.frames)
        CHECK(frame == noStatus.frames.front());
}

void testProgressHasNoSecrets() {
    p1::SearchProgress progress;
    CHECK(sizeof(progress) < 64);
    static_assert(!std::is_same<decltype(progress.position), std::array<uint8_t, 6>>::value,
                  "progress must not contain authorization bytes");
}

void testPositiveReplyWithoutTimingCapture() {
    auto config = quickConfig();
    p1::SearchState state;
    state.phase = SearchPhase::Sweep;
    state.position = 4;
    state.rngState = 12345;
    state.sweepSeed = 12345;
    for (uint8_t i = 0; i < 100; ++i) {
        state.rankOrder[i] = i;
        for (auto &order : state.backtrackOrder) order[i] = i;
    }
    Search search(config, state);
    const auto positiveWithoutRmt = [](void *, const uint8_t[8]) {
        p1::ProbeResult result{};
        result.replyValid = true; // Valid 50 B9 positive status.
        result.authorized = true;
        result.latencyValid = false; // Timing capture failed or disabled.
        return result;
    };
    CHECK(search.step(positiveWithoutRmt, nullptr) == SearchPhase::Found);
    CHECK(search.state().sweepNextIndex == 1);
    Search rankSearch(config, 67890);
    CHECK(rankSearch.step(positiveWithoutRmt, nullptr) == SearchPhase::Found);
    CHECK(rankSearch.state().position == 0);
}

} // namespace

int main() {
    testStuffingAndPairs();
    testFoundAndResume();
    testCancellationAndFailures();
    testRoundBoundaryFramReboot();
    testSweepMissingStatusAndFramReboot();
    testPositiveReplyWithoutTimingCapture();
    testProgressHasNoSecrets();
    return 0;
}
