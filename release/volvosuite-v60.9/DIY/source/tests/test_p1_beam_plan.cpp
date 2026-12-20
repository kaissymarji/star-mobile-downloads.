#include "P1BeamPlan.h"

#include <array>
#include <cassert>
#include <cstring>
#include <set>
#include <tuple>

class MemoryFram final : public p2::FramBytes {
public:
    std::array<uint8_t, 0x8000> data{};
    int writes_left = -1;
    int reads_left = -1;
    bool read(uint16_t at, uint8_t *out, std::size_t n) override {
        if (at + n > data.size() || reads_left == 0) return false;
        if (reads_left > 0) --reads_left;
        std::memcpy(out, data.data() + at, n);
        return true;
    }
    bool write(uint16_t at, const uint8_t *in, std::size_t n) override {
        if (at + n > data.size() || writes_left == 0) return false;
        if (writes_left > 0) --writes_left;
        std::memcpy(data.data() + at, in, n);
        return true;
    }
};

static p1_depth_journal::Record record() {
    p1_depth_journal::Record r{};
    r.part = 1;
    r.session_id = 71;
    r.profile_fingerprint = 0x12345678u;
    std::memcpy(r.module_id, "PHYSICAL-A", 11);
    std::memcpy(r.profile_id, "P1-DEPTH-S2", 12);
    return r;
}

int main() {
    using namespace p1_beam;
    static_assert(Slot0 == 0x6080 && End == 0x6100);
    MemoryFram fram{};
    const auto r = record();
    Store store(fram);
    Plan p{};
    assert(store.load(r, p) == Load::Empty);
    p.part = r.part;
    p.session = r.session_id;
    p.fingerprint = r.profile_fingerprint;
    p.identity_hash = identity_hash(r);
    p.stage = Stage::RankB1;
    p.beam_count = 3;
    p.beam[0].prefix[0] = 0x15;
    p.beam[1].prefix[0] = 0x64;
    p.beam[2].prefix[0] = 0x97;
    p.beam[1].cost = 7;
    p.beam[2].cost = 13;
    assert(valid(p));
    assert(store.save(p));
    assert(store.generation() == 1);
    Store restarted(fram);
    Plan loaded{};
    assert(restarted.load(r, loaded) == Load::Loaded);
    assert(loaded.beam[0].prefix[0] == 0x15);
    auto other = r;
    other.session_id++;
    assert(restarted.load(other, loaded) == Load::Empty);
    assert(restarted.load(r, loaded) == Load::Loaded);
    auto next = loaded;
    next.next_count = 0;
    next.cursor = 1;
    Entry a{};
    a.prefix = {0x15, 0x33, 0};
    a.cost = 4;
    Entry b{};
    b.prefix = {0x15, 0x21, 0};
    b.cost = 2;
    Entry c{};
    c.prefix = {0x15, 0x84, 0};
    c.cost = 9;
    Entry d{};
    d.prefix = {0x64, 0x07, 0};
    d.cost = 1;
    assert(insert(next, a) && insert(next, b) &&
           insert(next, c) && insert(next, d));
    assert(next.next_count == 3);
    assert(next.next[0].prefix[0] == 0x64);
    assert(next.next[1].prefix[1] == 0x21);
    assert(next.next[2].prefix[1] == 0x33);
    assert(store.save(next));
    for (int cut = 0; cut < 3; ++cut) {
        MemoryFram crashed = fram;
        Store writer(crashed);
        Plan prior{};
        assert(writer.load(r, prior) == Load::Loaded);
        prior.cursor = 2;
        crashed.writes_left = cut;
        assert(!writer.save(prior));
        crashed.writes_left = -1;
        Store readback(crashed);
        Plan after{};
        assert(readback.load(r, after) == Load::Loaded);
        assert(after.cursor == 1);
    }
    fram.data[Slot0 + 30] ^= 1;
    Store after_corrupt(fram);
    assert(after_corrupt.load(r, loaded) == Load::Loaded);
    assert(loaded.cursor == 1);
    uint8_t portable[SlotBytes]{};
    assert(after_corrupt.export_slot(r, portable));
    MemoryFram destination{};
    destination.data[0x5000] = 0x5a;
    destination.data[0x6000] = 0x3c;
    Store restored_beam(destination);
    assert(restored_beam.import_slot(r, portable));
    Plan portable_plan{};
    assert(restored_beam.load(r, portable_plan) == Load::Loaded);
    assert(portable_plan.cursor == 1 &&
           portable_plan.next == loaded.next);
    assert(destination.data[0x5000] == 0x5a &&
           destination.data[0x6000] == 0x3c);
    uint8_t tampered[SlotBytes]{};
    std::memcpy(tampered, portable, sizeof(tampered));
    tampered[30] ^= 1;
    assert(!restored_beam.import_slot(r, tampered));
    auto different = r;
    different.session_id++;
    assert(!restored_beam.import_slot(different, portable));
    assert(after_corrupt.clear());
    Store empty(fram);
    assert(empty.load(r, loaded) == Load::Empty);

    // The P1S5 header advances only after the beam slot. Repeated B1/B2
    // parents keep one exact score log, and the sweep cursor is durable.
    p1_depth_journal::Journal journal(fram);
    assert(journal.begin(r));
    for (int i = 0; i < 400; ++i) assert(journal.append_score(i));
    auto rank = journal.current();
    rank.active_depth = p1_depth_journal::BeamRankDepthMarker;
    rank.rank_position = 1;
    rank.prefix[0] = 0x15;
    rank.rank_seed += 2;
    rank.completed_cells = 0;
    rank.score_crc = 0;
    assert(journal.advance_beam_parent(rank));
    for (int i = 0; i < 400; ++i) assert(journal.append_score(i));
    rank = journal.current();
    rank.prefix[0] = 0x64;
    rank.rank_seed += 2;
    rank.completed_cells = 0;
    rank.score_crc = 0;
    assert(journal.advance_beam_parent(rank));
    for (int i = 0; i < 400; ++i) assert(journal.append_score(i));
    rank = journal.current();
    rank.rank_position = 2;
    rank.prefix[1] = 0x33;
    rank.rank_seed += 2;
    rank.completed_cells = 0;
    rank.score_crc = 0;
    assert(journal.advance_beam_parent(rank));
    for (int i = 0; i < 400; ++i) assert(journal.append_score(i));
    rank = journal.current();
    rank.phase = p1_depth_journal::Phase::Sweep;
    rank.active_depth = 3;
    rank.rank_position = p1_depth_journal::packed_beam_position(2, 0);
    assert(journal.update(rank));
    rank = journal.current();
    rank.phase = p1_depth_journal::Phase::Incomplete;
    rank.next_suffix = 1000000u;
    assert(journal.update(rank));
    rank = journal.current();
    rank.phase = p1_depth_journal::Phase::Sweep;
    rank.next_suffix = 0;
    rank.rank_position = p1_depth_journal::packed_beam_position(2, 1);
    assert(journal.switch_beam_prefix(rank));
    p1_depth_journal::Journal restarted_journal(fram);
    p1_depth_journal::Record restored{};
    assert(restarted_journal.load(restored) ==
           p1_depth_journal::LoadStatus::Loaded);
    assert(p1_depth_journal::beam_cursor(restored.rank_position) == 1);
    assert(restored.next_suffix == 0);

    // Power may fail after the P1S5 beam marker commits but before a
    // matching P1B6 slot is durable. This state must remain distinguishable
    // from a legacy P1S5 checkpoint, and a saved beam footer can restore it.
    MemoryFram interrupted{};
    p1_depth_journal::Journal interrupted_journal(interrupted);
    assert(interrupted_journal.begin(r));
    for (int i = 0; i < 400; ++i)
        assert(interrupted_journal.append_score(i));
    auto marked = interrupted_journal.current();
    marked.active_depth = p1_depth_journal::BeamRankDepthMarker;
    marked.rank_position = 1;
    marked.prefix[0] = 0x15;
    marked.rank_seed += 2;
    marked.completed_cells = 0;
    marked.score_crc = 0;
    assert(interrupted_journal.advance_beam_parent(marked));
    p1_depth_journal::Journal restarted_without_beam(interrupted);
    p1_depth_journal::Record missing_beam_record{};
    assert(restarted_without_beam.load(missing_beam_record) ==
           p1_depth_journal::LoadStatus::Loaded);
    assert(missing_beam_record.active_depth ==
           p1_depth_journal::BeamRankDepthMarker);
    Store missing_beam(interrupted);
    Plan unavailable{};
    assert(missing_beam.load(missing_beam_record, unavailable) == Load::Empty);
    assert(missing_beam.import_slot(missing_beam_record, portable));
    assert(missing_beam.load(missing_beam_record, unavailable) == Load::Loaded);

    // P1B7 retains all conditional children by traversing one parent at a
    // time. A true path can be second B0, third B1, second B2 without being
    // dropped by the three-slot P1B6 global beam.
    MemoryFram tree_fram{};
    tree_fram.data[0x5000] = 0x5a;
    tree_fram.data[0x6100] = 0x3c;
    p1_tree::Store tree_store(tree_fram);
    p1_tree::Plan tree{};
    assert(tree_store.load(r, tree) == Load::Empty);
    tree.part = r.part;
    tree.session = r.session_id;
    tree.fingerprint = r.profile_fingerprint;
    tree.identity_hash = identity_hash(r);
    tree.b0 = {0x15, 0x64, 0x97};
    tree.completed_calls = 400000;
    assert(p1_tree::valid(tree) && tree_store.save(tree));
    auto invalid_tree = tree;
    invalid_tree.b0[1] = invalid_tree.b0[0];
    assert(!p1_tree::valid(invalid_tree));
    invalid_tree = tree;
    invalid_tree.b1_cursor = 1;
    assert(!p1_tree::valid(invalid_tree));
    p1_tree::Store reloaded_tree(tree_fram);
    p1_tree::Plan loaded_tree{};
    assert(reloaded_tree.load(r, loaded_tree) == Load::Loaded);
    assert(loaded_tree.b0 == tree.b0);
    assert(reloaded_tree.load(different, loaded_tree) == Load::Empty);
    assert(reloaded_tree.load(r, loaded_tree) == Load::Loaded);
    for (int cut = 0; cut < 3; ++cut) {
        MemoryFram crashed = tree_fram;
        p1_tree::Store writer(crashed);
        p1_tree::Plan prior{};
        assert(writer.load(r, prior) == Load::Loaded);
        prior.root = 1;
        crashed.writes_left = cut;
        assert(!writer.save(prior));
        crashed.writes_left = -1;
        p1_tree::Store after(crashed);
        p1_tree::Plan surviving{};
        assert(after.load(r, surviving) == Load::Loaded);
        assert(surviving.root == 0);
    }
    // The commit byte can reach FRAM before its final readback fails. A
    // reboot must select that complete newer plan, not silently replay the
    // previously selected branch.
    MemoryFram committed_unconfirmed = tree_fram;
    p1_tree::Store commit_writer(committed_unconfirmed);
    p1_tree::Plan prior_commit{};
    assert(commit_writer.load(r, prior_commit) == Load::Loaded);
    prior_commit.root = 1;
    committed_unconfirmed.reads_left = 1;
    assert(!commit_writer.save(prior_commit));
    committed_unconfirmed.reads_left = -1;
    p1_tree::Store after_commit_loss(committed_unconfirmed);
    p1_tree::Plan committed_plan{};
    assert(after_commit_loss.load(r, committed_plan) == Load::Loaded);
    assert(committed_plan.root == 1);
    uint8_t tree_portable[SlotBytes]{};
    assert(reloaded_tree.export_slot(r, tree_portable));
    assert(p1_depth_journal::detail::get32(tree_portable + 1) ==
           p1_tree::Magic);
    MemoryFram tree_destination{};
    tree_destination.data[0x5000] = 0x71;
    tree_destination.data[0x6100] = 0x82;
    p1_tree::Store tree_restore(tree_destination);
    assert(tree_restore.import_slot(r, tree_portable));
    assert(tree_destination.data[0x5000] == 0x71 &&
           tree_destination.data[0x6100] == 0x82);
    tree_portable[40] ^= 1;
    assert(!tree_restore.import_slot(r, tree_portable));
    std::memcpy(tree_portable,
                p1_tree::encode(tree_store.current(), 1).data(),
                SlotBytes);
    tree_portable[32] = tree_portable[31];
    p1_depth_journal::detail::put32(tree_portable + 60,
        p1_depth_journal::detail::crc(tree_portable + 1, 59));
    p1_tree::Plan malformed{};
    uint32_t malformed_generation = 0;
    assert(!p1_tree::decode(tree_portable, malformed,
                            malformed_generation));

    p1_depth::Decision ranked{};
    ranked.reason = p1_depth::RankReason::Stable;
    ranked.confident = true;
    ranked.near_tie_count = 1;
    ranked.runner_up_lower_margin_us = 1;
    ranked.top_candidates = {11, 22, 33};
    std::set<std::tuple<uint8_t, uint8_t, uint8_t>> leaves;
    tree = tree_store.current();
    for (;;) {
        if (tree.stage == Stage::RankB1) {
            ranked.top_candidates = {11, 22, 33};
            assert(p1_tree::after_rank(tree, 1, ranked, false, 400000));
            continue;
        }
        if (tree.stage == Stage::RankB2) {
            ranked.top_candidates = {44, 55, 66};
            assert(p1_tree::after_rank(tree, 2, ranked, false, 400000));
            continue;
        }
        assert(tree.stage == Stage::SweepDepth3);
        assert(leaves.emplace(tree.b0[tree.root],
                              tree.b1[tree.b1_cursor],
                              tree.b2[tree.b2_cursor]).second);
        if (!p1_tree::more_paths(tree)) break;
        assert(p1_tree::after_sweep(tree, 1000000, false));
    }
    assert(leaves.size() == 27);
    assert(leaves.count({0x64, 0x33, 0x55}) == 1);
    assert(tree.completed_calls == 13u * 400000u +
                                   26u * 1000000u);

    // Mix weak and strong third-byte ranks under every conditional B0/B1
    // parent. Persist and reload every transition so the depth-two fallback
    // cannot consume another parent's depth-three branch after interruption.
    MemoryFram mixed_fram{};
    auto mixed = tree_store.current();
    auto save_and_reboot = [&](p1_tree::Plan &candidate) {
        p1_tree::Store writer(mixed_fram);
        p1_tree::Plan before{};
        const auto load = writer.load(r, before);
        assert(load == Load::Loaded || load == Load::Empty);
        assert(writer.save(candidate));
        p1_tree::Store rebooted(mixed_fram);
        p1_tree::Plan after{};
        assert(rebooted.load(r, after) == Load::Loaded);
        assert(p1_tree::encode(candidate, 1) ==
               p1_tree::encode(after, 1));
        candidate = after;
    };
    save_and_reboot(mixed);
    std::set<std::tuple<uint8_t, uint8_t, uint8_t, uint8_t>> mixed_paths;
    unsigned weak_paths = 0, strong_paths = 0;
    for (;;) {
        if (mixed.stage == Stage::RankB1) {
            ranked.top_candidates = {11, 22, 33};
            ranked.confident = true;
            ranked.near_tie_count = 1;
            assert(p1_tree::after_rank(mixed, 1, ranked, false, 400000));
            save_and_reboot(mixed);
            continue;
        }
        if (mixed.stage == Stage::RankB2) {
            ranked.top_candidates = {44, 55, 66};
            const bool weak = ((mixed.root + mixed.b1_cursor) & 1u) == 0u;
            ranked.confident = !weak;
            ranked.near_tie_count = weak ? 2 : 1;
            ranked.reason = weak ? p1_depth::RankReason::PassLeadersDisagree :
                                   p1_depth::RankReason::Stable;
            assert(p1_tree::after_rank(mixed, 2, ranked, false, 400000));
            assert(mixed.stage == (weak ? Stage::SweepDepth2 :
                                         Stage::SweepDepth3));
            save_and_reboot(mixed);
            continue;
        }
        const uint8_t depth = mixed.stage == Stage::SweepDepth2 ? 2u : 3u;
        assert(mixed_paths.emplace(mixed.root, mixed.b1_cursor, depth,
                                   mixed.b2_cursor).second);
        if (depth == 2) ++weak_paths;
        else ++strong_paths;
        if (!p1_tree::more_paths(mixed)) break;
        const uint32_t space = p1_depth::suffixSpace(depth);
        const auto incomplete = mixed;
        assert(!p1_tree::after_sweep(mixed, space - 1u, false));
        assert(p1_tree::encode(mixed, 1) ==
               p1_tree::encode(incomplete, 1));
        assert(p1_tree::after_sweep(mixed, space, false));
        save_and_reboot(mixed);
    }
    assert(weak_paths == 5 && strong_paths == 12);
    assert(mixed_paths.size() == 17);

    // Exercise different conditional candidate orders and weak-rank
    // locations. The physical prefix tuple must be visited once even when
    // every plan transition is followed by a simulated process restart.
    for (unsigned seed = 1; seed <= 64; ++seed) {
        MemoryFram fuzz_fram{};
        auto fuzz = tree_store.current();
        auto persist = [&](p1_tree::Plan &candidate) {
            p1_tree::Store writer(fuzz_fram);
            p1_tree::Plan old{};
            const auto load = writer.load(r, old);
            assert(load == Load::Empty || load == Load::Loaded);
            assert(writer.save(candidate));
            p1_tree::Store rebooted(fuzz_fram);
            p1_tree::Plan saved{};
            assert(rebooted.load(r, saved) == Load::Loaded);
            assert(p1_tree::encode(candidate, 1) ==
                   p1_tree::encode(saved, 1));
            candidate = saved;
        };
        persist(fuzz);
        std::set<std::tuple<uint8_t, uint8_t, uint8_t, uint8_t>> paths;
        unsigned depth_two = 0, depth_three = 0;
        for (;;) {
            if (fuzz.stage == Stage::RankB1) {
                const unsigned base = (seed * 7u + fuzz.root * 11u) % 100u;
                ranked.top_candidates = {
                    static_cast<uint8_t>(base),
                    static_cast<uint8_t>((base + 29u) % 100u),
                    static_cast<uint8_t>((base + 61u) % 100u)};
                ranked.reason = p1_depth::RankReason::Stable;
                ranked.confident = true;
                ranked.near_tie_count = 1;
                assert(p1_tree::after_rank(fuzz, 1, ranked, false, 400000));
                persist(fuzz);
                continue;
            }
            if (fuzz.stage == Stage::RankB2) {
                const unsigned base = (seed * 13u + fuzz.root * 17u +
                                       fuzz.b1_cursor * 23u) % 100u;
                ranked.top_candidates = {
                    static_cast<uint8_t>(base),
                    static_cast<uint8_t>((base + 19u) % 100u),
                    static_cast<uint8_t>((base + 47u) % 100u)};
                const bool weak =
                    (seed + fuzz.root * 3u + fuzz.b1_cursor) % 3u == 0u;
                ranked.reason = weak ?
                    p1_depth::RankReason::PassLeadersDisagree :
                    p1_depth::RankReason::Stable;
                ranked.confident = !weak;
                ranked.near_tie_count = weak ? 3 : 1;
                assert(p1_tree::after_rank(fuzz, 2, ranked, false, 400000));
                persist(fuzz);
                continue;
            }
            const uint8_t depth = fuzz.stage == Stage::SweepDepth2 ? 2u : 3u;
            const uint8_t b0 = fuzz.b0[fuzz.root];
            const uint8_t b1 = fuzz.b1[fuzz.b1_cursor];
            const uint8_t b2 = depth == 3 ? fuzz.b2[fuzz.b2_cursor] : 0;
            assert(paths.emplace(b0, b1, depth, b2).second);
            if (depth == 2) ++depth_two;
            else ++depth_three;
            if (!p1_tree::more_paths(fuzz)) break;
            assert(p1_tree::after_sweep(fuzz,
                p1_depth::suffixSpace(depth), false));
            persist(fuzz);
        }
        assert(depth_two == 3 && depth_three == 18);
        assert(paths.size() == 21);
    }

    // A P1B7 sidecar can be one step ahead of the P1S5 header across power
    // loss. Only an exhausted sweep may return to the next conditional rank.
    MemoryFram return_fram{};
    p1_depth_journal::Journal return_journal(return_fram);
    assert(return_journal.begin(r));
    for (int i = 0; i < 400; ++i)
        assert(return_journal.append_score(i));
    auto return_rank = return_journal.current();
    return_rank.active_depth = p1_depth_journal::BeamRankDepthMarker;
    return_rank.rank_position = 1;
    return_rank.prefix[0] = 0x15;
    return_rank.rank_seed += 2;
    return_rank.completed_cells = 0;
    return_rank.score_crc = 0;
    assert(return_journal.advance_beam_parent(return_rank));
    for (int i = 0; i < 400; ++i)
        assert(return_journal.append_score(i));
    return_rank = return_journal.current();
    return_rank.rank_position = 2;
    return_rank.prefix[1] = 0x11;
    return_rank.rank_seed += 2;
    return_rank.completed_cells = 0;
    return_rank.score_crc = 0;
    assert(return_journal.advance_beam_parent(return_rank));
    for (int i = 0; i < 400; ++i)
        assert(return_journal.append_score(i));
    auto return_sweep = return_journal.current();
    return_sweep.phase = p1_depth_journal::Phase::Sweep;
    return_sweep.active_depth = 3;
    return_sweep.rank_position =
        p1_depth_journal::packed_beam_position(2, 2);
    assert(return_journal.update(return_sweep));
    return_sweep = return_journal.current();
    return_sweep.phase = p1_depth_journal::Phase::Incomplete;
    return_sweep.next_suffix = 900000;
    assert(return_journal.update(return_sweep));
    return_rank = return_journal.current();
    return_rank.phase = p1_depth_journal::Phase::Rank;
    return_rank.active_depth = p1_depth_journal::BeamRankDepthMarker;
    return_rank.rank_position = 2;
    return_rank.prefix[1] = 0x22;
    return_rank.next_suffix = 0;
    return_rank.completed_cells = 0;
    return_rank.score_crc = 0;
    return_rank.rank_seed += 2;
    assert(!return_journal.return_to_beam_rank(return_rank));
    return_sweep = return_journal.current();
    return_sweep.next_suffix = 1000000;
    assert(return_journal.update(return_sweep));
    p1_depth_journal::Journal rebooted_return(return_fram);
    p1_depth_journal::Record behind{};
    assert(rebooted_return.load(behind) ==
           p1_depth_journal::LoadStatus::Loaded);
    assert(behind.phase == p1_depth_journal::Phase::Incomplete &&
           behind.next_suffix == 1000000);
    assert(rebooted_return.return_to_beam_rank(return_rank));
    p1_depth_journal::Record ahead{};
    assert(rebooted_return.load(ahead) ==
           p1_depth_journal::LoadStatus::Loaded);
    assert(ahead.phase == p1_depth_journal::Phase::Rank &&
           ahead.rank_position == 2 && ahead.prefix[1] == 0x22 &&
           ahead.completed_cells == 0);

    // Requested depth two ranks B1, then sweeps the selected B1 value.
    // The B1 rank header's second prefix byte is still zero at transition.
    MemoryFram depth_two_fram{};
    auto depth_two_record = r;
    depth_two_record.requested_depth = 2;
    p1_depth_journal::Journal depth_two_journal(depth_two_fram);
    assert(depth_two_journal.begin(depth_two_record));
    for (int i = 0; i < 400; ++i)
        assert(depth_two_journal.append_score(i));
    auto depth_two_rank = depth_two_journal.current();
    depth_two_rank.active_depth = p1_depth_journal::BeamRankDepthMarker;
    depth_two_rank.rank_position = 1;
    depth_two_rank.prefix[0] = 0x15;
    depth_two_rank.rank_seed += 2;
    depth_two_rank.completed_cells = 0;
    depth_two_rank.score_crc = 0;
    assert(depth_two_journal.advance_beam_parent(depth_two_rank));
    for (int i = 0; i < 400; ++i)
        assert(depth_two_journal.append_score(i));
    depth_two_rank = depth_two_journal.current();
    assert(depth_two_rank.prefix[1] == 0);
    auto depth_two_sweep = depth_two_rank;
    depth_two_sweep.phase = p1_depth_journal::Phase::Sweep;
    depth_two_sweep.active_depth = 2;
    depth_two_sweep.rank_position =
        p1_depth_journal::packed_beam_position(1, 0);
    depth_two_sweep.prefix[1] = 0x11;
    assert(depth_two_journal.update(depth_two_sweep));
    depth_two_sweep = depth_two_journal.current();
    depth_two_sweep.phase = p1_depth_journal::Phase::Incomplete;
    depth_two_sweep.next_suffix = 100000000;
    assert(depth_two_journal.update(depth_two_sweep));
    depth_two_sweep = depth_two_journal.current();
    depth_two_sweep.phase = p1_depth_journal::Phase::Sweep;
    depth_two_sweep.next_suffix = 0;
    depth_two_sweep.prefix[1] = 0x22;
    depth_two_sweep.rank_position =
        p1_depth_journal::packed_beam_position(1, 1);
    assert(depth_two_journal.switch_beam_prefix(depth_two_sweep));
}
