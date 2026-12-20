// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1Memory.h"

#include "mbedtls/sha256.h"

#include <array>
#include <cstdint>

namespace p1_transfer {

constexpr uint16_t UsbBlockBytes = 512;
constexpr uint32_t NoSequence = 0xffffffffu;

enum class Kind : uint8_t { Eeprom, Flash };
enum class Code : uint8_t {
    Ok, Done, InvalidState, InvalidSequence, MemoryError
};

struct Block {
    uint32_t session_id = 0;
    uint32_t sequence = 0;
    uint32_t offset = 0;
    uint16_t length = 0;
    uint32_t crc32 = 0;
    std::array<uint8_t, UsbBlockBytes> bytes{};
};

struct Completion {
    uint32_t session_id = 0;
    uint32_t part = 0;
    uint32_t total = 0;
    uint32_t logical_total = 0;
    bool verify_in_session = false;
    uint16_t mcu_part_id = 0;
    std::array<uint8_t, 32> sha256{};
};

// Pull-based transfer: the host asks for one 512-byte sequence at a time.
// A retry of the previous sequence returns an identical cached block. No
// partial BIN is exposed by firmware; host verifies CRC and final SHA before
// atomically publishing V200-compatible BIN/JSON files.
class Transfer {
public:
    Transfer(p1_memory::CanLink &link, uint32_t expected_part, uint32_t session_id);
    Transfer(p1_memory::CanLink &link, uint32_t expected_part, uint32_t session_id,
             p1_wire::LoaderFamily explicit_family);
    ~Transfer();
    Transfer(const Transfer &) = delete;
    Transfer &operator=(const Transfer &) = delete;

    p1_memory::Code begin(const p1_wire::Pin &pin, Kind kind);
    Code next(uint32_t sequence, Block *block, Completion *done);
    p1_memory::Code exit_mode();

    uint32_t session_id() const { return session_id_; }
    uint32_t part() const { return reader_.part(); }
    uint32_t total() const { return total_; }
    uint32_t logical_total() const { return logical_total_; }
    bool verify_in_session() const { return verify_in_session_; }
    uint32_t offset() const { return next_offset_; }
    uint32_t next_sequence() const { return next_sequence_; }
    uint16_t mcu_part_id() const { return reader_.mcu_part_id(); }
    p1_wire::LoaderFamily loader_family() const { return reader_.loader_family(); }
    Kind kind() const { return kind_; }
    bool ready() const { return ready_; }

private:
    p1_memory::Reader reader_;
    const uint32_t session_id_;
    Kind kind_ = Kind::Eeprom;
    uint32_t total_ = 0;
    uint32_t logical_total_ = 0;
    bool verify_in_session_ = false;
    uint32_t next_offset_ = 0;
    uint32_t next_sequence_ = 0;
    uint32_t last_sequence_ = NoSequence;
    bool ready_ = false;
    bool finalized_ = false;
    mbedtls_sha256_context sha_{};
    Block cached_{};
    Completion completed_{};

    p1_memory::Code read_block(uint32_t offset, p1_memory::Block *block);
};

} // namespace p1_transfer
