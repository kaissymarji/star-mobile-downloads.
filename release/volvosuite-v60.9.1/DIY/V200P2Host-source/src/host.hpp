// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p2_search.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

namespace v200p2 {

struct Frame {
    uint32_t id = 0;
    bool extended = false;
    uint8_t length = 0;
    uint8_t data[8]{};
};

class CanTransport {
public:
    virtual ~CanTransport() = default;
    virtual bool open() = 0;
    virtual void close() = 0;
    virtual bool send(const Frame &frame) = 0;
    virtual bool receive(Frame &frame, uint32_t timeout_ms) = 0;
    virtual void drain() = 0;
    virtual std::string error() const = 0;
};

struct TapResult {
    bool valid = false;
    uint32_t gap_ns = 0;
    uint32_t edges = 0;
    std::string fault;
    bool request_seen = false;
    bool reply_seen = false;
    uint8_t reply_status = 0xff;
};

class TimingTap {
public:
    virtual ~TimingTap() = default;
    virtual bool open() = 0;
    virtual void close() = 0;
    virtual bool arm(uint32_t sequence) = 0;
    virtual bool result(uint32_t sequence, TapResult &value) = 0;
    virtual std::string error() const = 0;
};

enum class IdentifyResult { Ok, Stopped, TransmitError, NoReply, WrongPart };

class P2Session final : public p2::TimingCanPort {
public:
    P2Session(CanTransport &can, TimingTap &tap,
              std::atomic<bool> &stop, unsigned enter_frames = 1000,
              unsigned enter_delay_ms = 5, unsigned trial_spacing_ms = 10);
    IdentifyResult identify(uint32_t &part);
    bool verify_known_pin(const p2::Pin &pin);
    bool wake_bus();
    bool preflight(unsigned samples = 16);
    void leave();
    p2::Exchange exchange(const p2::CanFrame &request, uint32_t timing_window_us,
                          uint32_t reply_timeout_ms) override;
    std::string error() const { return error_; }
    bool identified() const { return identified_; }
    uint32_t enter_min_us() const { return enter_min_us_; }
    uint32_t enter_max_us() const { return enter_max_us_; }
    uint32_t enter_mean_us() const { return enter_intervals_ ?
        static_cast<uint32_t>(enter_sum_us_ / enter_intervals_) : 0; }
private:
    bool send_broadcast(uint8_t service);
    bool probe_part(uint32_t &part);
    bool known_pin_trial(const p2::Pin &pin);
    void pace();
    CanTransport &can_;
    TimingTap &tap_;
    std::atomic<bool> &stop_;
    unsigned enter_frames_;
    unsigned enter_delay_ms_;
    unsigned trial_spacing_ms_;
    bool identified_ = false;
    uint32_t identified_part_ = 0;
    bool programming_ = false;
    bool pending_acceptance_ = false;
    uint32_t sequence_ = 0;
    std::chrono::steady_clock::time_point last_trial_{};
    std::string error_;
    uint32_t enter_min_us_ = 0, enter_max_us_ = 0, enter_intervals_ = 0;
    uint64_t enter_sum_us_ = 0;
};

// Explicit little-endian, two-slot CRC journal. A valid older slot survives
// a torn write to the next slot. It does not import the ESP FRAM binary layout.
class DiskJournal final : public p2::CheckpointStore {
public:
    explicit DiskJournal(std::string base_path);
    p2::LoadStatus load(p2::Checkpoint &state) override;
    bool save(const p2::Checkpoint &state) override;
    std::string error() const { return error_; }
    const std::string &base_path() const { return base_path_; }
private:
    std::string base_path_;
    std::string error_;
    uint64_t generation_ = 0;
    bool loaded_ = false;
};

std::string pin_hex(const p2::Pin &pin);
bool parse_pin_hex(const std::string &text, p2::Pin &pin);
bool valid_module_label(const std::string &label);
uint64_t attempts_in_this_run(uint64_t current, uint64_t baseline);

} // namespace v200p2
