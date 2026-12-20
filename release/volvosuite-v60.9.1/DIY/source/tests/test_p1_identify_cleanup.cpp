// SPDX-License-Identifier: GPL-3.0-only
#include "../main/p2_bench.hpp"

int main() {
    using p2_bench::IdentifyCode;
    using p2_bench::identify_failure_after_cleanup;
    // A failed exit ACK is surfaced independently; successful local teardown
    // must preserve the actual reason Identify could not reach the CEM.
    if (identify_failure_after_cleanup(IdentifyCode::NoValidReply, false) !=
        IdentifyCode::NoValidReply) return 1;
    if (identify_failure_after_cleanup(IdentifyCode::CanTransmitFailed, false) !=
        IdentifyCode::CanTransmitFailed) return 2;
    if (identify_failure_after_cleanup(IdentifyCode::LivePartMismatch, false) !=
        IdentifyCode::LivePartMismatch) return 3;
    if (identify_failure_after_cleanup(IdentifyCode::NoValidReply, true) !=
        IdentifyCode::TransportReleaseFailed) return 4;
}
