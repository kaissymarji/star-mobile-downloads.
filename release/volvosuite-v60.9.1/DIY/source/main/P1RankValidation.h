// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1Shuffle.h"

#include <array>
#include <cstdint>

// Bounded, read-only P1 rank experiment. It never enters the production
// search engine and never reads or writes a checkpoint or PIN vault.
namespace p1_rank_validation {

enum class State : uint8_t {
    Idle, Identify, Running, Done, Cancelled, Error
};

struct Config {
    uint32_t expected_part = 0;
    uint8_t position = 0;                  // Logical rank position, 0..2.
    std::array<uint8_t, 2> prefix{};       // BCD logical bytes before position.
    uint8_t repeats = 1;                   // 1..10 per B0/next-byte pair.
    uint8_t passes = 2;                    // 1..2 independent orderings.
    int16_t known_byte = -1;               // 0..99, reporting only.
    bool manual_shuffle = false;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
};

struct Summary {
    State state = State::Idle;
    uint32_t part = 0;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    uint8_t position = 0;
    uint8_t repeats = 0;
    uint8_t passes = 0;
    uint8_t pass = 0;                      // One-based active pass.
    uint8_t candidate = 0;                 // Decimal ordinal, 0..99.
    uint8_t adjacent = 0;                  // Decimal ordinal, 0..99.
    uint8_t completed_passes = 0;
    int16_t known_byte = -1;
    uint32_t attempted = 0;
    uint32_t valid = 0;
    uint32_t capture_faults = 0;
    uint32_t can_faults = 0;
    uint32_t unexpected_frames = 0;
    uint32_t nonstandard_replies = 0;
    uint32_t profile_average_us = 0;
    bool positive_observed = false;
    std::array<std::array<uint8_t, 10>, 2> original_top{};
    std::array<std::array<uint8_t, 10>, 2> ack_top{};
    std::array<uint8_t, 2> known_original_rank{{0, 0}};
    std::array<uint8_t, 2> known_ack_rank{{0, 0}};
    char error[48]{};
};

struct PageRow {
    uint8_t ordinal = 0;
    uint32_t original_score_us = 0;       // Reference-like clipped histogram sum.
    uint32_t ack_trimmed_milliticks = 0;  // 10%-trimmed mean, x1000.
    uint16_t ack_median_ticks = 0;
    uint32_t reply_max_mean_ns = 0;       // Within-reply low-to-low control.
};

struct Page {
    uint8_t pass = 0;                     // Zero-based completed pass.
    uint8_t offset = 0;
    uint8_t count = 0;
    std::array<PageRow, 20> rows{};       // Ordered by original score.
};

bool start(const Config &config);
void request_cancel();
bool running();
Summary snapshot();
bool page(uint8_t pass, uint8_t offset, Page &out);
const char *state_name(State state);

// A second, independent experiment mirrors the V200 matched-pair timing
// control. Both candidates use identical randomized filler and equal full
// classical-CAN stuffing counts. The score is candidate A minus B.
struct PairConfig {
    uint32_t expected_part = 0;
    uint8_t position = 0;
    std::array<uint8_t, 2> prefix{};
    uint8_t candidate_a = 0;             // Decimal ordinal, 0..99.
    uint8_t candidate_b = 0;
    uint16_t pairs = 10000;               // 1..10000; 500 pairs/block.
    bool manual_shuffle = false;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
};

struct PairBlock {
    uint16_t pairs = 0;
    double mean_us = 0;
    double sd_us = 0;
    double ci_low_us = 0;
    double ci_high_us = 0;
    double min_us = 0;
    double max_us = 0;
    double sof_mean_us = 0;
    double sof_sd_us = 0;
    double sof_ci_low_us = 0;
    double sof_ci_high_us = 0;
};

struct PairSummary {
    State state = State::Idle;
    uint32_t part = 0;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    uint8_t position = 0;
    uint8_t candidate_a = 0;
    uint8_t candidate_b = 0;
    uint16_t pairs_requested = 0;
    uint16_t pairs_completed = 0;
    uint8_t completed_blocks = 0;
    uint8_t positive_blocks = 0;
    uint8_t negative_blocks = 0;
    uint32_t attempted = 0;
    uint32_t valid = 0;
    uint32_t capture_faults = 0;
    uint32_t can_faults = 0;
    uint32_t unexpected_frames = 0;
    uint32_t nonstandard_replies = 0;
    bool positive_observed = false;
    double mean_us = 0;
    double sd_us = 0;
    double ci_low_us = 0;
    double ci_high_us = 0;
    double sof_mean_us = 0;
    double sof_sd_us = 0;
    double sof_ci_low_us = 0;
    double sof_ci_high_us = 0;
    char error[48]{};
};

struct PairPage {
    uint8_t offset = 0;
    uint8_t count = 0;
    std::array<PairBlock, 10> rows{};
};

bool start_pair(const PairConfig &config);
PairSummary pair_snapshot();
bool pair_page(uint8_t offset, PairPage &out);
bool pair_running();
void pair_request_cancel();

// Interleaved first-byte rank experiment. Candidate 00 is the common public
// reference, so it has an exactly zero score and consumes no self-comparisons.
struct PairRankConfig {
    uint32_t expected_part = 0;
    bool manual_shuffle = false;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
};

struct PairRankRow {
    uint8_t ordinal = 0;
    uint8_t ack_rank = 0;
    double ack_mean_us = 0;
    double ack_sd_us = 0;
    uint8_t sof_rank = 0;
    double sof_mean_us = 0;
    double sof_sd_us = 0;
};

struct PairRankSummary {
    State state = State::Idle;
    uint32_t part = 0;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    uint8_t pass = 0;                  // One-based active pass.
    uint8_t block = 0;                 // Completed 99-pair blocks in pass.
    uint8_t candidate = 0;
    uint8_t completed_passes = 0;
    uint32_t pairs_completed = 0;
    uint32_t attempted = 0;
    uint32_t valid = 0;
    uint32_t capture_faults = 0;
    uint32_t can_faults = 0;
    uint32_t unexpected_frames = 0;
    uint32_t nonstandard_replies = 0;
    bool positive_observed = false;
    std::array<std::array<uint8_t, 10>, 2> ack_top{};
    std::array<std::array<uint8_t, 10>, 2> sof_top{};
    char error[48]{};
};

struct PairRankPage {
    uint8_t pass = 0;                 // Zero-based completed pass.
    uint8_t offset = 0;
    uint8_t count = 0;
    std::array<PairRankRow, 20> rows{}; // Ordered by ACK rank.
};

bool start_pair_rank(const PairRankConfig &config);
PairRankSummary pair_rank_snapshot();
bool pair_rank_page(uint8_t pass, uint8_t offset, PairRankPage &out);
bool pair_rank_running();
void pair_rank_request_cancel();

} // namespace p1_rank_validation
