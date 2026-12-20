// SPDX-License-Identifier: GPL-3.0-only
// Host policy tests; no ESP, serial port, FRAM, or CEM required.
#include <cstdio>
#include "SearchMode.h"

namespace {
int failures = 0;

void expect(bool condition, const char *message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

void test_auto_cohorts() {
    cem::P3AutoPacing pacing;
    cem::SearchMode active = cem::SearchMode::Safe;
    for (unsigned i = 0; i < 63; ++i)
        active = pacing.exactRejection(active);
    expect(active == cem::SearchMode::Safe,
           "Safe stays active until 64 exact clean rejects");
    active = pacing.exactRejection(active);
    expect(active == cem::SearchMode::Fast && pacing.clean == 0,
           "the 64th Safe rejection selects Fast");
    for (unsigned i = 0; i < 63; ++i)
        active = pacing.exactRejection(active);
    expect(active == cem::SearchMode::Fast,
           "Fast requires its own 64 exact clean rejects");
    active = pacing.exactRejection(active);
    expect(active == cem::SearchMode::Turbo,
           "the 64th Fast rejection selects Turbo");
}

void test_fault_caps_and_reset() {
    cem::P3AutoPacing pacing;
    cem::SearchMode active = cem::SearchMode::Turbo;
    active = pacing.busFault(active);
    expect(active == cem::SearchMode::Fast &&
           pacing.ceiling == cem::SearchMode::Fast,
           "Turbo fault steps down to Fast");
    for (unsigned i = 0; i < 128; ++i)
        active = pacing.exactRejection(active);
    expect(active == cem::SearchMode::Fast,
           "failed Turbo is not promoted again during this run");
    active = pacing.busFault(active);
    expect(active == cem::SearchMode::Safe &&
           pacing.ceiling == cem::SearchMode::Safe,
           "Fast fault steps down to Safe");
    for (unsigned i = 0; i < 128; ++i)
        active = pacing.exactRejection(active);
    expect(active == cem::SearchMode::Safe,
           "failed Fast is not promoted again during this run");
    pacing.reset();
    expect(pacing.clean == 0 && pacing.ceiling == cem::SearchMode::Turbo,
           "new physical unit starts a fresh bounded calibration");
}

void test_request_and_exact_candidate() {
    expect(cem::p3PacingFromStored(0) == cem::P3PacingRequest::Auto &&
           cem::p3PacingFromStored(1) == cem::P3PacingRequest::Safe &&
           cem::p3PacingFromStored(2) == cem::P3PacingRequest::Manual,
           "requested policy has stable NVS values");
    expect(cem::checkpointWindow(cem::SearchMode::Safe) == 1 &&
           cem::checkpointWindow(cem::SearchMode::Turbo) == 16,
           "Safe and Turbo retain their existing FRAM window sizes");
    cem::Record record;
    record.state = cem::State::InFlight;
    record.next = 1024;
    record.inFlight = 1024;
    expect(cem::advanceAfterRejection(record, 1024) &&
           record.next == 1025 && record.last == 1024 &&
           record.inFlight == cem::NoIndex,
           "only the exact rejected candidate advances the journal record");
}
}

int main() {
    test_auto_cohorts();
    test_fault_caps_and_reset();
    test_request_and_exact_candidate();
    if (failures) return 1;
    std::puts("P3 auto pacing policy: OK");
    return 0;
}
