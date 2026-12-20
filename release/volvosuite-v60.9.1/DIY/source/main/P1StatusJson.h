// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "CommandJsonParsers.h"
#include "P2SearchApp.h"
#include "SearchMode.h"
#include "p1_protocol.hpp"
#include "P1Shuffle.h"
#include "p2_bench.hpp"

#include <cstddef>
#include <cstdint>

namespace p1_status_json {

inline constexpr size_t kStatusJsonCapacity = 4096;

using IdentityAppendFn = void (*)(char *out, size_t capacity, const char *op,
                                  const p2_bench::Status &bench);

struct AltStatusContext {
    uint32_t direct_depth_session_id = 0;
    bool session_pin_verified = false;
    uint32_t session_part = 0;
    const char *session_identity_fingerprint = "";
    bool session_current_positive = false;
    const char *session_module = "";
    p1_wire::Pin session_pin{};
    uint32_t observed_mcu_part = 0;
    uint16_t observed_mcu_id = 0;
    bool pending_shuffle_manual = false;
    uint32_t pending_shuffle_part = 0;
    p1_shuffle::Shuffle pending_shuffle = p1_shuffle::Identity;
    bool is_unlocked = false;
    const char *dump_kind = "";
    uint32_t dump_offset = 0;
    uint32_t dump_total = 0;
    const char *error_code = "";
    const char *conn_mode_name = "bench";
    IdentityAppendFn append_identity = nullptr;
};

struct GuardrailContext {
    Platform platform = Platform::P3;
    bool p1_pending_shuffle_manual = false;
    uint32_t p1_pending_shuffle_part = 0;
    p1_shuffle::Shuffle p1_pending_shuffle = p1_shuffle::Identity;
    bool p1_session_pin_verified = false;
    uint32_t p1_session_part = 0;
    uint32_t p1_observed_mcu_part = 0;
    const char *current_vin = "";
    cem::P3PacingRequest p3_pacing_requested = cem::P3PacingRequest::Auto;
    cem::SearchMode search_mode = cem::SearchMode::Safe;
    const char *conn_mode_name = "bench";
    const char *p2_active_pacing_name = "safe";
    const char *elf_sha256_prefix = "";
};

void build_alt_status(char out[kStatusJsonCapacity], const char *op,
                      bool include_live_hex, const AltStatusContext &ctx);

void invalidate_depth_discovery_cache();

void append_depth_discovery(char out[kStatusJsonCapacity],
                            uint32_t direct_depth_session_id,
                            bool all_other_workers_idle);

const char *with_guardrail_metadata(const char *json,
                                    char out[kStatusJsonCapacity],
                                    size_t output_capacity,
                                    const GuardrailContext &ctx);

} // namespace p1_status_json
