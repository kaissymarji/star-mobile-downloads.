// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1Shuffle.h"

#include <array>
#include <cstdint>

// Isolated RAM-only experiment. It does not authorize a PIN sweep or alter
// search checkpoint/NVS state. The caller must own and serialize P1 CAN use.
namespace p1_pace_pilot {

constexpr unsigned Blocks = 20;
constexpr unsigned DuosPerBlock = 250;
constexpr uint32_t MaxTrials = Blocks * DuosPerBlock * 4u * 2u;
constexpr uint32_t MaxRuntimeSeconds = 600;
constexpr uint32_t SafeSpacingUs = 5000;
constexpr uint32_t FastSpacingUs = 1000;
static_assert(MaxTrials == 40000);

enum class State : uint8_t { Idle, Running, Done, Cancelled, Error };
enum class Tier : uint8_t { Safe = 0, Fast = 1 };

struct Config {
    uint32_t expected_part = 0; // 0 binds to any freshly identified nonzero part.
    bool manual_shuffle = false;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char module_id[18]{};
    uint8_t position = 0; // Logical B0, B1, or B2.
    std::array<uint8_t, 2> prefix{}; // Prior packed-BCD logical bytes.
    uint8_t a = 0; // Ordinal 0..99, converted to packed BCD on wire.
    uint8_t b = 0;
};

struct TierStatus {
    uint32_t attempted = 0;
    uint32_t valid = 0;
    uint32_t capture_faults = 0;
    uint32_t can_faults = 0;
    uint32_t unexpected_frames = 0;
    uint32_t nonstandard_replies = 0;
    uint32_t positive_replies = 0;
    uint8_t completed_blocks = 0;
    double signal_mean_us = 0;
    double median_mean_us = 0; // Mean of 20 on-chip per-block medians.
    double signal_block_sd_us = 0;
    double signal_ci_low_us = 0;  // Valid only after all 20 blocks.
    double signal_ci_high_us = 0;
    double order_bias_mean_us = 0;
};

struct Block {
    uint8_t index = 0;
    double safe_signal_us = 0;
    double fast_signal_us = 0;
    double safe_median_us = 0;
    double fast_median_us = 0;
    double safe_order_bias_us = 0;
    double fast_order_bias_us = 0;
};

struct Status {
    State state = State::Idle;
    bool can_released = false; // ESP CAN was released after the terminal FF C8 attempt.
    uint32_t session_id = 0;
    uint32_t part = 0;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char shuffle_source[10]{};
    char module_id[18]{};
    uint8_t position = 0;
    std::array<uint8_t, 2> prefix{};
    uint8_t a = 0;
    uint8_t b = 0;
    uint8_t completed_blocks = 0;
    Tier active_tier = Tier::Safe;
    TierStatus safe{};
    TierStatus fast{};
    double fast_minus_safe_mean_us = 0;
    double fast_minus_safe_block_sd_us = 0;
    double fast_minus_safe_ci_low_us = 0; // Valid only after all 20 blocks.
    double fast_minus_safe_ci_high_us = 0;
    uint32_t elapsed_sec = 0;
    char reason[48]{};
    char error[48]{};
};

bool start(const Config &requested, uint32_t *session_id);
bool request_cancel(uint32_t session_id);
bool running();
Status snapshot();
bool block(uint32_t session_id, unsigned index, Block *out);
const char *state_name(State state);
const char *tier_name(Tier tier);

} // namespace p1_pace_pilot
