// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p1_alt_profile.hpp"
#include "P1MatchedFiller.h"
#include "P1Search.h" // Classical CAN stuffing equality.

#include <algorithm>
#include <array>
#include <cstdint>

namespace p1_alt {

enum class Phase : uint8_t { Rank, B3Order, Sweep, Found, Exhausted, Fault };
struct Trial { Request frame{}; bool timed = false; Phase phase = Phase::Fault; };
struct Observation {
    bool replyValid = false;
    bool timingValid = false;
    bool authorized = false;
    uint16_t ackToSofTicks = 0;
};
struct State {
    Phase phase = Phase::Rank;
    uint32_t livePart = 0;
    Pin shuffle = IdentityShuffle;
    Pin logical{};
    Pin foundWire{};
    uint64_t randomState = 1;
    uint64_t probes = 0;
    uint8_t position = 0;
    uint8_t round = 0;
    uint16_t sampleIndex = 0;
    uint8_t candidateIndex = 0;
    uint8_t activeSlot = 0;
    std::array<uint8_t, 100> order{};
    std::array<uint8_t, 100> interleave{};
    std::array<uint8_t, 100> b3Order{};
    // Largest round has 25 * 50 = 1,250 paired samples; RAM only.
    std::array<int32_t, 1250> pairedDelta{};
    uint32_t sweepIndex = 0;
    bool pending = false;
    bool secondTrial = false;
    bool candidateFirst = true;
    uint16_t firstTicks = 0;
    Request candidateFrame{};
    Request referenceFrame{};
    Trial pendingTrial{};
};

// Durable state is taken only between rank rounds or after a completed sweep
// trial. In-flight samples are replayed from the preceding round boundary.
struct ResumePoint {
    Phase phase = Phase::Rank;
    uint32_t livePart = 0;
    Pin shuffle = IdentityShuffle;
    Pin logical{};
    uint64_t randomState = 1;
    uint64_t probes = 0;
    uint8_t position = 0;
    uint8_t round = 0;
    std::array<uint8_t, 100> order{};
    std::array<uint8_t, 100> b3Order{};
    uint32_t sweepIndex = 0;
};

constexpr bool bcdOrder(const std::array<uint8_t, 100> &order) {
    std::array<bool, 100> seen{};
    for (uint8_t value : order) {
        const unsigned hi = value >> 4;
        const unsigned lo = value & 15u;
        if (hi > 9 || lo > 9) return false;
        const unsigned ordinal = hi * 10u + lo;
        if (seen[ordinal]) return false;
        seen[ordinal] = true;
    }
    return true;
}

constexpr uint64_t rankProbesPerPosition() {
    uint64_t probes = 0;
    for (unsigned round = 0; round < RankRanges.size(); ++round)
        probes += 2u * RankRanges[round] * RankSamples[round];
    return probes;
}
constexpr uint64_t rankProbesBeforeRound(unsigned round) {
    uint64_t probes = 0;
    for (unsigned i = 0; i < round; ++i)
        probes += 2u * RankRanges[i] * RankSamples[i];
    return probes;
}
constexpr uint64_t b3OrderProbes() { return 2u * 100u * 8u; }

constexpr bool validResumePoint(const ResumePoint &point) {
    if (!point.livePart || !validShuffle(point.shuffle) ||
        !point.randomState || !bcdOrder(point.order) ||
        !bcdOrder(point.b3Order) || point.sweepIndex > SweepSize)
        return false;
    for (uint8_t value : point.logical)
        if ((value >> 4) > 9 || (value & 15u) > 9) return false;
    if (point.phase == Phase::Rank)
        return point.position < CalculatedBytes &&
               point.round < RankRanges.size() && point.sweepIndex == 0 &&
               point.probes == point.position * rankProbesPerPosition() +
                               rankProbesBeforeRound(point.round);
    if (point.phase == Phase::B3Order)
        return point.position == CalculatedBytes && point.round == 0 &&
               point.sweepIndex == 0 &&
               point.probes == CalculatedBytes * rankProbesPerPosition();
    if (point.phase == Phase::Sweep)
        return point.position == CalculatedBytes && point.round == 0 &&
               point.probes == CalculatedBytes * rankProbesPerPosition() +
                               b3OrderProbes() + point.sweepIndex;
    return false;
}

class Engine {
public:
    explicit Engine(uint32_t part, const Pin &shuffle, uint64_t seed = 1) {
        state_.livePart = part;
        state_.shuffle = shuffle;
        state_.randomState = seed ? seed : 1;
        for (unsigned i = 0; i < 100; ++i) {
            state_.order[i] = bcd(i);
            state_.b3Order[i] = bcd(i);
        }
        if (!part || !validShuffle(shuffle)) state_.phase = Phase::Fault;
    }
    const State &state() const { return state_; }

    bool exportCheckpoint(ResumePoint &point) const {
        if (state_.pending || state_.secondTrial || state_.sampleIndex ||
            state_.candidateIndex ||
            (state_.phase != Phase::Rank &&
             state_.phase != Phase::B3Order &&
             state_.phase != Phase::Sweep)) return false;
        point.phase = state_.phase;
        point.livePart = state_.livePart;
        point.shuffle = state_.shuffle;
        point.logical = state_.logical;
        point.randomState = state_.randomState;
        point.probes = state_.probes;
        point.position = state_.position;
        point.round = state_.round;
        point.order = state_.order;
        point.b3Order = state_.b3Order;
        point.sweepIndex = state_.sweepIndex;
        return validResumePoint(point);
    }

    bool restoreCheckpoint(const ResumePoint &point) {
        if (!validResumePoint(point) || point.livePart != state_.livePart ||
            point.shuffle != state_.shuffle) return false;
        state_.phase = point.phase;
        state_.logical = point.logical;
        state_.randomState = point.randomState;
        state_.probes = point.probes;
        state_.position = point.position;
        state_.round = point.round;
        state_.sampleIndex = 0;
        state_.candidateIndex = 0;
        state_.activeSlot = 0;
        state_.order = point.order;
        state_.b3Order = point.b3Order;
        state_.pairedDelta.fill(0);
        state_.sweepIndex = point.sweepIndex;
        state_.pending = false;
        state_.secondTrial = false;
        state_.firstTicks = 0;
        state_.candidateFrame = {};
        state_.referenceFrame = {};
        state_.pendingTrial = {};
        return true;
    }

    bool next(Trial &trial) {
        if (state_.pending) { trial = state_.pendingTrial; return true; }
        if (state_.phase == Phase::Fault || state_.phase == Phase::Found ||
            state_.phase == Phase::Exhausted) return false;
        if (state_.phase == Phase::Sweep) {
            if (state_.sweepIndex >= SweepSize) {
                state_.phase = Phase::Exhausted;
                return false;
            }
            const Pin pin = sweepLogical(state_.logical, state_.sweepIndex,
                                         state_.b3Order);
            trial = {request(pin, state_.shuffle), false, Phase::Sweep};
        } else {
            if (!state_.secondTrial && !preparePair()) {
                state_.phase = Phase::Fault;
                return false;
            }
            const bool candidate = state_.candidateFirst != state_.secondTrial;
            trial = {candidate ? state_.candidateFrame : state_.referenceFrame,
                     true, state_.phase};
        }
        state_.pendingTrial = trial;
        state_.pending = true;
        return true;
    }

    bool observe(const Observation &sample) {
        if (!state_.pending || !sample.replyValid ||
            (state_.pendingTrial.timed &&
             (!sample.timingValid || !sample.ackToSofTicks))) {
            state_.phase = Phase::Fault;
            return false;
        }
        const Trial completed = state_.pendingTrial;
        state_.pending = false;
        ++state_.probes;
        if (sample.authorized) {
            for (unsigned i = 0; i < 6; ++i)
                state_.foundWire[i] = completed.frame[i + 2];
            state_.phase = Phase::Found;
            return true;
        }
        if (completed.phase == Phase::Sweep) {
            if (++state_.sweepIndex == SweepSize)
                state_.phase = Phase::Exhausted;
            return true;
        }
        if (!state_.secondTrial) {
            state_.firstTicks = sample.ackToSofTicks;
            state_.secondTrial = true;
            return true;
        }
        const int32_t candidate = state_.candidateFirst ?
            state_.firstTicks : sample.ackToSofTicks;
        const int32_t reference = state_.candidateFirst ?
            sample.ackToSofTicks : state_.firstTicks;
        const unsigned active = activeCount();
        const unsigned index = state_.sampleIndex * active + state_.activeSlot;
        if (index >= state_.pairedDelta.size()) {
            state_.phase = Phase::Fault;
            return false;
        }
        state_.pairedDelta[index] = candidate - reference;
        state_.secondTrial = false;
        if (++state_.candidateIndex == active) {
            state_.candidateIndex = 0;
            if (++state_.sampleIndex == samplesPerCandidate()) finishRound();
        }
        return state_.phase != Phase::Fault;
    }

private:
    State state_{};
    uint32_t nextRandom(uint32_t bound) {
        uint64_t x = state_.randomState;
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        state_.randomState = x;
        return static_cast<uint32_t>(x % bound);
    }
    unsigned activeCount() const {
        return state_.phase == Phase::B3Order ? 100u : RankRanges[state_.round];
    }
    unsigned samplesPerCandidate() const {
        return state_.phase == Phase::B3Order ? 8u : RankSamples[state_.round];
    }
    void shuffleBlock(unsigned active) {
        for (unsigned i = 0; i < active; ++i)
            state_.interleave[i] = static_cast<uint8_t>(i);
        for (unsigned i = active; i > 1; --i)
            std::swap(state_.interleave[i - 1],
                      state_.interleave[nextRandom(i)]);
    }
    bool preparePair() {
        const unsigned active = activeCount();
        if (state_.candidateIndex == 0) shuffleBlock(active);
        state_.activeSlot = state_.interleave[state_.candidateIndex];
        const uint8_t candidate = state_.order[state_.activeSlot];
        constexpr uint8_t reference = 0x00;
        const uint8_t position = static_cast<uint8_t>(
            state_.phase == Phase::B3Order ? 3u : state_.position);
        uint32_t rng32 = nextRandom(0x7fffffffu) | 1u;
        Pin c{}, r{};
        if (!p1_matched_filler::find_shared_bcd_tail(
                position, position ? state_.logical.data() : nullptr,
                candidate, reference, rng32, state_.shuffle, c, r, true))
            return false;
        state_.candidateFrame = request(c, state_.shuffle);
        state_.referenceFrame = request(r, state_.shuffle);
        state_.candidateFirst = nextRandom(2) != 0;
        return true;
    }
    void finishRound() {
        const unsigned active = activeCount();
        const unsigned count = samplesPerCandidate();
        const unsigned trim = count / 10u;
        std::array<int32_t, 400> values{};
        std::array<double, 100> scores{};
        for (unsigned slot = 0; slot < active; ++slot) {
            for (unsigned sample = 0; sample < count; ++sample)
                values[sample] = state_.pairedDelta[sample * active + slot];
            std::sort(values.begin(), values.begin() + count);
            int64_t sum = 0;
            for (unsigned sample = trim; sample < count - trim; ++sample)
                sum += values[sample];
            const uint8_t value = state_.order[slot];
            const unsigned ordinal = (value >> 4) * 10 + (value & 0x0f);
            scores[ordinal] = static_cast<double>(sum) /
                static_cast<double>(count - 2 * trim);
        }
        std::stable_sort(state_.order.begin(), state_.order.begin() + active,
            [&](uint8_t a, uint8_t b) {
                const unsigned ai = (a >> 4) * 10 + (a & 0x0f);
                const unsigned bi = (b >> 4) * 10 + (b & 0x0f);
                return scores[ai] > scores[bi];
            });
        state_.candidateIndex = 0;
        state_.sampleIndex = 0;
        state_.pairedDelta.fill(0);
        if (state_.phase == Phase::B3Order) {
            state_.b3Order = state_.order;
            state_.phase = Phase::Sweep;
            return;
        }
        if (++state_.round < RankRanges.size()) return;
        state_.logical[state_.position] = state_.order[0];
        state_.round = 0;
        if (++state_.position == CalculatedBytes)
            state_.phase = Phase::B3Order;
        for (unsigned i = 0; i < 100; ++i) state_.order[i] = bcd(i);
    }
};

} // namespace p1_alt
