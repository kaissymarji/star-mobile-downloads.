// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1PrefixSweepMath.h"
#include "P1Shuffle.h"
#include "p1_protocol.hpp"

#include <cstdint>

// An explicit-prefix, RAM-only B3/B4/B5 sweep. It is deliberately separate
// from the ranked P1 search and never reads, writes, or resumes P1/P2 storage.
// The USB dispatcher must grant exclusive CAN ownership before start().
namespace p1_prefix_sweep {

constexpr uint32_t MaxCandidates = p1_alt::SweepSize;
// At most one Fast->Safe retry and one accepted-PIN confirmation.
constexpr uint32_t MaxAuthorizationRequests = MaxCandidates + 2u;
constexpr uint32_t MaxRuntimeSeconds = 3u * 60u * 60u;
constexpr uint32_t SafeSpacingUs = 5000;
constexpr uint32_t FastSpacingUs = 1000;

enum class State : uint8_t {
    Idle, Running, Found, Exhausted, Cancelled, Error
};

struct Config {
    uint32_t expected_part = 0; // Explicit nonzero electronic ID, no allowlist.
    Prefix logical_prefix{};    // Exactly three BCD bytes supplied per run.
    bool manual_shuffle = false;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char module_id[18]{};       // Operator label; not inferred from part number.
    bool auto_fast = true;      // 32 Safe + 32 Fast valid candidates then Fast.
};

struct Status {
    State state = State::Idle;
    uint32_t session_id = 0;
    uint32_t part = 0;
    Prefix logical_prefix{};
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    char shuffle_source[10]{};
    char module_id[18]{};
    uint32_t next_index = 0;      // 0..1,000,000, never a saved checkpoint.
    uint32_t candidates_tested = 0;
    uint32_t attempted = 0;       // Includes one positive confirmation.
    uint32_t valid = 0;
    uint32_t can_faults = 0;
    uint32_t unexpected_frames = 0;
    uint32_t nonstandard_replies = 0;
    uint32_t pacing_fallbacks = 0;
    uint32_t spacing_us = SafeSpacingUs;
    uint32_t elapsed_sec = 0;
    bool fast_calibrated = false;
    bool positive_observed = false;
    bool pin_verified = false;
    bool can_released = false;
    bool rmt_released = false;
    bool exit_tx_fault = false;
    char reason[48]{};
    char error[48]{};
};

bool start(const Config &config, uint32_t *session_id);
bool request_cancel(uint32_t session_id);
bool running();
Status snapshot();
// The caller must enforce the product's PIN-reveal authorization policy.
bool reveal_verified(uint32_t session_id, p1_wire::Pin *out_wire_pin);
const char *state_name(State state);

} // namespace p1_prefix_sweep
