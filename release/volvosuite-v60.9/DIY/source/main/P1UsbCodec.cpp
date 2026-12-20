// SPDX-License-Identifier: GPL-3.0-only
#include "P1UsbCodec.h"

#include <cstdio>
#include <cstring>

namespace p1_usb {

namespace {
constexpr char Base64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr char Hex[] = "0123456789abcdef";
}

bool block_json(char *out, std::size_t capacity, uint32_t session_id,
                uint32_t sequence, uint32_t offset,
                const uint8_t *bytes, std::size_t length, uint32_t crc32) {
    if (!out || !bytes || length == 0 || length > 512 || capacity == 0)
        return false;
    const int head = std::snprintf(out, capacity,
            "{\"proto\":1,\"op\":\"p1block\",\"platform\":\"p1\","
            "\"sid\":%lu,\"seq\":%lu,\"offset\":%lu,\"len\":%u,"
            "\"crc32\":\"%08lx\",\"base64\":\"",
            static_cast<unsigned long>(session_id),
            static_cast<unsigned long>(sequence),
            static_cast<unsigned long>(offset),
            static_cast<unsigned>(length),
            static_cast<unsigned long>(crc32));
    if (head < 0 || static_cast<std::size_t>(head) >= capacity) return false;
    std::size_t used = static_cast<std::size_t>(head);
    const std::size_t encoded = ((length + 2) / 3) * 4;
    if (used + encoded + 4 > capacity) return false;
    for (std::size_t i = 0; i < length; i += 3) {
        const uint32_t value = (static_cast<uint32_t>(bytes[i]) << 16) |
                (i + 1 < length ? static_cast<uint32_t>(bytes[i + 1]) << 8 : 0) |
                (i + 2 < length ? bytes[i + 2] : 0);
        out[used++] = Base64[(value >> 18) & 63];
        out[used++] = Base64[(value >> 12) & 63];
        out[used++] = i + 1 < length ? Base64[(value >> 6) & 63] : '=';
        out[used++] = i + 2 < length ? Base64[value & 63] : '=';
    }
    out[used++] = '"';
    out[used++] = '}';
    out[used] = 0;
    return true;
}

bool done_json(char *out, std::size_t capacity, uint32_t session_id,
               const char *kind, uint32_t part, uint16_t mcu_part_id,
               uint32_t total, const uint8_t sha256[32],
               uint32_t logical_total, bool verify_in_session) {
    if (!out || !kind || !sha256 ||
        (std::strcmp(kind, "eeprom") != 0 &&
         std::strcmp(kind, "flash") != 0) ||
        (verify_in_session && (std::strcmp(kind, "eeprom") != 0 ||
         logical_total != 4096u || total != 8192u))) return false;
    char digest[65]{};
    for (unsigned i = 0; i < 32; ++i) {
        digest[2 * i] = Hex[sha256[i] >> 4];
        digest[2 * i + 1] = Hex[sha256[i] & 15];
    }
    const int count = std::snprintf(out, capacity,
            "{\"proto\":1,\"op\":\"p1done\",\"platform\":\"p1\","
            "\"sid\":%lu,\"kind\":\"%s\",\"part\":%lu,"
            "\"mcuPartId\":\"0x%04x\",%s\"total\":%lu,\"sha256\":\"%s\"}",
            static_cast<unsigned long>(session_id), kind,
            static_cast<unsigned long>(part),
            static_cast<unsigned>(mcu_part_id),
            verify_in_session ?
                "\"verificationMode\":\"in_session_double\",\"logicalTotal\":4096," : "",
            static_cast<unsigned long>(total), digest);
    return count > 0 && static_cast<std::size_t>(count) < capacity;
}

} // namespace p1_usb
