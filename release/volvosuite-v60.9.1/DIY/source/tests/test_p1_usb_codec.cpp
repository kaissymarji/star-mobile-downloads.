// SPDX-License-Identifier: GPL-3.0-only
#include "P1UsbCodec.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

int main() {
    uint8_t block[512]{};
    for (unsigned i = 0; i < sizeof(block); ++i)
        block[i] = static_cast<uint8_t>(i);
    char response[1024]{};
    if (!p1_usb::block_json(response, sizeof(response), 123, 511,
                            261632, block, sizeof(block), 0x12345678)) return 1;
    if (std::strlen(response) >= sizeof(response) ||
        !std::strstr(response, "\"seq\":511") ||
        !std::strstr(response, "\"offset\":261632") ||
        !std::strstr(response, "\"crc32\":\"12345678\"") ||
        !std::strstr(response, "\"base64\":\"AAECAwQF")) return 2;
    if (p1_usb::block_json(response, 100, 1, 0, 0, block, 512, 0)) return 3;
    uint8_t sha[32]{};
    for (unsigned i = 0; i < sizeof(sha); ++i) sha[i] = static_cast<uint8_t>(i);
    if (!p1_usb::done_json(response, sizeof(response), 123, "flash",
                           1u, 0x0011, 262144, sha)) return 4;
    if (!std::strstr(response, "\"mcuPartId\":\"0x0011\"") ||
        !std::strstr(response, "00010203040506070809")) return 5;
    if (!p1_usb::done_json(response, sizeof(response), 123, "eeprom",
                           23456789u, 0xc411, 8192, sha, 4096, true) ||
        !std::strstr(response, "\"verificationMode\":\"in_session_double\"") ||
        !std::strstr(response, "\"logicalTotal\":4096") ||
        !std::strstr(response, "\"total\":8192")) return 7;
    if (p1_usb::done_json(response, sizeof(response), 123, "eeprom",
                          23456789u, 0xc411, 4096, sha, 4096, true)) return 8;
    if (p1_usb::done_json(response, sizeof(response), 1, "bad", 1, 0x11, 1,
                          sha)) return 6;
    std::puts("P1 512-byte USB JSON framing: OK");
    return 0;
}
