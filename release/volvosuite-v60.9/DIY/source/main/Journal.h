// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "CemCore.h"

#include <stddef.h>
#include <stdint.h>

namespace cem {

constexpr uint32_t NoIndex = 0xFFFFFFFFu;

enum class State : uint8_t {
    Ready = 0,
    Searching = 1,
    InFlight = 2,
    Uncertain = 3,
    PendingConfirm = 4,
    Found = 5,
    Exhausted = 6,
    Stopped = 7,
    Error = 8,
    WaitingVin = 9
};

const char *stateName(State state);

struct Record {
    char vin[18] = {};
    uint32_t seq = 0;
    uint32_t next = 0;
    uint32_t inFlight = NoIndex;
    uint32_t last = NoIndex;
    State state = State::Ready;
    bool replayUsed = false;
    uint16_t error = 0;
    uint8_t pair = 0xFF;
    uint8_t activeSlot = 1;
};

class ByteStore {
public:
    virtual ~ByteStore() = default;
    virtual bool read(uint16_t address, uint8_t *data, size_t length) = 0;
    virtual bool write(uint16_t address, const uint8_t *data, size_t length) = 0;
};

/** 64 VIN records, each with two 48-byte FRAM journal slots. */
class Journal {
public:
    static constexpr uint8_t MaxRecords = 64;
    static constexpr uint8_t SlotBytes = 48;
    static constexpr uint16_t UsedBytes = MaxRecords * 2u * SlotBytes;

    explicit Journal(ByteStore &store) : store_(store) {}
    bool load();
    bool healthy() const { return healthy_; }
    Record *find(const char *vin);
    const Record *at(size_t ordinal) const;
    size_t count() const;
    bool create(const char *vin, Record &out);
    bool commit(Record &record);
    // Last CRC-validated next index for this pair. A Turbo search can advance
    // records_ in RAM while leaving the durable journal at the window start.
    uint32_t durableNext(const Record &record) const;

private:
    ByteStore &store_;
    Record records_[MaxRecords] = {};
    bool valid_[MaxRecords] = {};
    bool blank_[MaxRecords] = {};
    uint32_t durableNext_[MaxRecords] = {};
    bool healthy_ = false;
};

} // namespace cem
