// SPDX-License-Identifier: GPL-3.0-only
// Host-side behavioral checks. No ESP-IDF headers, serial port, or CEM needed.
#include <cstdio>
#include "P2Pacing.h"
#include "P2SearchApp.h"
#include "P2CaptureRecovery.h"
#include "RollingRate.h"

namespace {
int failures = 0;

void expect(bool condition, const char *message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

p2_bench::TrialExchange capture_fault(uint8_t reply_status = 0xFF) {
    p2_bench::TrialExchange trial{};
    trial.error = p2_bench::TrialError::CaptureUnavailable;
    trial.capture_fault = p2_bench::CaptureFault::Timeout;
    trial.paired_reply = reply_status != 0xFF;
    trial.reply_status = reply_status;
    return trial;
}

p2_bench::TrialExchange valid_trial(uint8_t reply_status = 0x02) {
    p2_bench::TrialExchange trial{};
    trial.error = p2_bench::TrialError::None;
    trial.paired_reply = true;
    trial.reply_status = reply_status;
    trial.capture_complete = true;
    trial.gap_valid = true;
    trial.gap_us = 100;
    return trial;
}

void test_pacing_policy() {
    expect(p2_pacing::canSelectTier(2, 0, false),
           "an idle Turbo request waits for live calibration");
    expect(p2_pacing::canSelectTier(1, 1, true),
           "a running worker may switch to a calibrated Fast tier");
    expect(p2_pacing::canSelectTier(-1, 0, true),
           "a running worker may return to Auto after a fallback");
    expect(!p2_pacing::canSelectTier(2, 1, true),
           "a running worker cannot rearm an unvalidated Turbo tier");
    expect(p2_pacing::spacingUs(true, 0) == p2_pacing::SafeSpacingUs,
           "profile keeps Safe spacing with Fast brute selected");
    expect(p2_pacing::spacingUs(true, 1) == p2_pacing::SafeSpacingUs,
           "rank keeps Safe spacing with Fast brute selected");
    expect(p2_pacing::spacingUs(true, 2) == p2_pacing::FastSpacingUs,
           "brute engages Fast without stopping at a phase boundary");
    expect(p2_pacing::spacingUs(true, 3) == p2_pacing::SafeSpacingUs,
           "PIN verification returns to Safe spacing");
    expect(p2_pacing::spacingUs(false, 2) == p2_pacing::SafeSpacingUs,
           "a failed calibration leaves brute at Safe spacing");
    expect(p2_pacing::SafeSpacingUs == 2500 &&
           p2_pacing::LegacySafeSpacingUs == 10000,
           "v60.3 Safe spacing removes artificial 10 ms tick throttle");
    expect(p2_pacing::rankSpacingUs(0) == p2_pacing::SafeSpacingUs &&
           p2_pacing::rankRmtIdleNs(0) == p2_pacing::SafeRmtIdleNs,
           "Safe rank tier uses 2.5 ms spacing and 2.0 ms RMT idle");
    expect(p2_pacing::rankSpacingUs(1) == p2_pacing::FastRankSpacingUs &&
           p2_pacing::rankRmtIdleNs(1) == p2_pacing::FastRmtIdleNs,
           "Fast rank tier engages 350 us spacing and 1.0 ms RMT idle");
    expect(p2_pacing::rankSpacingUs(2) == p2_pacing::TurboSpacingUs &&
           p2_pacing::rankRmtIdleNs(2) == p2_pacing::TurboRmtIdleNs,
           "Turbo rank tier engages 0 us spacing and 0.5 ms RMT idle");
    expect(p2_pacing::FastCanOnlySpacingUs == 800 &&
           p2_pacing::TurboCanOnlySpacingUs == 350 &&
           p2_pacing::UltraCanOnlySpacingUs == 0,
           "Brute CAN-only pacing tiers match calibrated 800/350/0 us thresholds");
    expect(p2_pacing::MediumRankSpacingUs == 50 &&
           p2_pacing::MediumRmtIdleNs == 750000,
           "Wide-gap Rank intermediate pacing tier uses 50 us spacing and 750 us RMT idle");
}

void test_terminal_release_policy() {
    p2::Checkpoint saved{};
    saved.stage = p2::CheckpointStage::Complete;
    saved.terminalStatus = p2::ResultStatus::Verified;
    saved.sessionId = 17;
    expect(p2_app::checkpoint_release_unconfirmed(saved),
           "a modern Verified record without release confirmation is unconfirmed");
    saved.releaseVerified = true;
    expect(!p2_app::checkpoint_release_unconfirmed(saved),
           "the checked release commit makes Verified publishable");
    saved.releaseVerified = false;
    saved.sessionId = 0;
    expect(!p2_app::checkpoint_release_unconfirmed(saved),
           "legacy verified records retain their compatibility rule");
    saved.sessionId = 17;
    saved.terminalStatus = p2::ResultStatus::Exhausted;
    expect(!p2_app::checkpoint_release_unconfirmed(saved),
           "non-PIN terminal results are unaffected");
}

void test_final_elapsed_binding() {
    p2::Checkpoint saved{};
    p2::ModuleBinding expected{};
    expected.identity[0] = 'M';
    expected.livePart = 12345678;
    expected.sessionId = 17;
    expected.profileId[0] = 'P';
    expected.manualCemType = true;
    expected.manualShuffle = true;
    expected.connectionMode = p2::ConnectionMode::Obd2;
    saved.magic = p2::kP2LCheckpointMagic;
    saved.configFingerprint = 6789;
    saved.moduleIdentity = expected.identity;
    saved.livePart = expected.livePart;
    saved.sessionId = expected.sessionId;
    saved.profileId = expected.profileId;
    saved.manualCemType = expected.manualCemType;
    saved.shuffle = p2::kP2LShuffle;
    saved.manualShuffle = expected.manualShuffle;
    saved.connectionMode = expected.connectionMode;
    const auto match = [&]() {
        return p2_app::checkpoint_matches_elapsed_binding(saved, expected,
            p2::kP2LCheckpointMagic, 6789, p2::kP2LShuffle);
    };
    expect(match(), "terminal elapsed update accepts its exact run tuple");
    saved.configFingerprint++;
    expect(!match(), "terminal elapsed rejects a different profile fingerprint");
    saved.configFingerprint--;
    saved.shuffle = p2::Shuffle{{0, 1, 2, 3, 4, 5}};
    expect(!match(), "terminal elapsed rejects another byte order");
    saved.shuffle = p2::kP2LShuffle;
    saved.manualShuffle = false;
    expect(!match(), "terminal elapsed rejects another shuffle source");
    saved.manualShuffle = true;
    saved.connectionMode = p2::ConnectionMode::Bench;
    expect(!match(), "terminal elapsed rejects another connection mode");
    saved.connectionMode = expected.connectionMode;
    saved.moduleIdentity[0] = 'X';
    expect(!match(), "terminal elapsed rejects another physical token");
    saved.moduleIdentity = expected.identity;
    saved.sessionId++;
    expect(!match(), "terminal elapsed rejects another session");
}

void test_capture_retry() {
    using p2_bench::CaptureFault;
    using p2_bench::TrialError;
    int calls = 0;
    int resets = 0;
    auto recovered = p2_capture::with_one_retry(
        [&]() { return ++calls == 1 ? capture_fault(0x02) : valid_trial(); },
        [&]() { ++resets; return true; });
    expect(calls == 2 && resets == 1 && recovered.error == TrialError::None &&
           recovered.capture_retries == 1 &&
           recovered.first_capture_fault == CaptureFault::Timeout,
           "one RMT capture fault retries the same trial once");

    calls = resets = 0;
    auto ambiguous = p2_capture::with_one_retry(
        [&]() { return ++calls == 1 ? capture_fault(0) : valid_trial(); },
        [&]() { ++resets; return true; });
    expect(calls == 2 && resets == 1 &&
           ambiguous.error == TrialError::CaptureUnavailable &&
           ambiguous.capture_fault == CaptureFault::AcceptanceAmbiguous,
           "an accepted first reply cannot become a rejected PIN after retry");

    calls = resets = 0;
    auto reset_failed = p2_capture::with_one_retry(
        [&]() { ++calls; return capture_fault(0x02); },
        [&]() { ++resets; return false; });
    expect(calls == 1 && resets == 1 &&
           reset_failed.error == TrialError::CaptureUnavailable &&
           reset_failed.capture_fault == CaptureFault::Reset,
           "a failed RMT reset does not transmit another candidate");

    calls = resets = 0;
    auto unknown = p2_capture::with_one_retry(
        [&]() { ++calls; return capture_fault(0x01); },
        [&]() { ++resets; return true; });
    expect(calls == 1 && resets == 0 &&
           p2_bench::unexpected_unlock_status(unknown) &&
           unknown.reply_status == 0x01,
           "unknown paired status stops a bounded capture preflight without retry");
    expect(!p2_bench::unexpected_unlock_status(valid_trial()) &&
           !p2_bench::unexpected_unlock_status(valid_trial(0x00)),
           "known accepted and rejected statuses remain eligible for preflight");
    auto cem_l_reject = valid_trial(0xFF);
    expect(p2_bench::is_canonical_p2_reject(cem_l_reject) &&
           !p2_bench::unexpected_unlock_status(cem_l_reject),
           "paired CEM-L FF with zero tail is a rejection, not identity loss");
    cem_l_reject.reply.data[7] = 1;
    expect(!p2_bench::is_canonical_p2_reject(cem_l_reject) &&
           p2_bench::unexpected_unlock_status(cem_l_reject),
           "nonzero FF tail remains an unexpected reply");

    calls = resets = 0;
    auto can_timeout = p2_capture::with_one_retry(
        [&]() {
            ++calls;
            p2_bench::TrialExchange trial{};
            trial.error = TrialError::ReplyTimeout;
            return trial;
        },
        [&]() { ++resets; return true; });
    expect(calls == 1 && resets == 0 &&
           can_timeout.error == TrialError::ReplyTimeout,
           "a missing CAN reply is not mistaken for an RMT retry");
}

void test_rolling_rate() {
    RollingRate3s rate;
    expect(rate.observe(0, 0) == 0, "rate needs two timed samples");
    expect(rate.observe(1000000, 1000) == 1000,
           "rate measures the current attempts per second");
    rate.observe(2000000, 2000);
    rate.observe(3000000, 3000);
    expect(rate.observe(4000000, 5000) == 1333,
           "the three-second rate reflects a faster recent phase");
    rate.reset();
    expect(rate.observe(4100000, 5000) == 0,
           "a phase boundary clears the previous pace");
    expect(rate.observe(5100000, 6100) == 1100,
           "new phase rate uses only new phase attempts");
    expect(rate.rate(8300000) == 0,
           "a stalled worker cannot advertise a stale rate");
}
} // namespace

int main() {
    test_pacing_policy();
    test_terminal_release_policy();
    test_final_elapsed_binding();
    test_capture_retry();
    test_rolling_rate();
    if (failures) return 1;
    std::puts("P2 pacing and capture recovery: OK");
    return 0;
}
