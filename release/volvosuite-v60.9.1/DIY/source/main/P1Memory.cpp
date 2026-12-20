// SPDX-License-Identifier: GPL-3.0-only
#include "P1Memory.h"
#include "P1RamLoaderData.h"

#include <cstddef>

namespace p1_memory {

uint32_t crc32(const uint8_t *bytes, uint32_t length) {
    if (!bytes && length) return 0;
    uint32_t result = 0xffffffffu;
    for (uint32_t i = 0; i < length; ++i) {
        result ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            result = (result >> 1) ^ ((result & 1u) ? 0xedb88320u : 0u);
    }
    return ~result;
}

bool Reader::mcu_matches_loaded_family() const {
    if (loader_family_ == p1_wire::LoaderFamily::Hc12S) {
        if (mcu_part_id_ == 0x0011) return true;
        if (mcu_part_id_ == 0x0033)
            return allow_hc12s_0033_ || expected_part_ >= 8690000u;
        return false;
    }
    return p1_wire::is_hcs12x_mcu_part_id(mcu_part_id_);
}

bool Reader::valid_region(p1_wire::MemoryArea area, uint8_t page,
                          uint16_t address, uint8_t length) const {
    if (length == 0 || length > 128) return false;
    const uint32_t end = static_cast<uint32_t>(address) + length;
    if (loader_family_ == p1_wire::LoaderFamily::Hc12S) {
        if (area == p1_wire::MemoryArea::Eeprom)
            return page == 0 && address >= 0x0400 && end <= 0x1000;
        if (area == p1_wire::MemoryArea::Flash)
            return page >= 0x30 && page <= 0x3f &&
                   address >= 0x8000 && end <= 0xc000;
        return false;
    }
    if (area == p1_wire::MemoryArea::Eeprom) {
        if (page >= 0xfc && page <= 0xfe)
            return address >= 0x0800 && end <= 0x0c00;
        if (page == 0xff)
            return address >= 0x0c00 && end <= 0x1000;
        return false;
    }
    if (area == p1_wire::MemoryArea::Flash) {
        if (address < 0x8000 || end > 0xc000) return false;
        if (p1_wire::is_hcs12x_384_mcu_part_id(mcu_part_id_))
            return (page >= 0xe0 && page <= 0xe7) ||
                   (page >= 0xf0);
        if (p1_wire::is_hcs12x_256_mcu_part_id(mcu_part_id_))
            return (page >= 0xe0 && page <= 0xe7) ||
                   (page >= 0xf8);
    }
    return false;
}

void Reader::drain() {
    p1_wire::Frame ignored{};
    for (unsigned i = 0; i < 32 && link_.receive(&ignored, 0); ++i) {}
}

Code Reader::receive_part(uint32_t *part) {
    if (!part) return Code::Protocol;
    drain();
    if (!link_.send(p1_wire::hardware_info())) return Code::Transport;
    p1_wire::Frame frame{};
    for (unsigned poll = 0; poll < 25; ++poll) {
        if (link_.cancelled()) return Code::Cancelled;
        if (!link_.receive(&frame, 100)) continue;
        if (p1_wire::parse_hardware_info(frame, part)) return Code::Ok;
    }
    return Code::Timeout;
}

Code Reader::identify() {
    if (state_ != State::New) return Code::InvalidState;
    uint32_t observed = 0;
    const Code result = receive_part(&observed);
    if (result != Code::Ok) return result;
    if (expected_part_ && observed != expected_part_) return Code::PartChanged;
    expected_part_ = observed;
    if (!family_pinned_)
        loader_family_ = p1_wire::preferred_loader_family(expected_part_);
    state_ = State::Identified;
    return Code::Ok;
}

Code Reader::authorize(const p1_wire::Pin &pin) {
    if (state_ != State::Identified) return Code::InvalidState;
    p1_wire::Frame request{};
    if (!p1_wire::checked_authorization_trial(pin, &request))
        return Code::InvalidPin;
    drain();
    if (!link_.send(request)) return Code::Transport;
    p1_wire::Frame reply{};
    for (unsigned poll = 0; poll < 25; ++poll) {
        if (link_.cancelled()) return Code::Cancelled;
        if (!link_.receive(&reply, 100)) continue;
        bool accepted = false;
        if (!p1_wire::parse_authorization_reply(reply, &accepted)) continue;
        if (!accepted) return Code::InvalidPin;
        state_ = State::Authorized;
        return Code::Ok;
    }
    return Code::Timeout;
}

Code Reader::check_same_part() {
    uint32_t observed = 0;
    const Code result = receive_part(&observed);
    if (result != Code::Ok) return result;
    return observed == expected_part_ ? Code::Ok : Code::PartChanged;
}

Code Reader::set_ram_address(uint16_t address) {
    drain();
    if (!link_.send(p1_wire::ram_address(address))) return Code::Transport;
    p1_wire::Frame reply{};
    for (unsigned poll = 0; poll < 25; ++poll) {
        if (link_.cancelled()) return Code::Cancelled;
        if (!link_.receive(&reply, 100)) continue;
        if (!p1_wire::is_reply(reply) || reply.data[0] != 0x50 ||
            reply.data[1] != 0x9c) continue;
        return p1_wire::parse_ram_address_reply(reply, address) ?
               Code::Ok : Code::Protocol;
    }
    return Code::Timeout;
}

Code Reader::upload_loader() {
    drain();
    if (!link_.send(p1_wire::primary_loader_entry())) return Code::Transport;
    p1_wire::Frame reply{};
    bool acknowledged = false;
    for (unsigned poll = 0; poll < 25; ++poll) {
        if (link_.cancelled()) return Code::Cancelled;
        if (!link_.receive(&reply, 100)) continue;
        if (!p1_wire::is_reply(reply) || reply.data[0] != 0x50 ||
            reply.data[1] != 0xc6) continue;
        if (!p1_wire::parse_primary_loader_reply(reply)) return Code::Protocol;
        acknowledged = true;
        break;
    }
    if (!acknowledged) return Code::Timeout;
    Code result = set_ram_address(0x1400);
    if (result != Code::Ok) return result;
    link_.delay_ms(1000);

    const LoaderRecord *records =
        loader_family_ == p1_wire::LoaderFamily::Hcs12X ?
            kHcs12xLoaderRecords.data() : kLoaderRecords.data();
    const std::size_t record_count =
        loader_family_ == p1_wire::LoaderFamily::Hcs12X ?
            kHcs12xLoaderRecords.size() : kLoaderRecords.size();
    // The 9S12X primary loader can checksum each RAM record before execution.
    // Its historical signed-char arithmetic can be modulo or end-around;
    // determine the variant from the first distinguishing reply and require
    // all subsequent records to agree with it.
    enum class ChecksumMode : uint8_t { Undetermined, Modulo, EndAround };
    ChecksumMode checksum_mode = ChecksumMode::Undetermined;

    for (std::size_t idx = 0; idx < record_count; ++idx) {
        const LoaderRecord &record = records[idx];
        if (link_.cancelled()) return Code::Cancelled;
        result = set_ram_address(record.address);
        if (result != Code::Ok) return result;
        for (uint8_t offset = 0; offset < record.length; offset += 6) {
            const uint8_t length = static_cast<uint8_t>(
                    record.length - offset < 6 ? record.length - offset : 6);
            p1_wire::Frame packet{};
            if (!p1_wire::ram_upload_chunk(record.bytes.data() + offset,
                                           length, &packet)) return Code::Protocol;
            if (!link_.send(packet)) return Code::Transport;
            link_.delay_ms(10);
        }
        if (loader_family_ != p1_wire::LoaderFamily::Hcs12X) continue;
        const uint32_t end = static_cast<uint32_t>(record.address) +
                             record.length;
        if (end > 0xffffu) return Code::Protocol;
        uint8_t modulo = 0, end_around = 0;
        for (uint8_t i = 0; i < record.length; ++i) {
            const uint8_t value = record.bytes[i];
            modulo = static_cast<uint8_t>(modulo + value);
            const uint16_t sum = static_cast<uint16_t>(end_around) + value;
            end_around = static_cast<uint8_t>((sum & 0xffu) + (sum >> 8));
        }
        drain();
        if (!link_.send(p1_wire::ram_upload_checksum(
                static_cast<uint16_t>(end)))) return Code::Transport;
        uint8_t observed = 0;
        bool received = false;
        for (unsigned poll = 0; poll < 25; ++poll) {
            if (link_.cancelled()) return Code::Cancelled;
            if (!link_.receive(&reply, 100)) continue;
            if (!p1_wire::parse_memory_checksum(reply, &observed)) continue;
            received = true;
            break;
        }
        if (!received) return Code::Timeout;
        const bool modulo_match = observed == modulo;
        const bool end_around_match = observed == end_around;
        if (checksum_mode == ChecksumMode::Undetermined) {
            if (modulo_match && !end_around_match)
                checksum_mode = ChecksumMode::Modulo;
            else if (end_around_match && !modulo_match)
                checksum_mode = ChecksumMode::EndAround;
            else if (!modulo_match) return Code::Integrity;
        } else if (checksum_mode == ChecksumMode::Modulo ?
                   !modulo_match : !end_around_match) {
            return Code::Integrity;
        }
    }
    return Code::Ok;
}

Code Reader::launch_loader() {
    Code result = set_ram_address(0x1400);
    if (result != Code::Ok) return result;
    drain();
    if (!link_.send(p1_wire::secondary_loader_start())) return Code::Transport;
    bool acknowledged = false;
    bool alive = false;
    p1_wire::Frame reply{};
    for (unsigned poll = 0; poll < 50 && (!acknowledged || !alive); ++poll) {
        if (link_.cancelled()) return Code::Cancelled;
        if (!link_.receive(&reply, 100)) continue;
        if (!p1_wire::is_reply(reply)) continue;
        if (reply.data[0] == 0x50 && reply.data[1] == 0xa0)
            acknowledged = p1_wire::parse_secondary_loader_ack(reply);
        else if (reply.data[0] == 0xff && reply.data[1] == 0xaf &&
                 reply.data[2] == 1) {
            p1_wire::LoaderAlive announced{};
            const bool recognized =
                    p1_wire::parse_secondary_loader_alive(reply, &announced);
            mcu_part_id_ = announced.mcu_part_id;
            if (!recognized)
                return Code::UnsupportedMcu;
            alive = true;
        }
    }
    if (!acknowledged || !alive) return Code::Timeout;
    return mcu_matches_loaded_family() ? Code::Ok : Code::UnsupportedMcu;
}

Code Reader::configure_loader() {
    drain();
    if (!link_.send(p1_wire::configure_secondary_loader()))
        return Code::Transport;
    p1_wire::Frame reply{};
    for (unsigned poll = 0; poll < 25; ++poll) {
        if (link_.cancelled()) return Code::Cancelled;
        if (!link_.receive(&reply, 100)) continue;
        if (!p1_wire::is_reply(reply) || reply.data[0] != 0x50 ||
            reply.data[1] != 0xaf || reply.data[2] != 2) continue;
        return p1_wire::parse_secondary_loader_config(reply) ?
               Code::Ok : Code::Protocol;
    }
    return Code::Timeout;
}

Code Reader::invalidate(Code result) {
    if (result != Code::Ok) {
        state_ = State::New;
        // Keep an announced but unsupported or cross-family ID available to
        // the caller for capability reporting or clean opposite-family retry.
        if (result != Code::UnsupportedMcu) mcu_part_id_ = 0;
        initee_ = 0;
        eeprom_map_validated_ = false;
    }
    return result;
}

Code Reader::prepare() {
    if (state_ != State::Authorized) return Code::InvalidState;
    Code result = check_same_part();
    if (result != Code::Ok) return invalidate(result);
    result = upload_loader();
    if (result != Code::Ok) return invalidate(result);
    result = launch_loader();
    if (result != Code::Ok) return invalidate(result);
    result = configure_loader();
    if (result != Code::Ok) return invalidate(result);
    initee_ = 0;
    eeprom_map_validated_ = false;
    state_ = State::Ready;
    return Code::Ok;
}

Code Reader::read_chunk(p1_wire::MemoryArea area, uint8_t page,
                        uint16_t address, uint8_t length, Block *block) {
    if (!block || state_ != State::Ready || !mcu_matches_loaded_family())
        return Code::InvalidState;
    p1_wire::Frame request{};
    if (!p1_wire::memory_read(area, page, address, length, &request))
        return Code::Protocol;
    drain();
    if (!link_.send(request)) return Code::Transport;
    Block output{};
    output.area = area;
    output.page = page;
    output.address = address;
    output.length = length;
    uint8_t copied = 0;
    uint16_t next_packet = 0;
    p1_wire::Frame reply{};
    for (unsigned poll = 0; poll < 80 && copied < length; ++poll) {
        if (link_.cancelled()) return Code::Cancelled;
        if (!link_.receive(&reply, 100)) continue;
        p1_wire::MemoryPacket packet{};
        if (!p1_wire::parse_memory_packet(reply, &packet)) continue;
        if (packet.index != next_packet ||
            static_cast<unsigned>(copied) + packet.count > length)
            return Code::Protocol;
        for (uint8_t i = 0; i < packet.count; ++i)
            output.bytes[copied + i] = packet.bytes[i];
        copied = static_cast<uint8_t>(copied + packet.count);
        ++next_packet;
    }
    if (copied != length) return Code::Timeout;
    if (!link_.send(p1_wire::memory_checksum())) return Code::Transport;
    for (unsigned poll = 0; poll < 25; ++poll) {
        if (link_.cancelled()) return Code::Cancelled;
        if (!link_.receive(&reply, 100)) continue;
        uint8_t checksum = 0;
        if (!p1_wire::parse_memory_checksum(reply, &checksum)) continue;
        uint8_t expected = 0;
        for (uint8_t i = 0; i < length; ++i)
            expected = static_cast<uint8_t>(expected + output.bytes[i]);
        if (checksum != expected) return Code::Integrity;
        output.crc32 = crc32(output.bytes.data(), length);
        *block = output;
        return Code::Ok;
    }
    return Code::Timeout;
}

Code Reader::ensure_eeprom_map() {
    if (eeprom_map_validated_) return Code::Ok;
    if (loader_family_ == p1_wire::LoaderFamily::Hcs12X) {
        // 9S12X maps EEPROM via EPAGE (0x0017) inside SBL's MemoryArea::Eeprom
        // handler and has no HC12 INITEE register at 0x0012.
        initee_ = 0;
        eeprom_map_validated_ = true;
        return Code::Ok;
    }
    Block register_value{};
    const Code result = read_chunk(p1_wire::MemoryArea::Register, 0, 0x0012,
                                   1, &register_value);
    if (result != Code::Ok) return invalidate(result);
    if (register_value.bytes[0] != 0x01 && register_value.bytes[0] != 0x09)
        return invalidate(Code::UnsupportedEepromMap);
    initee_ = register_value.bytes[0];
    eeprom_map_validated_ = true;
    return Code::Ok;
}

Code Reader::read_verified_block(p1_wire::MemoryArea area, uint8_t page,
                                 uint16_t address, uint8_t length, Block *block) {
    if (state_ != State::Ready || !mcu_matches_loaded_family())
        return Code::InvalidState;
    if (!block || !valid_region(area, page, address, length))
        return invalidate(Code::Protocol);
    if (area == p1_wire::MemoryArea::Eeprom) {
        const Code map = ensure_eeprom_map();
        if (map != Code::Ok) return map;
    }
    const Code result = read_chunk(area, page, address, length, block);
    return result == Code::Ok ? Code::Ok : invalidate(result);
}

Code Reader::read_eeprom(BlockSink &sink, ReadStats *stats) {
    if (!stats || state_ != State::Ready || !mcu_matches_loaded_family())
        return Code::InvalidState;
    *stats = ReadStats{};
    Code result = ensure_eeprom_map();
    if (result != Code::Ok) return result;
    stats->initee = initee_;
    const uint32_t total = live_eeprom_bytes();
    if (!total) return invalidate(Code::Protocol);
    for (uint32_t offset = 0; offset < total; offset += 128) {
        uint8_t page = 0;
        uint16_t address = 0;
        if (!p1_wire::eeprom_window_for_offset(mcu_part_id_, offset,
                                               &page, &address))
            return invalidate(Code::Protocol);
        Block block{};
        result = read_verified_block(p1_wire::MemoryArea::Eeprom, page,
                                     address, 128, &block);
        if (result != Code::Ok) return result;
        if (!sink.consume(block)) return invalidate(Code::SinkFailed);
        stats->bytes += block.length;
        ++stats->blocks;
    }
    return stats->bytes == total ? Code::Ok : invalidate(Code::Protocol);
}

Code Reader::read_flash(BlockSink &sink, ReadStats *stats) {
    if (!stats || state_ != State::Ready || !mcu_matches_loaded_family())
        return Code::InvalidState;
    *stats = ReadStats{};
    const uint32_t total = flash_image_bytes();
    if (!total) return invalidate(Code::Protocol);
    for (uint32_t offset = 0; offset < total; offset += 128) {
        uint8_t page = 0;
        uint16_t address = 0;
        if (!p1_wire::flash_window_for_offset(mcu_part_id_, offset,
                                              &page, &address))
            return invalidate(Code::Protocol);
        Block block{};
        const Code result = read_verified_block(p1_wire::MemoryArea::Flash,
                page, address, 128, &block);
        if (result != Code::Ok) return result;
        if (!sink.consume(block)) return invalidate(Code::SinkFailed);
        stats->bytes += block.length;
        ++stats->blocks;
    }
    return stats->bytes == total ? Code::Ok : invalidate(Code::Protocol);
}

Code Reader::exit_mode() {
    bool queued = false;
    for (unsigned i = 0; i < 3; ++i) {
        queued = link_.send(p1_wire::mode_exit());
        link_.delay_ms(20);
        if (queued) break;
    }
    state_ = State::New;
    mcu_part_id_ = 0;
    initee_ = 0;
    eeprom_map_validated_ = false;
    return queued ? Code::Ok : Code::Transport;
}

} // namespace p1_memory
