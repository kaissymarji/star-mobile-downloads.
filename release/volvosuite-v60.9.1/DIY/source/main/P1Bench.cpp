// SPDX-License-Identifier: GPL-3.0-only
#include "P1Bench.h"
#include "P1PulseAuditPolicy.h"

#include "driver/twai.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cstdio>

namespace p1_bench {

namespace {
p1_wire::Frame to_p1_frame(const p2::Frame &frame) {
    p1_wire::Frame out{frame.id, frame.extended, frame.length, {}};
    for (unsigned i = 0; i < 8; ++i) out.data[i] = frame.data[i];
    return out;
}

void log_raw_reply(const char *kind, const p1_wire::Frame &frame,
                   unsigned count = 1) {
    char data[17]{};
    const unsigned length = frame.length < 8 ? frame.length : 8;
    for (unsigned i = 0; i < length; ++i)
        std::snprintf(data + i * 2, sizeof(data) - i * 2, "%02X",
                      frame.data[i]);
    std::printf("# P1 AUTH CAN kind=%s id=%08lX ext=%u dlc=%u data=%s count=%u\n",
                kind, static_cast<unsigned long>(frame.id),
                frame.extended ? 1u : 0u, frame.length, data, count);
}
} // namespace

void set_connection_mode(ConnectionMode mode) {
    p2_bench::set_connection_mode(mode);
}

void set_catch_progress_callback(CatchProgressCallback callback) {
    p2_bench::set_catch_progress_callback(callback);
}

void request_catch_cancel() { p2_bench::request_catch_cancel(); }

IdentifyResult identify() { return p2_bench::identify(false); }

IdentifyResult revalidate_identity() {
    return p2_bench::revalidate_identity(false);
}

Probe authorization_trial(const p1_wire::Pin &pin, bool capture_timing,
                          uint32_t reply_timeout_ms,
                          bool retry_capture_once,
                          bool allow_raw_rank_filler) {
    Probe out{};
    if (!allow_raw_rank_filler && !p1_wire::valid_pin(pin)) return out;
    const p1_wire::Frame wire = p1_wire::authorization_trial(pin);
    p2::Frame frame{wire.id, wire.extended, wire.length, {}};
    for (unsigned i = 0; i < 8; ++i) frame.data[i] = wire.data[i];
    const p2_bench::TrialExchange trial = p2_bench::exchange_trial(
            frame, reply_timeout_ms, false, retry_capture_once,
            390000, capture_timing, true);
    out.capture_fault = trial.capture_fault;
    out.paired_reply = trial.paired_reply;
    out.nonstandard_reply_seen = trial.nonstandard_reply_seen;
    out.nonstandard_reply_count = trial.nonstandard_reply_count;
    if (trial.nonstandard_reply_seen) {
        out.first_nonstandard_reply =
                to_p1_frame(trial.first_nonstandard_reply);
        for (unsigned i = 0; i < trial.logged_nonstandard_replies; ++i)
            log_raw_reply("nonstandard_frame",
                          to_p1_frame(trial.nonstandard_replies[i]));
        if (trial.nonstandard_reply_count > trial.logged_nonstandard_replies)
            std::printf("# P1 AUTH CAN kind=nonstandard_overflow count=%u\n",
                        static_cast<unsigned>(trial.nonstandard_reply_count -
                                              trial.logged_nonstandard_replies));
    }
    if (trial.paired_reply) {
        out.raw_can_reply = to_p1_frame(trial.reply);
        bool noncanonical_tail = false;
        for (unsigned i = 3; i < 8; ++i)
            noncanonical_tail |= trial.reply.data[i] != 0;
        if (trial.reply_status != 0x02 || noncanonical_tail)
            log_raw_reply(trial.reply_status == 0x00 ? "positive" :
                          "nonstandard_status", out.raw_can_reply);
    }
    out.reply_wait_us = trial.reply_wait_us;
    out.unexpected_frames = trial.unexpected_frames;
    out.interframe_gap_ns = trial.gap_ns;
    out.ack_end_to_sof_ticks = trial.gap_ticks;
    out.request_ack_low_ticks = trial.request_ack_low_ticks;
    out.reply_sof_low_ticks = trial.reply_sof_low_ticks;
    out.request_sof_to_reply_sof_ticks =
            trial.request_sof_to_reply_sof_ticks;
    out.rmt_resolution_hz = trial.rmt_resolution_hz;
    out.rmt_symbols = trial.symbols;
    out.rmt_pulses = trial.pulse_count;
    out.gap_pulse_index = trial.gap_pulse_index;
    out.reply_low_to_low_ns = trial.reply_low_to_low_ns;
    out.reply_low_to_low_first = trial.reply_low_to_low_first;
    out.reply_low_to_low_next = trial.reply_low_to_low_next;
    out.reply_low_to_low_pairs = trial.reply_low_to_low_pairs;
    out.raw_gap_start = trial.raw_gap_start;
    out.raw_gap_count = trial.raw_gap_count;
    out.raw_reply_start = trial.raw_reply_start;
    out.raw_reply_count = trial.raw_reply_count;
    for (unsigned i = 0; i < p2_bench::TrialExchange::kRawWindow; ++i) {
        out.raw_gap[i] = trial.raw_gap[i];
        out.raw_reply[i] = trial.raw_reply[i];
    }
    out.dominant_before_gap = trial.dominant_before_gap;
    out.dominant_after_gap = trial.dominant_after_gap;
    out.capture_span_ns = trial.capture_span_ns;
    out.gap_start_ns = trial.gap_start_ns;
    out.gap_end_ns = trial.gap_end_ns;
    out.rmt_done_minus_reply_us = trial.rmt_done_minus_reply_us;
    out.rmt_reply_delta_valid = trial.rmt_reply_delta_valid;
    out.timing_valid = capture_timing && trial.gap_valid &&
                       trial.capture_complete;
    if (trial.paired_reply)
        out.reply_valid = p1_wire::parse_authorization_reply(
                out.raw_can_reply, &out.authorized);
    out.frame_association_valid = capture_timing &&
            p1_audit::two_frame_gap({
                    out.reply_valid, out.timing_valid,
                    out.rmt_reply_delta_valid, out.interframe_gap_ns,
                    out.gap_start_ns, out.gap_end_ns,
                    out.capture_span_ns, out.dominant_before_gap,
                    out.dominant_after_gap, out.rmt_done_minus_reply_us}) &&
            p1_audit::ack_to_reply_sof_edge(
                    out.request_ack_low_ticks, out.reply_sof_low_ticks,
                    out.ack_end_to_sof_ticks, out.rmt_resolution_hz);
    switch (trial.error) {
        case p2_bench::TrialError::None: break;
        case p2_bench::TrialError::IdentityRequired:
            out.error = ProbeError::NoIdentity; return out;
        case p2_bench::TrialError::ReplyTimeout:
            out.error = ProbeError::MissingReply; return out;
        case p2_bench::TrialError::CaptureUnavailable:
            out.error = ProbeError::CaptureFault; return out;
        case p2_bench::TrialError::BusChatter:
            out.error = ProbeError::BusChatter; return out;
        default:
            out.error = ProbeError::CanFault; return out;
    }
    if (!out.reply_valid) {
        out.error = ProbeError::UnexpectedReply;
        return out;
    }
    out.error = ProbeError::None;
    return out;
}

StopResult stop_checked() { return p2_bench::stop_checked(false); }

bool reset_capture() { return p2_bench::reset_capture(); }

void stop() { p2_bench::stop(false); }

bool MemoryCanLink::send(const p1_wire::Frame &frame) {
    const p2_bench::Status state = p2_bench::snapshot();
    // USB/FTDI receipt of p1stop cancels an in-flight memory read before the
    // main task handles Stop. That cancellation must not veto its exact FF C8
    // cleanup frame; all other memory commands remain cancelled.
    if (!memory_send_allowed(frame, cancelled(), state.identified,
                             state.can_ready, state.programming_mode))
        return false;
    twai_message_t message{};
    message.identifier = frame.id;
    message.extd = 1;
    message.ss = 1;
    message.data_length_code = 8;
    for (unsigned i = 0; i < 8; ++i) message.data[i] = frame.data[i];
    return twai_transmit(&message, pdMS_TO_TICKS(50)) == ESP_OK;
}

bool MemoryCanLink::receive(p1_wire::Frame *frame, uint32_t timeout_ms) {
    if (!frame || cancelled()) return false;
    twai_message_t message{};
    const TickType_t ticks = timeout_ms == 0 ? 0 :
            pdMS_TO_TICKS(timeout_ms) + 1;
    if (twai_receive(&message, ticks) != ESP_OK) return false;
    if (!message.extd || message.rtr ||
        message.identifier != p1_wire::kReplyId ||
        message.data_length_code != 8) {
        bus_chatter_ = true;
        return false;
    }
    frame->id = message.identifier;
    frame->extended = true;
    frame->length = 8;
    for (unsigned i = 0; i < 8; ++i) frame->data[i] = message.data[i];
    return true;
}

bool MemoryCanLink::cancelled() const {
    return cancel_.load() || bus_chatter_;
}

void MemoryCanLink::delay_ms(uint32_t milliseconds) {
    if (milliseconds == 0) return;
    vTaskDelay(pdMS_TO_TICKS(milliseconds) + 1);
}

} // namespace p1_bench
