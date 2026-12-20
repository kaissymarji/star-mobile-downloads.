// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Read-only P1 HC12/9S12 & 9S12X RAM-loader memory workflow. Requires a
// positive authorization reply, live part consistency, and strict silicon
// family match between the uploaded RAM loader and the announced MCU PARTID.

#include "p1_protocol.hpp"

#include <array>
#include <cstdint>

namespace p1_memory {

enum class Code : uint8_t {
    Ok,
    InvalidState,
    InvalidPin,
    Cancelled,
    Transport,
    Timeout,
    Protocol,
    PartChanged,
    UnsupportedMcu,
    UnsupportedEepromMap,
    Integrity,
    SinkFailed,
};

struct Block {
    p1_wire::MemoryArea area = p1_wire::MemoryArea::Eeprom;
    uint8_t page = 0;
    uint16_t address = 0;
    uint8_t length = 0;
    std::array<uint8_t, 128> bytes{};
    uint32_t crc32 = 0; // IEEE CRC-32 of this verified block's bytes.
};

struct ReadStats {
    uint32_t bytes = 0;
    uint16_t blocks = 0;
    uint8_t initee = 0;
};

class CanLink {
public:
    virtual ~CanLink() = default;
    virtual bool send(const p1_wire::Frame &frame) = 0;
    // False means no frame within timeout_ms. A timeout of zero is nonblocking.
    virtual bool receive(p1_wire::Frame *frame, uint32_t timeout_ms) = 0;
    virtual bool cancelled() const = 0;
    virtual void delay_ms(uint32_t milliseconds) = 0;
};

class BlockSink {
public:
    virtual ~BlockSink() = default;
    virtual bool consume(const Block &block) = 0;
};

uint32_t crc32(const uint8_t *bytes, uint32_t length);

class Reader {
public:
    explicit Reader(CanLink &link, uint32_t expected_part = 0)
        : link_(link),
          expected_part_(expected_part),
          loader_family_(p1_wire::preferred_loader_family(expected_part)) {}

    Reader(CanLink &link, uint32_t expected_part,
           p1_wire::LoaderFamily explicit_family,
           bool allow_hc12s_0033 = true)
        : link_(link),
          expected_part_(expected_part),
          loader_family_(explicit_family),
          family_pinned_(true),
          allow_hc12s_0033_(allow_hc12s_0033) {}

    Code identify();
    Code authorize(const p1_wire::Pin &pin);
    Code prepare();
    // Pull one independently verified block after prepare(). Re-reading the
    // same address is permitted; the caller tracks stream position and may
    // group four 128-byte blocks into one bounded 512-byte USB transfer.
    Code read_verified_block(p1_wire::MemoryArea area, uint8_t page,
                             uint16_t address, uint8_t length, Block *block);
    Code read_eeprom(BlockSink &sink, ReadStats *stats);
    Code read_flash(BlockSink &sink, ReadStats *stats);
    Code exit_mode();

    uint32_t part() const { return expected_part_; }
    uint16_t mcu_part_id() const { return mcu_part_id_; }
    p1_wire::LoaderFamily loader_family() const { return loader_family_; }
    uint32_t live_eeprom_bytes() const {
        return p1_wire::live_eeprom_bytes_for_mcu(mcu_part_id_);
    }
    uint32_t flash_image_bytes() const {
        return p1_wire::flash_image_bytes_for_mcu(mcu_part_id_);
    }
    uint8_t initee() const { return initee_; }
    bool ready() const { return state_ == State::Ready; }

private:
    enum class State : uint8_t { New, Identified, Authorized, Ready };
    CanLink &link_;
    uint32_t expected_part_ = 0;
    p1_wire::LoaderFamily loader_family_ = p1_wire::LoaderFamily::Hc12S;
    bool family_pinned_ = false;
    bool allow_hc12s_0033_ = false;
    uint16_t mcu_part_id_ = 0;
    uint8_t initee_ = 0;
    bool eeprom_map_validated_ = false;
    State state_ = State::New;

    bool mcu_matches_loaded_family() const;
    bool valid_region(p1_wire::MemoryArea area, uint8_t page,
                      uint16_t address, uint8_t length) const;
    void drain();
    Code receive_part(uint32_t *part);
    Code check_same_part();
    Code set_ram_address(uint16_t address);
    Code upload_loader();
    Code launch_loader();
    Code configure_loader();
    Code ensure_eeprom_map();
    Code invalidate(Code result);
    Code read_chunk(p1_wire::MemoryArea area, uint8_t page,
                    uint16_t address, uint8_t length, Block *block);
};

} // namespace p1_memory
