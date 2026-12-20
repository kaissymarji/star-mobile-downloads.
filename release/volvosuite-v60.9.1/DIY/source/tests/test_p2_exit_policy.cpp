// SPDX-License-Identifier: GPL-3.0-only
#include "P2ExitPolicy.h"

using namespace p2_exit;

constexpr Observation first_success{true, true, false, false, true, true};
static_assert(decide(first_success, 0) == Decision::Delivered,
              "stop after the first CAN-ACKed FF C8");
constexpr Observation failed_attempt{true, false, true, false, true, true};
static_assert(decide(failed_attempt, 0) == Decision::Retry,
              "an unconfirmed single-shot may retry within budget");
static_assert(decide(first_success, 1) == Decision::Delivered,
              "later confirmed success ends a bounded retry sequence");
static_assert(decide(failed_attempt, MaxAttempts - 1) == Decision::Fault,
              "the retry budget is finite");
constexpr Observation bus_off{true, false, true, true, false, true};
static_assert(decide(bus_off, 0) == Decision::Fault,
              "bus-off cannot be retried as a healthy exit");
constexpr Observation older_tx_pending{true, true, false, false, true, false};
static_assert(decide(older_tx_pending, 0) == Decision::Fault,
              "a TX-success with another queued frame is ambiguous");
constexpr Observation ambiguous_alerts{true, true, true, false, true, true};
static_assert(decide(ambiguous_alerts, 0) == Decision::Fault,
              "simultaneous success/failure alerts cannot prove FF C8");
constexpr Observation not_queued{false, true, false, false, true, true};
static_assert(decide(not_queued, 0) == Decision::Retry,
              "a stale success alert never validates an unqueued exit");

int main() { return 0; }
