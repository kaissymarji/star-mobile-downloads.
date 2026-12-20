// SPDX-License-Identifier: GPL-3.0-only
#include "E2Store.h"
#include "CemCore.h"
#include <string.h>

namespace e2 {
static constexpr uint32_t Magic = 0x33453243u; // C2E3, versioned by magic

bool Store::validRecord(const Record &r) const {
    return r.magic == Magic && r.next <= Segments && r.vin[17] == 0 &&
           cem::validVin(r.vin) &&
           r.crc == cem::crc32(reinterpret_cast<const uint8_t *>(&r),
                                offsetof(Record, crc));
}

bool Store::verifyData(const Record &r) {
    for (int segment = 0; segment < r.next; ++segment) {
        const size_t length = FrameCount[segment] * 4u;
        const uint16_t address = DataAddress + StartFrame[segment] * 4u;
        // Use the existing CRC function on a whole segment to avoid a second CRC dialect.
        uint8_t segmentBytes[2048];
        if (!bytes_.read(address, segmentBytes, length)) return false;
        if (cem::crc32(segmentBytes, length) != r.segmentCrc[segment]) return false;
    }
    return true;
}

bool Store::load() {
    Record a = {}, b = {};
    const bool hasA = bytes_.read(MetaA, reinterpret_cast<uint8_t *>(&a), sizeof(a)) && validRecord(a);
    const bool hasB = bytes_.read(MetaB, reinterpret_cast<uint8_t *>(&b), sizeof(b)) && validRecord(b);
    if (!hasA && !hasB) { valid_ = false; return true; }
    const bool useA = hasA && (!hasB || int32_t(a.seq - b.seq) > 0);
    record_ = useA ? a : b;
    active_ = useA ? MetaA : MetaB;
    valid_ = verifyData(record_);
    return valid_; // Corrupted committed data is an error, never silently retried.
}

bool Store::commit(Record next) {
    next.magic = Magic;
    next.seq = valid_ ? record_.seq + 1u : 1u;
    next.crc = cem::crc32(reinterpret_cast<const uint8_t *>(&next),
                          offsetof(Record, crc));
    const uint16_t target = active_ == MetaA ? MetaB : MetaA;
    Record readback = {};
    if (!bytes_.write(target, reinterpret_cast<const uint8_t *>(&next), sizeof(next)) ||
        !bytes_.read(target, reinterpret_cast<uint8_t *>(&readback), sizeof(readback)) ||
        memcmp(&next, &readback, sizeof(next)) != 0 || !validRecord(readback)) return false;
    record_ = next;
    active_ = target;
    valid_ = true;
    return true;
}

bool Store::matches(const char vin[18], const uint8_t pinHash[32]) const {
    return valid_ && vin && pinHash && memcmp(record_.vin, vin, 18) == 0 &&
           memcmp(record_.pinHash, pinHash, 32) == 0;
}

bool Store::bind(const char vin[18], const uint8_t pinHash[32]) {
    if (!vin || !pinHash || !cem::validVin(vin)) return false;
    if (matches(vin, pinHash)) return true;
    Record fresh = {};
    memcpy(fresh.vin, vin, 18);
    memcpy(fresh.pinHash, pinHash, 32);
    return commit(fresh);
}

bool Store::append(int segment, const uint8_t *data, size_t length) {
    if (!valid_ || !data || segment != record_.next || segment < 0 || segment >= Segments ||
        length != FrameCount[segment] * 4u) return false;
    const uint16_t address = DataAddress + StartFrame[segment] * 4u;
    uint8_t readback[2048];
    if (!bytes_.write(address, data, length) ||
        !bytes_.read(address, readback, length) || memcmp(readback, data, length) != 0)
        return false;
    Record updated = record_;
    updated.segmentCrc[segment] = cem::crc32(data, length);
    updated.next = segment + 1;
    return commit(updated);
}

bool Store::image(uint8_t out[ImageBytes]) {
    return out && valid_ && record_.next == Segments && verifyData(record_) &&
           bytes_.read(DataAddress, out, ImageBytes);
}
}
