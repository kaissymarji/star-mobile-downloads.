// SPDX-License-Identifier: GPL-3.0-only
#pragma once

// Pure profile and session identity policy. It performs no CAN, NVS or FRAM
// access. A transport worker must call release_bus() and verify CAN is down
// before publishing a terminal result.

#include <array>
#include <cstdint>
#include <cstring>

namespace cem_session {

enum class Platform : uint8_t { P1 = 1, P2 = 2, P3 = 3 };
enum class Connection : uint8_t { Bench = 1, Obd2 = 2 };

struct Profile {
    char id[17]{};                 // Stable operator-visible profile token.
    Platform platform = Platform::P1;
    Connection connection = Connection::Bench;
    uint16_t version = 1;
    uint32_t bitrate = 500000;
    uint32_t request_id = 0xFFFFEu;
    uint32_t reply_id = 0x3u;
    uint32_t timing_resolution_hz = 80000000;
    uint32_t rank_spacing_us = 5000;
    uint32_t sweep_spacing_us = 1000;
    uint32_t max_rank_requests = 400000;
    uint32_t max_sweep_requests = 1000002;
    uint8_t startup_attempts = 3;
    uint8_t rank_policy = 1;
    std::array<uint8_t, 6> shuffle{{0, 1, 2, 3, 4, 5}};
};

template <unsigned N>
inline bool valid_token(const char (&token)[N]) {
    bool ended = false;
    unsigned length = 0;
    for (unsigned i = 0; i < N; ++i) {
        const char c = token[i];
        if (!c) { ended = true; continue; }
        if (ended || !((c >= 'A' && c <= 'Z') ||
                       (c >= 'a' && c <= 'z') ||
                       (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
        ++length;
    }
    return ended && length > 0 && length < N;
}

inline bool valid_shuffle(const std::array<uint8_t, 6> &shuffle) {
    uint8_t seen = 0;
    for (uint8_t index : shuffle) {
        if (index > 5 || (seen & (1u << index))) return false;
        seen = static_cast<uint8_t>(seen | (1u << index));
    }
    return seen == 0x3fu;
}

inline bool valid_profile(const Profile &profile) {
    if (!valid_token(profile.id) ||
        (profile.platform != Platform::P1 &&
         profile.platform != Platform::P2 &&
         profile.platform != Platform::P3) ||
        (profile.connection != Connection::Bench &&
         profile.connection != Connection::Obd2) ||
        !profile.version || profile.bitrate < 10000 ||
        profile.bitrate > 1000000 ||
        profile.request_id > 0x1FFFFFFFu ||
        profile.reply_id > 0x1FFFFFFFu ||
        !profile.timing_resolution_hz ||
        profile.timing_resolution_hz > 100000000 ||
        profile.rank_spacing_us > 100000 ||
        profile.sweep_spacing_us > 100000 ||
        !profile.max_rank_requests || !profile.max_sweep_requests ||
        !profile.startup_attempts || !profile.rank_policy ||
        !valid_shuffle(profile.shuffle)) return false;
    return true;
}

inline uint32_t profile_fingerprint(const Profile &profile) {
    if (!valid_profile(profile)) return 0;
    uint32_t hash = 2166136261u;
    const auto byte = [&](uint8_t value) {
        hash = (hash ^ value) * 16777619u;
    };
    const auto word = [&](uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            byte(static_cast<uint8_t>(value >> (8u * i)));
    };
    for (char c : profile.id) byte(static_cast<uint8_t>(c));
    byte(static_cast<uint8_t>(profile.platform));
    byte(static_cast<uint8_t>(profile.connection));
    word(profile.version);
    word(profile.bitrate);
    word(profile.request_id);
    word(profile.reply_id);
    word(profile.timing_resolution_hz);
    word(profile.rank_spacing_us);
    word(profile.sweep_spacing_us);
    word(profile.max_rank_requests);
    word(profile.max_sweep_requests);
    byte(profile.startup_attempts);
    byte(profile.rank_policy);
    for (uint8_t index : profile.shuffle) byte(index);
    return hash ? hash : 1; // Zero remains the invalid/uninitialized sentinel.
}

struct Key {
    Platform platform = Platform::P1;
    uint32_t part = 0;             // P1/P2 electronic ID; never an allowlist.
    char vin[18]{};                // P3 VIN, empty for P1/P2.
    char module[18]{};             // Physical-unit token, not a part number.
    uint64_t session_id = 0;       // Preserve this ID across a true resume.
    char profile_id[17]{};
    uint32_t profile_fingerprint = 0;
};

inline bool valid_vin(const char (&vin)[18]) {
    if (vin[17]) return false;
    for (unsigned i = 0; i < 17; ++i) {
        const char c = vin[i];
        if (!((c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

inline bool valid_key(const Key &key) {
    if (!valid_token(key.module) || !valid_token(key.profile_id) ||
        !key.session_id || !key.profile_fingerprint) return false;
    if (key.platform == Platform::P3)
        return key.part == 0 && valid_vin(key.vin);
    if (key.platform == Platform::P1 || key.platform == Platform::P2) {
        if (!key.part) return false;
        for (char c : key.vin) if (c) return false;
        return true;
    }
    return false;
}

enum class Match : uint8_t {
    Ok, InvalidProfile, InvalidKey, PlatformChanged, ModuleChanged,
    SessionChanged, ProfileChanged, PartChanged, VinChanged
};

inline Match resume_match(const Key &saved, const Key &requested,
                          const Profile &active_profile) {
    if (!valid_profile(active_profile)) return Match::InvalidProfile;
    if (!valid_key(saved) || !valid_key(requested)) return Match::InvalidKey;
    if (saved.platform != requested.platform ||
        saved.platform != active_profile.platform) return Match::PlatformChanged;
    if (std::strcmp(saved.module, requested.module)) return Match::ModuleChanged;
    if (saved.session_id != requested.session_id) return Match::SessionChanged;
    if (std::strcmp(saved.profile_id, requested.profile_id) ||
        std::strcmp(saved.profile_id, active_profile.id) ||
        saved.profile_fingerprint != requested.profile_fingerprint ||
        saved.profile_fingerprint != profile_fingerprint(active_profile))
        return Match::ProfileChanged;
    if (saved.platform == Platform::P3)
        return std::strcmp(saved.vin, requested.vin) ? Match::VinChanged :
               Match::Ok;
    return saved.part == requested.part ? Match::Ok : Match::PartChanged;
}

enum class State : uint8_t {
    Idle, StartupRetry, Ready, Running, Found, Exhausted,
    Stopped, Fault, Lockout
};
enum class Fault : uint8_t {
    None, SerialUnavailable, CanSilent, TimingCapture,
    IdentityChanged, CanReleaseFailed, InvalidTransition
};

// A session guard records explicit startup retries and requires a bus-release
// acknowledgement after every Running terminal path. It cannot replace the
// transport driver's actual FF C8/CAN shutdown operation.
class Guard {
public:
    bool begin(const Key &key, const Profile &profile) {
        if (bus_owned_ || state_ == State::Running || !valid_key(key) ||
            !valid_profile(profile) || key.platform != profile.platform ||
            std::strcmp(key.profile_id, profile.id) ||
            key.profile_fingerprint != profile_fingerprint(profile))
            return false;
        key_ = key;
        max_startup_attempts_ = profile.startup_attempts;
        startup_attempts_ = 0;
        state_ = State::StartupRetry;
        fault_ = Fault::None;
        bus_owned_ = false;
        return true;
    }
    // Call immediately before the first programming-mode/CAN transmit. Even
    // an unanswered frame may have changed the CEM's mode, so every failed
    // startup must still attempt FF C8 and release the CAN driver.
    bool mark_can_attempt() {
        if (state_ != State::StartupRetry && state_ != State::Ready)
            return false;
        bus_owned_ = true;
        return true;
    }
    void startup_result(bool serial_ok, bool can_reply, bool timing_ok) {
        if (state_ != State::StartupRetry) {
            fault_ = Fault::InvalidTransition;
            state_ = State::Fault;
            return;
        }
        ++startup_attempts_;
        if (serial_ok && can_reply && timing_ok) {
            state_ = State::Ready;
            fault_ = Fault::None;
            return;
        }
        fault_ = !serial_ok ? Fault::SerialUnavailable :
                 !can_reply ? Fault::CanSilent : Fault::TimingCapture;
        if (startup_attempts_ >= max_startup_attempts_)
            state_ = State::Lockout;
    }
    bool start_trials() {
        if (state_ != State::Ready || !bus_owned_) return false;
        state_ = State::Running;
        return true;
    }
    bool check_part(uint32_t live_part) {
        if (state_ != State::Running || key_.platform == Platform::P3)
            return false;
        if (live_part && live_part == key_.part) return true;
        state_ = State::Lockout;
        fault_ = Fault::IdentityChanged;
        return false;
    }
    bool check_vin(const char (&live_vin)[18]) {
        if (state_ != State::Running || key_.platform != Platform::P3)
            return false;
        if (valid_vin(live_vin) && !std::strcmp(live_vin, key_.vin))
            return true;
        state_ = State::Lockout;
        fault_ = Fault::IdentityChanged;
        return false;
    }
    void finish(bool found) {
        if (state_ != State::Running) return;
        state_ = found ? State::Found : State::Exhausted;
    }
    void abort(Fault cause = Fault::None) {
        if (state_ != State::Running && state_ != State::Ready &&
            state_ != State::StartupRetry) return;
        fault_ = cause;
        state_ = cause == Fault::None ? State::Stopped : State::Fault;
    }
    void bus_release_result(bool released) {
        if (!bus_owned_) return;
        if (!released) {
            state_ = State::Fault;
            fault_ = Fault::CanReleaseFailed;
        } else bus_owned_ = false;
    }
    bool terminal_clean() const {
        return !bus_owned_ && (state_ == State::Found ||
            state_ == State::Exhausted || state_ == State::Stopped);
    }
    bool exit_required() const { return bus_owned_; }
    State state() const { return state_; }
    Fault fault() const { return fault_; }
    uint8_t startup_attempts() const { return startup_attempts_; }
    const Key &key() const { return key_; }
private:
    Key key_{};
    State state_ = State::Idle;
    Fault fault_ = Fault::None;
    uint8_t startup_attempts_ = 0;
    uint8_t max_startup_attempts_ = 0;
    bool bus_owned_ = false;
};

} // namespace cem_session
