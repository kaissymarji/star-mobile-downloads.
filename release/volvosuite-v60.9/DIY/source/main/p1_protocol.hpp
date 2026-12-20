// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Volvo P1 right-MCU CAN wire format (ECU 0x50 on 500 kbps HS-CAN), adapted from
// the GPL-3.0 V200 reader and Alain94W/VolvoSBLUploaderTool:
//   - Classic HC12/9S12 right MCUs (`0x0011`, `0x0033`): 3 KB visible EEPROM
//     (`0x0400..0x0FFF`, padded on host to 4 KB with 1 KB `0xFF` prefix) and
//     256 KB Flash (`PPAGE 0x30..0x3F` @ `0x8000..0xBFFF`).
//   - Later P1 9S12X right MCUs (`0xC411`/`0xC410` MC9S12XDT384 such as
//     `31327215`, and `0xC001`/`0xC000` MC9S12XDT256 such as `31254749` and
//     `31296881`): full 4 KB live EEPROM (`EPAGE 0xFC..0xFE` @ `0x0800..0x0BFF`
//     + `EPAGE 0xFF` @ `0x0C00..0x0FFF`) and 384 KB (`PPAGE 0xE0..0xE7`,
//     `0xF0..0xFF`) or 256 KB (`PPAGE 0xE0..0xE7`, `0xF8..0xFF`) Flash.

#include <array>
#include <cstddef>
#include <cstdint>

namespace p1_wire {

constexpr uint32_t kBitrate = 500000;
constexpr uint32_t kRequestId = 0x000ffffe;
constexpr uint32_t kReplyId = 0x00000003;
constexpr uint16_t kVerifiedMcuPartId = 0x0011;
constexpr uint32_t kFlashImageBytes = 262144;
constexpr uint32_t kHcs12x384FlashImageBytes = 393216;
constexpr uint32_t kLiveEepromBytes = 3072;
constexpr uint32_t kHcs12xLiveEepromBytes = 4096;

enum class LoaderFamily : uint8_t { Hc12S = 0, Hcs12X = 1 };

constexpr bool is_hc12s_mcu_part_id(uint16_t id) {
    return id == 0x0011 || id == 0x0033;
}

constexpr bool is_hcs12x_256_mcu_part_id(uint16_t id) {
    return id == 0xc000 || id == 0xc001;
}

constexpr bool is_hcs12x_384_mcu_part_id(uint16_t id) {
    return id == 0xc410 || id == 0xc411;
}

constexpr bool is_hcs12x_mcu_part_id(uint16_t id) {
    return is_hcs12x_256_mcu_part_id(id) || is_hcs12x_384_mcu_part_id(id);
}

constexpr bool is_supported_mcu_part_id(uint16_t id) {
    return is_hc12s_mcu_part_id(id) || is_hcs12x_mcu_part_id(id);
}

constexpr LoaderFamily loader_family_for_mcu(uint16_t id) {
    return is_hcs12x_mcu_part_id(id) ? LoaderFamily::Hcs12X :
                                       LoaderFamily::Hc12S;
}

constexpr LoaderFamily preferred_loader_family(uint32_t cem_part) {
    switch (cem_part) {
        case 31327215u:
        case 31254749u:
        case 31296881u:
            return LoaderFamily::Hcs12X;
        default:
            return LoaderFamily::Hc12S;
    }
}

constexpr uint32_t live_eeprom_bytes_for_mcu(uint16_t id) {
    if (is_hcs12x_mcu_part_id(id)) return kHcs12xLiveEepromBytes;
    if (is_hc12s_mcu_part_id(id)) return kLiveEepromBytes;
    return 0;
}

constexpr uint32_t flash_image_bytes_for_mcu(uint16_t id) {
    if (is_hcs12x_384_mcu_part_id(id)) return kHcs12x384FlashImageBytes;
    if (is_hc12s_mcu_part_id(id) || is_hcs12x_256_mcu_part_id(id))
        return kFlashImageBytes;
    return 0;
}

constexpr bool eeprom_window_for_offset(uint16_t mcu_id, uint32_t offset,
                                        uint8_t *page, uint16_t *address) {
    if (!page || !address) return false;
    if (is_hc12s_mcu_part_id(mcu_id)) {
        if (offset >= kLiveEepromBytes) return false;
        *page = 0x00;
        *address = static_cast<uint16_t>(0x0400u + offset);
        return true;
    }
    if (is_hcs12x_mcu_part_id(mcu_id)) {
        if (offset >= kHcs12xLiveEepromBytes) return false;
        const uint32_t bank = offset / 0x0400u;
        const uint16_t within = static_cast<uint16_t>(offset % 0x0400u);
        *page = static_cast<uint8_t>(0xfcu + bank);
        *address = static_cast<uint16_t>(
            (bank < 3u ? 0x0800u : 0x0c00u) + within);
        return true;
    }
    return false;
}

constexpr bool flash_window_for_offset(uint16_t mcu_id, uint32_t offset,
                                       uint8_t *page, uint16_t *address) {
    if (!page || !address) return false;
    const uint32_t total = flash_image_bytes_for_mcu(mcu_id);
    if (!total || offset >= total) return false;
    const uint32_t page_index = offset / 0x4000u;
    *address = static_cast<uint16_t>(0x8000u + (offset % 0x4000u));
    if (is_hc12s_mcu_part_id(mcu_id)) {
        *page = static_cast<uint8_t>(0x30u + page_index);
        return true;
    }
    if (is_hcs12x_256_mcu_part_id(mcu_id)) {
        *page = static_cast<uint8_t>(page_index < 8u ?
            (0xe0u + page_index) : (0xf8u + (page_index - 8u)));
        return true;
    }
    if (is_hcs12x_384_mcu_part_id(mcu_id)) {
        *page = static_cast<uint8_t>(page_index < 8u ?
            (0xe0u + page_index) : (0xf0u + (page_index - 8u)));
        return true;
    }
    return false;
}

using Payload = std::array<uint8_t, 8>;
using Pin = std::array<uint8_t, 6>;

struct Frame {
    uint32_t id = 0;
    bool extended = false;
    uint8_t length = 0;
    Payload data{};
};

constexpr bool valid_bcd(uint8_t value) {
    return (value >> 4) <= 9 && (value & 0x0f) <= 9;
}

constexpr uint8_t bcd_to_decimal(uint8_t value) {
    return static_cast<uint8_t>((value >> 4) * 10 + (value & 0x0f));
}

constexpr bool is_reply(const Frame &frame) {
    return frame.extended && frame.id == kReplyId && frame.length == 8;
}

constexpr Frame request(const Payload &payload) {
    return Frame{kRequestId, true, 8, payload};
}

constexpr Frame mode_enter() {
    return request({0xff, 0x86, 0, 0, 0, 0, 0, 0});
}

constexpr Frame mode_exit() {
    return request({0xff, 0xc8, 0, 0, 0, 0, 0, 0});
}

constexpr Frame hardware_info() {
    return request({0x50, 0x88, 0, 0, 0, 0, 0, 0});
}

constexpr bool parse_hardware_info(const Frame &frame, uint32_t *part) {
    if (!part || !is_reply(frame) || frame.data[0] != 0x50 ||
        frame.data[1] != 0x8e) return false;
    uint64_t value = 0;
    for (std::size_t i = 2; i < frame.data.size(); ++i) {
        if (!valid_bcd(frame.data[i])) return false;
        value = value * 100 + bcd_to_decimal(frame.data[i]);
    }
    if (!value || value > UINT32_MAX) return false;
    *part = static_cast<uint32_t>(value);
    return true;
}

constexpr bool valid_pin(const Pin &pin) {
    for (uint8_t value : pin)
        if (!valid_bcd(value)) return false;
    return true;
}

// The P1 reader sends B0..B5 in order. No P2 byte-shuffle is applied.
constexpr Frame authorization_trial(const Pin &pin) {
    return request({0x50, 0xbe, pin[0], pin[1], pin[2], pin[3], pin[4], pin[5]});
}

constexpr bool checked_authorization_trial(const Pin &pin, Frame *frame) {
    if (!frame || !valid_pin(pin)) return false;
    *frame = authorization_trial(pin);
    return true;
}

constexpr bool parse_authorization_reply(const Frame &frame, bool *authorized) {
    if (!authorized || !is_reply(frame) || frame.data[0] != 0x50 ||
        frame.data[1] != 0xb9 ||
        (frame.data[2] != 0x00 && frame.data[2] != 0x02)) return false;
    *authorized = frame.data[2] == 0x00;
    return true;
}

constexpr Frame primary_loader_entry() {
    return request({0x50, 0xc0, 0, 0, 0, 0, 0, 0});
}

constexpr bool parse_primary_loader_reply(const Frame &frame) {
    return is_reply(frame) && frame.data[0] == 0x50 &&
           frame.data[1] == 0xc6 && frame.data[2] == 0;
}

constexpr Frame ram_address(uint16_t address) {
    return request({0x50, 0x9c, 0, 0,
                    static_cast<uint8_t>(address >> 8),
                    static_cast<uint8_t>(address), 0, 0});
}

constexpr bool parse_ram_address_reply(const Frame &frame, uint16_t address) {
    return is_reply(frame) && frame.data[0] == 0x50 &&
           frame.data[1] == 0x9c && frame.data[2] == 0 &&
           frame.data[4] == static_cast<uint8_t>(address >> 8) &&
           frame.data[5] == static_cast<uint8_t>(address);
}

// A 1..6 byte RAM upload packet uses 50 A9..AE and zero-pads to eight bytes.
constexpr bool ram_upload_chunk(const uint8_t *bytes, std::size_t length,
                                Frame *frame) {
    if (!bytes || !frame || length == 0 || length > 6) return false;
    Payload payload{0x50, static_cast<uint8_t>(0xa8 + length), 0, 0, 0, 0, 0, 0};
    for (std::size_t i = 0; i < length; ++i) payload[2 + i] = bytes[i];
    *frame = request(payload);
    return true;
}

// The primary loader returns the checksum through the byte immediately
// following the uploaded Intel HEX record.
constexpr Frame ram_upload_checksum(uint16_t end_address) {
    return request({0x50, 0xb4, 0, 0,
                    static_cast<uint8_t>(end_address >> 8),
                    static_cast<uint8_t>(end_address), 0, 0});
}

constexpr Frame secondary_loader_start() {
    return request({0x50, 0xa0, 0, 0, 0, 0, 0, 0});
}

constexpr bool parse_secondary_loader_ack(const Frame &frame) {
    return is_reply(frame) && frame.data[0] == 0x50 && frame.data[1] == 0xa0;
}

struct LoaderAlive {
    uint16_t mcu_part_id = 0;
    uint8_t byte5 = 0;
    uint8_t byte6 = 0;
};

constexpr bool parse_secondary_loader_alive(const Frame &frame, LoaderAlive *alive) {
    if (!alive || !is_reply(frame) || frame.data[0] != 0xff ||
        frame.data[1] != 0xaf || frame.data[2] != 0x01) return false;
    alive->mcu_part_id = static_cast<uint16_t>((frame.data[3] << 8) | frame.data[4]);
    alive->byte5 = frame.data[5];
    alive->byte6 = frame.data[6];
    return is_supported_mcu_part_id(alive->mcu_part_id);
}

constexpr Frame configure_secondary_loader() {
    return request({0x50, 0xcc, 0x04, 0x04, 0, 0, 0, 0});
}

// Both SBLs populate data[3] = ((FCLKDIV & 0x3F) << 1) | (ECLKDIV & 0x3F),
// data[4] = FCLKDIV, and data[5] = ECLKDIV. On 16 MHz CEMs (div=9), data[3]
// is 0x1B ((0x1B & 3) == 3). On 8 MHz 9S12X CEMs such as 31327215 (div=4),
// data[3] is 0x0C while data[4]=0x84 and data[5]=0x84 have bit 7 (FDIVLD /
// EDIVLD) latched. Accept either representation.
constexpr bool parse_secondary_loader_config(const Frame &frame) {
    if (!is_reply(frame) || frame.data[0] != 0x50 ||
        frame.data[1] != 0xaf || frame.data[2] != 0x02) return false;
    if ((frame.data[3] & 0x03) == 0x03) return true;
    const bool fdiv_latched = (frame.data[4] & 0x80) != 0 &&
                              (frame.data[4] & 0x3f) != 0;
    const bool ediv_latched = (frame.data[5] & 0x80) != 0 &&
                              (frame.data[5] & 0x3f) != 0;
    return fdiv_latched && ediv_latched;
}

enum class MemoryArea : uint8_t { Flash = 0, Eeprom = 1, Register = 2 };

// The proven SBL accepts at most 128 bytes per 50 D0 request. Address-map
// policy is separate; MCU part ID and loader family must match before reads.
constexpr bool memory_read(MemoryArea area, uint8_t page, uint16_t address,
                           uint8_t length, Frame *frame) {
    if (!frame || static_cast<uint8_t>(area) > 2 || length == 0 || length > 128 ||
        static_cast<uint32_t>(address) + length > 0x10000) return false;
    *frame = request({0x50, 0xd0, static_cast<uint8_t>(area), page,
                      static_cast<uint8_t>(address >> 8),
                      static_cast<uint8_t>(address), 0, length});
    return true;
}

struct MemoryPacket {
    uint16_t index = 0;
    uint8_t count = 0;
    std::array<uint8_t, 5> bytes{};
};

constexpr bool parse_memory_packet(const Frame &frame, MemoryPacket *packet) {
    if (!packet || !is_reply(frame) || frame.data[0] < 0xa9 ||
        frame.data[0] > 0xad) return false;
    *packet = MemoryPacket{};
    packet->index = static_cast<uint16_t>((frame.data[1] << 8) | frame.data[2]);
    packet->count = static_cast<uint8_t>(frame.data[0] - 0xa8);
    for (std::size_t i = 0; i < packet->count; ++i)
        packet->bytes[i] = frame.data[3 + i];
    return true;
}

constexpr Frame memory_checksum() {
    return request({0x50, 0xb4, 0, 0, 0, 0, 0, 0});
}

constexpr bool parse_memory_checksum(const Frame &frame, uint8_t *checksum) {
    if (!checksum || !is_reply(frame) || frame.data[0] != 0x50 ||
        frame.data[1] != 0xb1) return false;
    *checksum = frame.data[2];
    return true;
}

} // namespace p1_wire
