// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p1_alt_rank.hpp"
#include "p2_fram_journal.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace p1_s3 {

// P3 retest ends at 0x7900. The two P1S3 slots occupy only the final
// 1,792 bytes of the MB85RC256V; P2 remains at 0x5000..0x5fff. The newer
// P1S5 profile overlaps these addresses. P1FramOwner must be checked before
// clearing or writing this legacy profile.
constexpr uint16_t Slot0 = 0x7900;
constexpr uint16_t SlotBytes = 0x0380;
constexpr uint16_t Slot1 = Slot0 + SlotBytes;
constexpr uint16_t End = Slot1 + SlotBytes;
constexpr uint8_t Commit = 0xa7;
constexpr uint8_t Version = 2;
constexpr uint8_t LegacyVersion = 1;
constexpr uint32_t Magic = 0x33533150u; // P1S3, little endian.
constexpr char ProfileId[] = "P1-S3-ACK80";
// Bump TimingPolicyVersion when the timing feature, filler, scoring, or
// candidate schedule changes. Old checkpoints must not cross search profiles.
constexpr uint8_t TimingPolicyVersion = 1;
constexpr uint32_t profileFingerprint() {
    uint32_t value = 2166136261u;
    const uint8_t prefix[] = {'P', '1', 'S', '3', 'A', 'C', 'K', '8', '0',
                              TimingPolicyVersion};
    for (uint8_t byte : prefix) value = (value ^ byte) * 16777619u;
    for (uint8_t range : p1_alt::RankRanges)
        value = (value ^ range) * 16777619u;
    for (uint16_t samples : p1_alt::RankSamples) {
        value = (value ^ static_cast<uint8_t>(samples)) * 16777619u;
        value = (value ^ static_cast<uint8_t>(samples >> 8)) * 16777619u;
    }
    return value;
}
constexpr uint32_t ProfileFingerprint = profileFingerprint();
constexpr std::size_t HeaderBytes = 24;
constexpr std::size_t LegacyPayloadBytes = 1 + 4 + 18 + 6 + 6 + 8 + 8 + 8 +
                                           1 + 1 + 100 + 100 + 4 + 1;
constexpr std::size_t PayloadBytes = LegacyPayloadBytes + 4;
static_assert(Slot0 >= 0x7900 && End == 0x8000);
static_assert(Slot0 >= 0x6000 && Slot0 >= 0x6100 + 64 * 2 * 48);
static_assert(HeaderBytes + PayloadBytes < SlotBytes);

struct Record {
    p1_alt::ResumePoint point{};
    char module[18]{}; // Exact user-assigned 17-character physical token.
    uint32_t sessionId = 0; // New on fresh start; required on every resume.
    uint64_t activeElapsedUs = 0;
    bool knownPart = false;
    bool shuffleOverridden = false;
};

enum class LoadStatus : uint8_t { Empty, Loaded, Legacy, Corrupt, Unavailable };

inline bool validModule(const char module[18]) {
    if (!module || module[17] != 0) return false;
    bool terminated = false;
    unsigned length = 0;
    for (unsigned i = 0; i < 17; ++i) {
        const char c = module[i];
        if (!c) { terminated = true; continue; }
        if (terminated) return false;
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) return false;
        ++length;
    }
    return length != 0;
}

inline bool validLegacyRecord(const Record &record) {
    return validModule(record.module) &&
           p1_alt::validResumePoint(record.point);
}
inline bool validRecord(const Record &record) {
    return record.sessionId != 0 && validLegacyRecord(record);
}
// The positive trial may land in any search phase. The bound NVS commit is
// the durable Found marker; the last FRAM phase does not constrain recovery.
inline bool mayHydrateVerifiedPin(const Record &record) {
    return validRecord(record) &&
           (record.point.phase == p1_alt::Phase::Rank ||
            record.point.phase == p1_alt::Phase::B3Order ||
            record.point.phase == p1_alt::Phase::Sweep);
}
inline bool resumeMatches(const Record &record, uint32_t livePart,
                          const char *module, uint32_t sessionId) {
    return validRecord(record) && livePart != 0 && module != nullptr &&
           sessionId != 0 && record.point.livePart == livePart &&
           record.sessionId == sessionId &&
           std::strcmp(record.module, module) == 0;
}

namespace detail {
using Header = std::array<uint8_t, HeaderBytes>;
using Payload = std::array<uint8_t, PayloadBytes>;

inline void put32(uint8_t *at, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) at[i] = static_cast<uint8_t>(value >> (8 * i));
}
inline void put64(uint8_t *at, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) at[i] = static_cast<uint8_t>(value >> (8 * i));
}
inline uint32_t get32(const uint8_t *at) {
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value |= uint32_t(at[i]) << (8 * i);
    return value;
}
inline uint64_t get64(const uint8_t *at) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= uint64_t(at[i]) << (8 * i);
    return value;
}
inline uint32_t crcByte(uint32_t crc, uint8_t byte) {
    crc ^= byte;
    for (unsigned bit = 0; bit < 8; ++bit)
        crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    return crc;
}
inline uint32_t crc(const Header &header, const Payload &payload,
                    std::size_t count = PayloadBytes) {
    uint32_t value = 0xffffffffu;
    for (unsigned i = 1; i < 16; ++i) value = crcByte(value, header[i]);
    for (unsigned i = 20; i < 24; ++i) value = crcByte(value, header[i]);
    for (std::size_t i = 0; i < count; ++i)
        value = crcByte(value, payload[i]);
    return ~value;
}

inline Payload encode(const Record &record) {
    Payload out{};
    std::size_t at = 0;
    out[at++] = static_cast<uint8_t>(record.point.phase);
    put32(out.data() + at, record.point.livePart); at += 4;
    std::memcpy(out.data() + at, record.module, 18); at += 18;
    std::memcpy(out.data() + at, record.point.shuffle.data(), 6); at += 6;
    std::memcpy(out.data() + at, record.point.logical.data(), 6); at += 6;
    put64(out.data() + at, record.point.randomState); at += 8;
    put64(out.data() + at, record.point.probes); at += 8;
    put64(out.data() + at, record.activeElapsedUs); at += 8;
    out[at++] = record.point.position;
    out[at++] = record.point.round;
    std::memcpy(out.data() + at, record.point.order.data(), 100); at += 100;
    std::memcpy(out.data() + at, record.point.b3Order.data(), 100); at += 100;
    put32(out.data() + at, record.point.sweepIndex); at += 4;
    out[at++] = static_cast<uint8_t>((record.knownPart ? 1u : 0u) |
                                     (record.shuffleOverridden ? 2u : 0u));
    put32(out.data() + at, record.sessionId); at += 4;
    (void)at;
    return out;
}

inline bool decode(const Payload &in, Record &record, bool legacy = false) {
    std::size_t at = 0;
    record = Record{};
    record.point.phase = static_cast<p1_alt::Phase>(in[at++]);
    record.point.livePart = get32(in.data() + at); at += 4;
    std::memcpy(record.module, in.data() + at, 18); at += 18;
    std::memcpy(record.point.shuffle.data(), in.data() + at, 6); at += 6;
    std::memcpy(record.point.logical.data(), in.data() + at, 6); at += 6;
    record.point.randomState = get64(in.data() + at); at += 8;
    record.point.probes = get64(in.data() + at); at += 8;
    record.activeElapsedUs = get64(in.data() + at); at += 8;
    record.point.position = in[at++];
    record.point.round = in[at++];
    std::memcpy(record.point.order.data(), in.data() + at, 100); at += 100;
    std::memcpy(record.point.b3Order.data(), in.data() + at, 100); at += 100;
    record.point.sweepIndex = get32(in.data() + at); at += 4;
    const uint8_t flags = in[at++];
    if (flags & ~3u) return false;
    record.knownPart = (flags & 1u) != 0;
    record.shuffleOverridden = (flags & 2u) != 0;
    if (legacy)
        return at == LegacyPayloadBytes && validLegacyRecord(record);
    record.sessionId = get32(in.data() + at); at += 4;
    return at == PayloadBytes && validRecord(record);
}

enum class SlotStatus : uint8_t { Blank, Valid, Legacy, Invalid, ReadFailed };
struct Slot {
    SlotStatus status = SlotStatus::ReadFailed;
    uint64_t generation = 0;
    Record record{};
};

inline bool blank(const Header &header) {
    bool zeros = true, erased = true;
    for (uint8_t byte : header) {
        zeros &= byte == 0;
        erased &= byte == 0xff;
    }
    return zeros || erased;
}
inline uint16_t base(unsigned slot) { return slot ? Slot1 : Slot0; }

inline Slot readSlot(p2::FramBytes &bytes, unsigned slot) {
    Slot result{};
    Header header{};
    const uint16_t address = base(slot);
    if (!bytes.read(address, header.data(), header.size())) return result;
    if (blank(header)) { result.status = SlotStatus::Blank; return result; }
    result.status = SlotStatus::Invalid;
    const bool legacy = header[5] == LegacyVersion;
    const std::size_t payload_bytes = legacy ? LegacyPayloadBytes : PayloadBytes;
    if (header[0] != Commit || get32(header.data() + 1) != Magic ||
        (header[5] != Version && !legacy) ||
        header[6] != uint8_t(payload_bytes) ||
        header[7] != uint8_t(payload_bytes >> 8) ||
        get32(header.data() + 20) != ProfileFingerprint) return result;
    Payload payload{};
    if (!bytes.read(static_cast<uint16_t>(address + HeaderBytes),
                    payload.data(), payload_bytes)) {
        result.status = SlotStatus::ReadFailed;
        return result;
    }
    if (get32(header.data() + 16) != crc(header, payload, payload_bytes) ||
        !decode(payload, result.record, legacy)) return result;
    result.status = legacy ? SlotStatus::Legacy : SlotStatus::Valid;
    result.generation = get64(header.data() + 8);
    return result;
}
} // namespace detail

class Journal {
public:
    explicit Journal(p2::FramBytes &bytes) : bytes_(bytes) {}
    uint64_t generation() const { return generation_; }

    LoadStatus load(Record &record) {
        const detail::Slot a = detail::readSlot(bytes_, 0);
        const detail::Slot b = detail::readSlot(bytes_, 1);
        initialized_ = a.status != detail::SlotStatus::ReadFailed &&
                       b.status != detail::SlotStatus::ReadFailed;
        corrupt_ = false;
        legacy_ = false;
        active_ = -1;
        generation_ = 0;
        if (!initialized_) return LoadStatus::Unavailable;
        const bool valid_a = a.status == detail::SlotStatus::Valid;
        const bool valid_b = b.status == detail::SlotStatus::Valid;
        if (valid_a && valid_b && a.generation == b.generation) {
            corrupt_ = true;
            return LoadStatus::Corrupt;
        }
        if (valid_a || valid_b) {
            const bool choose_b = valid_b &&
                    (!valid_a || b.generation > a.generation);
            const detail::Slot &chosen = choose_b ? b : a;
            active_ = choose_b ? 1 : 0;
            generation_ = chosen.generation;
            record = chosen.record;
            return LoadStatus::Loaded;
        }
        const bool legacy_a = a.status == detail::SlotStatus::Legacy;
        const bool legacy_b = b.status == detail::SlotStatus::Legacy;
        if (legacy_a || legacy_b) {
            const bool choose_b = legacy_b &&
                    (!legacy_a || b.generation > a.generation);
            const detail::Slot &chosen = choose_b ? b : a;
            generation_ = chosen.generation;
            record = chosen.record;
            legacy_ = true;
            // A v1 record can be inspected before explicit reset, but has no
            // session binding and must never be resumed or silently rewritten.
            return LoadStatus::Legacy;
        }
        if (a.status == detail::SlotStatus::Blank &&
            b.status == detail::SlotStatus::Blank) return LoadStatus::Empty;
        corrupt_ = true;
        return LoadStatus::Corrupt;
    }

    bool save(const Record &record) {
        if (!validRecord(record)) return false;
        if (!initialized_) {
            Record existing{};
            const LoadStatus status = load(existing);
            if (status != LoadStatus::Loaded && status != LoadStatus::Empty)
                return false;
        }
        if (corrupt_ || legacy_ || generation_ == UINT64_MAX) return false;
        const unsigned target = active_ == 0 ? 1u : 0u;
        const uint16_t address = detail::base(target);
        const detail::Payload payload = detail::encode(record);
        detail::Header header{};
        detail::put32(header.data() + 1, Magic);
        header[5] = Version;
        header[6] = static_cast<uint8_t>(PayloadBytes);
        header[7] = static_cast<uint8_t>(PayloadBytes >> 8);
        detail::put64(header.data() + 8, generation_ + 1);
        detail::put32(header.data() + 20, ProfileFingerprint);
        detail::put32(header.data() + 16, detail::crc(header, payload));
        const uint8_t invalid = 0;
        if (!bytes_.write(address, &invalid, 1) ||
            !bytes_.write(static_cast<uint16_t>(address + 1),
                          header.data() + 1, HeaderBytes - 1) ||
            !bytes_.write(static_cast<uint16_t>(address + HeaderBytes),
                          payload.data(), payload.size())) return false;
        detail::Header checked_header{};
        detail::Payload checked_payload{};
        if (!bytes_.read(static_cast<uint16_t>(address + 1),
                         checked_header.data() + 1, HeaderBytes - 1) ||
            !bytes_.read(static_cast<uint16_t>(address + HeaderBytes),
                         checked_payload.data(), checked_payload.size()) ||
            !std::equal(header.begin() + 1, header.end(),
                        checked_header.begin() + 1) ||
            checked_payload != payload ||
            !bytes_.write(address, &Commit, 1)) return false;
        const detail::Slot committed = detail::readSlot(bytes_, target);
        if (committed.status != detail::SlotStatus::Valid ||
            committed.generation != generation_ + 1) return false;
        active_ = static_cast<int8_t>(target);
        ++generation_;
        return true;
    }

    bool clear() {
        const uint8_t invalid = 0;
        if (!bytes_.write(Slot0, &invalid, 1) ||
            !bytes_.write(Slot1, &invalid, 1)) return false;
        std::array<uint8_t, 64> zeros{};
        std::array<uint8_t, 64> readback{};
        for (uint32_t at = Slot0; at < End; at += zeros.size()) {
            if (!bytes_.write(static_cast<uint16_t>(at), zeros.data(),
                              zeros.size()) ||
                !bytes_.read(static_cast<uint16_t>(at), readback.data(),
                             readback.size()) || readback != zeros) return false;
        }
        initialized_ = true;
        corrupt_ = false;
        legacy_ = false;
        active_ = -1;
        generation_ = 0;
        return true;
    }

private:
    p2::FramBytes &bytes_;
    bool initialized_ = false;
    bool corrupt_ = false;
    bool legacy_ = false;
    int8_t active_ = -1;
    uint64_t generation_ = 0;
};

} // namespace p1_s3
