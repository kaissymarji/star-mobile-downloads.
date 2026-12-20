// SPDX-License-Identifier: GPL-3.0-only
#include "P1S3Journal.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>

namespace {
struct MockFram final : p2::FramBytes {
    std::array<uint8_t, 0x8000> data{};
    int failWriteAt = -1;
    int writeCount = 0;
    bool failRead = false;
    MockFram() { data.fill(0xff); }
    bool read(uint16_t address, uint8_t *out, std::size_t count) override {
        if (failRead || !out || uint32_t(address) + count > data.size())
            return false;
        std::memcpy(out, data.data() + address, count);
        return true;
    }
    bool write(uint16_t address, const uint8_t *in,
               std::size_t count) override {
        if (!in || uint32_t(address) + count > data.size() ||
            (failWriteAt >= 0 && writeCount++ == failWriteAt)) return false;
        std::memcpy(data.data() + address, in, count);
        return true;
    }
};

p1_s3::Record initialRecord() {
    p1_alt::Engine engine(1u, p1_alt::ShuffledOrder245031, 1234567);
    p1_s3::Record record{};
    assert(engine.exportCheckpoint(record.point));
    std::memcpy(record.module, "P1-0000000001-001", 18);
    record.sessionId = 0x73514a27u;
    record.knownPart = false;
    return record;
}
} // namespace

int main() {
    MockFram fram;
    fram.data[0x4100] = 0x11; // Cleared legacy P1JR area.
    fram.data[0x5000] = 0x22; // P2.
    fram.data[0x6100] = 0x33; // P3 retest.
    p1_s3::Journal journal(fram);
    p1_s3::Record loaded{};
    assert(journal.load(loaded) == p1_s3::LoadStatus::Empty);
    const p1_s3::Record first = initialRecord();
    assert(p1_s3::validRecord(first));
    assert(p1_s3::mayHydrateVerifiedPin(first)); // Rank positive.
    assert(journal.save(first));
    assert(journal.load(loaded) == p1_s3::LoadStatus::Loaded);
    assert(loaded.point.livePart == 1u);
    assert(loaded.sessionId == first.sessionId);
    assert(loaded.point.probes == 0 && loaded.point.shuffle ==
           p1_alt::ShuffledOrder245031);
    assert(std::strcmp(loaded.module, first.module) == 0);
    assert(p1_s3::resumeMatches(loaded, 1u, first.module, first.sessionId));
    assert(!p1_s3::resumeMatches(loaded, 1u, first.module,
                                  first.sessionId + 1u));
    assert(!p1_s3::resumeMatches(loaded, 2u, first.module, first.sessionId));
    assert(!p1_s3::resumeMatches(loaded, 1u,
                                  "P1-0000000002-001", first.sessionId));

    p1_s3::Record second = first;
    second.point.phase = p1_alt::Phase::Sweep;
    second.point.position = 3;
    second.point.round = 0;
    second.point.logical[0] = 0x15;
    second.point.logical[1] = 0x54;
    second.point.logical[2] = 0x01;
    second.point.probes = 45764;
    second.point.sweepIndex = 64;
    second.activeElapsedUs = 45000000;
    assert(p1_s3::validRecord(second));
    assert(p1_s3::mayHydrateVerifiedPin(second)); // Sweep positive.
    p1_s3::Record b3_order = first;
    b3_order.point.phase = p1_alt::Phase::B3Order;
    b3_order.point.position = p1_alt::CalculatedBytes;
    b3_order.point.round = 0;
    b3_order.point.probes =
        p1_alt::CalculatedBytes * p1_alt::rankProbesPerPosition();
    assert(p1_s3::mayHydrateVerifiedPin(b3_order)); // B3Order positive.
    b3_order.sessionId = 0; // A legacy/ambiguous record cannot hydrate.
    assert(!p1_s3::mayHydrateVerifiedPin(b3_order));

    // Every interrupted write to the inactive slot retains the old commit.
    for (int cut = 0; cut < 4; ++cut) {
        MockFram interrupted = fram;
        interrupted.failWriteAt = cut;
        interrupted.writeCount = 0;
        p1_s3::Journal before(interrupted);
        assert(before.load(loaded) == p1_s3::LoadStatus::Loaded);
        assert(!before.save(second));
        interrupted.failWriteAt = -1;
        p1_s3::Journal after(interrupted);
        assert(after.load(loaded) == p1_s3::LoadStatus::Loaded);
        assert(loaded.point.probes == first.point.probes);
    }

    assert(journal.save(second));
    assert(journal.load(loaded) == p1_s3::LoadStatus::Loaded);
    assert(loaded.point.sweepIndex == 64 && loaded.point.probes == 45764);
    assert(loaded.activeElapsedUs == 45000000);
    assert(loaded.sessionId == first.sessionId);

    // A corrupt newer slot falls back to the previous CRC-valid generation.
    fram.data[p1_s3::Slot1 + p1_s3::HeaderBytes + 9] ^= 0x40;
    p1_s3::Journal afterCorruption(fram);
    assert(afterCorruption.load(loaded) == p1_s3::LoadStatus::Loaded);
    assert(loaded.point.probes == first.point.probes);
    fram.data[p1_s3::Slot0 + p1_s3::HeaderBytes + 9] ^= 0x20;
    p1_s3::Journal bothCorrupt(fram);
    assert(bothCorrupt.load(loaded) == p1_s3::LoadStatus::Corrupt);
    fram.failRead = true;
    assert(afterCorruption.load(loaded) == p1_s3::LoadStatus::Unavailable);
    fram.failRead = false;

    // Clear is restricted to 0x7900..0x7fff and verifies every byte.
    assert(afterCorruption.clear());
    assert(afterCorruption.load(loaded) == p1_s3::LoadStatus::Empty);
    for (uint32_t address = p1_s3::Slot0; address < p1_s3::End; ++address)
        assert(fram.data[address] == 0);
    assert(fram.data[0x4100] == 0x11);
    assert(fram.data[0x5000] == 0x22);
    assert(fram.data[0x6100] == 0x33);

    // A CRC-valid v1 journal remains readable but has no session ID. It
    // cannot be resumed or silently upgraded into a different CEM session.
    MockFram legacyFram;
    const p1_s3::detail::Payload legacyPayload =
        p1_s3::detail::encode(first);
    p1_s3::detail::Header legacyHeader{};
    legacyHeader[0] = p1_s3::Commit;
    p1_s3::detail::put32(legacyHeader.data() + 1, p1_s3::Magic);
    legacyHeader[5] = p1_s3::LegacyVersion;
    legacyHeader[6] = static_cast<uint8_t>(p1_s3::LegacyPayloadBytes);
    legacyHeader[7] =
        static_cast<uint8_t>(p1_s3::LegacyPayloadBytes >> 8);
    p1_s3::detail::put64(legacyHeader.data() + 8, 1);
    p1_s3::detail::put32(legacyHeader.data() + 20,
                          p1_s3::ProfileFingerprint);
    p1_s3::detail::put32(legacyHeader.data() + 16,
        p1_s3::detail::crc(legacyHeader, legacyPayload,
                            p1_s3::LegacyPayloadBytes));
    std::memcpy(legacyFram.data.data() + p1_s3::Slot0,
                legacyHeader.data(), legacyHeader.size());
    std::memcpy(legacyFram.data.data() + p1_s3::Slot0 +
                    p1_s3::HeaderBytes,
                legacyPayload.data(), p1_s3::LegacyPayloadBytes);
    p1_s3::Journal legacyJournal(legacyFram);
    assert(legacyJournal.load(loaded) == p1_s3::LoadStatus::Legacy);
    assert(loaded.sessionId == 0 && loaded.point.livePart == 1u);
    assert(!p1_s3::resumeMatches(loaded, 1u, first.module,
                                  first.sessionId));
    assert(!legacyJournal.save(first));
    assert(legacyFram.data[p1_s3::Slot0] == p1_s3::Commit);
    assert(legacyJournal.clear()); // Explicit fresh replacement only.
    assert(legacyJournal.load(loaded) == p1_s3::LoadStatus::Empty);
    assert(legacyJournal.save(first));
    assert(legacyJournal.load(loaded) == p1_s3::LoadStatus::Loaded);
    assert(p1_s3::resumeMatches(loaded, 1u, first.module,
                                  first.sessionId));

    p1_alt::Engine rank(2u, p1_alt::IdentityShuffle, 0x55);
    p1_alt::ResumePoint point{};
    assert(rank.exportCheckpoint(point));
    p1_alt::Trial trial{};
    assert(rank.next(trial) && !rank.exportCheckpoint(point));
    assert((rank.observe({true, true, false, 5000})));
    assert(!rank.exportCheckpoint(point)); // One half of a pair is not durable.
    assert(rank.next(trial));
    assert((rank.observe({true, true, false, 5001})));
    assert(!rank.exportCheckpoint(point)); // Partial rank round is replayed.
    // Finish the first 100 x 10 candidate/reference round. Only the exact
    // boundary, with all aggregate scores sorted, becomes resumable.
    for (unsigned request = 2; request < 2000; ++request) {
        assert(rank.next(trial));
        assert((rank.observe({true, true, false, 5000})));
    }
    assert(rank.exportCheckpoint(point));
    assert(point.phase == p1_alt::Phase::Rank && point.round == 1 &&
           point.probes == 2000);
    p1_alt::Engine replayed(2u, p1_alt::IdentityShuffle, 1);
    assert(replayed.restoreCheckpoint(point));
    assert(replayed.state().round == 1 && replayed.state().probes == 2000);
    p1_alt::Trial uninterrupted{};
    p1_alt::Trial restarted{};
    assert(rank.next(uninterrupted));
    assert(replayed.next(restarted));
    assert(uninterrupted.frame == restarted.frame);
    assert(uninterrupted.timed == restarted.timed);
    assert(uninterrupted.phase == restarted.phase);
    p1_alt::Engine wrongPart(1u, p1_alt::IdentityShuffle, 1);
    assert(!wrongPart.restoreCheckpoint(point));

    p1_alt::ResumePoint sweep = first.point;
    sweep.phase = p1_alt::Phase::Sweep;
    sweep.position = 3;
    sweep.sweepIndex = 64;
    sweep.probes = 45764;
    p1_alt::Engine resumed(1u, p1_alt::ShuffledOrder245031, 1);
    assert(resumed.restoreCheckpoint(sweep));
    assert(resumed.next(trial) && trial.phase == p1_alt::Phase::Sweep);
    assert((resumed.observe({true, false, false, 0})));
    assert(resumed.exportCheckpoint(point) && point.sweepIndex == 65);
    sweep.order[0] = sweep.order[1];
    assert(!resumed.restoreCheckpoint(sweep));
}
