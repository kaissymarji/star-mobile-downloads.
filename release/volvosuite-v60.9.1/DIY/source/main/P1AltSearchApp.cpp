// SPDX-License-Identifier: GPL-3.0-only
// Autonomous P1 80 MHz search with a P1S3 FRAM journal. P1S5 uses the
// same address range, so ownership is checked before any write or clear.
#include "P1AltSearchApp.h"

#include "P1Bench.h"
#include "P1DepthSearch.h"
#include "P1FramOwner.h"
#include "P1Pacing.h"
#include "P1S3Journal.h"
#include "CemPhysicalBindingPolicy.h"
#include "CemGeneratedModulePolicy.h"
#include "RollingRate.h"
#include "p1_alt_rank.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace p1_alt_app {
namespace {

std::atomic<bool> worker_running{false};
std::atomic<bool> stop_requested{false};
std::atomic<bool> storage_ready{false};
std::atomic<uint8_t> requested_pacing{
    static_cast<uint8_t>(p1_pacing::Mode::Auto)};
portMUX_TYPE status_mux = portMUX_INITIALIZER_UNLOCKED;
Status live_status{};
p1_wire::Pin verified_pin{};
uint32_t worker_part = 0;
p1_alt::Pin worker_shuffle{};
char worker_module[18]{};
p2::IdfFramBytes fram{I2C_NUM_0};
p1_s3::Journal journal{fram};
p1_s3::Record worker_record{};
bool worker_resume = false;
FoundPinCommit verified_pin_commit = nullptr;
FoundPinLoad verified_pin_load = nullptr;

bool valid_module(const char *module) {
    if (!module) return false;
    const size_t size = strnlen(module, 18);
    if (!size || size > 17) return false;
    for (size_t i = 0; i < size; ++i) {
        const char c = module[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) return false;
    }
    return true;
}

bool matches_worker(const p1_bench::IdentifyResult &identity) {
    return identity.code == p1_bench::IdentifyCode::Ok &&
           identity.part == worker_part &&
           (!cem_fingerprint::token_namespace(worker_module) ||
            (identity.identity_repeat_confirmed &&
             std::strcmp(identity.identity_fingerprint,
                         worker_module) == 0));
}

uint8_t phase_code(p1_alt::Phase phase) {
    switch (phase) {
        case p1_alt::Phase::Rank: return 1;
        case p1_alt::Phase::B3Order: return 2;
        case p1_alt::Phase::Sweep: return 3;
        case p1_alt::Phase::Found: return 4;
        case p1_alt::Phase::Exhausted: return 5;
        default: return 6;
    }
}

uint64_t rank_remaining(const p1_alt::State &state) {
    if (state.phase != p1_alt::Phase::Rank) return 0;
    uint64_t total = 0;
    for (unsigned round = 0; round < p1_alt::RankRanges.size(); ++round)
        total += 3u * 2u * p1_alt::RankRanges[round] *
                 p1_alt::RankSamples[round];
    return state.probes < total ? total - state.probes : 0;
}

void report(const p1_alt::State &state, RollingRate3s &rolling,
            int64_t began_us, uint64_t elapsed_base_us,
            p1_pacing::Tier tier) {
    const int64_t now = esp_timer_get_time();
    p1_alt::Pin logical = state.logical;
    if (state.phase == p1_alt::Phase::Rank && state.position < 3)
        logical[state.position] = state.order[0];
    const p1_alt::Pin wire = state.phase == p1_alt::Phase::Found ?
        state.foundWire : p1_alt::toWire(logical, state.shuffle);
    uint8_t locked = 0, active = 0;
    for (unsigned i = 0; i < state.position && i < 3; ++i)
        locked = static_cast<uint8_t>(locked | (1u << state.shuffle[i]));
    if (state.phase == p1_alt::Phase::Rank && state.position < 3)
        active = static_cast<uint8_t>(1u << state.shuffle[state.position]);
    else if (state.phase == p1_alt::Phase::B3Order)
        active = static_cast<uint8_t>(1u << state.shuffle[3]);
    else if (state.phase == p1_alt::Phase::Sweep)
        for (unsigned i = 3; i < 6; ++i)
            active = static_cast<uint8_t>(active | (1u << state.shuffle[i]));
    portENTER_CRITICAL(&status_mux);
    live_status.phase = phase_code(state.phase);
    live_status.position = state.position;
    live_status.round = state.phase == p1_alt::Phase::Rank ?
                        static_cast<uint8_t>(state.round + 1) : 0;
    live_status.locked_mask = locked;
    live_status.active_mask = active;
    for (unsigned i = 0; i < 5; ++i)
        live_status.rank_top[i] = state.order[i];
    std::memcpy(live_status.display_pin, wire.data(), 6);
    live_status.sweep_index = state.sweepIndex;
    live_status.attempts = state.probes;
    live_status.rank_remaining_probes = rank_remaining(state);
    live_status.rate_per_sec = rolling.observe(now, state.probes);
    live_status.total_elapsed_sec = (elapsed_base_us +
        (now > began_us ? static_cast<uint64_t>(now - began_us) : 0u)) /
        1000000u;
    live_status.elapsed_known = true;
    std::snprintf(live_status.pacing_active,
                  sizeof(live_status.pacing_active), "%s",
                  p1_pacing::name(tier));
    std::snprintf(live_status.pacing_requested,
                  sizeof(live_status.pacing_requested), "%s",
                  p1_pacing::name(static_cast<p1_pacing::Mode>(
                      requested_pacing.load())));
    portEXIT_CRITICAL(&status_mux);
}

void reflect_checkpoint(const p1_s3::Record &record, bool idle) {
    portENTER_CRITICAL(&status_mux);
    live_status.storage_ready = true;
    live_status.checkpoint = true;
    live_status.checkpoint_generation = journal.generation();
    live_status.checkpoint_resumable =
        !cem_generated_module::p1(record.module) &&
        (record.point.phase != p1_alt::Phase::Sweep ||
         record.point.sweepIndex < p1_alt::SweepSize);
    live_status.saved_attempts = record.point.probes;
    live_status.checkpoint_part = record.point.livePart;
    live_status.checkpoint_session_id = record.sessionId;
    live_status.checkpoint_shuffle = record.point.shuffle;
    std::memcpy(live_status.checkpoint_module, record.module,
                sizeof(record.module));
    if (idle && !live_status.has_pin && !live_status.running) {
        live_status.part = record.point.livePart;
        live_status.session_id = record.sessionId;
        live_status.shuffle = record.point.shuffle;
        live_status.known_part = record.knownPart;
        live_status.shuffle_overridden = record.shuffleOverridden;
        std::memcpy(live_status.module, record.module, sizeof(record.module));
        live_status.phase = phase_code(record.point.phase);
        live_status.position = record.point.position;
        for (unsigned i = 0; i < 5; ++i)
            live_status.rank_top[i] = record.point.order[i];
        live_status.round = record.point.phase == p1_alt::Phase::Rank ?
                            static_cast<uint8_t>(record.point.round + 1) : 0;
        live_status.rank_remaining_probes =
            record.point.phase == p1_alt::Phase::Rank ?
            3u * p1_alt::rankProbesPerPosition() - record.point.probes : 0;
        live_status.sweep_index = record.point.sweepIndex;
        live_status.attempts = record.point.probes;
        live_status.total_elapsed_sec = record.activeElapsedUs / 1000000u;
        live_status.elapsed_known = true;
        const p1_alt::Pin wire = p1_alt::toWire(record.point.logical,
                                               record.point.shuffle);
        std::memcpy(live_status.display_pin, wire.data(), wire.size());
        live_status.locked_mask = 0;
        live_status.active_mask = 0;
        for (unsigned i = 0; i < record.point.position && i < 3; ++i)
            live_status.locked_mask = static_cast<uint8_t>(
                    live_status.locked_mask |
                    (1u << record.point.shuffle[i]));
        if (record.point.phase == p1_alt::Phase::Rank)
            live_status.active_mask = static_cast<uint8_t>(
                    1u << record.point.shuffle[record.point.position]);
        else if (record.point.phase == p1_alt::Phase::B3Order)
            live_status.active_mask = static_cast<uint8_t>(
                    1u << record.point.shuffle[3]);
        else if (record.point.phase == p1_alt::Phase::Sweep)
            for (unsigned i = 3; i < 6; ++i)
                live_status.active_mask = static_cast<uint8_t>(
                        live_status.active_mask |
                        (1u << record.point.shuffle[i]));
    }
    portEXIT_CRITICAL(&status_mux);
}

void worker(void *) {
    const int64_t began_us = esp_timer_get_time();
    const uint64_t elapsed_base_us = worker_resume ?
                                     worker_record.activeElapsedUs : 0;
    const uint64_t seed = worker_resume ? worker_record.point.randomState :
            (static_cast<uint64_t>(esp_random()) << 32) | esp_random();
    std::unique_ptr<p1_alt::Engine> engine(
        new (std::nothrow) p1_alt::Engine(worker_part, worker_shuffle, seed));
    const char *error = "";
    if (!engine || engine->state().phase == p1_alt::Phase::Fault)
        error = "p1_search_memory_unavailable";
    if (!error[0] && worker_resume &&
        !engine->restoreCheckpoint(worker_record.point))
        error = "p1_checkpoint_invalid";
    if (!error[0]) {
        const p1_bench::IdentifyResult identity =
            p1_bench::revalidate_identity();
        if (!matches_worker(identity)) error = "p1_live_identity_mismatch";
    }
    p1_s3::Record durable = worker_record;
    bool have_durable = worker_resume;
    const auto elapsed_now = [&]() -> uint64_t {
        const int64_t now = esp_timer_get_time();
        return elapsed_base_us +
               (now > began_us ? static_cast<uint64_t>(now - began_us) : 0u);
    };
    const auto save_boundary = [&](const p1_alt::ResumePoint &point) {
        p1_s3::Record next = durable;
        next.point = point;
        next.activeElapsedUs = elapsed_now();
        if (!journal.save(next)) return false;
        durable = next;
        have_durable = true;
        reflect_checkpoint(durable, false);
        return true;
    };
    if (!error[0] && !worker_resume) {
        p1_alt::ResumePoint initial{};
        if (!engine->exportCheckpoint(initial) || !save_boundary(initial))
            error = "p1_checkpoint_write_failed";
    }
    RollingRate3s rolling;
    uint8_t previous_phase = 0;
    int64_t last_report_us = 0;
    bool forced_safe = false;
    uint8_t faults = 0;
    while (!error[0] && !stop_requested.load()) {
        p1_alt::Trial request{};
        if (!engine->next(request)) {
            if (engine->state().phase == p1_alt::Phase::Fault)
                error = "p1_search_engine_fault";
            break;
        }
        const auto requested = static_cast<p1_pacing::Mode>(
            requested_pacing.load());
        const p1_pacing::Tier tier = forced_safe ||
            requested == p1_pacing::Mode::Safe ? p1_pacing::Tier::Safe :
            requested == p1_pacing::Mode::Turbo ? p1_pacing::Tier::Turbo :
            requested == p1_pacing::Mode::Fast ? p1_pacing::Tier::Fast :
            request.phase == p1_alt::Phase::Sweep ? p1_pacing::Tier::Fast :
            p1_pacing::Tier::Safe;
        p1_wire::Pin wire{};
        for (unsigned i = 0; i < 6; ++i) wire[i] = request.frame[i + 2];
        esp_rom_delay_us(p1_pacing::delay_us(tier));
        const p1_bench::Probe trial = p1_bench::authorization_trial(
            wire, request.timed, 1000, false);
        if (trial.reply_valid && trial.authorized) {
            // A valid positive CAN reply must not be lost because the parallel
            // RMT capture failed. Confirm it against the same live CEM without
            // using timing evidence before reporting a recovered PIN.
            const p1_bench::IdentifyResult identity =
                p1_bench::revalidate_identity();
            if (!matches_worker(identity)) {
                error = "p1_positive_live_identity_mismatch";
                break;
            }
            const p1_bench::Probe confirmed = p1_bench::authorization_trial(
                wire, false, 1000, false);
            if (confirmed.error != p1_bench::ProbeError::None ||
                !confirmed.reply_valid || !confirmed.authorized ||
                confirmed.unexpected_frames) {
                error = "p1_positive_not_verified";
                break;
            }
            // The engine exits before scoring this trial. A nonzero timing
            // placeholder satisfies its pending-trial invariant without
            // treating the faulty capture as ranking evidence.
            p1_alt::Observation accepted{};
            accepted.replyValid = true;
            accepted.timingValid = true;
            accepted.authorized = true;
            accepted.ackToSofTicks = request.timed ? 1 : 0;
            if (!engine->observe(accepted)) {
                error = "p1_search_engine_fault";
                break;
            }
            break;
        }
        const bool good = trial.error == p1_bench::ProbeError::None &&
            trial.reply_valid && !trial.unexpected_frames &&
            (!request.timed || (trial.timing_valid &&
             trial.frame_association_valid &&
             trial.rmt_resolution_hz == 80000000 &&
             trial.ack_end_to_sof_ticks > 1280));
        if (!good) {
            if (tier != p1_pacing::Tier::Safe && faults++ < 2) {
                forced_safe = true;
                portENTER_CRITICAL(&status_mux);
                ++live_status.pacing_fallbacks;
                portEXIT_CRITICAL(&status_mux);
                const p1_bench::IdentifyResult identity =
                    p1_bench::revalidate_identity();
                if (matches_worker(identity)) continue; // Retry same PIN.
            }
            error = trial.unexpected_frames ?
                "obd2_bus_woke_close_doors" : "p1_trial_capture_or_can_fault";
            break;
        }
        faults = 0;
        p1_alt::Observation observation{};
        observation.replyValid = true;
        observation.timingValid = !request.timed ||
            (trial.timing_valid && trial.frame_association_valid);
        observation.authorized = trial.authorized;
        observation.ackToSofTicks = trial.ack_end_to_sof_ticks;
        if (!engine->observe(observation)) {
            error = "p1_search_engine_fault";
            break;
        }
        const p1_alt::State &state = engine->state();
        p1_alt::ResumePoint boundary{};
        if (engine->exportCheckpoint(boundary) &&
            (boundary.phase != p1_alt::Phase::Sweep ||
             boundary.sweepIndex % 64u == 0u) &&
            (boundary.probes != durable.point.probes || !have_durable) &&
            !save_boundary(boundary)) {
            error = "p1_checkpoint_write_failed";
            break;
        }
        const uint8_t phase = phase_code(state.phase);
        const bool phase_changed = phase != previous_phase;
        if (phase_changed) { rolling.reset(); previous_phase = phase; }
        const int64_t now = esp_timer_get_time();
        if (phase_changed || now - last_report_us >= 100000 ||
            state.phase == p1_alt::Phase::Found ||
            state.phase == p1_alt::Phase::Exhausted) {
            report(state, rolling, began_us, elapsed_base_us, tier);
            last_report_us = now;
        }
        if (state.phase == p1_alt::Phase::Found ||
            state.phase == p1_alt::Phase::Exhausted) break;
        if ((state.probes & 63u) == 0) vTaskDelay(1);
        if ((state.probes & 4095u) == 0) {
            const p1_bench::IdentifyResult identity =
                p1_bench::revalidate_identity();
            if (!matches_worker(identity)) {
                error = "p1_live_identity_mismatch";
                break;
            }
        }
    }
    const p1_alt::Phase phase = engine ? engine->state().phase :
                                p1_alt::Phase::Fault;
    if (!error[0] && phase == p1_alt::Phase::Found) {
        const p1_alt::Pin &found = engine->state().foundWire;
        p1_wire::Pin pin{};
        for (unsigned i = 0; i < 6; ++i) pin[i] = found[i];
        const p1_bench::Probe confirmed = p1_bench::authorization_trial(
            pin, false, 1000, false);
        if (confirmed.error != p1_bench::ProbeError::None ||
            !confirmed.reply_valid || !confirmed.authorized)
            error = "p1_positive_not_verified";
        else verified_pin = pin;
    }
    if (have_durable && (stop_requested.load() || error[0] ||
                         phase == p1_alt::Phase::Exhausted)) {
        durable.activeElapsedUs = elapsed_now();
        if (phase == p1_alt::Phase::Exhausted && engine) {
            durable.point.sweepIndex = p1_alt::SweepSize;
            durable.point.probes = engine->state().probes;
        }
        if (!journal.save(durable)) {
            if (!error[0]) error = "p1_checkpoint_write_failed";
        } else reflect_checkpoint(durable, false);
    }
    const auto stopped = p1_bench::stop_checked();
    const auto bus = p2_bench::snapshot();
    const bool released = !error[0] && phase == p1_alt::Phase::Found ?
        p1_bench::clean_exit(stopped, bus) :
        p1_bench::clean_failed_start(stopped, bus);
    if (!released) {
        error = "p1_exit_or_release_failed";
        verified_pin.fill(0);
    }
    // NVS commits and reads back the session-bound PIN before the worker
    // publishes Found. A reset in this window leaves the earlier P1S3 sweep
    // checkpoint intact; it can never publish a PIN that exists only in RAM.
    if (!error[0] && phase == p1_alt::Phase::Found &&
        (!verified_pin_commit ||
         !verified_pin_commit(worker_part, worker_module, verified_pin,
                              worker_record.sessionId, p1_s3::ProfileId))) {
        error = "p1_found_pin_persist_failed";
        verified_pin.fill(0);
    }
    portENTER_CRITICAL(&status_mux);
    live_status.running = false;
    live_status.stopping = false;
    live_status.rate_per_sec = 0;
    live_status.total_elapsed_sec = elapsed_now() / 1000000u;
    live_status.elapsed_known = true;
    if (error[0])
        std::snprintf(live_status.error, sizeof(live_status.error), "%s", error);
    else if (phase == p1_alt::Phase::Found) {
        live_status.has_pin = true;
        live_status.found_hydrated = false;
        live_status.current_authorization_verified = true;
        live_status.checkpoint_resumable = false;
        live_status.phase = 4;
        std::snprintf(live_status.result, sizeof(live_status.result), "verified");
    } else if (stop_requested.load())
        std::snprintf(live_status.result, sizeof(live_status.result), "stopped");
    else if (phase == p1_alt::Phase::Exhausted) {
        live_status.phase = 5;
        std::snprintf(live_status.result, sizeof(live_status.result), "exhausted");
    }
    portEXIT_CRITICAL(&status_mux);
    worker_running.store(false);
    stop_requested.store(false);
    engine.reset();
    vTaskDelete(nullptr);
}

} // namespace

void set_found_pin_loader(FoundPinLoad loader) {
    if (!worker_running.load()) verified_pin_load = loader;
}

void clear_current_authorization() {
    portENTER_CRITICAL(&status_mux);
    live_status.current_authorization_verified = false;
    portEXIT_CRITICAL(&status_mux);
}

void set_storage_ready(bool ready) {
    storage_ready.store(ready);
    portENTER_CRITICAL(&status_mux);
    live_status.storage_ready = ready;
    portEXIT_CRITICAL(&status_mux);
    if (!ready || worker_running.load()) return;
    const auto owner = p1_fram_owner::inspect(fram);
    p1_s3::Record saved{};
    const p1_s3::LoadStatus loaded =
        p1_fram_owner::can_write_s3(owner) ? journal.load(saved) :
        owner == p1_fram_owner::Kind::Unavailable ?
            p1_s3::LoadStatus::Unavailable : p1_s3::LoadStatus::Corrupt;
    if (loaded == p1_s3::LoadStatus::Loaded ||
        loaded == p1_s3::LoadStatus::Legacy) {
        reflect_checkpoint(saved, true);
        // The accepted PIN can occur during Rank, B3Order, or Sweep. A
        // checked-release NVS commit is the durable Found marker regardless
        // of the last FRAM phase when power was lost.
        if (loaded == p1_s3::LoadStatus::Loaded &&
            verified_pin_load && p1_s3::mayHydrateVerifiedPin(saved)) {
            p1_wire::Pin recovered{};
            if (verified_pin_load(saved.point.livePart, saved.module,
                                  saved.sessionId, p1_s3::ProfileId,
                                  &recovered) &&
                p1_wire::valid_pin(recovered)) {
                verified_pin = recovered;
                portENTER_CRITICAL(&status_mux);
                live_status.has_pin = true;
                live_status.found_hydrated = true;
                live_status.current_authorization_verified = false;
                live_status.checkpoint_resumable = false;
                live_status.phase = 4;
                std::snprintf(live_status.result,
                              sizeof(live_status.result), "verified");
                portEXIT_CRITICAL(&status_mux);
            }
        }
        if (loaded == p1_s3::LoadStatus::Legacy) {
            portENTER_CRITICAL(&status_mux);
            live_status.checkpoint_resumable = false;
            std::snprintf(live_status.error, sizeof(live_status.error),
                          "p1_legacy_checkpoint_read_only");
            portEXIT_CRITICAL(&status_mux);
        }
        return;
    }
    portENTER_CRITICAL(&status_mux);
    verified_pin.fill(0);
    live_status.has_pin = false;
    live_status.found_hydrated = false;
    live_status.current_authorization_verified = false;
    live_status.checkpoint = false;
    live_status.checkpoint_resumable = false;
    live_status.saved_attempts = 0;
    live_status.checkpoint_generation = 0;
    live_status.checkpoint_part = 0;
    live_status.checkpoint_session_id = 0;
    live_status.checkpoint_shuffle = p1_shuffle::Identity;
    std::memset(live_status.checkpoint_module, 0,
                sizeof(live_status.checkpoint_module));
    // A P1S5 depth checkpoint is reported by the depth status fields. It is
    // not a fault in the legacy P1S3 search, so do not surface it as `error`.
    if (std::strcmp(live_status.error, "p1_depth_checkpoint_present") == 0 ||
        ((loaded == p1_s3::LoadStatus::Empty ||
          owner == p1_fram_owner::Kind::S5) &&
        (std::strcmp(live_status.error, "p1_checkpoint_corrupt") == 0 ||
         std::strcmp(live_status.error, "p1_checkpoint_unavailable") == 0)))
        live_status.error[0] = 0;
    if (owner != p1_fram_owner::Kind::S5 &&
        loaded == p1_s3::LoadStatus::Corrupt)
        std::snprintf(live_status.error, sizeof(live_status.error),
                      "p1_checkpoint_corrupt");
    else if (loaded == p1_s3::LoadStatus::Unavailable) {
        live_status.storage_ready = false;
        std::snprintf(live_status.error, sizeof(live_status.error),
                      "p1_checkpoint_unavailable");
    }
    portEXIT_CRITICAL(&status_mux);
}
bool worker_idle() { return !worker_running.load(); }
bool request_stop() {
    if (!worker_running.load()) return false;
    stop_requested.store(true);
    portENTER_CRITICAL(&status_mux);
    live_status.stopping = true;
    portEXIT_CRITICAL(&status_mux);
    return true;
}

StartCode start(const char *module, bool resume, bool replace,
                bool confirm_same_cem, uint32_t expected_part,
                bool force_verified_overwrite,
                const p1_shuffle::Shuffle *override_shuffle,
                uint32_t expected_session_id,
                FoundPinCommit found_pin_commit) {
    (void)force_verified_overwrite;
    if (worker_running.load() || p1_depth_app::running() ||
        p1_depth_app::archive_import_pending()) return StartCode::Busy;
    if (!valid_module(module)) return StartCode::InvalidModule;
    if (!found_pin_commit || !verified_pin_load)
        return StartCode::FoundPinSinkUnavailable;
    if (!resume &&
        (cem_fingerprint::token_namespace(module) ||
         cem_physical_binding::serial_namespace(module)))
        return StartCode::InvalidModule;
    if (!storage_ready.load()) return StartCode::StorageUnavailable;
    const auto owner = p1_fram_owner::inspect(fram);
    if (owner == p1_fram_owner::Kind::Unavailable)
        return StartCode::StorageUnavailable;
    if (!p1_fram_owner::can_write_s3(owner))
        return StartCode::ForeignCheckpointProtected;
    if (resume && !confirm_same_cem) return StartCode::ConfirmationRequired;
    if (resume && !expected_session_id) return StartCode::SessionMismatch;
    p1_s3::Record stored{};
    const p1_s3::LoadStatus loaded = journal.load(stored);
    if (loaded == p1_s3::LoadStatus::Unavailable)
        return StartCode::StorageUnavailable;
    if (loaded == p1_s3::LoadStatus::Corrupt && (resume || !replace))
        return StartCode::CheckpointCorrupt;
    if (resume && loaded == p1_s3::LoadStatus::Legacy)
        return StartCode::LegacyCheckpoint;
    if (resume && loaded != p1_s3::LoadStatus::Loaded)
        return StartCode::NoCheckpoint;
    if (resume && cem_generated_module::p1(stored.module))
        return StartCode::GeneratedModuleResumeBlocked;
    if (resume && verified_pin_load && loaded == p1_s3::LoadStatus::Loaded) {
        p1_wire::Pin recovered{};
        if (verified_pin_load(stored.point.livePart, stored.module,
                              stored.sessionId, p1_s3::ProfileId,
                              &recovered) && p1_wire::valid_pin(recovered))
            return StartCode::CheckpointComplete;
    }
    if (resume && stored.sessionId != expected_session_id)
        return StartCode::SessionMismatch;
    if (resume && stored.point.phase == p1_alt::Phase::Sweep &&
        stored.point.sweepIndex == p1_alt::SweepSize)
        return StartCode::CheckpointComplete;
    if (!resume && (loaded == p1_s3::LoadStatus::Loaded ||
                    loaded == p1_s3::LoadStatus::Legacy) && !replace)
        return StartCode::CheckpointExists;
    const auto fail_after_identify = [](StartCode reason) {
        const auto stopped = p1_bench::stop_checked();
        return p1_bench::clean_failed_start(stopped, p2_bench::snapshot()) ?
               reason : StartCode::ExitOrReleaseFailed;
    };
    const p1_bench::IdentifyResult identity = p1_bench::identify();
    if ((identity.code != p1_bench::IdentifyCode::Ok &&
         identity.code != p1_bench::IdentifyCode::AlreadyIdentified) ||
        identity.part == 0) {
        return fail_after_identify(StartCode::IdentityFailed);
    }
    if (expected_part && expected_part != identity.part) {
        return fail_after_identify(StartCode::PartMismatch);
    }
    if (resume && !p1_s3::resumeMatches(stored, identity.part, module,
                                        expected_session_id)) {
        return fail_after_identify(StartCode::PartMismatch);
    }
    if (resume && cem_fingerprint::token_namespace(module) &&
        (!identity.identity_repeat_confirmed ||
         std::strcmp(identity.identity_fingerprint, module) != 0))
        return fail_after_identify(StartCode::PartMismatch);
    const p1_shuffle::Selection selection = resume ?
        p1_shuffle::Selection{stored.point.shuffle, stored.knownPart,
                              stored.shuffleOverridden, true} :
        p1_shuffle::select(identity.part, override_shuffle);
    if (!selection.valid ||
        (resume && override_shuffle &&
         *override_shuffle != stored.point.shuffle)) {
        return fail_after_identify(StartCode::InvalidShuffle);
    }
    if (!resume && replace && !journal.clear()) {
        return fail_after_identify(StartCode::CheckpointWriteFailed);
    }
    worker_part = identity.part;
    worker_shuffle = selection.shuffle;
    const char *resolved_module = !resume &&
            identity.identity_repeat_confirmed &&
            identity.identity_fingerprint[0] ?
            identity.identity_fingerprint : module;
    std::snprintf(worker_module, sizeof(worker_module), "%s",
                  resolved_module);
    worker_record = resume ? stored : p1_s3::Record{};
    worker_record.sessionId = resume ? stored.sessionId :
                              (esp_random() | 1u);
    std::snprintf(worker_record.module, sizeof(worker_record.module), "%s",
                  resolved_module);
    worker_record.knownPart = selection.known_part;
    worker_record.shuffleOverridden = selection.overridden;
    worker_resume = resume;
    verified_pin_commit = found_pin_commit;
    verified_pin.fill(0);
    portENTER_CRITICAL(&status_mux);
    live_status = Status{};
    live_status.running = true;
    live_status.phase = 1;
    live_status.part = identity.part;
    live_status.session_id = worker_record.sessionId;
    live_status.shuffle = selection.shuffle;
    live_status.known_part = selection.known_part;
    live_status.shuffle_overridden = selection.overridden;
    live_status.storage_ready = true;
    live_status.checkpoint = resume;
    live_status.checkpoint_resumable = resume;
    live_status.checkpoint_part = resume ? stored.point.livePart : 0;
    live_status.checkpoint_session_id = resume ? stored.sessionId : 0;
    live_status.checkpoint_shuffle = resume ? stored.point.shuffle :
                                    p1_shuffle::Identity;
    if (resume)
        std::memcpy(live_status.checkpoint_module, stored.module,
                    sizeof(stored.module));
    live_status.saved_attempts = resume ? stored.point.probes : 0;
    live_status.checkpoint_generation = resume ? journal.generation() : 0;
    live_status.attempts = live_status.saved_attempts;
    live_status.total_elapsed_sec = resume ?
                                    stored.activeElapsedUs / 1000000u : 0;
    live_status.elapsed_known = resume;
    std::snprintf(live_status.module, sizeof(live_status.module), "%s",
                  worker_module);
    portEXIT_CRITICAL(&status_mux);
    stop_requested.store(false);
    worker_running.store(true);
    if (xTaskCreate(worker, "p1_search", 16384, nullptr, 7, nullptr) != pdPASS) {
        worker_running.store(false);
        const StartCode ended = fail_after_identify(StartCode::TaskCreateFailed);
        portENTER_CRITICAL(&status_mux);
        live_status.running = false;
        std::snprintf(live_status.error, sizeof(live_status.error),
                      "%s", start_code_name(ended));
        portEXIT_CRITICAL(&status_mux);
        return ended;
    }
    return StartCode::Started;
}

bool can_reset_checkpoint() {
    if (worker_running.load() || p1_depth_app::running() ||
        p1_depth_app::archive_import_pending() || !storage_ready.load() ||
        !p1_fram_owner::can_write_s3(p1_fram_owner::inspect(fram)))
        return false;
    return true;
}

bool reset_checkpoint(bool force_verified_overwrite) {
    (void)force_verified_overwrite;
    if (!can_reset_checkpoint() || !journal.clear()) return false;
    verified_pin.fill(0);
    portENTER_CRITICAL(&status_mux);
    live_status = Status{};
    live_status.storage_ready = true;
    portEXIT_CRITICAL(&status_mux);
    return true;
}

bool select_pacing(p1_pacing::Mode mode) {
    if (mode > p1_pacing::Mode::Safe) return false;
    requested_pacing.store(static_cast<uint8_t>(mode));
    portENTER_CRITICAL(&status_mux);
    std::snprintf(live_status.pacing_requested,
                  sizeof(live_status.pacing_requested), "%s",
                  p1_pacing::name(mode));
    portEXIT_CRITICAL(&status_mux);
    return true;
}

Status snapshot() {
    portENTER_CRITICAL(&status_mux);
    const Status result = live_status;
    portEXIT_CRITICAL(&status_mux);
    return result;
}

bool reveal(char out_pin[13], uint32_t *out_part, char out_module[18]) {
    if (!out_pin || !out_part || !out_module || worker_running.load())
        return false;
    const Status status = snapshot();
    if (!status.has_pin || !p1_wire::valid_pin(verified_pin)) return false;
    if (cem_fingerprint::token_namespace(status.module)) {
        const p2_bench::Status bench = p2_bench::snapshot();
        if (bench.identified &&
            (!bench.identity_repeat_confirmed ||
             bench.part != status.part ||
             std::strcmp(bench.identity_fingerprint, status.module) != 0))
            return false;
    }
    std::snprintf(out_pin, 13, "%02X%02X%02X%02X%02X%02X",
                  verified_pin[0], verified_pin[1], verified_pin[2],
                  verified_pin[3], verified_pin[4], verified_pin[5]);
    *out_part = status.part;
    std::snprintf(out_module, 18, "%s", status.module);
    return true;
}

const char *start_code_name(StartCode code) {
    switch (code) {
        case StartCode::Started: return "started";
        case StartCode::Busy: return "p1_busy";
        case StartCode::InvalidModule: return "invalid_module_label";
        case StartCode::PartMismatch: return "p1_live_part_mismatch";
        case StartCode::IdentityFailed: return "p1_identify_failed";
        case StartCode::TaskCreateFailed: return "p1_task_create_failed";
        case StartCode::MemoryUnavailable: return "p1_memory_unavailable";
        case StartCode::NoCheckpoint: return "p1_no_checkpoint";
        case StartCode::InvalidShuffle: return "invalid_p1_shuffle";
        case StartCode::StorageUnavailable: return "p1_fram_unavailable";
        case StartCode::CheckpointCorrupt: return "p1_checkpoint_corrupt";
        case StartCode::LegacyCheckpoint: return "p1_legacy_checkpoint_read_only";
        case StartCode::CheckpointExists: return "p1_checkpoint_reset_required";
        case StartCode::ForeignCheckpointProtected:
            return "p1_depth_checkpoint_archive_required";
        case StartCode::CheckpointWriteFailed: return "p1_checkpoint_write_failed";
        case StartCode::ConfirmationRequired: return "confirm_same_cem_required";
        case StartCode::SessionMismatch: return "p1_checkpoint_session_mismatch";
        case StartCode::GeneratedModuleResumeBlocked:
            return "physical_module_label_required_for_resume";
        case StartCode::CheckpointComplete: return "p1_checkpoint_exhausted";
        case StartCode::ExitOrReleaseFailed: return "p1_exit_or_release_failed";
        case StartCode::FoundPinSinkUnavailable:
            return "p1_found_pin_storage_unavailable";
    }
    return "p1_unknown_error";
}

} // namespace p1_alt_app
