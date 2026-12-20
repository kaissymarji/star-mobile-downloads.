// SPDX-License-Identifier: GPL-3.0-only
#include "host.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <thread>

namespace v200p2 {
namespace {
constexpr uint32_t kTxId = 0x000ffffe;
constexpr uint32_t kRxId = 0x00000003;

bool parse_part(const Frame &frame, uint32_t &part) {
    if (frame.id != kRxId || !frame.extended || frame.length != 8 ||
        frame.data[0] != 0x50 || frame.data[1] != 0x8e) return false;
    uint64_t value = 0;
    for (unsigned i = 2; i < 8; ++i) {
        const uint8_t b = frame.data[i];
        if (!p2::isBcd(b)) return false;
        value = value * 100 + (b >> 4) * 10 + (b & 15);
    }
    if (value > UINT32_MAX) return false;
    part = static_cast<uint32_t>(value);
    return true;
}

bool paired_unlock(const Frame &frame) {
    return frame.id == kRxId && frame.extended && frame.length == 8 &&
        frame.data[0] == 0x50 && frame.data[1] == 0xb9;
}

std::string unexpected_unlock_status(const Frame &frame) {
    std::ostringstream out;
    out << "unexpected paired PIN status 0x" << std::uppercase << std::hex
        << std::setfill('0') << std::setw(2)
        << static_cast<unsigned>(frame.data[2]) << " from CAN 0x"
        << std::setw(8) << frame.id << " data=";
    for (unsigned i = 0; i < 8; ++i) {
        if (i) out << ' ';
        out << std::setw(2) << static_cast<unsigned>(frame.data[i]);
    }
    return out.str();
}
} // namespace

P2Session::P2Session(CanTransport &can, TimingTap &tap, std::atomic<bool> &stop,
                     unsigned enter_frames, unsigned enter_delay_ms,
                     unsigned trial_spacing_ms)
    : can_(can), tap_(tap), stop_(stop), enter_frames_(enter_frames),
      enter_delay_ms_(enter_delay_ms), trial_spacing_ms_(trial_spacing_ms) {}

bool P2Session::send_broadcast(uint8_t service) {
    Frame frame{};
    frame.id = kTxId;
    frame.extended = true;
    frame.length = 8;
    frame.data[0] = 0xff;
    frame.data[1] = service;
    return can_.send(frame);
}

bool P2Session::probe_part(uint32_t &part) {
    Frame request{};
    request.id = kTxId;
    request.extended = true;
    request.length = 8;
    request.data[0] = 0x50;
    request.data[1] = 0x88;
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (stop_) { error_ = "stopped during identity probe"; return false; }
        can_.drain();
        if (!can_.send(request)) { error_ = "part query TX: " + can_.error(); return false; }
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(300);
        while (std::chrono::steady_clock::now() < deadline) {
            Frame reply{};
            if (!can_.receive(reply, 10)) continue;
            if (parse_part(reply, part)) return true;
        }
    }
    error_ = "no valid 50 8E part reply";
    return false;
}

IdentifyResult P2Session::identify(uint32_t &part) {
    part = 0;
    identified_ = false;
    identified_part_ = 0;
    pending_acceptance_ = false;
    error_.clear();
    can_.drain();
    enter_min_us_ = enter_max_us_ = enter_intervals_ = 0;
    enter_sum_us_ = 0;
    const auto burst_start = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point previous{};
    for (unsigned i = 0; i < enter_frames_; ++i) {
        if (enter_delay_ms_) {
            const auto target = burst_start +
                std::chrono::milliseconds(uint64_t(i) * enter_delay_ms_);
            while (std::chrono::steady_clock::now() < target)
                std::this_thread::yield();
        }
        const auto now = std::chrono::steady_clock::now();
        if (previous != std::chrono::steady_clock::time_point{}) {
            const auto us = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(now - previous).count());
            enter_min_us_ = enter_intervals_ ? std::min(enter_min_us_, us) : us;
            enter_max_us_ = std::max(enter_max_us_, us);
            enter_sum_us_ += us;
            ++enter_intervals_;
        }
        previous = now;
        if (stop_) { error_ = "stopped before part query"; leave(); return IdentifyResult::Stopped; }
        if (!send_broadcast(0x86)) {
            error_ = "programming-mode TX: " + can_.error();
            leave();
            return IdentifyResult::TransmitError;
        }
        programming_ = true;
    }
    if (enter_delay_ms_) {
        const auto target = burst_start +
            std::chrono::milliseconds(uint64_t(enter_frames_) * enter_delay_ms_);
        while (std::chrono::steady_clock::now() < target)
            std::this_thread::yield();
    }
    if (!probe_part(part)) {
        const IdentifyResult code = stop_ ? IdentifyResult::Stopped : IdentifyResult::NoReply;
        leave();
        return code;
    }
    if (part == 0) {
        error_ = "invalid zero CEM part";
        leave();
        return IdentifyResult::WrongPart;
    }
    identified_ = true;
    identified_part_ = part;
    return IdentifyResult::Ok;
}

bool P2Session::known_pin_trial(const p2::Pin &pin) {
    if (!identified_) { error_ = "CEM identity is not current"; return false; }
    Frame request{};
    request.id = kTxId;
    request.extended = true;
    request.length = 8;
    request.data[0] = 0x50;
    request.data[1] = 0xbe;
    std::copy(pin.begin(), pin.end(), request.data + 2);
    can_.drain();
    if (!can_.send(request)) { error_ = "known PIN TX: " + can_.error(); return false; }
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
    while (std::chrono::steady_clock::now() < until) {
        Frame reply{};
        if (!can_.receive(reply, 10)) continue;
        if (!paired_unlock(reply)) continue;
        if (reply.data[2] == 0x00) return true;
        if (reply.data[2] == 0x02) { error_ = "CEM rejected known PIN"; return false; }
        error_ = unexpected_unlock_status(reply);
        return false;
    }
    error_ = "paired known PIN reply timeout";
    return false;
}

bool P2Session::verify_known_pin(const p2::Pin &pin) {
    const uint32_t expected = identified_part_;
    if (!expected || !known_pin_trial(pin)) return false;
    leave();
    uint32_t fresh_part = 0;
    if (identify(fresh_part) != IdentifyResult::Ok || fresh_part != expected) {
        error_ = "same CEM part did not re-identify in fresh session";
        return false;
    }
    return known_pin_trial(pin);
}

bool P2Session::wake_bus() {
    for (unsigned i = 0; i < 50; ++i) {
        if (!send_broadcast(0xc8)) {
            error_ = "bus wake TX: " + can_.error();
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return true;
}

void P2Session::leave() {
    identified_ = false;
    identified_part_ = 0;
    if (!programming_) return;
    // Match the tested ESP exit sequence. Bounded when only the test fixture
    // entered a shortened programming-mode burst.
    const unsigned count = enter_frames_ == 1000 ? 50 : 2;
    for (unsigned i = 0; i < count; ++i) {
        if (!send_broadcast(0xc8)) break;
        if (enter_frames_ == 1000) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    programming_ = false;
}

void P2Session::pace() {
    if (!trial_spacing_ms_) return;
    if (last_trial_ != std::chrono::steady_clock::time_point{}) {
        const auto next = last_trial_ + std::chrono::milliseconds(trial_spacing_ms_);
        std::this_thread::sleep_until(next);
    }
    last_trial_ = std::chrono::steady_clock::now();
}

p2::Exchange P2Session::exchange(const p2::CanFrame &request,
                                  uint32_t timing_window_us,
                                  uint32_t reply_timeout_ms) {
    p2::Exchange result{};
    if (!identified_ || timing_window_us != 2000 || request.id != kTxId ||
        !request.extended || request.data[0] != 0x50 || request.data[1] != 0xbe) {
        error_ = "invalid or unarmed P2 unlock request";
        return result;
    }
    // An accepted 50 B9 00 in the brute phase is only a candidate. Re-enter
    // programming mode and prove the exact part again before a second key
    // trial can mark it verified. If re-entry fails, the engine leaves its
    // durable Verify checkpoint pending for a later fresh-session retry.
    if (pending_acceptance_) {
        pending_acceptance_ = false;
        const uint32_t expected = identified_part_;
        leave();
        uint32_t part = 0;
        if (identify(part) != IdentifyResult::Ok || part != expected) {
            error_ = "fresh-session verification identity failed: " + error_;
            return result;
        }
    }
    pace();
    can_.drain();
    const uint32_t seq = ++sequence_;
    if (!tap_.arm(seq)) {
        error_ = "Teensy ARM failed: " + tap_.error();
        result.status = p2::ExchangeStatus::TimingUnavailable;
        return result; // Nothing transmitted on a failed arm.
    }
    Frame sent{};
    sent.id = request.id;
    sent.extended = request.extended;
    sent.length = 8;
    std::copy(request.data.begin(), request.data.end(), sent.data);
    if (!can_.send(sent)) {
        TapResult unused{};
        tap_.result(seq, unused);
        error_ = "P2 CAN TX failed: " + can_.error();
        return result;
    }
    Frame reply{};
    bool received = false;
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(reply_timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        Frame frame{};
        if (!can_.receive(frame, 10)) continue;
        if (paired_unlock(frame)) { reply = frame; received = true; break; }
    }
    TapResult measured{};
    const bool tap_ok = tap_.result(seq, measured);
    if (!received) {
        identified_ = false;
        error_ = "paired 50 B9 reply timeout";
        return result;
    }
    if (reply.data[2] != 0x00 && reply.data[2] != 0x02) {
        error_ = unexpected_unlock_status(reply);
        return result;
    }
    if (!tap_ok || !measured.valid || !measured.request_seen ||
        !measured.reply_seen || measured.reply_status != reply.data[2] ||
        measured.gap_ns < 1000) {
        error_ = "Teensy capture invalid: " +
            (tap_ok ? measured.fault + " (RXD edges " +
                std::to_string(measured.edges) + ", request " +
                (measured.request_seen ? "seen" : "missing") + ", reply " +
                (measured.reply_seen ? "seen" : "missing") + ")" : tap_.error());
        result.status = p2::ExchangeStatus::TimingUnavailable;
        return result;
    }
    result.status = p2::ExchangeStatus::Ok;
    result.maxGapUs = measured.gap_ns / 1000;
    result.reply.id = reply.id;
    result.reply.extended = reply.extended;
    std::copy(reply.data, reply.data + 8, result.reply.data.begin());
    if (reply.data[2] == 0x00) pending_acceptance_ = true;
    return result;
}

bool P2Session::preflight(unsigned samples) {
    if (!identified_ || !samples || samples > 16) {
        error_ = "preflight requires an identified CEM and 1-16 samples";
        return false;
    }
    // A repeatable timing check before allowing the full search. Any accepted
    // trial is treated as a terminal event rather than silently discarded.
    for (unsigned i = 0; i < samples; ++i) {
        if (stop_) { error_ = "preflight stopped"; return false; }
        p2::Pin pin{};
        for (unsigned j = 0; j < pin.size(); ++j)
            pin[j] = p2::toBcd(static_cast<uint8_t>((i * 17 + j * 13) % 100));
        const p2::Exchange x = exchange(p2::makeUnlockRequest(pin), 2000, 1000);
        if (p2::classifyExchange(x) != p2::AttemptKind::Rejected) {
            if (x.status == p2::ExchangeStatus::Ok && p2::isUnlockSuccess(x.reply))
                error_ = "preflight candidate was accepted; stop for review";
            return false;
        }
    }
    return true;
}

std::string pin_hex(const p2::Pin &pin) {
    std::ostringstream out;
    out << std::uppercase << std::hex << std::setfill('0');
    for (uint8_t b : pin) out << std::setw(2) << static_cast<unsigned>(b);
    return out.str();
}

bool parse_pin_hex(const std::string &text, p2::Pin &pin) {
    if (text.size() != 12) return false;
    for (unsigned i = 0; i < 6; ++i) {
        const char hi = text[2 * i], lo = text[2 * i + 1];
        if (!std::isxdigit(static_cast<unsigned char>(hi)) ||
            !std::isxdigit(static_cast<unsigned char>(lo))) return false;
        pin[i] = static_cast<uint8_t>(std::stoi(text.substr(2 * i, 2), nullptr, 16));
        if (!p2::isBcd(pin[i])) return false;
    }
    return true;
}

bool valid_module_label(const std::string &label) {
    if (label.size() != 17) return false;
    for (char c : label)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) return false;
    return true;
}

uint64_t attempts_in_this_run(uint64_t current, uint64_t baseline) {
    return current >= baseline ? current - baseline : 0;
}

} // namespace v200p2
