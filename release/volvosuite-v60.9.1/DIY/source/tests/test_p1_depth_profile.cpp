// SPDX-License-Identifier: GPL-3.0-only
#include "P1DepthProfile.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <iostream>

using p1_depth_profile::Mode;

static p1_depth_journal::Record search_record(bool obd2, bool legacy,
                                               bool legacy_beam = false,
                                               bool previous_tree = false,
                                               bool previous_v9 = false) {
    p1_depth_app::Config selected{};
    selected.obd2 = obd2;
    selected.legacy_profile = legacy;
    selected.legacy_beam_profile = legacy_beam;
    selected.legacy_v8_tree_profile = previous_tree;
    selected.requested_depth = 3;
    selected.rank_pacing = p1_depth_app::RankPacing::Auto;
    p1_depth_journal::Record record{};
    record.part = 12345678u; // Invented electronic ID, never an allowlist.
    record.session_id = 765u;
    record.requested_depth = 3;
    record.rank_seed = 1;
    std::snprintf(record.module_id, sizeof(record.module_id), "%s",
                  "SYNTH-PHYSICAL");
    std::snprintf(record.profile_id, sizeof(record.profile_id), "%s",
                  p1_depth_app::ProfileId);
    auto profile = p1_depth_profile::make_profile(selected, record.shuffle);
    if (previous_tree) profile.version = 6;
    if (previous_v9) profile.version = 9;
    record.profile_fingerprint = cem_session::profile_fingerprint(profile);
    assert(p1_depth_journal::valid(record));
    return record;
}

static p1_depth_journal::Record branch_record(bool obd2,
                                              bool legacy = false) {
    p1_depth_app::BranchConfig selected{};
    selected.search.obd2 = obd2;
    selected.search.requested_depth = 3;
    selected.search.rank_pacing = p1_depth_app::RankPacing::Safe;
    selected.search.legacy_profile = legacy;
    selected.depth = 3;
    selected.prefix = {0x15, 0x26, 0x37};
    p1_depth_journal::Record record{};
    record.phase = p1_depth_journal::Phase::Sweep;
    record.part = 12345678u;
    record.session_id = 876u;
    record.requested_depth = static_cast<uint8_t>(
        p1_depth_journal::BranchModeBit | 3u | (1u << 5));
    record.active_depth = 3;
    record.rank_position = selected.prefix[2];
    record.prefix = {selected.prefix[0], selected.prefix[1]};
    record.rank_seed = 765u; // Origin session.
    record.score_crc = 0x123abcdeu; // Origin profile fingerprint.
    std::snprintf(record.module_id, sizeof(record.module_id), "%s",
                  "SYNTH-PHYSICAL");
    std::snprintf(record.profile_id, sizeof(record.profile_id), "%s",
                  p1_depth_app::BranchProfileId);
    const uint32_t base = cem_session::profile_fingerprint(
        p1_depth_profile::make_branch_profile(selected, record.shuffle));
    record.profile_fingerprint = p1_depth_branch::fingerprint(base,
        record.rank_seed, record.score_crc, record.part, record.module_id,
        selected.depth, selected.prefix, record.shuffle);
    assert(p1_depth_journal::valid(record));
    return record;
}

int main() {
    for (bool legacy : {false, true}) {
        auto bench = search_record(false, legacy);
        auto obd2 = search_record(true, legacy);
        assert(bench.profile_fingerprint != obd2.profile_fingerprint);
        assert(p1_depth_profile::checkpoint_mode(bench) == Mode::Bench);
        assert(p1_depth_profile::checkpoint_mode(obd2) == Mode::Obd2);
        assert(p1_depth_profile::checkpoint_resumable(bench));
        assert(p1_depth_profile::checkpoint_resumable(obd2));
        bench.profile_fingerprint ^= 1u;
        assert(p1_depth_profile::checkpoint_mode(bench) == Mode::Unknown);
        assert(!p1_depth_profile::checkpoint_resumable(bench));
    }
    for (bool obd2 : {false, true}) {
        const auto tree = search_record(obd2, false);
        const auto previous_tree = search_record(obd2, false, false, true);
        const auto previous_v9 = search_record(obd2, false, false,
                                               false, true);
        const auto old_beam = search_record(obd2, false, true);
        assert(tree.profile_fingerprint != previous_tree.profile_fingerprint);
        assert(tree.profile_fingerprint != previous_v9.profile_fingerprint);
        assert(tree.profile_fingerprint != old_beam.profile_fingerprint);
        assert(!p1_depth_profile::previous_tree_profile(tree));
        assert(p1_depth_profile::previous_tree_profile(previous_tree));
        assert(p1_depth_profile::previous_v9_tree_profile(previous_v9));
        assert(p1_depth_profile::checkpoint_resumable(tree));
        assert(!p1_depth_profile::checkpoint_resumable(previous_tree));
        assert(!p1_depth_profile::checkpoint_resumable(previous_v9));
        assert(p1_depth_profile::checkpoint_resumable(old_beam));
        assert(p1_depth_profile::checkpoint_mode(previous_tree) ==
               (obd2 ? Mode::Obd2 : Mode::Bench));
        assert(p1_depth_profile::checkpoint_mode(previous_v9) ==
               (obd2 ? Mode::Obd2 : Mode::Bench));
        assert(p1_depth_profile::checkpoint_mode(old_beam) ==
               (obd2 ? Mode::Obd2 : Mode::Bench));
        assert(p1_depth_profile::checkpoint_mode(tree) ==
               (obd2 ? Mode::Obd2 : Mode::Bench));
    }
    auto branch_bench = branch_record(false);
    auto branch_obd2 = branch_record(true);
    assert(branch_bench.profile_fingerprint !=
           branch_obd2.profile_fingerprint);
    assert(p1_depth_profile::checkpoint_mode(branch_bench) == Mode::Bench);
    assert(p1_depth_profile::checkpoint_mode(branch_obd2) == Mode::Obd2);
    assert(p1_depth_profile::checkpoint_resumable(branch_bench));
    assert(p1_depth_profile::checkpoint_resumable(branch_obd2));
    assert(p1_depth_profile::checkpoint_mode(
        branch_record(true, true)) == Mode::Obd2);
    branch_obd2.rank_position = 0x38;
    assert(p1_depth_profile::checkpoint_mode(branch_obd2) == Mode::Unknown);
    auto wrong_profile = search_record(false, false);
    std::snprintf(wrong_profile.profile_id,
                  sizeof(wrong_profile.profile_id), "%s", "SYNTH-OTHER");
    assert(p1_depth_profile::checkpoint_mode(wrong_profile) ==
           Mode::Unknown);
    assert(!p1_depth_profile::checkpoint_resumable(wrong_profile));
    std::cout << "P1 checkpoint mode proof passed\n";
}
