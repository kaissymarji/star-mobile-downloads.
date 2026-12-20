// SPDX-License-Identifier: GPL-3.0-only
#include "P1RankValidation.h"

#include "P1Bench.h"
#include "p1_alt_profile.hpp"

#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace p1_rank_validation {
namespace {

constexpr unsigned kCandidates = 100;
constexpr unsigned kAdjacent = 100;
constexpr unsigned kProfileTrials = 1000;
constexpr unsigned kMaxSamples = kAdjacent * 10;
constexpr int64_t kDeadlineUs = 40LL * 60 * 1000 * 1000;

struct CandidateScores {
    uint32_t original_us = 0;
    uint32_t ack_trimmed_milliticks = 0;
    uint16_t ack_median_ticks = 0;
    uint32_t reply_max_mean_ns = 0;
};

struct PassScores {
    std::array<CandidateScores, kCandidates> candidates{};
    std::array<uint8_t, kCandidates> original_order{};
    std::array<uint8_t, kCandidates> ack_order{};
};

portMUX_TYPE status_mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> active{false};
std::atomic<bool> cancel_requested{false};
Summary live{};
Config worker_config{};
PassScores completed[2]{};
// A single candidate's first-round samples are enough to reproduce the
// original clipped microsecond histogram score. Keep large buffers off stacks.
// Two 16-bit RMT pulses can span at most 1,638 us at 80 MHz.
std::array<uint16_t, 2048> edge_histogram{};
std::array<uint16_t, kMaxSamples> ack_samples{};

uint32_t random_next(uint32_t &state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

template<std::size_t N>
void randomize(std::array<uint8_t, N> &values, uint32_t &state) {
    for (unsigned i = 0; i < N; ++i)
        values[i] = static_cast<uint8_t>(i);
    for (unsigned i = N; i > 1; --i)
        std::swap(values[i - 1], values[random_next(state) % i]);
}

bool valid_bcd(uint8_t value) {
    return (value >> 4) <= 9 && (value & 15u) <= 9;
}

void set_error(const char *message) {
    portENTER_CRITICAL(&status_mux);
    live.state = State::Error;
    std::snprintf(live.error, sizeof(live.error), "%s", message);
    portEXIT_CRITICAL(&status_mux);
}

bool sample(const p1_alt::Pin &logical, const p1_shuffle::Shuffle &shuffle,
            uint16_t *edge_us, uint16_t *ack_ticks, uint32_t *reply_max_ns) {
    if (cancel_requested.load()) return false;
    const p1_alt::Pin wire = p1_alt::toWire(logical, shuffle);
    // Deliberately use the known stable diagnostic tier. This experiment
    // measures ranking, not maximum throughput.
    esp_rom_delay_us(5000);
    const p1_bench::Probe probe =
            p1_bench::authorization_trial(wire, true, 50, false);
    portENTER_CRITICAL(&status_mux);
    ++live.attempted;
    live.unexpected_frames += probe.unexpected_frames;
    live.nonstandard_replies += probe.nonstandard_reply_count;
    if (probe.authorized) live.positive_observed = true;
    portEXIT_CRITICAL(&status_mux);
    if (probe.authorized) { set_error("positive_reply_observed"); return false; }
    if (probe.unexpected_frames || probe.nonstandard_reply_count) {
        portENTER_CRITICAL(&status_mux);
        ++live.can_faults;
        portEXIT_CRITICAL(&status_mux);
        set_error("unexpected_can_frame");
        return false;
    }
    const bool timing_ok = probe.timing_valid &&
            probe.frame_association_valid &&
            probe.rmt_resolution_hz == 80000000 &&
            probe.request_ack_low_ticks >= 80 &&
            probe.ack_end_to_sof_ticks > 1280 &&
            probe.reply_low_to_low_ns > 0;
    if (probe.error != p1_bench::ProbeError::None ||
        !probe.reply_valid || !timing_ok) {
        const bool capture_failure =
                probe.error == p1_bench::ProbeError::CaptureFault ||
                (probe.error == p1_bench::ProbeError::None && !timing_ok);
        portENTER_CRITICAL(&status_mux);
        if (capture_failure) ++live.capture_faults;
        else ++live.can_faults;
        portEXIT_CRITICAL(&status_mux);
        set_error(capture_failure ? "rmt_capture_or_edge_fault" :
                  "can_reply_or_link_fault");
        return false;
    }
    // The Teensy measures the longest time between successive RXD dominant
    // edges. The dominant request ACK before this gap and reply SOF after it
    // form that interval. Integer microsecond binning matches its histogram.
    const uint32_t edge_ticks =
            static_cast<uint32_t>(probe.request_ack_low_ticks) +
            probe.ack_end_to_sof_ticks;
    *edge_us = static_cast<uint16_t>(edge_ticks / 80u);
    *ack_ticks = probe.ack_end_to_sof_ticks;
    *reply_max_ns = probe.reply_low_to_low_ns;
    portENTER_CRITICAL(&status_mux);
    ++live.valid;
    portEXIT_CRITICAL(&status_mux);
    return true;
}

void publish_pass(unsigned pass_index, const PassScores &data) {
    portENTER_CRITICAL(&status_mux);
    completed[pass_index] = data;
    for (unsigned i = 0; i < 10; ++i) {
        live.original_top[pass_index][i] = data.original_order[i];
        live.ack_top[pass_index][i] = data.ack_order[i];
    }
    if (live.known_byte >= 0) {
        for (unsigned i = 0; i < kCandidates; ++i) {
            if (data.original_order[i] == live.known_byte)
                live.known_original_rank[pass_index] =
                        static_cast<uint8_t>(i + 1);
            if (data.ack_order[i] == live.known_byte)
                live.known_ack_rank[pass_index] =
                        static_cast<uint8_t>(i + 1);
        }
    }
    live.completed_passes = static_cast<uint8_t>(pass_index + 1);
    portEXIT_CRITICAL(&status_mux);
}

void run() {
    const Config config = worker_config;
    const int64_t began_us = esp_timer_get_time();
    const p1_bench::IdentifyResult identity = p1_bench::identify();
    if ((identity.code != p1_bench::IdentifyCode::Ok &&
         identity.code != p1_bench::IdentifyCode::AlreadyIdentified) ||
        !identity.part) {
        set_error("p1_live_identify_failed");
        return;
    }
    if (config.expected_part && identity.part != config.expected_part) {
        set_error("p1_live_part_changed");
        return;
    }
    const p1_shuffle::Selection selection = p1_shuffle::select(
            identity.part, config.manual_shuffle ? &config.shuffle : nullptr);
    if (!selection.valid) { set_error("invalid_p1_shuffle"); return; }
    portENTER_CRITICAL(&status_mux);
    live.part = identity.part;
    live.shuffle = selection.shuffle;
    live.state = State::Running;
    portEXIT_CRITICAL(&status_mux);

    uint32_t rng = esp_random() | 1u;
    uint64_t profile_sum_us = 0;
    for (unsigned i = 0; i < kProfileTrials; ++i) {
        if (cancel_requested.load()) return;
        p1_alt::Pin pin{};
        for (uint8_t &byte : pin)
            byte = p1_alt::bcd(random_next(rng) % 100u);
        uint16_t edge_us = 0, ack_ticks = 0;
        uint32_t reply_max_ns = 0;
        if (!sample(pin, selection.shuffle, &edge_us, &ack_ticks,
                    &reply_max_ns)) return;
        profile_sum_us += edge_us;
        if ((i & 63u) == 63u) vTaskDelay(1);
    }
    const uint32_t profile_avg_us =
            static_cast<uint32_t>(profile_sum_us / kProfileTrials);
    const uint32_t lower = profile_avg_us / 2u;
    const uint32_t upper = std::max(lower + 1u,
                                    profile_avg_us + lower);
    portENTER_CRITICAL(&status_mux);
    live.profile_average_us = profile_avg_us;
    portEXIT_CRITICAL(&status_mux);

    for (unsigned pass_index = 0; pass_index < config.passes; ++pass_index) {
        PassScores data{};
        std::array<uint8_t, kCandidates> candidate_order{};
        std::array<uint8_t, kAdjacent> adjacent_order{};
        randomize(candidate_order, rng);
        randomize(adjacent_order, rng);
        portENTER_CRITICAL(&status_mux);
        live.pass = static_cast<uint8_t>(pass_index + 1);
        portEXIT_CRITICAL(&status_mux);
        for (unsigned candidate_index = 0;
             candidate_index < kCandidates; ++candidate_index) {
            if (cancel_requested.load()) return;
            if (esp_timer_get_time() - began_us > kDeadlineUs) {
                set_error("reference_rank_deadline"); return;
            }
            if (candidate_index && candidate_index % 10u == 0u) {
                const p1_bench::IdentifyResult check =
                        p1_bench::revalidate_identity();
                if (check.code != p1_bench::IdentifyCode::Ok ||
                    check.part != identity.part) {
                    set_error("p1_live_part_changed"); return;
                }
            }
            const uint8_t candidate = candidate_order[candidate_index];
            portENTER_CRITICAL(&status_mux);
            live.candidate = candidate;
            portEXIT_CRITICAL(&status_mux);
            edge_histogram.fill(0);
            const unsigned samples = kAdjacent * config.repeats;
            uint64_t reply_max_sum_ns = 0;
            unsigned sample_index = 0;
            for (unsigned adjacent_index = 0;
                 adjacent_index < kAdjacent; ++adjacent_index) {
                const uint8_t adjacent = adjacent_order[adjacent_index];
                portENTER_CRITICAL(&status_mux);
                live.adjacent = adjacent;
                portEXIT_CRITICAL(&status_mux);
                for (unsigned repeat = 0; repeat < config.repeats; ++repeat) {
                    if (cancel_requested.load()) return;
                    p1_alt::Pin logical{};
                    for (unsigned i = 0; i < config.position; ++i)
                        logical[i] = config.prefix[i];
                    logical[config.position] = p1_alt::bcd(candidate);
                    logical[config.position + 1] = p1_alt::bcd(adjacent);
                    logical[config.position + 2] = p1_alt::bcd(repeat);
                    uint16_t edge_us = 0, ack_ticks = 0;
                    uint32_t reply_max_ns = 0;
                    if (!sample(logical, selection.shuffle, &edge_us,
                                &ack_ticks, &reply_max_ns)) return;
                    ++edge_histogram[std::min<unsigned>(
                            edge_us, edge_histogram.size() - 1u)];
                    ack_samples[sample_index++] = ack_ticks;
                    reply_max_sum_ns += reply_max_ns;
                    if ((sample_index & 63u) == 63u) vTaskDelay(1);
                }
            }
            uint64_t score = 0;
            for (unsigned us = 0; us < edge_histogram.size(); ++us) {
                const uint32_t clipped =
                        std::max(lower, std::min<uint32_t>(us, upper - 1u));
                score += static_cast<uint64_t>(clipped) *
                         edge_histogram[us];
            }
            std::sort(ack_samples.begin(), ack_samples.begin() + samples);
            const unsigned trim = samples / 10u;
            uint64_t ack_sum = 0;
            for (unsigned i = trim; i < samples - trim; ++i)
                ack_sum += ack_samples[i];
            CandidateScores &row = data.candidates[candidate];
            row.original_us = static_cast<uint32_t>(score);
            row.ack_trimmed_milliticks = static_cast<uint32_t>(
                    (ack_sum * 1000u + (samples - 2u * trim) / 2u) /
                    (samples - 2u * trim));
            row.ack_median_ticks = ack_samples[samples / 2u];
            row.reply_max_mean_ns = static_cast<uint32_t>(
                    reply_max_sum_ns / samples);
        }
        for (unsigned i = 0; i < kCandidates; ++i) {
            data.original_order[i] = static_cast<uint8_t>(i);
            data.ack_order[i] = static_cast<uint8_t>(i);
        }
        std::stable_sort(data.original_order.begin(),
                         data.original_order.end(), [&](uint8_t a, uint8_t b) {
            return data.candidates[a].original_us >
                   data.candidates[b].original_us;
        });
        std::stable_sort(data.ack_order.begin(), data.ack_order.end(),
                         [&](uint8_t a, uint8_t b) {
            return data.candidates[a].ack_trimmed_milliticks >
                   data.candidates[b].ack_trimmed_milliticks;
        });
        publish_pass(pass_index, data);
    }
}

void worker(void *) {
    run();
    // Neither this diagnostic nor its cleanup touches FRAM/NVS. A completed
    // rank is publishable only after FF C8 was queued and TWAI/RMT released.
    const auto stopped = p1_bench::stop_checked();
    const auto bus = p2_bench::snapshot();
    portENTER_CRITICAL(&status_mux);
    const bool completed = live.state != State::Error &&
        !cancel_requested.load();
    const bool released = completed ? p1_bench::clean_exit(stopped, bus) :
                                      p1_bench::clean_failed_start(stopped, bus);
    if (!released) {
        live.state = State::Error;
        std::snprintf(live.error, sizeof(live.error), "%s",
                      "p1_rank_transport_release_failed");
    }
    if (live.state != State::Error)
        live.state = cancel_requested.load() ? State::Cancelled : State::Done;
    portEXIT_CRITICAL(&status_mux);
    active.store(false);
    vTaskDelete(nullptr);
}

} // namespace

bool start(const Config &config) {
    if (active.load() || pair_running() || pair_rank_running() ||
        config.position > 2 ||
        config.repeats < 1 || config.repeats > 10 ||
        config.passes < 1 || config.passes > 2 ||
        config.known_byte < -1 || config.known_byte > 99 ||
        (config.manual_shuffle && !p1_shuffle::valid(config.shuffle)))
        return false;
    for (unsigned i = 0; i < config.position; ++i)
        if (!valid_bcd(config.prefix[i])) return false;
    worker_config = config;
    cancel_requested.store(false);
    portENTER_CRITICAL(&status_mux);
    live = {};
    completed[0] = {};
    completed[1] = {};
    live.state = State::Identify;
    live.position = config.position;
    live.repeats = config.repeats;
    live.passes = config.passes;
    live.known_byte = config.known_byte;
    portEXIT_CRITICAL(&status_mux);
    active.store(true);
    if (xTaskCreate(worker, "p1_ref_rank", 8192, nullptr, 6, nullptr) !=
        pdPASS) {
        active.store(false);
        set_error("p1_reference_worker_unavailable");
        return false;
    }
    return true;
}

void request_cancel() {
    cancel_requested.store(true);
    pair_request_cancel();
    pair_rank_request_cancel();
}
bool running() {
    return active.load() || pair_running() || pair_rank_running();
}

Summary snapshot() {
    portENTER_CRITICAL(&status_mux);
    const Summary copy = live;
    portEXIT_CRITICAL(&status_mux);
    return copy;
}

bool page(uint8_t pass, uint8_t offset, Page &out) {
    if (pass >= 2 || offset >= kCandidates || offset % 20u != 0u)
        return false;
    portENTER_CRITICAL(&status_mux);
    if (pass >= live.completed_passes) {
        portEXIT_CRITICAL(&status_mux);
        return false;
    }
    out = {};
    out.pass = pass;
    out.offset = offset;
    out.count = static_cast<uint8_t>(std::min<unsigned>(20u,
                                                kCandidates - offset));
    for (unsigned i = 0; i < out.count; ++i) {
        const uint8_t ordinal = completed[pass].original_order[offset + i];
        const CandidateScores &score = completed[pass].candidates[ordinal];
        out.rows[i] = {ordinal, score.original_us,
                       score.ack_trimmed_milliticks,
                       score.ack_median_ticks,
                       score.reply_max_mean_ns};
    }
    portEXIT_CRITICAL(&status_mux);
    return true;
}

const char *state_name(State state) {
    switch (state) {
        case State::Idle: return "idle";
        case State::Identify: return "identify";
        case State::Running: return "running";
        case State::Done: return "done";
        case State::Cancelled: return "cancelled";
        case State::Error: return "error";
    }
    return "error";
}

} // namespace p1_rank_validation
