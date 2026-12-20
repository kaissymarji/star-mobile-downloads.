// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>

namespace p1_usb {

// Binary transfer stays on native USB. Each complete line is below the
// firmware's 1024-byte response buffer for a 512-byte block.
bool block_json(char *out, std::size_t capacity, uint32_t session_id,
                uint32_t sequence, uint32_t offset,
                const uint8_t *bytes, std::size_t length, uint32_t crc32);
bool done_json(char *out, std::size_t capacity, uint32_t session_id,
               const char *kind, uint32_t part, uint16_t mcu_part_id,
               uint32_t total, const uint8_t sha256[32],
               uint32_t logical_total = 0, bool verify_in_session = false);

} // namespace p1_usb
