#include "../main/P1DepthJournal.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>

class FakeFram final : public p2::FramBytes {
public:
    std::array<uint8_t, 0x8000> data{};
    int writes_before_failure = -1;
    int partial_failure_bytes = -1;
    bool read(uint16_t address, uint8_t *out, std::size_t size) override {
        if (address + size > data.size()) return false;
        std::memcpy(out, data.data() + address, size);
        return true;
    }
    bool write(uint16_t address, const uint8_t *in,
               std::size_t size) override {
        if (address + size > data.size()) return false;
        if (writes_before_failure == 0) {
            if (partial_failure_bytes >= 0) {
                const std::size_t copied = std::min<std::size_t>(
                    size, static_cast<std::size_t>(partial_failure_bytes));
                std::memcpy(data.data() + address, in, copied);
            }
            return false;
        }
        if (writes_before_failure > 0) --writes_before_failure;
        std::memcpy(data.data() + address, in, size);
        return true;
    }
};

static p1_depth_journal::Record seed_record() {
    p1_depth_journal::Record r{};
    r.session_id = 7;
    r.part = 1u;
    r.profile_fingerprint = 0x87654321;
    std::memcpy(r.module_id, "P1-DEMO-UNIT", 13);
    std::memcpy(r.profile_id, "P1-DEPTH-S1", 12);
    r.rank_seed = 0x12573491;
    return r;
}

int main() {
    using namespace p1_depth_journal;
    static_assert(Begin >= p2::kP2JournalEndExclusive);
    static_assert(End <= 0x8000);
    static_assert(suffix_space(2) == 100000000u);
    static_assert(suffix_space(3) == 1000000u);
    FakeFram fram{};
    fram.data[0x5000] = 0x5a;
    Journal journal(fram);
    Record read{};
    assert(journal.load(read) == LoadStatus::Empty);
    const Record fresh = seed_record();
    assert(valid(fresh));
    assert(journal.begin(fresh));
    assert(journal.generation() == 1);
    for (int i = 0; i < 100; ++i) assert(journal.append_score(i - 50));
    Journal restarted(fram);
    std::array<int16_t, ScoreCells> scores{};
    assert(restarted.load(read, &scores) == LoadStatus::Loaded);
    assert(read.completed_cells == 100 && scores[0] == -50 &&
           scores[99] == 49);
    // Interrupt an inactive-header write after the score cell: the previous
    // committed header still names exactly 100 cells; cell 101 is replayed.
    fram.writes_before_failure = 2;
    assert(!journal.append_score(50));
    fram.writes_before_failure = -1;
    Journal after_crash(fram);
    assert(after_crash.load(read, &scores) == LoadStatus::Loaded);
    assert(read.completed_cells == 100);
    assert(after_crash.append_score(50));
    for (int i = 101; i < 400; ++i)
        assert(after_crash.append_score(i - 50));
    assert(after_crash.current().completed_cells == 400);
    Record next = after_crash.current();
    next.rank_position = 1;
    next.prefix[0] = 0x15;
    next.rank_seed = 0x76543210;
    next.completed_cells = 0;
    next.score_crc = 0;
    assert(after_crash.update(next));
    Journal resumed_second(fram);
    assert(resumed_second.load(read, &scores) == LoadStatus::Loaded);
    assert(read.rank_position == 1 && read.completed_cells == 0 &&
           read.prefix[0] == 0x15);
    for (int i = 0; i < 400; ++i)
        assert(resumed_second.append_score(i));
    next = resumed_second.current();
    next.rank_position = 2;
    next.prefix[1] = 0x54;
    next.rank_seed = 0x9abc1234;
    next.completed_cells = 0;
    next.score_crc = 0;
    assert(resumed_second.update(next));
    for (int i = 0; i < 400; ++i)
        assert(resumed_second.append_score(i));
    next = resumed_second.current();
    next.phase = Phase::Sweep;
    next.active_depth = 2;
    assert(resumed_second.update(next));
    next.next_suffix = 4096;
    assert(resumed_second.update(next));
    next = resumed_second.current();
    next.next_suffix = 4095;
    assert(!resumed_second.update(next));
    Journal sweep_restart(fram);
    assert(sweep_restart.load(read, &scores) == LoadStatus::Loaded);
    assert(read.active_depth == 2 && read.next_suffix == 4096);
    next = read;
    next.module_id[0] = 'X';
    assert(!sweep_restart.update(next));
    assert(fram.data[0x5000] == 0x5a);
    assert(sweep_restart.clear());
    assert(fram.data[0x5000] == 0x5a);
    assert(sweep_restart.load(read) == LoadStatus::Empty);

    // Manual depth-2 must transition directly after B1; a full B2 rank is
    // not required. Packed rank-tier flags must not change the saved depth.
    FakeFram manual_fram{};
    Journal manual(manual_fram);
    Record manual_record = seed_record();
    manual_record.requested_depth = 2u | (2u << 5);
    manual_record.requested_depth = with_rank_fast(
        manual_record.requested_depth, 0, true);
    assert(depth_value(manual_record.requested_depth) == 2);
    assert(pacing_value(manual_record.requested_depth) == 2);
    assert(manual.begin(manual_record));
    for (int i = 0; i < 400; ++i) assert(manual.append_score(i));
    Record safe_restart = manual.current();
    safe_restart.requested_depth = with_rank_fast(
        safe_restart.requested_depth, 0, false);
    safe_restart.completed_cells = 0;
    safe_restart.score_crc = 0;
    safe_restart.rank_seed ^= 2u;
    assert(manual.update(safe_restart));
    assert(!rank_fast(manual.current().requested_depth, 0));
    assert(depth_value(manual.current().requested_depth) == 2);
    for (int i = 0; i < 400; ++i) assert(manual.append_score(i));
    Record b1 = manual.current();
    b1.rank_position = 1;
    b1.rank_seed ^= 4u;
    b1.completed_cells = 0;
    b1.score_crc = 0;
    assert(manual.update(b1));
    for (int i = 0; i < 400; ++i) assert(manual.append_score(i));
    Record manual_sweep = manual.current();
    manual_sweep.phase = Phase::Sweep;
    manual_sweep.active_depth = 2;
    assert(valid(manual_sweep));
    assert(manual.update(manual_sweep));
    Journal manual_reboot(manual_fram);
    assert(manual_reboot.load(read) == LoadStatus::Loaded);
    assert(read.active_depth == 2 && read.rank_position == 1 &&
           read.completed_cells == 400 &&
           depth_value(read.requested_depth) == 2 &&
           pacing_value(read.requested_depth) == 2);
    Record closed = read;
    closed.phase = Phase::Found;
    assert(manual_reboot.update(closed));
    assert(manual_reboot.load(read) == LoadStatus::Loaded &&
           read.phase == Phase::Found);

    // A new session is durable before the first preflight trial. Its Fast
    // flags may be armed only while the rank log is empty. A torn Fast-header
    // write leaves the committed Safe header available after reboot.
    FakeFram preflight_fram{};
    Journal preflight(preflight_fram);
    Record preflight_record = seed_record();
    preflight_record.session_id = 301;
    assert(preflight.begin(preflight_record));
    Record armed = preflight.current();
    for (unsigned position = 0; position < 3; ++position)
        armed.requested_depth = with_rank_fast(
            armed.requested_depth, position, true);
    armed.elapsed_seconds = 1;
    preflight_fram.writes_before_failure = 1;
    preflight_fram.partial_failure_bytes = 13;
    assert(!preflight.update(armed));
    preflight_fram.writes_before_failure = -1;
    preflight_fram.partial_failure_bytes = -1;
    Journal preflight_reboot(preflight_fram);
    assert(preflight_reboot.load(read) == LoadStatus::Loaded &&
           read.session_id == 301 && read.completed_cells == 0 &&
           (read.requested_depth & RankFastMask) == 0);
    assert(preflight_reboot.update(armed));
    assert(preflight_reboot.load(read) == LoadStatus::Loaded &&
           (read.requested_depth & RankFastMask) == RankFastMask);
    Record wrong_preflight = read;
    ++wrong_preflight.profile_fingerprint;
    assert(!preflight_reboot.update(wrong_preflight));
    wrong_preflight = read;
    wrong_preflight.shuffle = p1_shuffle::Shuffled245031;
    assert(!preflight_reboot.update(wrong_preflight));
    wrong_preflight = read;
    wrong_preflight.requested_depth =
        static_cast<uint8_t>(wrong_preflight.requested_depth ^ 0x03u);
    assert(!preflight_reboot.update(wrong_preflight));
    assert(preflight_reboot.append_score(10));
    Record late_arming = preflight_reboot.current();
    late_arming.requested_depth =
        static_cast<uint8_t>(late_arming.requested_depth & ~RankFastMask);
    assert(!preflight_reboot.update(late_arming));

    // A positive authorization can arrive during the automatic timing
    // preflight, before any rank cell has been measured.
    Record preflight_found = seed_record();
    preflight_found.phase = Phase::Found;
    assert(valid(preflight_found));
    FakeFram rank_positive_fram{};
    Journal rank_positive(rank_positive_fram);
    assert(rank_positive.begin(seed_record()));
    for (int i = 0; i < 17; ++i)
        assert(rank_positive.append_score(i));
    Record rank_found = rank_positive.current();
    rank_found.phase = Phase::Found;
    assert(rank_positive.update(rank_found));
    assert(!rank_positive.update(seed_record()));
    Journal found_reboot(rank_positive_fram);
    assert(found_reboot.load(read) == LoadStatus::Loaded &&
           read.phase == Phase::Found && read.completed_cells == 17);

    // Complete P1S5 state moves through the host archive. A different live
    // part/session/profile cannot import it, even when its FRAM slot is free.
    FakeFram source_fram{};
    Journal source(source_fram);
    Record source_record = seed_record();
    source_record.session_id = 81;
    source_record.part = 42;
    assert(source.begin(source_record));
    for (int i = 0; i < 73; ++i)
        assert(source.append_score(static_cast<int16_t>(i * 7 - 200)));
    std::array<uint8_t, ArchiveMaxBytes> portable{};
    std::size_t portable_length = 0;
    uint32_t source_generation = 0;
    Record exported{};
    assert(source.export_archive(portable.data(), portable.size(),
        portable_length, exported, source_generation) == LoadStatus::Loaded);
    assert(portable_length == HeaderBytes + 73 * ScoreCellBytes &&
           exported.completed_cells == 73 && source_generation > 1);
    FakeFram target_fram{};
    target_fram.data[0x5000] = 0x5a;
    target_fram.data[0x6000] = 0xa5;
    Journal target(target_fram);
    Record other = seed_record();
    other.session_id = 99;
    other.part = 84;
    assert(target.begin(other));
    Record wrong = exported;
    wrong.part = other.part;
    assert(!target.import_archive(portable.data(), portable_length, wrong));
    wrong = exported;
    wrong.session_id++;
    assert(!target.import_archive(portable.data(), portable_length, wrong));
    wrong = exported;
    wrong.profile_fingerprint++;
    assert(!target.import_archive(portable.data(), portable_length, wrong));
    wrong = exported;
    wrong.module_id[0] = 'X';
    assert(!target.import_archive(portable.data(), portable_length, wrong));
    wrong = exported;
    wrong.profile_id[0] = 'X';
    assert(!target.import_archive(portable.data(), portable_length, wrong));
    wrong = exported;
    wrong.shuffle = p1_shuffle::Shuffled245031;
    assert(!target.import_archive(portable.data(), portable_length, wrong));
    assert(target.load(read) == LoadStatus::Loaded && read.part == other.part);
    auto tampered = portable;
    tampered[HeaderBytes + 8] ^= 1;
    assert(!target.import_archive(tampered.data(), portable_length, exported));
    assert(target.load(read) == LoadStatus::Loaded && read.part == other.part);

    // If power fails after the import marker commits, a partial shared score
    // log must be Corrupt, never a resumable record from either CEM. Replaying
    // the encrypted host archive recovers the exact rank offset and scores.
    target_fram.writes_before_failure = 8;
    assert(!target.import_archive(portable.data(), portable_length, exported));
    assert(!target.append_score(123));
    target_fram.writes_before_failure = -1;
    Journal interrupted(target_fram);
    assert(interrupted.load(read) == LoadStatus::Corrupt);
    assert(interrupted.import_archive(portable.data(), portable_length,
                                      exported));
    Journal recovered(target_fram);
    std::array<int16_t, ScoreCells> recovered_scores{};
    assert(recovered.load(read, &recovered_scores) == LoadStatus::Loaded);
    assert(read.part == exported.part &&
           read.session_id == exported.session_id &&
           read.profile_fingerprint == exported.profile_fingerprint &&
           read.completed_cells == 73 &&
           recovered_scores[0] == -200 &&
           recovered_scores[72] == 72 * 7 - 200);
    assert(target_fram.data[0x5000] == 0x5a &&
           target_fram.data[0x6000] == 0xa5);
    Record terminal = exported;
    terminal.phase = Phase::Found;
    Journal terminal_source(source_fram);
    assert(terminal_source.load(read) == LoadStatus::Loaded);
    assert(terminal_source.update(terminal));
    assert(terminal_source.export_archive(portable.data(), portable.size(),
        portable_length, exported, source_generation) == LoadStatus::Loaded);
    assert(!recovered.import_archive(portable.data(), portable_length,
                                     exported));

    // A full score log and an in-progress suffix offset survive a module
    // round trip. Branch records have no score cells but retain their origin
    // binding and offset in the same portable format.
    FakeFram sweep_fram{};
    Journal sweep_source(sweep_fram);
    Record sweep_record = seed_record();
    sweep_record.session_id = 91;
    sweep_record.part = 124;
    sweep_record.requested_depth = 2;
    sweep_record.rank_position = 1;
    assert(sweep_source.begin(sweep_record));
    for (int i = 0; i < 400; ++i)
        assert(sweep_source.append_score(i - 180));
    sweep_record = sweep_source.current();
    sweep_record.phase = Phase::Sweep;
    sweep_record.active_depth = 2;
    assert(sweep_source.update(sweep_record));
    sweep_record.next_suffix = 32768;
    assert(sweep_source.update(sweep_record));
    assert(sweep_source.export_archive(portable.data(), portable.size(),
        portable_length, exported, source_generation) == LoadStatus::Loaded &&
        portable_length == HeaderBytes + ScoreCells * ScoreCellBytes);
    FakeFram sweep_target_fram{};
    Journal sweep_target(sweep_target_fram);
    assert(sweep_target.import_archive(portable.data(), portable_length,
                                       exported));
    assert(sweep_target.load(read) == LoadStatus::Loaded &&
           read.phase == Phase::Sweep && read.next_suffix == 32768 &&
           read.completed_cells == 400);

    // Cut power at every write boundary of a full 400-cell restore. A failed
    // import may leave the old intact record or a marked Corrupt P1 slot, but
    // it must never expose a partially imported rank/sweep checkpoint.
    FakeFram old_fram{};
    Journal old_writer(old_fram);
    Record old_record = seed_record();
    old_record.part = 500;
    old_record.session_id = 501;
    assert(old_writer.begin(old_record));
    for (int cut = 0; cut < 100; ++cut) {
        FakeFram power_cut = old_fram;
        power_cut.writes_before_failure = cut;
        Journal interrupted_import(power_cut);
        const bool committed = interrupted_import.import_archive(
            portable.data(), portable_length, exported);
        power_cut.writes_before_failure = -1;
        Journal restart(power_cut);
        const LoadStatus state = restart.load(read);
        if (committed) {
            assert(state == LoadStatus::Loaded &&
                   read.part == sweep_record.part &&
                   read.next_suffix == 32768);
        } else {
            assert(state == LoadStatus::Corrupt ||
                   (state == LoadStatus::Loaded &&
                    read.part == old_record.part));
        }
    }

    FakeFram branch_fram{};
    Journal branch_source(branch_fram);
    Record branch = seed_record();
    branch.session_id = 102;
    branch.part = 125;
    branch.phase = Phase::Incomplete;
    branch.requested_depth = BranchModeBit | 2u;
    branch.active_depth = 2;
    branch.rank_seed = 81; // Origin rank session.
    branch.score_crc = 0x87654321u; // Origin profile fingerprint.
    branch.next_suffix = 65536;
    std::memset(branch.profile_id, 0, sizeof(branch.profile_id));
    std::memcpy(branch.profile_id, "P1-BRANCH-S1", 13);
    assert(valid(branch) && branch_source.begin(branch));
    assert(branch_source.export_archive(portable.data(), portable.size(),
        portable_length, exported, source_generation) == LoadStatus::Loaded &&
        portable_length == HeaderBytes);
    FakeFram branch_target_fram{};
    Journal branch_target(branch_target_fram);
    assert(branch_target.import_archive(portable.data(), portable_length,
                                        exported));
    assert(branch_target.load(read) == LoadStatus::Loaded &&
           branch_mode(read.requested_depth) &&
           read.rank_seed == 81 && read.next_suffix == 65536);
}
