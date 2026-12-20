// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>

namespace p2 {

constexpr uint32_t kTxId = 0xFFFFE;
constexpr uint32_t kRxId = 0x0003;
constexpr uint8_t kCemId = 0x50;
constexpr uint8_t kShuffle[6] = {3, 1, 5, 0, 2, 4};

enum class CemType : uint8_t { H, L };

constexpr const char *p2_cem_type_name(CemType type) {
    return type == CemType::L ? "CEM-L" : "CEM-H";
}

// 50 8E reports an electronic part number but no L/H variant marker.
// Until a profile is explicitly selected, report a neutral P2 identity.
constexpr const char *p2_cem_type_name(uint32_t part) {
    return part ? "CEM-P2" : "";
}

struct Frame {
    uint32_t id;
    bool extended;
    uint8_t length;
    uint8_t data[8];
};

constexpr bool bcd_valid(uint8_t x) {
    return (x >> 4) <= 9 && (x & 15) <= 9;
}

constexpr uint8_t bcd_to_bin(uint8_t x) {
    return static_cast<uint8_t>((x >> 4) * 10 + (x & 15));
}

constexpr bool parse_part_reply(const Frame &frame, uint32_t *part) {
    if (!part || !frame.extended || frame.id != kRxId || frame.length != 8 ||
        frame.data[0] != kCemId || frame.data[1] != 0x8E) return false;
    uint64_t value = 0;
    for (unsigned i = 2; i < 8; ++i) {
        if (!bcd_valid(frame.data[i])) return false;
        value = value * 100 + bcd_to_bin(frame.data[i]);
    }
    if (value == 0 || value > UINT32_MAX) return false;
    *part = static_cast<uint32_t>(value);
    return true;
}

constexpr bool parse_unlock_reply(const Frame &frame, uint8_t *status) {
    if (!status || !frame.extended || frame.id != kRxId || frame.length != 8 ||
        frame.data[0] != kCemId || frame.data[1] != 0xB9) return false;
    *status = frame.data[2];
    return true;
}

// Experimental bench diagnostic only. This recognizes the CAN envelope of
// an observed 50 96 reply; the remaining bytes are opaque and have NOT been
// validated as a physical CEM serial or software identifier.
constexpr bool is_raw_5096_reply(const Frame &frame) {
    return frame.extended && frame.id == kRxId && frame.length == 8 &&
           frame.data[0] == kCemId && frame.data[1] == 0x96;
}

constexpr Frame make_unlock_trial(const uint8_t logical_pin[6]) {
    Frame frame{kTxId, true, 8, {kCemId, 0xBE, 0, 0, 0, 0, 0, 0}};
    for (unsigned i = 0; i < 6; ++i) frame.data[2 + kShuffle[i]] = logical_pin[i];
    return frame;
}

struct Pulse {
    bool high;
    uint16_t ticks;
};

struct PulseGapPlacement {
    uint16_t ticks = 0;
    uint16_t index = 0;
    uint16_t dominant_before = 0;
    uint16_t dominant_after = 0;
    uint32_t start_ticks = 0;
    uint32_t end_ticks = 0;
    uint32_t span_ticks = 0;
};

// Return the exact pulse chosen by the legacy longest-gap metric, together
// with its position in the capture. Position alone does not prove that the
// pulse is between the complete request and reply CAN frames.
constexpr bool longest_internal_recessive_gap_placement(
        const Pulse *pulses, size_t count, PulseGapPlacement *placement) {
    if (!pulses || !placement || count < 3 || count > UINT16_MAX) return false;
    size_t first_low = count, last_low = count;
    for (size_t i = 0; i < count; ++i) {
        if (!pulses[i].high && pulses[i].ticks) {
            if (first_low == count) first_low = i;
            last_low = i;
        }
    }
    if (first_low == count || last_low <= first_low + 1) return false;
    PulseGapPlacement result{};
    uint32_t elapsed_ticks = 0;
    uint16_t dominant_total = 0;
    for (size_t i = 0; i < count; ++i) {
        const Pulse &pulse = pulses[i];
        if (i > first_low && i < last_low && pulse.high &&
            pulse.ticks > result.ticks) {
            result.ticks = pulse.ticks;
            result.index = static_cast<uint16_t>(i);
            result.dominant_before = dominant_total;
            result.start_ticks = elapsed_ticks;
            result.end_ticks = elapsed_ticks + pulse.ticks;
        }
        if (!pulse.high && pulse.ticks) ++dominant_total;
        elapsed_ticks += pulse.ticks;
    }
    if (!result.ticks) return false;
    result.span_ticks = elapsed_ticks;
    result.dominant_after = dominant_total - result.dominant_before;
    *placement = result;
    return true;
}

// In a checked quiet-bus request/reply capture, the first dominant RXD pulse
// begins the transmitted request SOF and the dominant pulse immediately after
// the selected long gap begins the reply SOF. This timestamp is independent
// of the ACK-to-SOF high pulse used by the existing production timing path.
constexpr bool request_sof_to_reply_sof_ticks(
        const Pulse *pulses, size_t count,
        const PulseGapPlacement &gap, uint32_t *ticks) {
    if (!pulses || !ticks || gap.index == 0 ||
        static_cast<size_t>(gap.index) + 1 >= count ||
        pulses[gap.index + 1].high ||
        gap.end_ticks <= gap.start_ticks) return false;
    uint32_t elapsed = 0;
    bool first_low_seen = false;
    uint32_t first_low_start = 0;
    for (size_t i = 0; i < gap.index; ++i) {
        if (!first_low_seen && !pulses[i].high) {
            first_low_start = elapsed;
            first_low_seen = true;
        }
        elapsed += pulses[i].ticks;
    }
    if (!first_low_seen || elapsed != gap.start_ticks ||
        gap.start_ticks <= first_low_start ||
        gap.end_ticks <= first_low_start) return false;
    *ticks = gap.end_ticks - first_low_start;
    return true;
}

// RXD is recessive when high. The initial and final idle periods are deliberately
// excluded; only a high interval bounded by dominant low periods can be used.
constexpr bool longest_internal_recessive_gap(const Pulse *pulses, size_t count,
                                            uint16_t *ticks) {
    if (!ticks) return false;
    PulseGapPlacement placement{};
    if (!longest_internal_recessive_gap_placement(pulses, count,
                                                 &placement)) return false;
    *ticks = placement.ticks;
    return true;
}

} // namespace p2
