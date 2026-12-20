// SPDX-License-Identifier: GPL-3.0-only
#include "P1TransferPlan.h"

#include <cstdint>
#include <cstdio>

int main() {
    using p1_transfer::physical_offset;
    using p1_transfer::stream_total;
    static_assert(stream_total(4096, true) == 8192,
                  "two passes over one 4 KiB EEPROM");
    static_assert(stream_total(4096, false) == 4096,
                  "legacy transfer length unchanged");
    static_assert(physical_offset(0, 4096, true) == 0,
                  "first pass starts at EPAGE FC");
    static_assert(physical_offset(4095, 4096, true) == 4095,
                  "first pass ends at EPAGE FF");
    static_assert(physical_offset(4096, 4096, true) == 0,
                  "second pass returns to EPAGE FC");
    static_assert(physical_offset(8191, 4096, true) == 4095,
                  "second pass ends at EPAGE FF");
    static_assert(physical_offset(4096, 4096, false) == 4096,
                  "legacy offset never wraps");

    uint32_t blocks = 0;
    for (uint32_t offset = 0; offset < stream_total(4096, true);
         offset += 128, ++blocks) {
        const uint32_t mapped = physical_offset(offset, 4096, true);
        const unsigned page = 0xfcu + mapped / 0x400u;
        const uint16_t address = static_cast<uint16_t>(
                (page == 0xff ? 0x0c00u : 0x0800u) + mapped % 0x400u);
        if (page < 0xfc || page > 0xff || address < 0x0800 ||
            address + 128 > (page == 0xff ? 0x1000 : 0x0c00) ||
            mapped != physical_offset(offset + 4096u < 8192u ?
                    offset + 4096u : offset - 4096u, 4096, true))
            return 1;
    }
    if (blocks != 64) return 2;
    std::puts("P1 in-session 2x4KB EEPROM stream plan: OK");
    return 0;
}
