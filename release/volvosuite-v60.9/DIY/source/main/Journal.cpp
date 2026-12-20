// SPDX-License-Identifier: GPL-3.0-only
#include "Journal.h"

#include <string.h>

namespace cem {

static constexpr uint32_t Magic = 0x334D4543u; // CEM3, little endian
static constexpr uint32_t CandidateLimit = 16777216u;

static void put16(uint8_t *p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}
static uint16_t get16(const uint8_t *p) {
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}
static uint32_t get32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

const char *stateName(State state) {
    switch (state) {
        case State::Ready: return "ready";
        case State::Searching: return "searching";
        case State::InFlight: return "in_flight";
        case State::Uncertain: return "uncertain";
        case State::PendingConfirm: return "confirming";
        case State::Found: return "found";
        case State::Exhausted: return "exhausted";
        case State::Stopped: return "stopped";
        case State::Error: return "error";
        case State::WaitingVin: return "waiting_vin";
    }
    return "invalid";
}

static bool sane(const Record &r) {
    if (!validVin(r.vin) || r.next > CandidateLimit ||
        (r.inFlight != NoIndex && r.inFlight >= CandidateLimit) ||
        (r.last != NoIndex && r.last >= CandidateLimit) ||
        static_cast<uint8_t>(r.state) > static_cast<uint8_t>(State::WaitingVin)) return false;
    if ((r.state == State::InFlight || r.state == State::Uncertain) &&
        r.inFlight == NoIndex) return false;
    if ((r.state == State::InFlight || r.state == State::Uncertain) &&
        r.inFlight != r.next) return false;
    if ((r.state == State::Ready || r.state == State::Searching ||
         r.state == State::PendingConfirm || r.state == State::Found ||
         r.state == State::Exhausted || r.state == State::Stopped ||
         r.state == State::WaitingVin) && r.inFlight != NoIndex) return false;
    return true;
}

static void encode(const Record &r, uint8_t out[Journal::SlotBytes]) {
    memset(out, 0, Journal::SlotBytes);
    put32(out, Magic);
    put32(out + 4, r.seq);
    memcpy(out + 8, r.vin, 17);
    out[25] = static_cast<uint8_t>(r.state);
    out[26] = r.replayUsed ? 1 : 0;
    put32(out + 28, r.next);
    put32(out + 32, r.inFlight);
    put32(out + 36, r.last);
    put16(out + 40, r.error);
    put32(out + 44, crc32(out, 44));
}

static bool decode(const uint8_t in[Journal::SlotBytes], Record &r) {
    if (get32(in) != Magic || get32(in + 44) != crc32(in, 44) ||
        in[27] != 0 || in[42] != 0 || in[43] != 0 || in[26] > 1) return false;
    r = Record{};
    memcpy(r.vin, in + 8, 17);
    r.vin[17] = 0;
    r.seq = get32(in + 4);
    r.state = static_cast<State>(in[25]);
    r.replayUsed = in[26] != 0;
    r.next = get32(in + 28);
    r.inFlight = get32(in + 32);
    r.last = get32(in + 36);
    r.error = get16(in + 40);
    return sane(r);
}

static bool allFF(const uint8_t *data, size_t size) {
    for (size_t i = 0; i < size; ++i) if (data[i] != 0xFF) return false;
    return true;
}

bool Journal::load() {
    healthy_ = true;
    memset(valid_, 0, sizeof(valid_));
    memset(blank_, 0, sizeof(blank_));
    memset(durableNext_, 0, sizeof(durableNext_));
    for (uint8_t pair = 0; pair < MaxRecords; ++pair) {
        uint8_t a[SlotBytes], b[SlotBytes];
        const uint16_t base = uint16_t(pair) * 2u * SlotBytes;
        if (!store_.read(base, a, SlotBytes) ||
            !store_.read(base + SlotBytes, b, SlotBytes)) {
            healthy_ = false;
            return false;
        }
        Record ra, rb;
        const bool va = decode(a, ra), vb = decode(b, rb);
        if (!va && !vb) {
            blank_[pair] = allFF(a, SlotBytes) && allFF(b, SlotBytes);
            if (!blank_[pair]) healthy_ = false;
            continue;
        }
        if (va && vb && strcmp(ra.vin, rb.vin) != 0) {
            healthy_ = false;
            continue;
        }
        const bool chooseB = !va || (vb && int32_t(rb.seq - ra.seq) > 0);
        records_[pair] = chooseB ? rb : ra;
        records_[pair].pair = pair;
        records_[pair].activeSlot = chooseB ? 1 : 0;
        durableNext_[pair] = records_[pair].next;
        valid_[pair] = true;
    }
    // Duplicate VINs across pairs indicate a torn or copied allocation.
    for (uint8_t a = 0; a < MaxRecords; ++a) if (valid_[a])
        for (uint8_t b = a + 1; b < MaxRecords; ++b) if (valid_[b] &&
                strcmp(records_[a].vin, records_[b].vin) == 0) healthy_ = false;
    return healthy_;
}

Record *Journal::find(const char *vin) {
    if (!validVin(vin)) return nullptr;
    for (uint8_t i = 0; i < MaxRecords; ++i)
        if (valid_[i] && strcmp(records_[i].vin, vin) == 0) return &records_[i];
    return nullptr;
}

size_t Journal::count() const {
    size_t n = 0;
    for (bool v : valid_) if (v) ++n;
    return n;
}

const Record *Journal::at(size_t ordinal) const {
    for (uint8_t i = 0; i < MaxRecords; ++i) if (valid_[i]) {
        if (ordinal == 0) return &records_[i];
        --ordinal;
    }
    return nullptr;
}

uint32_t Journal::durableNext(const Record &record) const {
    return record.pair < MaxRecords && valid_[record.pair] &&
           strcmp(records_[record.pair].vin, record.vin) == 0 ?
           durableNext_[record.pair] : 0u;
}

bool Journal::create(const char *vin, Record &out) {
    if (!healthy_ || !validVin(vin) || find(vin)) return false;
    for (uint8_t pair = 0; pair < MaxRecords; ++pair) if (blank_[pair]) {
        Record r;
        memcpy(r.vin, vin, 18);
        r.pair = pair;
        r.activeSlot = 1; // first write goes to slot 0
        if (!commit(r)) return false;
        out = records_[pair];
        return true;
    }
    return false;
}

bool Journal::commit(Record &record) {
    if (!healthy_ || !sane(record) || record.pair >= MaxRecords ||
        (valid_[record.pair] &&
         strcmp(records_[record.pair].vin, record.vin) != 0)) return false;
    Record next = record;
    next.seq = record.seq + 1;
    const uint8_t target = record.activeSlot == 0 ? 1 : 0;
    const uint16_t address = (uint16_t(record.pair) * 2u + target) * SlotBytes;
    uint8_t encoded[SlotBytes];
    encode(next, encoded);
    // The CRC is written last. A failed or torn write never authorizes a key TX.
    if (!store_.write(address, encoded, 44) ||
        !store_.write(address + 44, encoded + 44, 4)) return false;
    uint8_t actual[SlotBytes];
    Record check;
    if (!store_.read(address, actual, SlotBytes) || !decode(actual, check) ||
        check.seq != next.seq || strcmp(check.vin, next.vin) != 0) return false;
    next.activeSlot = target;
    records_[record.pair] = next;
    durableNext_[record.pair] = next.next;
    valid_[record.pair] = true;
    blank_[record.pair] = false;
    record = next;
    return true;
}

} // namespace cem
