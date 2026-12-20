"""Guard P1DepthSearch.cpp against copied screening scores and false Safe rank throttling."""

# SPDX-License-Identifier: GPL-3.0-only

from pathlib import Path
import unittest


MAIN_DIR = Path(__file__).resolve().parents[1] / "main"


class P1V57TournamentGuardTests(unittest.TestCase):
    def test_rank_position_never_copies_screening_scores_into_finalist_blocks(self):
        search_cpp = (MAIN_DIR / "P1DepthSearch.cpp").read_text(encoding="utf-8")
        rank_pos = search_cpp.split("bool rank_position(", 1)[1].split(
            "bool rank_with_safe_fallback(", 1
        )[0]
        self.assertNotIn("group == 2 ? 0u : 2u", rank_pos)
        self.assertIn("EliminatedScoreRaw", rank_pos)
        self.assertIn("EliminatedScoreUs", rank_pos)
        self.assertIn("decide_tournament(evidence)", rank_pos)

    def test_transport_clean_v57_rank_does_not_throttle_to_safe_on_near_ties(self):
        search_cpp = (MAIN_DIR / "P1DepthSearch.cpp").read_text(encoding="utf-8")
        fallback = search_cpp.split("bool rank_with_safe_fallback(", 1)[1].split(
            "p1_beam::Plan initial_beam_plan(", 1
        )[0]
        self.assertIn(
            "use_legacy_400k_rank() && p1_depth::needsSafeRankRetry(*decision)",
            fallback,
        )


if __name__ == "__main__":
    unittest.main()
