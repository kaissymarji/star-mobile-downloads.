// SPDX-License-Identifier: GPL-3.0-only
#include "P1Transfer.h"
#include "P1TransferPlan.h"

#include <algorithm>
#include <cstring>

namespace p1_transfer {

Transfer::Transfer(p1_memory::CanLink &link, uint32_t expected_part,
                   uint32_t session_id)
    : reader_(link, expected_part,
              p1_wire::preferred_loader_family(expected_part), true),
      session_id_(session_id) {
    mbedtls_sha256_init(&sha_);
}

Transfer::Transfer(p1_memory::CanLink &link, uint32_t expected_part,
                   uint32_t session_id,
                   p1_wire::LoaderFamily explicit_family)
    : reader_(link, expected_part, explicit_family, true),
      session_id_(session_id) {
    mbedtls_sha256_init(&sha_);
}

Transfer::~Transfer() { mbedtls_sha256_free(&sha_); }

p1_memory::Code Transfer::begin(const p1_wire::Pin &pin, Kind kind) {
    if (ready_ || finalized_ || session_id_ == 0) return p1_memory::Code::InvalidState;
    p1_memory::Code code = reader_.identify();
    if (code != p1_memory::Code::Ok) return code;
    code = reader_.authorize(pin);
    if (code != p1_memory::Code::Ok) return code;
    code = reader_.prepare();
    if (code != p1_memory::Code::Ok) return code;
    kind_ = kind;
    logical_total_ = kind == Kind::Flash ? reader_.flash_image_bytes() :
                                           reader_.live_eeprom_bytes();
    if (logical_total_ == 0) return p1_memory::Code::UnsupportedMcu;
    // Read both complete 9S12X EEPROM passes before leaving this loader
    // session. Separate-session reads on the validated 0xC411 unit differed.
    verify_in_session_ = kind == Kind::Eeprom &&
        reader_.loader_family() == p1_wire::LoaderFamily::Hcs12X &&
        logical_total_ == 4096u;
    total_ = stream_total(logical_total_, verify_in_session_);
    if (mbedtls_sha256_starts(&sha_, 0) != 0) {
        return p1_memory::Code::Integrity;
    }
    ready_ = true;
    return p1_memory::Code::Ok;
}

p1_memory::Code Transfer::read_block(uint32_t offset,
                                    p1_memory::Block *block) {
    if (!block || offset >= total_) return p1_memory::Code::InvalidState;
    uint8_t page = 0;
    uint16_t address = 0;
    if (kind_ == Kind::Eeprom) {
        const uint32_t mapped = physical_offset(offset, logical_total_,
                                                verify_in_session_);
        if (!p1_wire::eeprom_window_for_offset(reader_.mcu_part_id(), mapped,
                                               &page, &address))
            return p1_memory::Code::Protocol;
        return reader_.read_verified_block(
                p1_wire::MemoryArea::Eeprom, page, address, 128, block);
    }
    if (!p1_wire::flash_window_for_offset(reader_.mcu_part_id(), offset,
                                          &page, &address))
        return p1_memory::Code::Protocol;
    return reader_.read_verified_block(p1_wire::MemoryArea::Flash,
                                       page, address, 128, block);
}

Code Transfer::next(uint32_t sequence, Block *block, Completion *done) {
    if (!ready_) return Code::InvalidState;
    if (sequence == last_sequence_ && block) {
        *block = cached_;
        return Code::Ok;
    }
    if (sequence != next_sequence_) return Code::InvalidSequence;
    if (next_offset_ == total_) {
        if (!done) return Code::InvalidState;
        if (!finalized_) {
            completed_.session_id = session_id_;
            completed_.part = reader_.part();
            completed_.total = total_;
            completed_.logical_total = logical_total_;
            completed_.verify_in_session = verify_in_session_;
            completed_.mcu_part_id = reader_.mcu_part_id();
            if (mbedtls_sha256_finish(&sha_, completed_.sha256.data()) != 0) {
                ready_ = false;
                return Code::MemoryError;
            }
            finalized_ = true;
        }
        *done = completed_;
        return Code::Done;
    }
    if (!block) return Code::InvalidState;
    Block candidate{};
    candidate.session_id = session_id_;
    candidate.sequence = sequence;
    candidate.offset = next_offset_;
    candidate.length = static_cast<uint16_t>(
            std::min<uint32_t>(UsbBlockBytes, total_ - next_offset_));
    for (uint16_t within = 0; within < candidate.length; within += 128) {
        p1_memory::Block verified{};
        const p1_memory::Code code = read_block(next_offset_ + within,
                                                 &verified);
        if (code != p1_memory::Code::Ok || verified.length != 128) {
            ready_ = false;
            return Code::MemoryError;
        }
        std::memcpy(candidate.bytes.data() + within,
                    verified.bytes.data(), 128);
    }
    candidate.crc32 = p1_memory::crc32(candidate.bytes.data(),
                                        candidate.length);
    if (mbedtls_sha256_update(&sha_, candidate.bytes.data(),
                              candidate.length) != 0) {
        ready_ = false;
        return Code::MemoryError;
    }
    cached_ = candidate;
    last_sequence_ = sequence;
    next_offset_ += candidate.length;
    ++next_sequence_;
    *block = candidate;
    return Code::Ok;
}

p1_memory::Code Transfer::exit_mode() {
    ready_ = false;
    return reader_.exit_mode();
}

} // namespace p1_transfer
