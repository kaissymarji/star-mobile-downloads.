// SPDX-License-Identifier: GPL-3.0-only
#include "P3Retest.h"

#include <string.h>

namespace p3_retest {
namespace {

constexpr uint32_t Magic = 0x33545250u; // PRT3, little endian

void put32(uint8_t *out, uint32_t v) {
    out[0] = static_cast<uint8_t>(v);
    out[1] = static_cast<uint8_t>(v >> 8);
    out[2] = static_cast<uint8_t>(v >> 16);
    out[3] = static_cast<uint8_t>(v >> 24);
}

uint32_t get32(const uint8_t *in) {
    return uint32_t(in[0]) | (uint32_t(in[1]) << 8) |
           (uint32_t(in[2]) << 16) | (uint32_t(in[3]) << 24);
}

bool blank(const uint8_t *bytes) {
    for (unsigned i = 0; i < Marker::SlotBytes; ++i)
        if (bytes[i] != 0xFF) return false;
    return true;
}

bool decode(const uint8_t *bytes, uint32_t &seq, char vin[18], bool &active) {
    if (get32(bytes) != Magic ||
        get32(bytes + 60) != cem::crc32(bytes, 60) ||
        bytes[25] > 1) return false;
    for (unsigned i = 26; i < 60; ++i) if (bytes[i] != 0) return false;
    memcpy(vin, bytes + 8, 17);
    vin[17] = 0;
    if (!cem::validVin(vin)) return false;
    seq = get32(bytes + 4);
    active = bytes[25] == 1;
    return true;
}

} // namespace

bool WindowStore::read(uint16_t address, uint8_t *data, size_t length) {
    return address <= cem::Journal::UsedBytes &&
           length <= static_cast<size_t>(cem::Journal::UsedBytes - address) &&
           backing_.read(static_cast<uint16_t>(Base + address), data, length);
}

bool WindowStore::write(uint16_t address, const uint8_t *data, size_t length) {
    return address <= cem::Journal::UsedBytes &&
           length <= static_cast<size_t>(cem::Journal::UsedBytes - address) &&
           backing_.write(static_cast<uint16_t>(Base + address), data, length);
}

bool WindowStore::repairTornFirstAllocation() {
    uint8_t first[cem::Journal::SlotBytes] = {};
    uint8_t other[cem::Journal::SlotBytes] = {};
    if (!read(0, first, sizeof(first)) ||
        !read(cem::Journal::SlotBytes, other, sizeof(other))) return false;
    bool firstBlank = true, otherBlank = true;
    for (uint8_t byte : first) if (byte != 0xFF) firstBlank = false;
    for (uint8_t byte : other) if (byte != 0xFF) otherBlank = false;
    if (firstBlank || !otherBlank) return false;
    // A valid record must never be erased, even if a prior load failed due
    // to a transient I2C error.
    if (get32(first) == 0x334D4543u &&
        get32(first + 44) == cem::crc32(first, 44)) return false;
    uint8_t page[cem::Journal::SlotBytes] = {};
    for (uint16_t address = 2 * cem::Journal::SlotBytes;
         address < cem::Journal::UsedBytes;
         address += sizeof(page)) {
        if (!read(address, page, sizeof(page))) return false;
        for (uint8_t byte : page) if (byte != 0xFF) return false;
    }
    uint8_t blankSlot[cem::Journal::SlotBytes];
    memset(blankSlot, 0xFF, sizeof(blankSlot));
    if (!write(0, blankSlot, sizeof(blankSlot)) ||
        !read(0, first, sizeof(first))) return false;
    return memcmp(first, blankSlot, sizeof(first)) == 0;
}

bool Marker::load() {
    ready_ = false;
    hasRecord_ = false;
    active_ = false;
    vin_[0] = 0;
    uint8_t a[SlotBytes] = {}, b[SlotBytes] = {};
    if (!backing_.read(SlotA, a, sizeof(a)) ||
        !backing_.read(SlotB, b, sizeof(b))) return false;
    uint32_t sa = 0, sb = 0;
    bool aa = false, ab = false;
    char va[18] = {}, vb[18] = {};
    const bool goodA = decode(a, sa, va, aa);
    const bool goodB = decode(b, sb, vb, ab);
    if (!goodA && !goodB) {
        const bool blankA = blank(a), blankB = blank(b);
        // A cut during the very first marker commit leaves one partial slot
        // and one untouched blank slot. Treat that as inactive and rewrite
        // only the partial slot on the next explicit retest request.
        if (!blankA && !blankB) return false;
        seq_ = 0;
        activeSlot_ = blankA && !blankB ? 0 : 1;
        ready_ = true;
        return true;
    }
    // A later inactive marker may be followed by a newly selected VIN.
    // Sequence and CRC determine the current marker; a torn newer write
    // still falls back to the older valid slot, even when VINs differ.
    const bool chooseB = !goodA || (goodB && int32_t(sb - sa) > 0);
    seq_ = chooseB ? sb : sa;
    active_ = chooseB ? ab : aa;
    memcpy(vin_, chooseB ? vb : va, sizeof(vin_));
    activeSlot_ = chooseB ? 1 : 0;
    hasRecord_ = true;
    ready_ = true;
    return true;
}

bool Marker::set(const char vin[18], bool active) {
    if (!ready_ || !cem::validVin(vin) ||
        (hasRecord_ && active_ && strcmp(vin_, vin) != 0)) return false;
    const uint8_t target = activeSlot_ == 0 ? 1 : 0;
    const uint16_t address = target == 0 ? SlotA : SlotB;
    const uint32_t nextSeq = seq_ + 1;
    uint8_t encoded[SlotBytes] = {};
    put32(encoded, Magic);
    put32(encoded + 4, nextSeq);
    memcpy(encoded + 8, vin, 17);
    encoded[25] = active ? 1 : 0;
    put32(encoded + 60, cem::crc32(encoded, 60));
    const uint8_t invalid[4] = {};
    if (!backing_.write(address + 60, invalid, sizeof(invalid)) ||
        !backing_.write(address, encoded, 60) ||
        !backing_.write(address + 60, encoded + 60, 4)) return false;
    uint8_t actual[SlotBytes] = {};
    uint32_t readSeq = 0;
    bool readActive = false;
    char readVin[18] = {};
    if (!backing_.read(address, actual, sizeof(actual)) ||
        !decode(actual, readSeq, readVin, readActive) ||
        memcmp(actual, encoded, sizeof(actual)) != 0 ||
        readSeq != nextSeq || readActive != active ||
        strcmp(readVin, vin) != 0) return false;
    seq_ = nextSeq;
    active_ = active;
    activeSlot_ = target;
    hasRecord_ = true;
    memcpy(vin_, vin, 18);
    return true;
}

} // namespace p3_retest
