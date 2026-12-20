// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "Journal.h"

#include <stddef.h>
#include <stdint.h>

namespace p3_retest {

// MB85RC256V map: original P3 0x0000..0x17ff, E2 to 0x40ff,
// P2 0x5000..0x5fff, retest marker 0x6000..0x607f,
// retest P3 journal 0x6100..0x78ff. No original slot is remapped.
class WindowStore final : public cem::ByteStore {
public:
    static constexpr uint16_t Base = 0x6100;
    static_assert(Base + cem::Journal::UsedBytes <= 0x8000);

    explicit WindowStore(cem::ByteStore &backing) : backing_(backing) {}
    bool read(uint16_t address, uint8_t *data, size_t length) override;
    bool write(uint16_t address, const uint8_t *data, size_t length) override;
    // Explicit, inactive-marker repair for a cut during the first scratch
    // allocation. Never call while a test marker is active.
    bool repairTornFirstAllocation();

private:
    cem::ByteStore &backing_;
};

// Two CRC-last 64-byte slots. A torn marker update leaves the previous
// active/inactive choice available; only a fresh matching VIN can resume.
class Marker {
public:
    static constexpr uint16_t SlotA = 0x6000;
    static constexpr uint16_t SlotB = 0x6040;
    static constexpr uint16_t SlotBytes = 64;

    explicit Marker(cem::ByteStore &backing) : backing_(backing) {}
    bool load();
    bool set(const char vin[18], bool active);
    bool ready() const { return ready_; }
    bool active() const { return ready_ && active_; }
    const char *vin() const { return ready_ && hasRecord_ ? vin_ : ""; }
    bool hasRecord() const { return ready_ && hasRecord_; }

private:
    cem::ByteStore &backing_;
    bool ready_ = false;
    bool hasRecord_ = false;
    bool active_ = false;
    uint8_t activeSlot_ = 1;
    uint32_t seq_ = 0;
    char vin_[18] = {};
};

} // namespace p3_retest
