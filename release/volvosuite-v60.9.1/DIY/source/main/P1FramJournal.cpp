// SPDX-License-Identifier: GPL-3.0-only
#include "P1FramJournal.h"
#include "E2Store.h"
#include "P3Retest.h"
#include "p2_fram_journal.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace p1 {
namespace {

static_assert(JournalSlot0 >= e2::Store::MetaB + 128);
static_assert(JournalEndExclusive <= p2::kP2JournalSlot0);
static_assert(JournalEndExclusive <= p3_retest::Marker::SlotA);

constexpr uint8_t Commit = 0xa5;
constexpr uint8_t Version = 1;
constexpr std::size_t HeaderBytes = 20;
constexpr std::size_t PayloadBytes =
        4 + 18 + 4 + 6 + 2 + 4 + 2 + 8 + 1 + 8 + 4 + 4 + 8 +
        4 + 4 + 8 + 8 + 1 + 6 + 4 + 4 +
        RankCandidates * (4 + 4 + 2 + 1) + 4 * RankCandidates;
static_assert(HeaderBytes + PayloadBytes < JournalSlotBytes);

using Header = std::array<uint8_t, HeaderBytes>;
using Payload = std::array<uint8_t, PayloadBytes>;

uint16_t slotAddress(unsigned slot) {
    return slot == 0 ? JournalSlot0 : JournalSlot1;
}

void put8(Payload &bytes, std::size_t &at, uint8_t value) {
    bytes[at++] = value;
}
void put16(Payload &bytes, std::size_t &at, uint16_t value) {
    put8(bytes, at, static_cast<uint8_t>(value));
    put8(bytes, at, static_cast<uint8_t>(value >> 8));
}
void put32(Payload &bytes, std::size_t &at, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) put8(bytes, at, static_cast<uint8_t>(value >> (i * 8)));
}
void put64(Payload &bytes, std::size_t &at, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) put8(bytes, at, static_cast<uint8_t>(value >> (i * 8)));
}
uint8_t get8(const Payload &bytes, std::size_t &at) {
    return bytes[at++];
}
uint16_t get16(const Payload &bytes, std::size_t &at) {
    uint16_t value = get8(bytes, at);
    value |= static_cast<uint16_t>(get8(bytes, at)) << 8;
    return value;
}
uint32_t get32(const Payload &bytes, std::size_t &at) {
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value |= static_cast<uint32_t>(get8(bytes, at)) << (i * 8);
    return value;
}
uint64_t get64(const Payload &bytes, std::size_t &at) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= static_cast<uint64_t>(get8(bytes, at)) << (i * 8);
    return value;
}

Payload encode(const Checkpoint &state) {
    Payload bytes{};
    std::size_t at = 0;
    put32(bytes, at, state.part);
    for (char c : state.moduleLabel) put8(bytes, at, static_cast<uint8_t>(c));
    put32(bytes, at, state.configFingerprint);
    put8(bytes, at, static_cast<uint8_t>(state.stage));
    put8(bytes, at, state.position);
    put8(bytes, at, state.rankRound);
    put16(bytes, at, state.rankBlock);
    put8(bytes, at, state.nextCandidate);
    put8(bytes, at, state.lockedMask);
    put8(bytes, at, state.verified ? 1 : 0);
    put8(bytes, at, state.rankReference);
    put8(bytes, at, state.validationPass);
    put8(bytes, at, state.validationCursor);
    put8(bytes, at, state.validationCandidate);
    put16(bytes, at, state.validationPairs);
    put64(bytes, at, static_cast<uint64_t>(state.validationLlr));
    put8(bytes, at, state.backtrackDepth);
    put64(bytes, at, state.rngState);
    for (uint8_t value : state.backtrackCursor) put8(bytes, at, value);
    for (uint8_t value : state.backtrackPass) put8(bytes, at, value);
    put64(bytes, at, state.sweepSeed);
    put32(bytes, at, state.sweepNextIndex);
    put32(bytes, at, state.inFlightSweepIndex);
    put64(bytes, at, state.attempts);
    put64(bytes, at, state.activeElapsedUs);
    put8(bytes, at, state.elapsedKnown ? 1 : 0);
    for (uint8_t value : state.pin) put8(bytes, at, value);
    for (uint8_t value : state.rankLockStreak) put8(bytes, at, value);
    for (uint8_t value : state.rankConfidencePct) put8(bytes, at, value);
    for (int32_t sum : state.rankDeltaSumTicks100ns)
        put32(bytes, at, static_cast<uint32_t>(sum));
    for (uint32_t square : state.rankSumSquares4Us2)
        put32(bytes, at, square);
    for (uint16_t count : state.rankSamples) put16(bytes, at, count);
    for (uint8_t value : state.rankOrder) put8(bytes, at, value);
    for (const auto &order : state.backtrackOrder)
        for (uint8_t value : order) put8(bytes, at, value);
    (void)at; // PayloadBytes is the fixed wire size; host tests round-trip it.
    return bytes;
}

Checkpoint decode(const Payload &bytes) {
    Checkpoint state;
    std::size_t at = 0;
    state.part = get32(bytes, at);
    for (char &c : state.moduleLabel) c = static_cast<char>(get8(bytes, at));
    state.configFingerprint = get32(bytes, at);
    state.stage = static_cast<Stage>(get8(bytes, at));
    state.position = get8(bytes, at);
    state.rankRound = get8(bytes, at);
    state.rankBlock = get16(bytes, at);
    state.nextCandidate = get8(bytes, at);
    state.lockedMask = get8(bytes, at);
    state.verified = get8(bytes, at) == 1;
    state.rankReference = get8(bytes, at);
    state.validationPass = get8(bytes, at);
    state.validationCursor = get8(bytes, at);
    state.validationCandidate = get8(bytes, at);
    state.validationPairs = get16(bytes, at);
    {
        const uint64_t raw = get64(bytes, at);
        std::memcpy(&state.validationLlr, &raw, sizeof(raw));
    }
    state.backtrackDepth = get8(bytes, at);
    state.rngState = get64(bytes, at);
    for (uint8_t &value : state.backtrackCursor) value = get8(bytes, at);
    for (uint8_t &value : state.backtrackPass) value = get8(bytes, at);
    state.sweepSeed = get64(bytes, at);
    state.sweepNextIndex = get32(bytes, at);
    state.inFlightSweepIndex = get32(bytes, at);
    state.attempts = get64(bytes, at);
    state.activeElapsedUs = get64(bytes, at);
    state.elapsedKnown = get8(bytes, at) == 1;
    for (uint8_t &value : state.pin) value = get8(bytes, at);
    for (uint8_t &value : state.rankLockStreak) value = get8(bytes, at);
    for (uint8_t &value : state.rankConfidencePct) value = get8(bytes, at);
    for (int32_t &sum : state.rankDeltaSumTicks100ns) {
        const uint32_t raw = get32(bytes, at);
        std::memcpy(&sum, &raw, sizeof(sum));
    }
    for (uint32_t &square : state.rankSumSquares4Us2)
        square = get32(bytes, at);
    for (uint16_t &count : state.rankSamples) count = get16(bytes, at);
    for (uint8_t &value : state.rankOrder) value = get8(bytes, at);
    for (auto &order : state.backtrackOrder)
        for (uint8_t &value : order) value = get8(bytes, at);
    (void)at;
    return state;
}

uint32_t crcByte(uint32_t crc, uint8_t value) {
    crc ^= value;
    for (unsigned i = 0; i < 8; ++i)
        crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    return crc;
}

uint32_t recordCrc(const Header &header, const Payload &payload) {
    uint32_t crc = 0xffffffffu;
    for (std::size_t i = 1; i < 16; ++i) crc = crcByte(crc, header[i]);
    for (uint8_t value : payload) crc = crcByte(crc, value);
    return ~crc;
}

Header makeHeader(uint64_t generation, const Payload &payload) {
    Header header{};
    header[1] = 'P'; header[2] = '1'; header[3] = 'J'; header[4] = 'R';
    header[5] = Version;
    header[6] = static_cast<uint8_t>(PayloadBytes);
    header[7] = static_cast<uint8_t>(PayloadBytes >> 8);
    for (unsigned i = 0; i < 8; ++i)
        header[8 + i] = static_cast<uint8_t>(generation >> (i * 8));
    const uint32_t crc = recordCrc(header, payload);
    for (unsigned i = 0; i < 4; ++i)
        header[16 + i] = static_cast<uint8_t>(crc >> (i * 8));
    return header;
}

uint64_t headerGeneration(const Header &header) {
    uint64_t generation = 0;
    for (unsigned i = 0; i < 8; ++i)
        generation |= static_cast<uint64_t>(header[8 + i]) << (i * 8);
    return generation;
}

uint32_t headerCrc(const Header &header) {
    uint32_t crc = 0;
    for (unsigned i = 0; i < 4; ++i)
        crc |= static_cast<uint32_t>(header[16 + i]) << (i * 8);
    return crc;
}

bool blankHeader(const Header &header) {
    return std::all_of(header.begin(), header.end(),
                       [](uint8_t value) { return value == 0xff; }) ||
           std::all_of(header.begin(), header.end(),
                       [](uint8_t value) { return value == 0; });
}

struct SlotInfo {
    bool valid = false;
    bool blank = false;
    bool ioError = false;
    uint64_t generation = 0;
};

SlotInfo inspectSlot(cem::ByteStore &bytes, unsigned slot) {
    SlotInfo info;
    Header header{};
    const uint16_t base = slotAddress(slot);
    if (!bytes.read(base, header.data(), header.size())) {
        info.ioError = true;
        return info;
    }
    if (blankHeader(header)) {
        info.blank = true;
        return info;
    }
    if (header[0] != Commit || header[1] != 'P' || header[2] != '1' ||
        header[3] != 'J' || header[4] != 'R' || header[5] != Version ||
        header[6] != static_cast<uint8_t>(PayloadBytes) ||
        header[7] != static_cast<uint8_t>(PayloadBytes >> 8)) return info;
    Payload payload{};
    if (!bytes.read(static_cast<uint16_t>(base + HeaderBytes),
                    payload.data(), payload.size())) {
        info.ioError = true;
        return info;
    }
    if (recordCrc(header, payload) != headerCrc(header) ||
        !validCheckpoint(decode(payload))) return info;
    info.valid = true;
    info.generation = headerGeneration(header);
    return info;
}

} // namespace

bool validCheckpoint(const Checkpoint &state) {
    if (state.stage > Stage::Backtrack || state.position > 4 ||
        state.rankBlock > 5000 ||
        state.nextCandidate > RankCandidates ||
        (state.lockedMask & 0xf0u) != 0 ||
        state.rankReference >= RankCandidates ||
        state.validationCandidate >= RankCandidates ||
        state.validationCursor > RankCandidates ||
        state.backtrackDepth > 3 ||
        state.sweepNextIndex > 10000 ||
        (state.inFlightSweepIndex != NoSweepIndex &&
         state.inFlightSweepIndex >= 10000)) return false;
    if (state.stage == Stage::Rank && state.position >= 4) return false;
    if (state.stage == Stage::Sweep && state.position != 4) return false;
    if (state.verified != (state.stage == Stage::Complete)) return false;
    if (state.stage == Stage::Idle) {
        if (state.part != 0) return false;
    } else {
        if (state.part == 0 || state.moduleLabel[0] == 0 ||
            std::memchr(state.moduleLabel, 0,
                        sizeof(state.moduleLabel)) == nullptr) return false;
    }
    for (uint8_t value : state.pin)
        if ((value >> 4) > 9 || (value & 0x0f) > 9) return false;
    for (uint8_t pct : state.rankConfidencePct)
        if (pct > 100) return false;
    for (uint8_t cursor : state.backtrackCursor)
        if (cursor > RankCandidates) return false;
    for (std::size_t i = 0; i < RankCandidates; ++i) {
        const uint16_t samples = state.rankSamples[i];
        if (samples > MaxRankPairsPerCandidate ||
            static_cast<int64_t>(state.rankDeltaSumTicks100ns[i]) <
                    -static_cast<int64_t>(samples) * MaxPairDeltaTicks100ns ||
            static_cast<int64_t>(state.rankDeltaSumTicks100ns[i]) >
                    static_cast<int64_t>(samples) * MaxPairDeltaTicks100ns ||
            static_cast<uint64_t>(state.rankSumSquares4Us2[i]) >
                    static_cast<uint64_t>(samples) * MaxPairSquare4Us2)
            return false;
    }
    const auto validOrder = [](const std::array<uint8_t, RankCandidates> &order) {
        bool seen[RankCandidates] = {};
        for (uint8_t value : order) {
            if (value >= RankCandidates || seen[value]) return false;
            seen[value] = true;
        }
        return true;
    };
    if (!validOrder(state.rankOrder)) return false;
    for (const auto &order : state.backtrackOrder)
        if (!validOrder(order)) return false;
    return true;
}

bool matchesPart(const Checkpoint &state, uint32_t livePart) {
    return validCheckpoint(state) && state.stage != Stage::Idle &&
           livePart != 0 && state.part == livePart;
}

LoadStatus FramJournal::load(Checkpoint &state) {
    const SlotInfo a = inspectSlot(bytes_, 0);
    const SlotInfo b = inspectSlot(bytes_, 1);
    if (a.ioError || b.ioError) {
        initialized_ = false;
        return LoadStatus::IoError;
    }
    if (!a.valid && !b.valid) {
        state = Checkpoint{};
        initialized_ = true;
        activeSlot_ = -1;
        generation_ = 0;
        boundPart_ = 0;
        corrupt_ = !(a.blank && b.blank);
        return corrupt_ ? LoadStatus::Corrupt : LoadStatus::Empty;
    }
    const unsigned chosen = !a.valid ? 1 : !b.valid ? 0 :
            static_cast<int64_t>(a.generation - b.generation) > 0 ? 0 : 1;
    Payload payload{};
    if (!bytes_.read(static_cast<uint16_t>(slotAddress(chosen) + HeaderBytes),
                     payload.data(), payload.size())) {
        initialized_ = false;
        return LoadStatus::IoError;
    }
    state = decode(payload);
    initialized_ = true;
    corrupt_ = false;
    activeSlot_ = static_cast<int8_t>(chosen);
    generation_ = chosen == 0 ? a.generation : b.generation;
    boundPart_ = state.part;
    return LoadStatus::Loaded;
}

bool FramJournal::save(const Checkpoint &state) {
    if (!validCheckpoint(state)) return false;
    if (corrupt_) return false;
    if (!initialized_) {
        Checkpoint old;
        const LoadStatus status = load(old);
        if (status == LoadStatus::Corrupt || status == LoadStatus::IoError)
            return false;
    }
    if (boundPart_ != 0 && state.part != boundPart_ && !explicitReset_)
        return false;
    const unsigned slot = activeSlot_ == 0 ? 1 : 0;
    const uint16_t base = slotAddress(slot);
    const Payload payload = encode(state);
    const Header header = makeHeader(generation_ + 1, payload);
    const uint8_t invalid = 0;
    if (!bytes_.write(base, &invalid, 1) ||
        !bytes_.write(static_cast<uint16_t>(base + 1),
                      header.data() + 1, header.size() - 1) ||
        !bytes_.write(static_cast<uint16_t>(base + HeaderBytes),
                      payload.data(), payload.size())) {
        initialized_ = false;
        return false;
    }
    Header checkHeader{};
    if (!bytes_.read(base, checkHeader.data(), checkHeader.size()) ||
        checkHeader != header) {
        initialized_ = false;
        return false;
    }
    std::array<uint8_t, 64> check{};
    for (std::size_t at = 0; at < payload.size(); at += check.size()) {
        const std::size_t count = std::min(check.size(), payload.size() - at);
        if (!bytes_.read(static_cast<uint16_t>(base + HeaderBytes + at),
                         check.data(), count) ||
            std::memcmp(check.data(), payload.data() + at, count) != 0) {
            initialized_ = false;
            return false;
        }
    }
    if (!bytes_.write(base, &Commit, 1)) {
        initialized_ = false;
        return false;
    }
    uint8_t marker = 0;
    if (!bytes_.read(base, &marker, 1) || marker != Commit) {
        initialized_ = false;
        return false;
    }
    activeSlot_ = static_cast<int8_t>(slot);
    generation_ += 1;
    boundPart_ = state.part;
    return true;
}

bool FramJournal::reset() {
    if (!initialized_) {
        Checkpoint old;
        const LoadStatus status = load(old);
        if (status == LoadStatus::IoError) return false;
    }
    if (corrupt_) {
        // Only an explicit reset may replace a P1 region with no valid slot.
        corrupt_ = false;
        initialized_ = true;
        activeSlot_ = -1;
        generation_ = 0;
        boundPart_ = 0;
    }
    explicitReset_ = true;
    const bool saved = save(Checkpoint{});
    explicitReset_ = false;
    return saved;
}

} // namespace p1
