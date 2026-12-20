// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "host.hpp"
#include <windows.h>
#include <array>
#include <string>

namespace v200p2 {

struct AdapterInfo {
    std::string firmware;
    std::string dll;
    std::string api;
    uint32_t millivolts = 0;
    bool voltage_valid = false;
};

struct TrafficStats {
    uint32_t tx_ok = 0, tx_extended = 0, tx_error = 0;
    uint32_t rx_total = 0, tx_echo = 0, rx_id3 = 0, rx_id3_extended = 0;
    uint32_t rx_part_reply = 0, rx_other = 0, rx_error = 0;
    std::array<uint32_t, 16> ids{};
    std::array<uint32_t, 16> id_counts{};
    uint32_t distinct_ids = 0, extra_ids = 0;
};

bool read_adapter_info(AdapterInfo &info, std::string &error);

enum class FilterMode { All, Id3, ExtendedId3 };

class V200Can final : public CanTransport {
public:
    explicit V200Can(FilterMode mode = FilterMode::All) : filter_mode_(mode) {}
    bool open() override;
    void close() override;
    bool send(const Frame &frame) override;
    bool receive(Frame &frame, uint32_t timeout_ms) override;
    void drain() override;
    std::string error() const override { return error_; }
    TrafficStats stats() const { return stats_; }
    void reset_stats() { stats_ = TrafficStats{}; }
    ~V200Can() override { close(); }
private:
    HMODULE library_ = nullptr;
    uint32_t device_ = 0, channel_ = 0, filter_ = 0;
    bool opened_ = false, connected_ = false, filtered_ = false;
    std::string error_;
    TrafficStats stats_{};
    FilterMode filter_mode_ = FilterMode::All;
    void observe_message(uint32_t status, const uint8_t *data, uint32_t size);
    void *open_fn_ = nullptr, *close_fn_ = nullptr, *connect_fn_ = nullptr;
    void *disconnect_fn_ = nullptr, *filter_fn_ = nullptr, *stop_filter_fn_ = nullptr;
    void *read_fn_ = nullptr, *write_fn_ = nullptr, *last_error_fn_ = nullptr;
    std::string detail(const char *operation, uint32_t status) const;
};

class TeensyTap final : public TimingTap {
public:
    explicit TeensyTap(std::string port) : port_(std::move(port)) {}
    bool open() override;
    void close() override;
    bool arm(uint32_t sequence) override;
    bool result(uint32_t sequence, TapResult &value) override;
    std::string error() const override { return error_; }
    ~TeensyTap() override { close(); }
private:
    bool write_line(const std::string &line);
    bool read_line(std::string &line, uint32_t deadline_ms);
    std::string port_;
    HANDLE serial_ = INVALID_HANDLE_VALUE;
    std::string error_;
};

} // namespace v200p2
