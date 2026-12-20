#include "P1DepthUsbStatus.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>

namespace p1_depth_app {
const char *state_name(State state) {
    return state == State::Error ? "error" : "sweeping";
}
const char *rank_reason_name(p1_depth::RankReason) {
    return "combined_top3_rank_unverified";
}
}

template <size_t N>
static void fill(char (&out)[N], char c) {
    std::memset(out, c, N - 1);
    out[N - 1] = 0;
}

int main() {
    p1_depth_app::Status s{};
    s.state = p1_depth_app::State::Error;
    s.found_hydrated = true;
    s.session_id = 4294967295u;
    s.rank_evidence_mask = 5;
    s.rank_run_generation = {{4294967295u, 4294967295u,
                              4294967295u}};
    s.rank_run_seed = {{4294967295u, 4294967295u, 4294967295u}};
    s.rank_prefix = {{{{0x99, 0x99}}, {{0x99, 0x99}},
                      {{0x99, 0x99}}}};
    s.part = 4294967295u;
    s.profile_fingerprint = 4294967295u;
    s.branch_mode = true;
    s.origin_session_id = 4294967295u;
    s.origin_profile_fingerprint = 4294967295u;
    s.branch_prefix = {{0x99, 0x99, 0x99}};
    s.checkpoint_generation = 4294967295u;
    s.suffix_total = 100000000u;
    s.suffix_index = 99999999u;
    s.suffix_budget = 1000000u;
    s.suffix_slice_attempted = 1000000u;
    s.saved_attempts_minimum = 18446744073709551615ull;
    s.authorization_calls = 18446744073709551615ull;
    s.elapsed_seconds = 4294967295u;
    s.live_rate = 4294967295u;
    fill(s.module_id, 'M');
    fill(s.profile_id, 'P');
    fill(s.origin_profile_id, 'Q');
    fill(s.fallback_reason, 'R');
    fill(s.shuffle_source, 'S');
    fill(s.conn_mode, 'O');
    fill(s.fault, 'F');
    fill(s.last_capture_fault, 'C');
    s.capture_retries = 4294967295u;
    fill(s.lockout, 'L');
    for (auto &rank : s.rank) {
        rank.confident = true;
        rank.top_candidates = {97, 98, 99};
        rank.pass_top_candidates = {{{97, 98, 99}, {97, 98, 99}}};
        rank.top_candidates_count = 3;
        rank.near_tie_count = 3;
        rank.pass_near_tie_count = {3, 3};
        rank.top3_overlap_count = 3;
        rank.leader_pass_rank = {99, 99};
        rank.pooled_margin_us = 123456.78901;
    }
    std::array<char, 3072> output{};
    assert(p1_depth_usb::status_json(output.data(), output.size(),
                                     "p1depthstatus", s,
                                     false, true, true, true));
    const size_t status_length = std::strlen(output.data());
    assert(status_length < output.size());
    assert(std::strstr(output.data(), "\"rankTop3\":") != nullptr);
    assert(std::strstr(output.data(), "\"rankPassTop3\":") != nullptr);
    assert(std::strstr(output.data(),
                       "\"rankTop3OverlapCount\":") != nullptr);
    assert(std::strstr(output.data(), "\"rankDecision\":") != nullptr);
    assert(std::strstr(output.data(), "\"rankEvidenceMask\":5") != nullptr);
    assert(std::strstr(output.data(), "\"rankCallsPerPosition\":144000") != nullptr);
    assert(std::strstr(output.data(),
                       "\"rankRunGeneration\":[4294967295,") != nullptr);
    assert(std::strstr(output.data(),
                       "\"rankPrefix\":[[99,99],") != nullptr);
    assert(std::strstr(output.data(), "\"branchMode\":true") != nullptr);
    assert(std::strstr(output.data(), "\"identified\":false") != nullptr);
    assert(std::strstr(output.data(), "\"shuffleConfirmed\":true") != nullptr);
    assert(std::strstr(output.data(), "\"foundHydrated\":true") != nullptr);
    assert(std::strstr(output.data(),
                       "\"pinCurrentAuthorizationVerified\":false") != nullptr);
    assert(std::strstr(output.data(),
                       "\"captureRetries\":4294967295") != nullptr);
    assert(std::strstr(output.data(), "\"lastCaptureFault\":\"C") != nullptr);
    assert(!p1_depth_usb::status_json(output.data(), 128,
                                      "p1depthstatus", s,
                                      true, true, true, true));
    std::array<p1_depth::CandidateEvidence, 5> rows{};
    for (auto &row : rows) {
        row.completed_blocks = 4;
        row.block_mean_us = {123456.7891, 123456.7891,
                             123456.7891, 123456.7891};
    }
    rows[0].block_mean_us[0] = -0.0123;
    rows[0].block_mean_us[1] = 0.0001;
    assert(p1_depth_usb::rank_page_json(output.data(), output.size(),
                                        s, 2, 19, rows));
    assert(std::strlen(output.data()) < output.size());
    assert(std::strstr(output.data(),
                       "\"blockScoresUs\":[-0.0123,0.0001,123456.7891,123456.7891]") != nullptr);
    assert(std::strstr(output.data(),
                       "\"rankRunSeed\":4294967295") != nullptr);
    assert(std::strstr(output.data(),
                       "\"rankPrefix\":[99,99]") != nullptr);
    rows[0].block_mean_us[0] = 1000000001.0;
    assert(!p1_depth_usb::rank_page_json(output.data(), output.size(),
                                         s, 2, 19, rows));
    std::printf("Depth JSON worst-case status %zu bytes; page fits %zu-byte buffer\n",
                status_length, output.size());
}
