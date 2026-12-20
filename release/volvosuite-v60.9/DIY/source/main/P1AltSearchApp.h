// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1Shuffle.h"
#include "P1Pacing.h"
#include "p1_protocol.hpp"
#include <cstdint>

namespace p1_alt_app {

enum class StartCode : uint8_t {
    Started, Busy, InvalidModule, PartMismatch, IdentityFailed,
    TaskCreateFailed, MemoryUnavailable, NoCheckpoint, InvalidShuffle,
    StorageUnavailable, CheckpointCorrupt, LegacyCheckpoint, CheckpointExists,
    ForeignCheckpointProtected,
    CheckpointWriteFailed, ConfirmationRequired, SessionMismatch,
    GeneratedModuleResumeBlocked,
    CheckpointComplete,
    ExitOrReleaseFailed,
    FoundPinSinkUnavailable,
};

using FoundPinCommit = bool (*)(uint32_t part, const char module[18],
                               const p1_wire::Pin &pin,
                               uint32_t session_id, const char *profile_id);
using FoundPinLoad = bool (*)(uint32_t part, const char module[18],
                             uint32_t session_id, const char *profile_id,
                             p1_wire::Pin *out_pin);

struct Status {
    bool running = false;
    bool stopping = false;
    bool has_pin = false;
    bool found_hydrated = false;
    bool current_authorization_verified = false;
    bool checkpoint = false; // Valid, independently committed P1S3 record.
    bool checkpoint_resumable = false;
    bool storage_ready = false;
    bool elapsed_known = false;
    bool known_part = false;
    bool shuffle_overridden = false;
    uint8_t phase = 0; // 1 rank, 2 B3 order, 3 sweep, 4 found, 5 exhausted.
    uint8_t position = 0; // Logical rank byte 0..2; 3 during B3/sweep.
    uint8_t round = 0;
    uint8_t locked_mask = 0;
    uint8_t active_mask = 0;
    uint8_t rank_top[5]{}; // Current logical candidate order, provisional.
    uint8_t display_pin[6]{}; // Wire order, provisional until found.
    uint32_t part = 0;
    uint32_t session_id = 0;
    uint32_t checkpoint_part = 0;
    uint32_t checkpoint_session_id = 0;
    uint32_t sweep_index = 0;
    uint32_t rate_per_sec = 0;
    uint64_t attempts = 0;
    uint64_t saved_attempts = 0;
    uint64_t checkpoint_generation = 0;
    uint64_t rank_remaining_probes = 0;
    uint64_t total_elapsed_sec = 0;
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    p1_shuffle::Shuffle checkpoint_shuffle = p1_shuffle::Identity;
    char pacing_active[8] = "safe";
    char pacing_requested[8] = "auto";
    uint32_t pacing_fallbacks = 0;
    char module[18]{};
    char checkpoint_module[18]{};
    char result[32]{};
    char error[48]{};
};

void set_storage_ready(bool ready);
void set_found_pin_loader(FoundPinLoad loader);
void clear_current_authorization();
bool worker_idle();
bool request_stop();
StartCode start(const char *module, bool resume, bool replace,
                bool confirm_same_cem, uint32_t expected_part = 0,
                bool force_verified_overwrite = false,
                const p1_shuffle::Shuffle *override_shuffle = nullptr,
                uint32_t expected_session_id = 0,
                FoundPinCommit found_pin_commit = nullptr);
bool reset_checkpoint(bool force_verified_overwrite = false);
bool can_reset_checkpoint(); // Read-only guard for shared P1S3/P1S5 FRAM.
bool select_pacing(p1_pacing::Mode mode);
Status snapshot();
bool reveal(char out_pin[13], uint32_t *out_part, char out_module[18]);
const char *start_code_name(StartCode code);

} // namespace p1_alt_app
