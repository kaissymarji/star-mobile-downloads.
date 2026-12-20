#include "../main/P1FoundPin.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

class FakeFram final : public p2::FramBytes {
public:
    std::array<uint8_t, 0x8000> data{};
    int tear_after = -1;
    bool read(uint16_t at, uint8_t *out, std::size_t n) override {
        if (std::size_t(at) + n > data.size()) return false;
        std::memcpy(out, data.data() + at, n);
        return true;
    }
    bool write(uint16_t at, const uint8_t *in, std::size_t n) override {
        if (std::size_t(at) + n > data.size()) return false;
        if (tear_after >= 0) {
            const std::size_t copied = static_cast<std::size_t>(tear_after) < n ?
                static_cast<std::size_t>(tear_after) : n;
            std::memcpy(data.data() + at, in, copied);
            return false;
        }
        std::memcpy(data.data() + at, in, n);
        return true;
    }
};

static p1_depth_journal::Record identity() {
    p1_depth_journal::Record r{};
    r.part = 1;
    r.session_id = 23;
    r.profile_fingerprint = 0x5af39de2u;
    r.rank_seed = 57;
    std::memcpy(r.module_id, "TEST_MODULE", 12);
    std::memcpy(r.profile_id, "P1-DEPTH-S2", 12);
    return r;
}

int main() {
    using namespace p1_depth_journal;
    static_assert(p1_found_pin::Begin >= End);
    static_assert(p1_found_pin::Begin + p1_found_pin::Bytes == 0x8000);
    const p1_wire::Pin pin{{0x12, 0x34, 0x56, 0x78, 0x90, 0x01}};
    FakeFram fram{};
    fram.data[0x5000] = 0x5a; // P2 slot sentinel.
    fram.data[0x6000] = 0xa6; // P3 retest sentinel.
    Journal journal(fram);
    const Record start = identity();
    assert(journal.begin(start));
    p1_found_pin::Store sidecar(fram);
    assert(sidecar.save(journal.current(), pin));
    assert(fram.data[0x5000] == 0x5a && fram.data[0x6000] == 0xa6);
    Record found = journal.current();
    found.phase = Phase::Found;
    assert(journal.update(found));
    Journal restarted(fram);
    Record loaded{};
    assert(restarted.load(loaded) == LoadStatus::Loaded);
    p1_wire::Pin recovered{};
    assert(sidecar.load(loaded, recovered) && recovered == pin);
    uint8_t archive_tail[p1_found_pin::Bytes]{};
    assert(sidecar.export_raw(loaded, archive_tail));
    assert(p1_found_pin::Store::decode_raw(loaded, archive_tail, recovered) &&
           recovered == pin);

    Record different = loaded;
    ++different.session_id;
    assert(!sidecar.load(different, recovered));
    different = loaded;
    ++different.part;
    assert(!sidecar.load(different, recovered));
    different = loaded;
    different.module_id[0] = 'X';
    assert(!sidecar.load(different, recovered));
    different = loaded;
    different.profile_id[0] = 'X';
    assert(!sidecar.load(different, recovered));
    different = loaded;
    ++different.profile_fingerprint;
    assert(!sidecar.load(different, recovered));
    different = loaded;
    different.shuffle = {{2, 4, 5, 0, 3, 1}};
    assert(!sidecar.load(different, recovered));
    different = loaded;
    different.phase = Phase::Sweep;
    different.active_depth = 3;
    different.rank_position = 2;
    different.completed_cells = ScoreCells;
    assert(!sidecar.load(different, recovered));
    for (std::size_t i = 0; i < p1_found_pin::Bytes; ++i) {
        fram.data[p1_found_pin::Begin + i] ^= 1u;
        assert(!sidecar.load(loaded, recovered));
        fram.data[p1_found_pin::Begin + i] ^= 1u;
    }
    p1_wire::Pin invalid = pin;
    invalid[0] = 0xff;
    assert(!sidecar.save(loaded, invalid));
    assert(sidecar.load(loaded, recovered) && recovered == pin);

    // A fresh session's preflight may hit the PIN before any rank cell.
    // The new journal must already be committed, and a torn sidecar or Found
    // header must never resurrect the previous module's record.
    FakeFram preflight_fram{};
    Journal preflight(preflight_fram);
    Record old_unit = identity();
    old_unit.part = 11;
    old_unit.session_id = 41;
    assert(preflight.begin(old_unit));
    Record new_unit = identity();
    new_unit.part = 12;
    new_unit.session_id = 42;
    assert(preflight.begin(new_unit));
    p1_found_pin::Store preflight_store(preflight_fram);
    preflight_fram.tear_after = 3;
    assert(!preflight_store.save(preflight.current(), pin));
    preflight_fram.tear_after = -1;
    Journal after_preflight_cut(preflight_fram);
    assert(after_preflight_cut.load(loaded) == LoadStatus::Loaded &&
           loaded.part == new_unit.part &&
           loaded.session_id == new_unit.session_id &&
           loaded.phase == Phase::Rank && loaded.completed_cells == 0);
    assert(!preflight_store.load(loaded, recovered));
    assert(preflight_store.save(loaded, pin));
    Record preflight_found = loaded;
    preflight_found.phase = Phase::Found;
    preflight_fram.tear_after = 3;
    assert(!after_preflight_cut.update(preflight_found));
    preflight_fram.tear_after = -1;
    Journal after_found_cut(preflight_fram);
    assert(after_found_cut.load(loaded) == LoadStatus::Loaded &&
           loaded.part == new_unit.part &&
           loaded.session_id == new_unit.session_id &&
           loaded.phase == Phase::Rank);
    assert(after_found_cut.update(preflight_found));
    Journal preflight_reboot(preflight_fram);
    assert(preflight_reboot.load(loaded) == LoadStatus::Loaded &&
           loaded.phase == Phase::Found &&
           loaded.part == new_unit.part &&
           loaded.session_id == new_unit.session_id &&
           preflight_store.load(loaded, recovered) && recovered == pin);

    // A torn sidecar write cannot create a Found journal header. It may only
    // leave the previously committed non-Found rank/sweep state resumable.
    for (int cut = 0; cut <= 7; ++cut) {
        FakeFram torn{};
        Journal before(torn);
        assert(before.begin(identity()));
        torn.tear_after = cut;
        p1_found_pin::Store store(torn);
        assert(!store.save(before.current(), pin));
        torn.tear_after = -1;
        Journal after(torn);
        Record unchanged{};
        assert(after.load(unchanged) == LoadStatus::Loaded);
        assert(unchanged.phase == Phase::Rank);
    }
}
