// SPDX-License-Identifier: GPL-3.0-only
#include "P1Memory.h"
#include "P1RamLoaderData.h"

#include <cstdio>
#include <deque>

namespace {
int failures = 0;

void expect(bool condition, const char *description) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", description);
        ++failures;
    }
}

class FakeLink final : public p1_memory::CanLink {
public:
    uint32_t part = 1u;
    uint16_t mcu_part_id = 0x0011;
    uint8_t initee = 0x09;
    bool even_8mhz_dividers = false;
    bool cancel = false;
    bool fail_next_send = false;
    bool corrupt_checksum = false;
    bool packet_gap = false;
    uint32_t uploaded_bytes = 0;
    uint32_t ram_address_count = 0;
    uint32_t exit_count = 0;
    int exit_accept_limit = -1;
    uint32_t delay_total_ms = 0;
    uint32_t d0_count = 0;

    bool send(const p1_wire::Frame &frame) override {
        if (fail_next_send) {
            fail_next_send = false;
            return false;
        }
        if (frame.id != p1_wire::kRequestId || !frame.extended ||
            frame.length != 8) return false;
        const auto &data = frame.data;
        if (data[0] == 0xff && data[1] == 0xc8) {
            if (exit_accept_limit >= 0 &&
                exit_count >= static_cast<uint32_t>(exit_accept_limit))
                return false;
            ++exit_count;
        } else if (data[0] == 0x50 && data[1] == 0x88) {
            uint32_t value = part;
            p1_wire::Payload response{0x50, 0x8e, 0, 0, 0, 0, 0, 0};
            for (int i = 7; i >= 2; --i) {
                const uint8_t pair = static_cast<uint8_t>(value % 100);
                response[i] = static_cast<uint8_t>((pair / 10 << 4) | pair % 10);
                value /= 100;
            }
            push(response);
        } else if (data[0] == 0x50 && data[1] == 0xbe) {
            push({0x50, 0xb9, 0, 0, 0, 0, 0, 0});
        } else if (data[0] == 0x50 && data[1] == 0xc0) {
            push({0x50, 0xc6, 0, 0, 0, 0, 0, 0});
        } else if (data[0] == 0x50 && data[1] == 0x9c) {
            ++ram_address_count;
            upload_checksum_ = 0;
            push({0x50, 0x9c, 0, 0, data[4], data[5], 0, 0});
        } else if (data[0] == 0x50 && data[1] >= 0xa9 && data[1] <= 0xae) {
            uploaded_bytes += static_cast<uint32_t>(data[1] - 0xa8);
            for (uint8_t i = 0; i < data[1] - 0xa8; ++i)
                upload_checksum_ = static_cast<uint8_t>(upload_checksum_ +
                                                         data[2 + i]);
        } else if (data[0] == 0x50 && data[1] == 0xa0) {
            push({0x50, 0xa0, 0, 0, 0, 0, 0, 0});
            push({0xff, 0xaf, 1, static_cast<uint8_t>(mcu_part_id >> 8),
                  static_cast<uint8_t>(mcu_part_id), 0x09, 2, 0});
        } else if (data[0] == 0x50 && data[1] == 0xcc) {
            if (even_8mhz_dividers)
                push({0x50, 0xaf, 2, 0x0c, 0x84, 0x84, 0, 0});
            else
                push({0x50, 0xaf, 2, 3, 0, 0, 0, 0});
        } else if (data[0] == 0x50 && data[1] == 0xd0) {
            ++d0_count;
            const uint16_t address = static_cast<uint16_t>((data[4] << 8) | data[5]);
            const uint16_t length = static_cast<uint16_t>((data[6] << 8) | data[7]);
            last_checksum_ = 0;
            for (uint16_t offset = 0, packet = 0; offset < length; ++packet) {
                const uint8_t count = static_cast<uint8_t>(
                        length - offset < 5 ? length - offset : 5);
                p1_wire::Payload response{
                    static_cast<uint8_t>(0xa8 + count),
                    static_cast<uint8_t>(packet >> 8),
                    static_cast<uint8_t>(packet), 0, 0, 0, 0, 0};
                if (packet_gap && packet == 1) response[2] = 2;
                for (uint8_t i = 0; i < count; ++i) {
                    const uint8_t value = data[2] == 2 && address == 0x0012 ?
                        initee : static_cast<uint8_t>(address + offset + i +
                                                    data[3] * 2 + data[2]);
                    response[3 + i] = value;
                    last_checksum_ = static_cast<uint8_t>(last_checksum_ + value);
                }
                push(response);
                offset = static_cast<uint16_t>(offset + count);
            }
        } else if (data[0] == 0x50 && data[1] == 0xb4) {
            push({0x50, 0xb1,
                  static_cast<uint8_t>(((data[4] || data[5]) ?
                      upload_checksum_ : last_checksum_) +
                      (corrupt_checksum ? 1 : 0)),
                  0, 0, 0, 0, 0});
        } else {
            return false;
        }
        return true;
    }

    bool receive(p1_wire::Frame *frame, uint32_t) override {
        if (!frame || pending_.empty()) return false;
        *frame = pending_.front();
        pending_.pop_front();
        return true;
    }

    bool cancelled() const override { return cancel; }
    void delay_ms(uint32_t milliseconds) override {
        delay_total_ms += milliseconds;
    }

private:
    std::deque<p1_wire::Frame> pending_;
    uint8_t last_checksum_ = 0;
    uint8_t upload_checksum_ = 0;

    void push(const p1_wire::Payload &data) {
        pending_.push_back({p1_wire::kReplyId, true, 8, data});
    }
};

class CountingSink final : public p1_memory::BlockSink {
public:
    uint32_t bytes = 0;
    uint16_t blocks = 0;
    p1_memory::Block first{};
    p1_memory::Block last{};
    bool fail = false;

    bool consume(const p1_memory::Block &block) override {
        if (fail) return false;
        if (!blocks) first = block;
        last = block;
        ++blocks;
        bytes += block.length;
        return block.crc32 == p1_memory::crc32(block.bytes.data(), block.length);
    }
};

const p1_wire::Pin kPin{0x12, 0x34, 0x56, 0x78, 0x90, 0x01};

void make_ready(FakeLink &link, p1_memory::Reader &reader) {
    using p1_memory::Code;
    expect(reader.identify() == Code::Ok, "live identity before memory read");
    expect(reader.authorize(kPin) == Code::Ok, "positive authorization before loader");
    expect(reader.prepare() == Code::Ok, "checked HC12 loader upload and launch");
    expect(reader.ready() && reader.mcu_part_id() == 0x0011,
           "verified MCU map is ready");
    expect(link.uploaded_bytes == 2034 && link.ram_address_count == 66,
           "all 64 checked Intel HEX records uploaded without alteration");
}

} // namespace

int main() {
    using namespace p1_memory;
    static_assert(kLoaderRecords.size() == 64, "source-verified HEX records");
    uint32_t loader_bytes = 0;
    for (const LoaderRecord &record : kLoaderRecords) loader_bytes += record.length;
    expect(loader_bytes == 2034 && kLoaderRecords.front().address == 0x1400 &&
           kLoaderRecords.back().address == 0x3520,
           "checked 2034-byte HC12 loader layout");
    const uint8_t vector[9] = {'1','2','3','4','5','6','7','8','9'};
    expect(crc32(vector, 9) == 0xcbf43926, "standard IEEE CRC-32 vector");

    FakeLink link;
    Reader reader(link);
    CountingSink sink;
    ReadStats stats{};
    expect(reader.read_eeprom(sink, &stats) == Code::InvalidState,
           "memory read blocked before live identity and authorization");
    make_ready(link, reader);
    expect(reader.part() == 1u, "live nonzero part retained");
    expect(reader.read_eeprom(sink, &stats) == Code::Ok &&
           stats.initee == 0x09 && stats.blocks == 24 && stats.bytes == 3072 &&
           sink.blocks == 24 && sink.bytes == 3072,
           "24 checksum-verified 128-byte live EEPROM blocks");
    expect(sink.first.address == 0x0400 && sink.last.address == 0x0f80 &&
           sink.first.area == p1_wire::MemoryArea::Eeprom,
           "EEPROM first 1 KiB is never read or emitted");
    expect(reader.read_flash(sink, &stats) == Code::Ok &&
           stats.blocks == 2048 && stats.bytes == 262144,
           "all sixteen 16-KiB flash pages and 2048 checked blocks");
    expect(sink.last.page == 0x3f && sink.last.address == 0xbf80 &&
           sink.blocks == 24 + 2048,
           "last flash page/address and streaming block count");
    const uint32_t delay_before_exit = link.delay_total_ms;
    expect(reader.exit_mode() == Code::Ok && link.exit_count == 1 &&
           link.delay_total_ms == delay_before_exit + 20 && !reader.ready(),
           "first queued FF C8 stops redundant memory exits");

    FakeLink one_exit;
    one_exit.exit_accept_limit = 1;
    Reader one_exit_reader(one_exit);
    expect(one_exit_reader.exit_mode() == Code::Ok &&
           one_exit.exit_count == 1 && one_exit.delay_total_ms == 20,
           "first successful memory exit avoids later no-ACK sends");
    FakeLink retry_exit;
    retry_exit.fail_next_send = true;
    Reader retry_exit_reader(retry_exit);
    expect(retry_exit_reader.exit_mode() == Code::Ok &&
           retry_exit.exit_count == 1 && retry_exit.delay_total_ms == 40,
           "memory exit retries only when first send was not queued");
    FakeLink no_exit;
    no_exit.exit_accept_limit = 0;
    Reader no_exit_reader(no_exit);
    expect(no_exit_reader.exit_mode() == Code::Transport &&
           no_exit.exit_count == 0 && no_exit.delay_total_ms == 60,
           "no queued FF C8 reports unconfirmed exit");

    FakeLink pull_link;
    Reader pull_reader(pull_link);
    make_ready(pull_link, pull_reader);
    Block pulled[4]{};
    for (uint16_t i = 0; i < 4; ++i) {
        const Code result = pull_reader.read_verified_block(
                p1_wire::MemoryArea::Eeprom, 0,
                static_cast<uint16_t>(0x0400 + i * 128), 128, &pulled[i]);
        expect(result == Code::Ok && pull_reader.ready() &&
               pulled[i].address == 0x0400 + i * 128,
               "sequential 128-byte pull keeps loader session ready");
    }
    expect(pull_reader.initee() == 0x09 && pull_link.d0_count == 5,
           "first EEPROM pull validates INITEE once, then streams four blocks");
    Block repeated{};
    expect(pull_reader.read_verified_block(p1_wire::MemoryArea::Eeprom, 0,
           0x0400, 128, &repeated) == Code::Ok &&
           repeated.bytes == pulled[0].bytes &&
           repeated.crc32 == pulled[0].crc32 && pull_reader.ready(),
           "same block may be retried without moving stream state");

    const auto invalid_range = [](p1_wire::MemoryArea area, uint8_t page,
                                  uint16_t address, uint8_t length,
                                  const char *description) {
        FakeLink local_link;
        Reader local_reader(local_link);
        make_ready(local_link, local_reader);
        Block output{};
        expect(local_reader.read_verified_block(area, page, address, length,
                                                &output) == Code::Protocol &&
               !local_reader.ready() && local_link.d0_count == 0,
               description);
    };
    invalid_range(p1_wire::MemoryArea::Eeprom, 0, 0x03ff, 1,
                  "EEPROM register-masked first 1KiB rejected");
    invalid_range(p1_wire::MemoryArea::Eeprom, 0, 0x0fff, 2,
                  "EEPROM end crossing rejected");
    invalid_range(p1_wire::MemoryArea::Eeprom, 1, 0x0400, 128,
                  "EEPROM page other than zero rejected");
    invalid_range(p1_wire::MemoryArea::Flash, 0x2f, 0x8000, 128,
                  "flash page below 0x30 rejected");
    invalid_range(p1_wire::MemoryArea::Flash, 0x40, 0x8000, 128,
                  "flash page above 0x3F rejected");
    invalid_range(p1_wire::MemoryArea::Flash, 0x30, 0xbfff, 2,
                  "flash window end crossing rejected");
    invalid_range(p1_wire::MemoryArea::Register, 0, 0x0012, 1,
                  "raw register pull rejected");
    invalid_range(p1_wire::MemoryArea::Flash, 0x30, 0x8000, 0,
                  "zero-length pull rejected");

    FakeLink swapped;
    Reader swapped_reader(swapped);
    expect(swapped_reader.identify() == Code::Ok &&
           swapped_reader.authorize(kPin) == Code::Ok,
           "swap test preconditions");
    swapped.part = 2u;
    expect(swapped_reader.prepare() == Code::PartChanged &&
           swapped.uploaded_bytes == 0,
           "same-session part mismatch stops before loader upload");

    FakeLink other_mcu;
    other_mcu.mcu_part_id = 0x0033;
    Reader other_reader(other_mcu);
    expect(other_reader.identify() == Code::Ok &&
           other_reader.authorize(kPin) == Code::Ok &&
           other_reader.prepare() == Code::UnsupportedMcu &&
           other_reader.mcu_part_id() == 0x0033 &&
           other_mcu.uploaded_bytes == 2034 && !other_reader.ready(),
           "non-0x0011 MCU cannot enter memory-read state");

    FakeLink unlisted_mcu;
    unlisted_mcu.mcu_part_id = 0xC411;
    Reader unlisted_reader(unlisted_mcu);
    expect(unlisted_reader.identify() == Code::Ok &&
           unlisted_reader.authorize(kPin) == Code::Ok &&
           unlisted_reader.prepare() == Code::UnsupportedMcu &&
           unlisted_reader.mcu_part_id() == 0xC411 &&
           !unlisted_reader.ready(),
           "unlisted live MCU ID remains visible for capability reporting");

    FakeLink bad_map;
    Reader map_reader(bad_map);
    make_ready(bad_map, map_reader);
    bad_map.initee = 0x00;
    CountingSink map_sink;
    expect(map_reader.read_eeprom(map_sink, &stats) ==
                   Code::UnsupportedEepromMap && map_sink.blocks == 0,
           "unsupported INITEE map emits no EEPROM block");

    FakeLink bad_sum;
    Reader sum_reader(bad_sum);
    make_ready(bad_sum, sum_reader);
    bad_sum.corrupt_checksum = true;
    CountingSink sum_sink;
    expect(sum_reader.read_eeprom(sum_sink, &stats) == Code::Integrity &&
           sum_sink.blocks == 0,
           "SBL additive checksum failure blocks output");

    FakeLink gap;
    Reader gap_reader(gap);
    make_ready(gap, gap_reader);
    gap.packet_gap = true;
    CountingSink gap_sink;
    expect(gap_reader.read_eeprom(gap_sink, &stats) == Code::Protocol &&
           gap_sink.blocks == 0, "packet gap cannot publish memory");

    FakeLink stopped;
    Reader stopped_reader(stopped);
    make_ready(stopped, stopped_reader);
    stopped.cancel = true;
    CountingSink stopped_sink;
    expect(stopped_reader.read_flash(stopped_sink, &stats) == Code::Cancelled &&
           stopped_sink.blocks == 0,
           "cancellation leaves complete-image publication to caller");

    // --- v58 9S12X Right-MCU (31327215 MC9S12XDT384 0xC411 & 31254749 MC9S12XDT256 0xC001) ---
    static_assert(kHcs12xLoaderRecords.size() == 66, "source-verified 9S12X HEX records");
    uint32_t loader_9x_bytes = 0;
    for (const LoaderRecord &record : kHcs12xLoaderRecords)
        loader_9x_bytes += record.length;
    expect(loader_9x_bytes == 2094 &&
           kHcs12xLoaderRecords.front().address == 0x1400,
           "checked 2094-byte 9S12X loader layout");

    FakeLink link_31327215;
    link_31327215.part = 31327215u;
    link_31327215.mcu_part_id = 0xC411;
    link_31327215.even_8mhz_dividers = true;
    link_31327215.initee = 0x00; // 9S12X must NOT read 0x0012 INITEE!
    Reader reader_31327215(link_31327215, 31327215u);
    expect(reader_31327215.identify() == Code::Ok &&
           reader_31327215.authorize(kPin) == Code::Ok &&
           reader_31327215.prepare() == Code::Ok &&
           reader_31327215.ready() &&
           reader_31327215.mcu_part_id() == 0xC411 &&
           link_31327215.uploaded_bytes == 2094 &&
           link_31327215.ram_address_count == 68,
           "31327215 auto-selects 9S12X loader and accepts 8 MHz 0x84 FDIVLD/EDIVLD");
    CountingSink sink_9x;
    ReadStats stats_9x{};
    expect(reader_31327215.read_eeprom(sink_9x, &stats_9x) == Code::Ok &&
           stats_9x.bytes == 4096 && stats_9x.blocks == 32 &&
           sink_9x.bytes == 4096 && sink_9x.blocks == 32 &&
           link_31327215.d0_count == 32 &&
           sink_9x.first.page == 0xFC && sink_9x.first.address == 0x0800 &&
           sink_9x.last.page == 0xFF && sink_9x.last.address == 0x0F80,
           "31327215 reads all 4096 live EEPROM bytes across EPAGE 0xFC..0xFF without 0x0012");
    CountingSink flash_9x;
    ReadStats fstats_9x{};
    expect(reader_31327215.read_flash(flash_9x, &fstats_9x) == Code::Ok &&
           fstats_9x.bytes == 393216 && fstats_9x.blocks == 3072 &&
           flash_9x.first.page == 0xE0 && flash_9x.first.address == 0x8000 &&
           flash_9x.last.page == 0xFF && flash_9x.last.address == 0xBF80,
           "31327215 reads all 384 KB (24 x 16 KB) flash across PPAGE 0xE0..0xE7, 0xF0..0xFF");

    FakeLink corrupt_9x_loader;
    corrupt_9x_loader.part = 23456789u;
    corrupt_9x_loader.mcu_part_id = 0xC411;
    corrupt_9x_loader.even_8mhz_dividers = true;
    corrupt_9x_loader.corrupt_checksum = true;
    Reader corrupt_9x_reader(corrupt_9x_loader, 23456789u,
                             p1_wire::LoaderFamily::Hcs12X);
    expect(corrupt_9x_reader.identify() == Code::Ok &&
           corrupt_9x_reader.authorize(kPin) == Code::Ok &&
           corrupt_9x_reader.prepare() == Code::Integrity &&
           !corrupt_9x_reader.ready(),
           "unlisted P1 part cannot execute a corrupt 9S12X RAM record");

    FakeLink unlisted_9x;
    unlisted_9x.part = 23456789u;
    unlisted_9x.mcu_part_id = 0xC411;
    unlisted_9x.even_8mhz_dividers = true;
    Reader unlisted_9x_reader(unlisted_9x, 23456789u,
                              p1_wire::LoaderFamily::Hcs12X);
    expect(unlisted_9x_reader.identify() == Code::Ok &&
           unlisted_9x_reader.authorize(kPin) == Code::Ok &&
           unlisted_9x_reader.prepare() == Code::Ok &&
           unlisted_9x_reader.ready() &&
           unlisted_9x_reader.mcu_part_id() == 0xC411,
           "unlisted nonzero P1 part accepts the live 9S12X MCU and loader");

    // 31254749 (0xC001 MC9S12XDT256): 4 KB live EEPROM + 256 KB Flash (0xE0..0xE7, 0xF8..0xFF)
    FakeLink link_31254749;
    link_31254749.part = 31254749u;
    link_31254749.mcu_part_id = 0xC001;
    link_31254749.even_8mhz_dividers = true;
    Reader reader_31254749(link_31254749, 31254749u);
    CountingSink flash_256x;
    ReadStats fstats_256x{};
    expect(reader_31254749.identify() == Code::Ok &&
           reader_31254749.authorize(kPin) == Code::Ok &&
           reader_31254749.prepare() == Code::Ok &&
           reader_31254749.read_flash(flash_256x, &fstats_256x) == Code::Ok &&
           fstats_256x.bytes == 262144 && fstats_256x.blocks == 2048,
           "31254749 0xC001 reads 256 KB flash across PPAGE 0xE0..0xE7, 0xF8..0xFF");
    Block forbidden_gap{};
    expect(reader_31254749.read_verified_block(p1_wire::MemoryArea::Flash,
           0xF0, 0x8000, 128, &forbidden_gap) == Code::Protocol &&
           !reader_31254749.ready(),
           "0xC001 256 KB 9S12X rejects unmapped PPAGE 0xF0");

    // Cross-family isolation: 9S12X loader uploaded to 0x0011 MCU fails closed
    FakeLink mismatch_9x_on_hc12;
    mismatch_9x_on_hc12.part = 31327215u;
    mismatch_9x_on_hc12.mcu_part_id = 0x0011;
    Reader mismatch_reader(mismatch_9x_on_hc12, 31327215u);
    expect(mismatch_reader.identify() == Code::Ok &&
           mismatch_reader.authorize(kPin) == Code::Ok &&
           mismatch_reader.prepare() == Code::UnsupportedMcu &&
           mismatch_reader.mcu_part_id() == 0x0011 &&
           !mismatch_reader.ready(),
           "9S12X loader refuses 0x0011 MCU while retaining mcu_part_id for retry");

    if (failures) return 1;
    std::puts("P1 HC12 loader and checksum-verified memory stream: OK");
    return 0;
}
