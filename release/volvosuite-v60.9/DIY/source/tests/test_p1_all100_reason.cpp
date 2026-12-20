// SPDX-License-Identifier: GPL-3.0-only
#include "P1All100RankReason.h"

#include <cassert>
#include <cstring>

int main() {
    using p1_all100_rank::decision_reason;
    using p1_depth::RankReason;
    assert(std::strcmp(decision_reason(RankReason::Stable),
                       "repeatable_leader_unverified") == 0);
    assert(std::strcmp(decision_reason(RankReason::CombinedTop3),
                       "combined_top3_rank_unverified") == 0);
    assert(std::strcmp(decision_reason(RankReason::RestoredSelection),
                       "restored_selection_unverified") == 0);
    assert(std::strcmp(decision_reason(RankReason::InvalidEvidence),
                       "invalid_rank_evidence") == 0);
    assert(std::strcmp(decision_reason(RankReason::PassLeadersDisagree),
                       "combined_leader_outside_pass_top3") == 0);
    assert(std::strcmp(decision_reason(RankReason::PassMarginWeak),
                       "combined_score_tied") == 0);
    assert(std::strcmp(decision_reason(RankReason::BlockDispersionWeak),
                       "leader_runner_block_reversal") == 0);
    assert(std::strcmp(decision_reason(static_cast<RankReason>(255)),
                       "unknown_rank_decision") == 0);
}
