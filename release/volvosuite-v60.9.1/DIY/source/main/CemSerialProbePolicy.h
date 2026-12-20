// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include "protocol.hpp"

// 50 90 -> 50 96 matched an eight-digit identifier printed on two P1 CEMs.
// The six reply bytes look like packed BCD, but uniqueness and P2 coverage
// remain unverified. This parser classifies diagnostic evidence only; it must
// not by itself authorize checkpoint binding or auto-resume.
namespace cem_serial_probe {

enum class State : uint8_t {
    Missing, WrongEnvelope, UnexpectedFrame, Duplicate,
    InvalidBcd, Zero, Candidate
};

struct Assessment {
    State state = State::Missing;
    char digits[13]{};       // Exactly 12 BCD digits plus NUL.
    char token[16]{};        // Reserved SN1 + 12 digits plus NUL.
    constexpr bool format_valid() const { return state == State::Candidate; }
};

constexpr Assessment parse(const p2::Frame &frame) {
    Assessment out{};
    if (!p2::is_raw_5096_reply(frame)) {
        out.state = State::WrongEnvelope;
        return out;
    }
    bool nonzero = false;
    for (unsigned i = 0; i < 6; ++i) {
        const uint8_t bcd = frame.data[2 + i];
        if (!p2::bcd_valid(bcd)) {
            out.state = State::InvalidBcd;
            return out;
        }
        nonzero = nonzero || bcd != 0;
        out.digits[2 * i] = static_cast<char>('0' + (bcd >> 4));
        out.digits[2 * i + 1] = static_cast<char>('0' + (bcd & 0x0f));
    }
    if (!nonzero) {
        out.state = State::Zero;
        out.digits[0] = 0;
        return out;
    }
    out.token[0] = 'S';
    out.token[1] = 'N';
    out.token[2] = '1';
    for (unsigned i = 0; i < 12; ++i) out.token[3 + i] = out.digits[i];
    out.state = State::Candidate;
    return out;
}

constexpr Assessment assess(bool raw_seen, const p2::Frame &raw,
                            uint8_t unexpected_frames,
                            const p2::Frame &first_unexpected) {
    if (!raw_seen) {
        Assessment out{};
        if (unexpected_frames) out.state = State::UnexpectedFrame;
        return out;
    }
    if (unexpected_frames) {
        Assessment out{};
        out.state = p2::is_raw_5096_reply(first_unexpected) ?
                    State::Duplicate : State::UnexpectedFrame;
        return out;
    }
    return parse(raw);
}

constexpr const char *state_name(State state) {
    switch (state) {
        case State::Missing: return "missing";
        case State::WrongEnvelope: return "wrong_envelope";
        case State::UnexpectedFrame: return "unexpected_frame";
        case State::Duplicate: return "duplicate";
        case State::InvalidBcd: return "invalid_bcd";
        case State::Zero: return "zero";
        case State::Candidate: return "candidate_unverified";
    }
    return "unknown";
}

} // namespace cem_serial_probe
