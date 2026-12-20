// SPDX-License-Identifier: GPL-3.0-only
#include "p1_protocol.hpp"

#include <cstdio>

namespace {
int failures = 0;

void expect(bool condition, const char *description) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", description);
        ++failures;
    }
}

p1_wire::Frame reply(const p1_wire::Payload &payload) {
    return {p1_wire::kReplyId, true, 8, payload};
}
} // namespace

int main() {
    using namespace p1_wire;
    static_assert(kBitrate == 500000 && kRequestId == 0x000ffffe &&
                  kReplyId == 3, "verified P1 CAN addressing");
    static_assert(mode_enter().data[0] == 0xff &&
                  mode_enter().data[1] == 0x86, "bootloader entry bytes");
    static_assert(mode_exit().data[1] == 0xc8 &&
                  hardware_info().data[1] == 0x88, "session bytes");
    expect(mode_enter().extended && mode_enter().length == 8,
           "29-bit, eight-byte request frame");

    uint32_t part = 0;
    Frame identity = reply({0x50, 0x8e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01});
    expect(parse_hardware_info(identity, &part) && part == 1u,
           "nonzero BCD hardware identity");
    identity.data = {0x50, 0x8e, 0x00, 0x42, 0x94, 0x96, 0x72, 0x95};
    expect(parse_hardware_info(identity, &part) && part == UINT32_MAX,
           "largest accepted 32-bit hardware identity");
    identity.data[7] = 0x96;
    expect(!parse_hardware_info(identity, &part), "out-of-range hardware identity");
    identity.data = {0x50, 0x8e, 0, 0, 0, 0, 0, 0};
    expect(!parse_hardware_info(identity, &part), "zero hardware identity");
    identity.data[6] = 0xa0;
    expect(!parse_hardware_info(identity, &part), "invalid BCD hardware identity");
    identity.data[6] = 0;
    identity.extended = false;
    expect(!parse_hardware_info(identity, &part), "11-bit identity is rejected");
    identity.extended = true;
    identity.id = 4;
    expect(!parse_hardware_info(identity, &part), "wrong reply CAN ID is rejected");

    const Pin pin{0x12, 0x34, 0x56, 0x78, 0x90, 0x01};
    expect(valid_pin(pin), "six BCD authorization bytes");
    expect(!valid_pin(Pin{0x12, 0x34, 0xab, 0x78, 0x90, 0x01}),
           "non-BCD authorization byte rejected");
    const Frame trial = authorization_trial(pin);
    expect(trial.data == Payload{0x50, 0xbe, 0x12, 0x34, 0x56, 0x78, 0x90, 0x01},
           "P1 authorization remains in B0..B5 wire order");
    Frame checked{};
    expect(checked_authorization_trial(pin, &checked) && checked.data == trial.data,
           "checked BCD authorization builder");
    expect(!checked_authorization_trial(
                   Pin{0x12, 0x34, 0xab, 0x78, 0x90, 0x01}, &checked),
           "checked builder rejects non-BCD PIN");
    bool authorized = false;
    expect(parse_authorization_reply(reply({0x50, 0xb9, 0, 0, 0, 0, 0, 0}),
                                     &authorized) && authorized,
           "positive authorization status");
    expect(parse_authorization_reply(reply({0x50, 0xb9, 2, 0, 0, 0, 0, 0}),
                                     &authorized) && !authorized,
           "negative authorization status");
    expect(!parse_authorization_reply(reply({0x50, 0xb9, 1, 0, 0, 0, 0, 0}),
                                      &authorized),
           "unknown authorization status rejected");
    expect(!parse_authorization_reply(reply({0x50, 0xb9, 3, 0, 0, 0, 0, 0}),
                                      &authorized),
           "other nonstandard authorization status rejected");
    Frame noncanonical = reply({0x50, 0xb9, 0, 0x7f, 0, 0, 0, 0});
    expect(parse_authorization_reply(noncanonical, &authorized) && authorized,
           "positive parser currently ignores trailing bytes; audit must log raw frame");
    noncanonical.data[2] = 2;
    expect(parse_authorization_reply(noncanonical, &authorized) && !authorized,
           "negative parser currently ignores trailing bytes");
    noncanonical.data[1] = 0xba;
    expect(!parse_authorization_reply(noncanonical, &authorized),
           "other reply opcode is not an authorization result");
    noncanonical.data[1] = 0xb9;
    noncanonical.length = 7;
    expect(!parse_authorization_reply(noncanonical, &authorized),
           "short authorization reply is rejected");
    noncanonical.length = 8;
    noncanonical.extended = false;
    expect(!parse_authorization_reply(noncanonical, &authorized),
           "11-bit authorization reply is rejected");
    noncanonical.extended = true;
    noncanonical.id = 4;
    expect(!parse_authorization_reply(noncanonical, &authorized),
           "different CAN ID cannot authorize");

    expect(primary_loader_entry().data ==
                   Payload{0x50, 0xc0, 0, 0, 0, 0, 0, 0},
           "primary loader entry request");
    expect(parse_primary_loader_reply(reply({0x50, 0xc6, 0, 0, 0, 0, 0, 0})),
           "primary loader accepted");
    expect(!parse_primary_loader_reply(reply({0x50, 0xc6, 1, 0, 0, 0, 0, 0})),
           "primary loader rejection status");
    expect(ram_address(0x1400).data ==
                   Payload{0x50, 0x9c, 0, 0, 0x14, 0, 0, 0},
           "RAM loader upload address");
    expect(parse_ram_address_reply(reply({0x50, 0x9c, 0, 0, 0x14, 0, 0, 0}),
                                   0x1400),
           "RAM address acknowledgement");
    expect(!parse_ram_address_reply(reply({0x50, 0x9c, 0, 0, 0x15, 0, 0, 0}),
                                    0x1400),
           "different RAM address rejected");
    Frame upload{};
    const uint8_t bytes[6] = {1, 2, 3, 4, 5, 6};
    expect(ram_upload_chunk(bytes, 6, &upload) &&
                   upload.data == Payload{0x50, 0xae, 1, 2, 3, 4, 5, 6},
           "six-byte loader data packet");
    expect(ram_upload_chunk(bytes, 1, &upload) &&
                   upload.data == Payload{0x50, 0xa9, 1, 0, 0, 0, 0, 0},
           "short loader data packet");
    expect(!ram_upload_chunk(bytes, 0, &upload) &&
                   !ram_upload_chunk(bytes, 7, &upload),
           "loader upload length bounds");
    expect(ram_upload_checksum(0x3456).data ==
                   Payload{0x50, 0xb4, 0, 0, 0x34, 0x56, 0, 0},
           "9S12X RAM record checksum request names its end address");
    expect(secondary_loader_start().data ==
                   Payload{0x50, 0xa0, 0, 0, 0, 0, 0, 0},
           "secondary loader start request");
    expect(parse_secondary_loader_ack(reply({0x50, 0xa0, 0, 0, 0, 0, 0, 0})),
           "secondary loader acknowledgement");
    LoaderAlive alive{};
    expect(parse_secondary_loader_alive(
                   reply({0xff, 0xaf, 1, 0, 0x11, 0x09, 0x02, 0}), &alive) &&
                   alive.mcu_part_id == kVerifiedMcuPartId &&
                   alive.byte5 == 0x09 && alive.byte6 == 0x02,
           "secondary loader alive and MCU identity");
    expect(!parse_secondary_loader_alive(
                   reply({0xff, 0xaf, 1, 0, 0x22, 0, 0, 0}), &alive),
           "unknown MCU part ID rejected");
    expect(configure_secondary_loader().data ==
                   Payload{0x50, 0xcc, 4, 4, 0, 0, 0, 0},
           "secondary loader clock configuration");
    expect(parse_secondary_loader_config(
                   reply({0x50, 0xaf, 2, 3, 0, 0, 0, 0})),
           "both SBL clock dividers acknowledged");
    expect(!parse_secondary_loader_config(
                   reply({0x50, 0xaf, 2, 1, 0, 0, 0, 0})),
           "incomplete SBL clock divider acknowledgement");

    Frame read{};
    expect(memory_read(MemoryArea::Eeprom, 0, 0x0400, 128, &read) &&
                   read.data == Payload{0x50, 0xd0, 1, 0, 4, 0, 0, 128},
           "128-byte live EEPROM request");
    expect(memory_read(MemoryArea::Flash, 0x30, 0x8000, 128, &read) &&
                   read.data == Payload{0x50, 0xd0, 0, 0x30, 0x80, 0, 0, 128},
           "paged flash request");
    expect(!memory_read(MemoryArea::Flash, 0x30, 0xffff, 128, &read) &&
                   !memory_read(MemoryArea::Flash, 0x30, 0x8000, 0, &read) &&
                   !memory_read(static_cast<MemoryArea>(3), 0, 0x0400, 128, &read),
           "read request length and address bounds");
    MemoryPacket packet{};
    expect(parse_memory_packet(reply({0xad, 0, 7, 1, 2, 3, 4, 5}), &packet) &&
                   packet.index == 7 && packet.count == 5 &&
                   packet.bytes == std::array<uint8_t, 5>{1, 2, 3, 4, 5},
           "indexed five-byte SBL data packet");
    expect(!parse_memory_packet(reply({0xae, 0, 7, 1, 2, 3, 4, 5}), &packet),
           "out-of-range SBL data packet rejected");
    expect(memory_checksum().data ==
                   Payload{0x50, 0xb4, 0, 0, 0, 0, 0, 0},
           "last-transfer checksum request");
    uint8_t checksum = 0;
    expect(parse_memory_checksum(
                   reply({0x50, 0xb1, 0x7e, 0, 0, 0, 0, 0}), &checksum) &&
                   checksum == 0x7e,
           "last-transfer additive checksum response");

    if (failures) return 1;
    std::puts("P1 source-verified CAN wire protocol: OK");
    return 0;
}
