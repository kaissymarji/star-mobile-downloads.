// SPDX-License-Identifier: GPL-3.0-only
// Real P1S3/P1S5 records in fake FRAM prove that each profile sees both
// alternate header slots before replacing their shared address range.
#include "../main/P1FramOwner.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>

class FakeFram final : public p2::FramBytes {
public:
    std::array<uint8_t, 0x8000> data{};
    bool fail_read = false;
    FakeFram() { data.fill(0xff); }
    bool read(uint16_t at, uint8_t *out, std::size_t size) override {
        if (fail_read || !out || uint32_t(at) + size > data.size())
            return false;
        std::memcpy(out, data.data() + at, size);
        return true;
    }
    bool write(uint16_t at, const uint8_t *in, std::size_t size) override {
        if (!in || uint32_t(at) + size > data.size()) return false;
        std::memcpy(data.data() + at, in, size);
        return true;
    }
};

static p1_s3::Record s3_record() {
    p1_alt::Engine engine(1u, p1_alt::ShuffledOrder245031, 1234567u);
    p1_s3::Record record{};
    assert(engine.exportCheckpoint(record.point));
    std::memcpy(record.module, "P1-0000000001-001", 18);
    record.sessionId = 0x44556677u;
    assert(p1_s3::validRecord(record));
    return record;
}

static p1_depth_journal::Record s5_record() {
    p1_depth_journal::Record record{};
    record.session_id = 0x44556677u;
    record.part = 2u;
    record.profile_fingerprint = 0x12345678u;
    std::memcpy(record.module_id, "P1-DEPTH-UNIT", 14);
    std::memcpy(record.profile_id, "P1-DEPTH-S2", 12);
    record.rank_seed = 0x76543210u;
    assert(p1_depth_journal::valid(record));
    return record;
}

int main() {
    using p1_fram_owner::Kind;
    FakeFram empty;
    assert(p1_fram_owner::inspect(empty) == Kind::Empty);
    assert(p1_fram_owner::can_write_s3(Kind::Empty));
    assert(p1_fram_owner::can_replace_s5(Kind::Empty, false));
    FakeFram importing;
    importing.data[p1_depth_journal::ArchiveImportMarker] =
        p1_depth_journal::ArchiveImportActive;
    assert(p1_fram_owner::inspect(importing) == Kind::S5);
    assert(!p1_fram_owner::can_write_s3(
        p1_fram_owner::inspect(importing)));

    FakeFram s3;
    p1_s3::Journal old_journal(s3);
    auto old = s3_record();
    p1_s3::Record before{};
    assert(old_journal.load(before) == p1_s3::LoadStatus::Empty);
    assert(old_journal.save(old));
    assert(p1_fram_owner::inspect(s3) == Kind::S3);
    assert(p1_fram_owner::can_write_s3(Kind::S3));
    assert(!p1_fram_owner::can_replace_s5(Kind::S3, false));
    assert(p1_fram_owner::can_replace_s5(Kind::S3, true));
    old.activeElapsedUs = 1000000u;
    assert(old_journal.save(old)); // Committed alternate P1S3 slot.
    std::fill(s3.data.begin() + p1_s3::Slot0,
              s3.data.begin() + p1_s3::Slot1, 0);
    p1_s3::Record recovered{};
    p1_s3::Journal second_slot_only(s3);
    assert(second_slot_only.load(recovered) == p1_s3::LoadStatus::Loaded);
    assert(recovered.activeElapsedUs == old.activeElapsedUs);
    // The P1S5 journal alone calls this empty: its alternate header is
    // inside the now-blank first P1S3 slot, not at the valid P1S3 Slot1.
    p1_depth_journal::Journal blind_depth(s3);
    p1_depth_journal::Record ignored{};
    assert(blind_depth.load(ignored) ==
           p1_depth_journal::LoadStatus::Empty);
    assert(p1_fram_owner::inspect(s3) == Kind::S3);
    assert(!p1_fram_owner::can_replace_s5(
        p1_fram_owner::inspect(s3), false));

    FakeFram short_label;
    auto short_record = s3_record();
    std::memset(short_record.module, 0, sizeof(short_record.module));
    std::memcpy(short_record.module, "BENCH-A", 8);
    assert(p1_s3::validRecord(short_record));
    p1_s3::Journal short_journal(short_label);
    assert(short_journal.save(short_record));
    p1_s3::Record short_recovered{};
    assert(short_journal.load(short_recovered) == p1_s3::LoadStatus::Loaded);
    assert(std::strcmp(short_recovered.module, "BENCH-A") == 0);
    assert(p1_fram_owner::inspect(short_label) == Kind::S3);

    FakeFram s5;
    p1_depth_journal::Journal depth(s5);
    assert(depth.begin(s5_record()));
    assert(p1_fram_owner::inspect(s5) == Kind::S5);
    assert(!p1_fram_owner::can_write_s3(Kind::S5));
    assert(depth.append_score(7)); // Committed alternate P1S5 header.
    s5.data[p1_depth_journal::Header0] = 0; // Interrupted old-slot erase.
    p1_depth_journal::Journal recovered_depth(s5);
    assert(recovered_depth.load(ignored) ==
           p1_depth_journal::LoadStatus::Loaded);
    assert(ignored.completed_cells == 1);
    assert(p1_fram_owner::inspect(s5) == Kind::S5);
    assert(!p1_fram_owner::can_write_s3(
        p1_fram_owner::inspect(s5)));

    FakeFram mixed = s5;
    // A partially converted region must not be erased by either profile
    // without an explicit host discard decision.
    std::memcpy(mixed.data.data() + p1_s3::Slot1,
                s3.data.data() + p1_s3::Slot1, p1_s3::HeaderBytes);
    assert(p1_fram_owner::inspect(mixed) == Kind::Mixed);
    assert(!p1_fram_owner::can_write_s3(Kind::Mixed));
    assert(!p1_fram_owner::can_replace_s5(Kind::Mixed, false));
    assert(p1_fram_owner::can_replace_s5(Kind::Mixed, true));

    FakeFram unreadable_owner;
    unreadable_owner.data[p1_s3::Slot0 + 1] = 0x42;
    assert(p1_fram_owner::inspect(unreadable_owner) == Kind::Unknown);
    assert(!p1_fram_owner::can_write_s3(Kind::Unknown));
    assert(!p1_fram_owner::can_replace_s5(Kind::Unknown, false));
    assert(p1_fram_owner::can_replace_s5(Kind::Unknown, true));

    mixed.fail_read = true;
    assert(p1_fram_owner::inspect(mixed) == Kind::Unavailable);
    assert(!p1_fram_owner::can_write_s3(Kind::Unavailable));
    assert(!p1_fram_owner::can_replace_s5(Kind::Unavailable, true));
}
