// E2 checkpoint lives outside the 6,144-byte PIN-search FRAM journal.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Journal.h"
#include "E2Frames.h"
#include <stdint.h>

namespace e2 {
class Store {
public:
    explicit Store(cem::ByteStore &bytes) : bytes_(bytes) {}
    bool load();
    bool bind(const char vin[18], const uint8_t pinHash[32]);
    bool append(int segment, const uint8_t *data, size_t length);
    bool image(uint8_t out[ImageBytes]);
    int next() const { return valid_ ? record_.next : 0; }
    bool valid() const { return valid_; }
    const char *vin() const { return valid_ ? record_.vin : ""; }
    bool matches(const char vin[18], const uint8_t pinHash[32]) const;
    static constexpr uint16_t DataAddress = 0x2000;
    static constexpr uint16_t MetaA = 0x4000;
    static constexpr uint16_t MetaB = 0x4080;
private:
#pragma pack(push, 1)
    struct Record {
        uint32_t magic;
        uint32_t seq;
        char vin[18];
        uint8_t pinHash[32];
        uint8_t next;
        uint8_t reserved;
        uint32_t segmentCrc[Segments];
        uint32_t crc;
    };
#pragma pack(pop)
    static_assert(sizeof(Record) <= 128, "E2 metadata slot overflow");
    bool commit(Record next);
    bool validRecord(const Record &record) const;
    bool verifyData(const Record &record);
    cem::ByteStore &bytes_;
    Record record_ = {};
    bool valid_ = false;
    uint16_t active_ = MetaB;
};
}
