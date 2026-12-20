// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1DepthJournal.h"
#include "p1_protocol.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

// The P1S5 journal ends at 0x7ff8, which is its interrupted-import marker.
// The seven remaining bytes hold six 7-bit decimal PIN bytes (42 bits) and a
// 14-bit integrity tag over the PIN and module/session/profile binding.
// Write and read back this sidecar *before* committing Phase::Found. A crash
// before the Found header cannot expose the sidecar; a committed Found header
// always has a previously verified sidecar. No P2/P3 FRAM addresses are used.
namespace p1_found_pin {

constexpr uint16_t Begin = p1_depth_journal::ArchiveImportMarker + 1u;
constexpr std::size_t Bytes = 7;
static_assert(Begin == 0x7ff9);
static_assert(Begin + Bytes == 0x8000);

inline uint16_t crc_byte(uint16_t crc, uint8_t value) {
    crc ^= static_cast<uint16_t>(value) << 6u;
    for (unsigned bit = 0; bit < 8; ++bit)
        crc = static_cast<uint16_t>(((crc & 0x2000u) ?
            (crc << 1u) ^ 0x0805u : crc << 1u) & 0x3fffu);
    return crc;
}

inline uint16_t checksum(const p1_depth_journal::Record &identity,
                         const p1_wire::Pin &pin) {
    uint16_t crc = 0x29a7u;
    const uint32_t numbers[] = {identity.part, identity.session_id,
                                identity.profile_fingerprint};
    for (uint32_t value : numbers)
        for (unsigned i = 0; i < 4; ++i)
            crc = crc_byte(crc, static_cast<uint8_t>(value >> (i * 8u)));
    for (char c : identity.module_id)
        crc = crc_byte(crc, static_cast<uint8_t>(c));
    for (char c : identity.profile_id)
        crc = crc_byte(crc, static_cast<uint8_t>(c));
    for (uint8_t value : identity.shuffle)
        crc = crc_byte(crc, value);
    for (uint8_t value : pin)
        crc = crc_byte(crc, p1_wire::bcd_to_decimal(value));
    return crc;
}

class Store {
public:
    explicit Store(p2::FramBytes &bytes) : bytes_(bytes) {}

    bool save(const p1_depth_journal::Record &identity,
              const p1_wire::Pin &pin) {
        if (!p1_depth_journal::valid(identity) ||
            !p1_wire::valid_pin(pin)) return false;
        std::array<uint8_t, Bytes> encoded{};
        uint64_t packed = static_cast<uint64_t>(checksum(identity, pin)) << 42u;
        for (unsigned i = 0; i < pin.size(); ++i)
            packed |= uint64_t(p1_wire::bcd_to_decimal(pin[i])) << (i * 7u);
        for (unsigned i = 0; i < encoded.size(); ++i)
            encoded[i] = static_cast<uint8_t>(packed >> (i * 8u));
        std::array<uint8_t, Bytes> checked{};
        return bytes_.write(Begin, encoded.data(), encoded.size()) &&
               bytes_.read(Begin, checked.data(), checked.size()) &&
               checked == encoded;
    }

    bool load(const p1_depth_journal::Record &found,
              p1_wire::Pin &out) const {
        out.fill(0);
        std::array<uint8_t, Bytes> encoded{};
        if (!bytes_.read(Begin, encoded.data(), encoded.size())) return false;
        return decode_raw(found, encoded.data(), out);
    }

    bool export_raw(const p1_depth_journal::Record &found,
                    uint8_t out[Bytes]) const {
        if (!out || !bytes_.read(Begin, out, Bytes)) return false;
        p1_wire::Pin checked{};
        return decode_raw(found, out, checked);
    }

    static bool decode_raw(const p1_depth_journal::Record &found,
                           const uint8_t raw[Bytes], p1_wire::Pin &out) {
        out.fill(0);
        if (!raw || !p1_depth_journal::valid(found) ||
            found.phase != p1_depth_journal::Phase::Found) return false;
        uint64_t packed = 0;
        for (unsigned i = 0; i < Bytes; ++i)
            packed |= uint64_t(raw[i]) << (i * 8u);
        p1_wire::Pin checked{};
        for (unsigned i = 0; i < checked.size(); ++i) {
            const uint8_t decimal = static_cast<uint8_t>(
                (packed >> (i * 7u)) & 0x7fu);
            if (decimal > 99) return false;
            checked[i] = static_cast<uint8_t>(
                ((decimal / 10u) << 4u) | (decimal % 10u));
        }
        if (static_cast<uint16_t>(packed >> 42u) !=
            checksum(found, checked)) return false;
        out = checked;
        return true;
    }

private:
    p2::FramBytes &bytes_;
};

} // namespace p1_found_pin
