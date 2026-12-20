// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1Shuffle.h"

#include <array>
#include <cstdint>

// Bounded P1 timing experiment. No PIN sweep, FRAM, NVS, or vault access.
// The caller owns USB dispatch and must block concurrent CAN users.
namespace p1_adapt {

constexpr uint32_t MaxTrials = 404112;
constexpr uint32_t MaxRuntimeSeconds = 55u * 60u;

enum class State : uint8_t {
    Idle, Running, Done, Inconclusive, Cancelled, Error
};
enum class Phase : uint8_t {
    Identify, Calibrate, Rank, Holdout, Complete
};

struct Config {
    uint32_t expected_part = 0; // 0 accepts any live nonzero P1 part.
    bool manual_shuffle = false;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char module_id[18]{};       // Operator's physical-unit label, if known.
};

struct Summary {
    State state = State::Idle;
    Phase phase = Phase::Identify;
    uint32_t session_id = 0;
    uint32_t part = 0;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char shuffle_source[10]{}; // Confirmed manual, table, or default selection.
    char module_id[18]{};
    uint8_t stage = 0;            // One-based active tier; 0 before rank.
    uint8_t pass = 0;             // One-based active pass; 0 before rank.
    uint8_t completed_stages = 0; // Both passes published; 0..3.
    uint8_t candidate = 0;
    uint32_t attempted = 0;
    uint32_t valid = 0;
    uint32_t pairs_completed = 0;
    uint32_t capture_faults = 0;
    uint32_t can_faults = 0;
    uint32_t unexpected_frames = 0;
    uint32_t nonstandard_replies = 0;
    bool positive_observed = false;
    uint32_t a_first_pairs = 0; // Exactly balanced with b_first_pairs.
    uint32_t b_first_pairs = 0;
    double order_bias_mean_us = 0; // First-request minus second, ABBA averaged.
    double order_bias_sd_us = 0;
    uint32_t elapsed_sec = 0;
    double control_mean_us = 0;
    double control_sd_us = 0;
    double paired_sd_median_us = 0; // Latest completed tier, nonzero candidates.
    uint8_t leader[2]{};        // Final pass leaders, 0..99.
    bool rank_stable = false;   // Both final-pass leaders agree AND heldout CI > 0.
    uint8_t holdout_candidate = 0;
    uint8_t holdout_rival = 0;
    uint16_t holdout_pairs = 0;
    uint8_t holdout_positive_blocks = 0;
    uint8_t holdout_negative_blocks = 0;
    double holdout_block_sd_us = 0;
    double holdout_mean_us = 0;
    double holdout_sd_us = 0;
    double holdout_ci_low_us = 0;
    double holdout_ci_high_us = 0;
    char reason[48]{};
    char error[48]{};
};

struct PageRow {
    uint8_t rank = 0;
    uint8_t byte = 0;
    double mean_us = 0;
    double sd_us = 0; // SD of ABBA duo means, not individual paired deltas.
    uint16_t duos = 0;
    uint16_t pairs = 0;
    bool retained = false; // Candidate selected for the next tier/holdout.
};

struct Page {
    uint32_t session_id = 0;
    uint32_t part = 0;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char module_id[18]{};
    uint8_t stage = 0; // Zero-based completed tier.
    uint8_t pass = 0;  // Zero-based independent pass.
    uint8_t offset = 0;
    uint8_t count = 0;
    uint8_t active_candidates = 0; // Sampled in this tier: 100/90/50.
    double block_mean_us = 0; // Mean of per-block candidate means in this pass.
    double block_sd_us = 0;   // Across randomized candidate blocks.
    std::array<PageRow, 20> rows{};
};

bool start(const Config &config, uint32_t *session_id);
bool request_cancel(uint32_t session_id);
bool running();
Summary snapshot();
bool page(uint32_t session_id, uint8_t stage, uint8_t pass,
          uint8_t offset, Page &out);
const char *state_name(State state);
const char *phase_name(Phase phase);

} // namespace p1_adapt
