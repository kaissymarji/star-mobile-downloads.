"""Guard all P1 rankers against bounded 1,000-attempt bit-stuffing filler loops."""

# SPDX-License-Identifier: GPL-3.0-only

from pathlib import Path
import re
import unittest


MAIN_DIR = Path(__file__).resolve().parents[1] / "main"


class P1MatchedFillerGuardTests(unittest.TestCase):
    def test_no_raw_1000_attempt_filler_loops_remain_in_firmware_rankers(self):
        rankers = [
            "P1DepthSearch.cpp",
            "P1B3PreorderPolicy.h",
            "P1All100Rank.cpp",
            "P1AdaptiveRank.cpp",
            "P1PacingPilot.cpp",
            "P1PairRank.cpp",
            "P1PairHoldout.cpp",
            "p1_alt_rank.hpp",
            "main.cpp",
        ]
        bounded_loop = re.compile(r"for\s*\(\s*unsigned\s+(?:tries|attempt)\s*=\s*0\s*;\s*(?:tries|attempt)\s*<\s*(?:500|1000)\s*;")
        for fname in rankers:
            with self.subTest(file=fname):
                text = (MAIN_DIR / fname).read_text(encoding="utf-8")
                self.assertIn("P1MatchedFiller.h", text)
                self.assertIsNone(
                    bounded_loop.search(text),
                    f"Bounded 500/1000-attempt filler loop still present in {fname}",
                )

    def test_auto_pacing_uses_fast_250us_for_rmt_rank_and_disarms_turbo_on_retry(self):
        search_cpp = (MAIN_DIR / "P1DepthSearch.cpp").read_text(encoding="utf-8")
        preflight = search_cpp.split("bool preflight(", 1)[1].split("bool calibrate_sweep(", 1)[0]
        self.assertIn("config.rank_pacing == RankPacing::Turbo;", preflight)
        self.assertNotIn("config.rank_pacing == RankPacing::Auto", preflight)
        fallback = search_cpp.split("bool rank_with_safe_fallback(", 1)[1].split("p1_beam::Plan initial_beam_plan(", 1)[0]
        self.assertIn("turbo_rank_usable = false;", fallback)


if __name__ == "__main__":
    unittest.main()
