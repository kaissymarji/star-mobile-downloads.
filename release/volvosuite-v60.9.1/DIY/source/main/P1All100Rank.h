// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1Shuffle.h"

#include <array>
#include <cstdint>

// RAM-only, bounded P1 timing experiment. It never starts a suffix sweep or
// writes NVS/FRAM. A completed ranking is evidence, not a verified PIN.
namespace p1_all100_rank {

constexpr unsigned Candidates = 100;
constexpr unsigned Passes = 2;
constexpr unsigned BlocksPerPass = 2;
constexpr unsigned DuosPerBlock = 250;
constexpr unsigned PageSize = 5;
constexpr uint32_t MaxTrials = Candidates * Passes * BlocksPerPass *
                               DuosPerBlock * 4u;
constexpr uint32_t MaxRuntimeSeconds = 3600;
constexpr char ProfileId[] = "P1-ALL100-S2";
// Core affinity changes the capture environment. It is encoded in the
// profile fingerprint; keep unpinned until a controlled pilot validates CPU1.
constexpr bool WorkerAffinityCpu1 = false;
static_assert(MaxTrials == 400000);

enum class State : uint8_t {
    Idle, Running, Done, Inconclusive, Cancelled, Error
};

struct Config {
    uint32_t expected_part = 0; // Optional check; zero accepts any live part.
    bool manual_shuffle = false;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char module_id[18]{}; // Optional label; derived from live part if blank.
    uint8_t position = 0; // Logical B0, B1, or B2.
    std::array<uint8_t, 2> prefix{}; // Prior packed-BCD logical bytes.
    uint32_t spacing_us = 5000; // Safe or pilot-validated Fast (1000).
};

struct Row {
    uint8_t candidate = 0;
    std::array<uint8_t, Passes> blocks{};
    std::array<double, Passes * BlocksPerPass> block_mean_us{};
    std::array<double, Passes> trimmed_mean_us{};
    std::array<double, Passes> median_us{};
    double pooled_mean_us = 0;
};

struct Status {
    State state = State::Idle;
    uint32_t session_id = 0;
    char profile_id[17]{};
    uint32_t profile_fingerprint = 0;
    char module_id[18]{};
    uint32_t part = 0;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char shuffle_source[10]{};
    uint8_t position = 0;
    std::array<uint8_t, 2> prefix{};
    uint32_t spacing_us = 5000;
    uint32_t attempted = 0;
    uint32_t valid = 0;
    uint32_t capture_faults = 0;
    uint32_t can_faults = 0;
    uint32_t unexpected_frames = 0;
    uint32_t nonstandard_replies = 0;
    uint32_t positive_replies = 0;
    uint16_t completed_cells = 0; // 0..400 candidate/pass/block cells.
    uint8_t active_pass = 0; // 1 or 2 while running.
    uint8_t active_block = 0; // 1 or 2 while running.
    uint8_t active_candidate = 0;
    std::array<uint8_t, Passes> pass_leader{};
    uint8_t pooled_leader = 0;
    bool leaders_agree = false;
    bool combined_top3_accepted = false;
    std::array<uint8_t, 3> pooled_top3{};
    std::array<std::array<uint8_t, 3>, Passes> pass_top3{};
    std::array<uint8_t, Passes> pooled_leader_pass_rank{};
    std::array<uint8_t, Passes> pass_near_tie_count{};
    uint8_t top3_overlap_count = 0;
    uint8_t near_tie_count = 0;
    double pooled_margin_us = 0;
    bool can_released = false;
    uint32_t elapsed_sec = 0;
    char reason[48]{};
    char error[48]{};
};

bool start(const Config &requested, uint32_t *session_id);
bool request_cancel(uint32_t session_id);
bool running();
Status snapshot();
bool page(uint32_t session_id, unsigned page_index,
          std::array<Row, PageSize> *out);
const char *state_name(State state);

} // namespace p1_all100_rank
