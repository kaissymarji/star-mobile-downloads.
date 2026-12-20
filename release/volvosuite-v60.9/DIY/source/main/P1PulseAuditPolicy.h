// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace p1_audit {

// At 500 kbit/s a >50 us uninterrupted recessive interval cannot be inside
// one stuffed CAN data frame. The surrounding dominant transitions and the
// RMT completion timestamp are required so a request-only capture cannot be
// mistaken for a request/reply gap. This validates capture geometry; it does
// not validate that a timing-ranked B0 byte is correct.
struct Geometry {
    bool reply_valid = false;
    bool capture_valid = false;
    bool rmt_reply_delta_valid = false;
    uint32_t gap_ns = 0;
    uint32_t gap_start_ns = 0;
    uint32_t gap_end_ns = 0;
    uint32_t capture_span_ns = 0;
    uint16_t dominant_before = 0;
    uint16_t dominant_after = 0;
    int64_t rmt_done_minus_reply_us = 0;
};

constexpr bool two_frame_gap(const Geometry &sample) {
    return sample.reply_valid && sample.capture_valid &&
           sample.rmt_reply_delta_valid &&
           sample.gap_ns > 50000 &&
           sample.gap_start_ns >= 200000 &&
           sample.gap_end_ns + 1 >= sample.gap_start_ns + sample.gap_ns &&
           sample.gap_end_ns <= sample.gap_start_ns + sample.gap_ns + 1 &&
           sample.capture_span_ns >= sample.gap_end_ns + 200000 &&
           sample.dominant_before >= 16 && sample.dominant_after >= 16 &&
           sample.rmt_done_minus_reply_us >= 0 &&
           sample.rmt_done_minus_reply_us <= 5000;
}

// At 500 kbit/s and an actual 80 MHz RX channel, one CAN bit is 160 ticks.
// A valid ACK slot is dominant for one bit and separated from the CRC by a
// recessive delimiter. Its trailing edge begins the unique long high pulse;
// the next falling edge is the reply SOF. This is an edge-geometry check, not
// a CAN bitstream decoder or proof of a PIN timing leak.
constexpr bool ack_to_reply_sof_edge(uint16_t ack_low_ticks,
                                     uint16_t reply_sof_low_ticks,
                                     uint16_t high_gap_ticks,
                                     uint32_t rmt_hz) {
    return rmt_hz == 80000000 &&
           ack_low_ticks >= 128 && ack_low_ticks <= 192 &&
           reply_sof_low_ticks >= 128 &&
           high_gap_ticks > 1280;
}

} // namespace p1_audit
