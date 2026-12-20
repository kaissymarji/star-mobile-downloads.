#include "../main/P1DepthBranch.h"

#include <array>
#include <cassert>
#include <cstring>

class BranchFram final : public p2::FramBytes {
public:
    std::array<uint8_t, 0x8000> bytes{};
    bool read(uint16_t at, uint8_t *out, size_t count) override {
        if (at + count > bytes.size()) return false;
        std::memcpy(out, bytes.data() + at, count);
        return true;
    }
    bool write(uint16_t at, const uint8_t *in, size_t count) override {
        if (at + count > bytes.size()) return false;
        std::memcpy(bytes.data() + at, in, count);
        return true;
    }
};

int main() {
    using namespace p1_depth_journal;
    constexpr uint32_t origin_session = 101;
    constexpr uint32_t origin_fingerprint = 0x13123456u;
    const std::array<uint8_t, 3> prefix{{0x15, 0x64, 0x99}};
    const auto shuffle = p1_shuffle::Identity;
    Record rank{};
    rank.phase = Phase::Exhausted;
    rank.active_depth = 3;
    rank.rank_position = 2;
    rank.completed_cells = ScoreCells;
    rank.session_id = origin_session;
    rank.part = 0x1234567u;
    rank.profile_fingerprint = origin_fingerprint;
    std::memcpy(rank.module_id, "P1-KNOWN-UNIT", 14);
    std::memcpy(rank.profile_id, "P1-DEPTH-S2", 12);
    rank.rank_seed = 17;
    rank.shuffle = shuffle;
    rank.next_suffix = suffix_space(3);
    assert(valid(rank));
    Record incomplete_origin = rank;
    incomplete_origin.phase = Phase::Incomplete;
    incomplete_origin.next_suffix = 1234;
    assert(valid(incomplete_origin));
    assert(!p1_depth_branch::origin_matches(incomplete_origin,
        origin_session, origin_fingerprint, incomplete_origin.part,
        incomplete_origin.module_id, shuffle, "P1-DEPTH-S2"));
    assert(p1_depth_branch::origin_matches(rank, origin_session,
        origin_fingerprint, rank.part, rank.module_id, shuffle,
        "P1-DEPTH-S2"));
    assert(!p1_depth_branch::origin_matches(rank, origin_session + 1,
        origin_fingerprint, rank.part, rank.module_id, shuffle,
        "P1-DEPTH-S2"));
    assert(!p1_depth_branch::origin_matches(rank, origin_session,
        origin_fingerprint, rank.part + 1, rank.module_id, shuffle,
        "P1-DEPTH-S2"));
    Record unlisted = rank;
    unlisted.part = 0x12345678u;
    assert(p1_depth_branch::origin_matches(unlisted, origin_session,
        origin_fingerprint, unlisted.part, unlisted.module_id, shuffle,
        "P1-DEPTH-S2")); // No part-number eligibility list.

    const uint32_t fingerprint = p1_depth_branch::fingerprint(
        0x1b2c3d4eu, origin_session, origin_fingerprint, rank.part,
        rank.module_id, 3, prefix, shuffle);
    assert(fingerprint != 0);
    auto depth_two_prefix = prefix;
    depth_two_prefix[2] = 0;
    const uint32_t depth_two_fingerprint = p1_depth_branch::fingerprint(
        0x1b2c3d4eu, origin_session, origin_fingerprint, rank.part,
        rank.module_id, 2, depth_two_prefix, shuffle);
    assert(depth_two_fingerprint && fingerprint != depth_two_fingerprint);
    auto changed = prefix;
    changed[2] = 0x98;
    assert(fingerprint != p1_depth_branch::fingerprint(
        0x1b2c3d4eu, origin_session, origin_fingerprint, rank.part,
        rank.module_id, 3, changed, shuffle));

    Record branch{};
    branch.phase = Phase::Sweep;
    branch.requested_depth = BranchModeBit | 3u | (1u << 5);
    branch.active_depth = 3;
    branch.rank_position = prefix[2];
    branch.completed_cells = 0;
    branch.session_id = 202;
    branch.part = rank.part;
    branch.profile_fingerprint = fingerprint;
    std::memcpy(branch.module_id, rank.module_id,
                sizeof(branch.module_id));
    std::memcpy(branch.profile_id, p1_depth_branch::ProfileId,
                sizeof(p1_depth_branch::ProfileId));
    branch.shuffle = shuffle;
    branch.prefix = {{prefix[0], prefix[1]}};
    branch.rank_seed = origin_session;
    branch.score_crc = origin_fingerprint;
    assert(valid(branch));
    assert(!p1_depth_branch::origin_matches(branch, origin_session,
        origin_fingerprint, rank.part, rank.module_id, shuffle,
        "P1-DEPTH-S2")); // Previous branch must be exhausted.

    BranchFram fram{};
    fram.bytes[0x5000] = 0x5a; // Separate P2 FRAM range.
    Journal journal(fram);
    assert(journal.begin(branch));
    assert(!journal.append_score(12));
    Record updated = journal.current();
    updated.next_suffix = 4096;
    assert(journal.update(updated));
    Journal reboot(fram);
    Record read{};
    assert(reboot.load(read) == LoadStatus::Loaded);
    assert(read.next_suffix == 4096 && read.score_crc == origin_fingerprint);
    assert(p1_depth_branch::resume_matches(read, branch.session_id,
        fingerprint, origin_session, origin_fingerprint, rank.part,
        rank.module_id, 3, prefix, shuffle));
    assert(!p1_depth_branch::resume_matches(read, branch.session_id,
        fingerprint, origin_session, origin_fingerprint, rank.part,
        rank.module_id, 3, changed, shuffle));
    updated = read;
    updated.next_suffix = 4095;
    assert(!reboot.update(updated));
    updated.next_suffix = suffix_space(3);
    updated.phase = Phase::Exhausted;
    assert(reboot.update(updated));
    assert(p1_depth_branch::origin_matches(reboot.current(),
        origin_session, origin_fingerprint, rank.part, rank.module_id,
        shuffle, "P1-DEPTH-S2"));
    assert(!reboot.update(read));
    assert(fram.bytes[0x5000] == 0x5a);
}
