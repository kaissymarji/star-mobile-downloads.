// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace p1_transfer {

// Transport offsets are monotonic. The confirmed 9S12X EEPROM route maps the
// second 4 KiB back onto the same physical pages in one loader session.
constexpr uint32_t stream_total(uint32_t logical_total,
                                bool verify_in_session) {
    return verify_in_session ? 2u * logical_total : logical_total;
}

constexpr uint32_t physical_offset(uint32_t stream_offset,
                                   uint32_t logical_total,
                                   bool verify_in_session) {
    return verify_in_session ? stream_offset % logical_total : stream_offset;
}

} // namespace p1_transfer
