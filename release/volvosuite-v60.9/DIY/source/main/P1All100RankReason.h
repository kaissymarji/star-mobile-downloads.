// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1DepthPolicy.h"

namespace p1_all100_rank {

// A bounded rank is diagnostic evidence, never a verified PIN. Preserve the
// actual decision cause so noisy blocks are not mistaken for pass disagreement.
constexpr const char *decision_reason(p1_depth::RankReason reason) {
    switch (reason) {
        case p1_depth::RankReason::Stable:
            return "repeatable_leader_unverified";
        case p1_depth::RankReason::CombinedTop3:
            return "combined_top3_rank_unverified";
        case p1_depth::RankReason::RestoredSelection:
            return "restored_selection_unverified";
        case p1_depth::RankReason::InvalidEvidence:
            return "invalid_rank_evidence";
        case p1_depth::RankReason::PassLeadersDisagree:
            return "combined_leader_outside_pass_top3";
        case p1_depth::RankReason::PassMarginWeak:
            return "combined_score_tied";
        case p1_depth::RankReason::BlockDispersionWeak:
            return "leader_runner_block_reversal";
    }
    return "unknown_rank_decision";
}

} // namespace p1_all100_rank
