// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace p1_depth_resume {

enum class Decision : uint8_t {
    Allow,
    ConfirmationRequired,
    LivePartRequired,
};

// A saved session can only be resumed after the operator confirms that the
// same physical CEM is connected and supplies its previously identified part.
// The worker still performs a fresh electronic Identify before any PIN trial.
constexpr Decision check(bool resume, bool confirmed, uint32_t expected_part) {
    if (!resume) return Decision::Allow;
    if (!confirmed) return Decision::ConfirmationRequired;
    return expected_part ? Decision::Allow : Decision::LivePartRequired;
}

} // namespace p1_depth_resume
