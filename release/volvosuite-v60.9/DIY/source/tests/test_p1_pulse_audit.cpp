// SPDX-License-Identifier: GPL-3.0-only
// Host checks for the RMT pulse placement exported by the P1 bench audit.
#include "protocol.hpp"
#include "P1PulseAuditPolicy.h"

#include <cstdio>

namespace {
int failures = 0;

void expect(bool condition, const char *message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}
}

int main() {
    const p2::Pulse pulses[] = {
        {true, 20}, {false, 2}, {true, 50}, {false, 3},
        {true, 50}, {false, 4}, {true, 30},
    };
    p2::PulseGapPlacement placement{};
    expect(p2::longest_internal_recessive_gap_placement(
                   pulses, 7, &placement), "bounded gap exists");
    expect(placement.ticks == 50 && placement.index == 2,
           "first longest internal gap wins on a tie");
    expect(placement.start_ticks == 22 && placement.end_ticks == 72 &&
           placement.span_ticks == 159,
           "placement includes the full capture span");
    expect(placement.dominant_before == 1 &&
           placement.dominant_after == 2,
           "dominant transitions are counted on both sides");
    uint16_t legacy_ticks = 0;
    expect(p2::longest_internal_recessive_gap(pulses, 7,
                                             &legacy_ticks) &&
           legacy_ticks == placement.ticks,
           "audit selects the same pulse as the original metric");

    const p2::Pulse one_frame[] = {
        {false, 2}, {true, 4}, {false, 3}, {true, 2},
    };
    expect(p2::longest_internal_recessive_gap_placement(
                   one_frame, 4, &placement) && placement.ticks == 4,
           "a single CAN frame can also produce a valid internal gap");
    const p2::Pulse no_gap[] = {{true, 10}, {false, 2}, {true, 10}};
    expect(!p2::longest_internal_recessive_gap_placement(
                   no_gap, 3, &placement),
           "unbounded recessive idle is rejected");
    expect(!p2::longest_internal_recessive_gap_placement(
                   pulses, 7, nullptr), "null output is rejected");

    const p2::Pulse two_frames[] = {
        {true, 100}, {false, 160}, {true, 160}, {false, 160},
        {true, 6000}, {false, 160}, {true, 160}, {false, 160},
    };
    p2::PulseGapPlacement two_frame_gap{};
    expect(p2::longest_internal_recessive_gap_placement(
                   two_frames, 8, &two_frame_gap) &&
           two_frame_gap.index == 4,
           "request/reply recessive interval is selected");
    uint32_t sof_ticks = 0;
    expect(p2::request_sof_to_reply_sof_ticks(
                   two_frames, 8, two_frame_gap, &sof_ticks) &&
           sof_ticks == 6480,
           "first request dominant edge to reply SOF is measured");
    p2::Pulse invalid_reply[8]{};
    for (unsigned i = 0; i < 8; ++i) invalid_reply[i] = two_frames[i];
    invalid_reply[5].high = true;
    expect(!p2::request_sof_to_reply_sof_ticks(
                   invalid_reply, 8, two_frame_gap, &sof_ticks),
           "a missing dominant reply SOF is rejected");
    p2::PulseGapPlacement shifted_gap = two_frame_gap;
    ++shifted_gap.start_ticks;
    expect(!p2::request_sof_to_reply_sof_ticks(
                   two_frames, 8, shifted_gap, &sof_ticks),
           "a gap position inconsistent with the raw trace is rejected");

    p1_audit::Geometry geometry{};
    geometry.reply_valid = true;
    geometry.capture_valid = true;
    geometry.rmt_reply_delta_valid = true;
    geometry.gap_ns = 100000;
    geometry.gap_start_ns = 280000;
    geometry.gap_end_ns = 380000;
    geometry.capture_span_ns = 650000;
    geometry.dominant_before = 30;
    geometry.dominant_after = 28;
    geometry.rmt_done_minus_reply_us = 2000;
    expect(p1_audit::two_frame_gap(geometry),
           "two complete frame-shaped pulse groups pass");
    geometry.rmt_done_minus_reply_us = -1;
    expect(!p1_audit::two_frame_gap(geometry),
           "capture ending before CAN reply cannot pass");
    geometry.rmt_done_minus_reply_us = 2000;
    geometry.gap_ns = 20000;
    geometry.gap_end_ns = 300000;
    expect(!p1_audit::two_frame_gap(geometry),
           "in-frame sized recessive run cannot pass");
    geometry.gap_ns = 100000;
    geometry.gap_end_ns = 380000;
    geometry.dominant_after = 3;
    expect(!p1_audit::two_frame_gap(geometry),
           "request-only pulse train cannot pass");
    geometry.dominant_after = 28;
    geometry.capture_span_ns = 450000;
    expect(!p1_audit::two_frame_gap(geometry),
           "truncated response pulse train cannot pass");

    if (!failures) std::puts("P1 pulse placement checks passed");
    return failures ? 1 : 0;
}
