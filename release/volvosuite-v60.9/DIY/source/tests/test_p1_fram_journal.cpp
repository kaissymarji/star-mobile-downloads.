// SPDX-License-Identifier: GPL-3.0-only
#include "P1FramJournal.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace {

int failures = 0;
void expect(bool ok, const char *message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

class MemoryFram final : public cem::ByteStore {
public:
    std::vector<uint8_t> data = std::vector<uint8_t>(0x8000, 0xff);
    std::size_t writeAllowance = std::numeric_limits<std::size_t>::max();
    bool failRead = false;

    bool read(uint16_t address, uint8_t *out, std::size_t length) override {
        if (failRead || static_cast<std::size_t>(address) + length > data.size())
            return false;
        std::memcpy(out, data.data() + address, length);
        return true;
    }
    bool write(uint16_t address, const uint8_t *in, std::size_t length) override {
        if (static_cast<std::size_t>(address) + length > data.size()) return false;
        const std::size_t written = length < writeAllowance ? length : writeAllowance;
        std::memcpy(data.data() + address, in, written);
        writeAllowance -= written;
        return written == length;
    }
};

p1::Checkpoint rankCheckpoint(uint64_t attempts) {
    p1::Checkpoint state;
    state.part = 1u;
    std::memcpy(state.moduleLabel, "P1_CEM_MODULE_A", 16);
    state.configFingerprint = 0x93ab4251;
    state.stage = p1::Stage::Rank;
    state.position = 2;
    state.rankRound = 3;
    state.rankBlock = 192;
    state.nextCandidate = 0; // Commit only after a completed rank round.
    state.lockedMask = 0x03;
    state.pin = {0x12, 0x34, 0x00, 0x00, 0x00, 0x00};
    state.rankReference = 57;
    state.validationCandidate = 42;
    state.validationPairs = 11;
    state.validationLlr = -1234567;
    state.backtrackDepth = 1;
    state.backtrackCursor = {2, 4, 0, 0};
    state.backtrackPass = {1, 1, 0, 0};
    state.rngState = 0x482a35f8c7e01b6dULL;
    state.sweepSeed = 0x99aa55cc33ee77bbULL;
    state.attempts = attempts;
    state.activeElapsedUs = 48123567;
    state.rankDeltaSumTicks100ns[57] = -8844;
    state.rankSumSquares4Us2[57] = 10000;
    state.rankSamples[57] = 120;
    std::swap(state.rankOrder[0], state.rankOrder[57]);
    std::swap(state.backtrackOrder[2][0], state.backtrackOrder[2][42]);
    return state;
}

void testBlankRoundTripAndIsolation() {
    MemoryFram memory;
    const std::vector<uint8_t> before = memory.data;
    p1::FramJournal journal(memory);
    p1::Checkpoint loaded;
    expect(journal.load(loaded) == p1::LoadStatus::Empty,
           "blank P1 region is empty");
    const p1::Checkpoint state = rankCheckpoint(12345);
    expect(p1::validCheckpoint(state), "rank checkpoint validates");
    expect(journal.save(state), "first P1 rank save commits");
    p1::FramJournal reopened(memory);
    expect(reopened.load(loaded) == p1::LoadStatus::Loaded,
           "fresh journal loads committed P1 record");
    expect(loaded.part == state.part &&
           std::strcmp(loaded.moduleLabel, state.moduleLabel) == 0 &&
           loaded.position == 2 && loaded.rankRound == 3 &&
           loaded.rankBlock == 192 &&
           loaded.pin[0] == 0x12 && loaded.pin[1] == 0x34 &&
           loaded.rankDeltaSumTicks100ns[57] == -8844 &&
           loaded.rankSumSquares4Us2[57] == 10000 &&
           loaded.rankSamples[57] == 120 &&
           loaded.rankOrder[0] == 57 &&
           loaded.backtrackOrder[2][0] == 42 &&
           loaded.validationLlr == -1234567 &&
           loaded.rngState == state.rngState &&
           loaded.sweepSeed == state.sweepSeed &&
           loaded.attempts == 12345 &&
           loaded.activeElapsedUs == 48123567,
           "P1 rank, backtrack, sweep, and elapsed fields round-trip");
    expect(p1::matchesPart(loaded, state.part), "same live part matches");
    expect(!p1::matchesPart(loaded, 2u) &&
           !p1::matchesPart(loaded, 0),
           "different or zero live part cannot resume");
    p1::Checkpoint swapped = state;
    swapped.part = 2u;
    expect(!journal.save(swapped),
           "same journal refuses a new part until explicit reset");
    for (std::size_t i = 0; i < memory.data.size(); ++i)
        if ((i < p1::JournalSlot0 || i >= p1::JournalEndExclusive) &&
            memory.data[i] != before[i]) {
            expect(false, "P1 write changed a P2/P3/E2/other FRAM byte");
            break;
        }
    expect(memory.data[p1::JournalSlot0] == 0xa5 &&
           memory.data[p1::JournalSlot0 + 1] == 'P' &&
           memory.data[p1::JournalSlot0 + 2] == '1' &&
           memory.data[p1::JournalSlot0 + 3] == 'J' &&
           memory.data[p1::JournalSlot0 + 4] == 'R',
           "P1 slot uses its own committed header magic");
}

void testTornWriteAndCrcFallback() {
    MemoryFram memory;
    p1::FramJournal journal(memory);
    p1::Checkpoint first = rankCheckpoint(100);
    p1::Checkpoint second = rankCheckpoint(200);
    expect(journal.save(first) && journal.save(second),
           "two alternating P1 slots commit");
    memory.data[p1::JournalSlot1 + 20 + 57] ^= 0x04;
    p1::Checkpoint loaded;
    p1::FramJournal crcRecovery(memory);
    expect(crcRecovery.load(loaded) == p1::LoadStatus::Loaded &&
           loaded.attempts == 100,
           "CRC-damaged newest slot falls back to prior checkpoint");
    memory.data[p1::JournalSlot1 + 20 + 57] ^= 0x04;

    p1::FramJournal current(memory);
    expect(current.load(loaded) == p1::LoadStatus::Loaded &&
           loaded.attempts == 200, "newest intact generation selected");
    memory.writeAllowance = 150;
    p1::Checkpoint third = rankCheckpoint(300);
    expect(!current.save(third), "power-cut partial write reports failure");
    memory.writeAllowance = std::numeric_limits<std::size_t>::max();
    p1::FramJournal restarted(memory);
    expect(restarted.load(loaded) == p1::LoadStatus::Loaded &&
           loaded.attempts == 200,
           "power-cut inactive slot leaves prior committed checkpoint");
    p1::Checkpoint fourth = rankCheckpoint(400);
    expect(restarted.save(fourth), "journal recovers after torn write");
    p1::FramJournal final(memory);
    expect(final.load(loaded) == p1::LoadStatus::Loaded &&
           loaded.attempts == 400, "post-recovery generation loads");
}

void testResetCorruptionAndValidation() {
    MemoryFram memory;
    p1::FramJournal journal(memory);
    p1::Checkpoint state = rankCheckpoint(1);
    state.pin[0] = 0xfa;
    expect(!journal.save(state), "non-BCD PIN byte rejected");
    state = rankCheckpoint(1);
    state.rankOrder[0] = state.rankOrder[1];
    expect(!journal.save(state), "duplicate rank candidate rejected");
    state = rankCheckpoint(1);
    state.sweepNextIndex = 10001;
    expect(!journal.save(state), "out-of-range sweep cursor rejected");
    state = rankCheckpoint(1);
    state.part = 0;
    expect(!journal.save(state), "zero active part rejected");
    state = rankCheckpoint(1);
    state.rankSamples[57] = p1::MaxRankPairsPerCandidate;
    state.rankDeltaSumTicks100ns[57] = 85000000;
    state.rankSumSquares4Us2[57] = 2125000000u;
    expect(p1::validCheckpoint(state),
           "8500 bounded 1000 us pairs fit fixed-point moments");
    state.rankSamples[57]++;
    expect(!p1::validCheckpoint(state),
           "candidate count beyond the full rank schedule rejected");
    state.rankSamples[57] = p1::MaxRankPairsPerCandidate;
    state.rankDeltaSumTicks100ns[57]++;
    expect(!p1::validCheckpoint(state),
           "paired delta sum beyond 1000 us bound rejected");
    state.rankDeltaSumTicks100ns[57]--;
    state.rankSumSquares4Us2[57]++;
    expect(!p1::validCheckpoint(state),
           "squared delta sum beyond bounded 32-bit scale rejected");
    memory.data[p1::JournalSlot0] = 0xa5;
    memory.data[p1::JournalSlot1] = 0xa5;
    p1::Checkpoint loaded;
    p1::FramJournal corrupt(memory);
    expect(corrupt.load(loaded) == p1::LoadStatus::Corrupt,
           "invalid P1 slot headers report corruption");
    expect(!corrupt.save(rankCheckpoint(2)),
           "corrupt region requires explicit reset before writing");
    expect(corrupt.reset(), "explicit P1 reset repairs corrupt P1 region");
    p1::FramJournal restarted(memory);
    expect(restarted.load(loaded) == p1::LoadStatus::Loaded &&
           loaded.stage == p1::Stage::Idle && loaded.part == 0 &&
           !p1::matchesPart(loaded, 1u),
           "reset commits a newer idle record without accepting old part");
    memory.failRead = true;
    p1::FramJournal badIo(memory);
    expect(badIo.load(loaded) == p1::LoadStatus::IoError,
           "FRAM read failure is distinct from blank or corrupt");
}

void testSweepResume() {
    MemoryFram memory;
    p1::FramJournal journal(memory);
    p1::Checkpoint state = rankCheckpoint(40123);
    state.stage = p1::Stage::Sweep;
    state.position = 4;
    state.lockedMask = 0x0f;
    state.pin = {0x12, 0x34, 0x56, 0x78, 0, 0};
    state.sweepNextIndex = 8077;
    state.inFlightSweepIndex = 8077;
    state.activeElapsedUs = 987654321;
    expect(journal.save(state), "B4/B5 sweep checkpoint saves");
    p1::Checkpoint loaded;
    p1::FramJournal resumed(memory);
    expect(resumed.load(loaded) == p1::LoadStatus::Loaded &&
           loaded.sweepNextIndex == 8077 &&
           loaded.inFlightSweepIndex == 8077 &&
           loaded.sweepSeed == state.sweepSeed &&
           loaded.activeElapsedUs == 987654321,
           "sweep resumes at exact durable/in-flight pair and total elapsed");
}

} // namespace

int main() {
    testBlankRoundTripAndIsolation();
    testTornWriteAndCrcFallback();
    testResetCorruptionAndValidation();
    testSweepResume();
    if (failures) return 1;
    std::puts("P1 isolated FRAM journal: OK");
    return 0;
}
