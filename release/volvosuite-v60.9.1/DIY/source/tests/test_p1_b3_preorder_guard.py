"""Guard P1DepthSearch.cpp so failed B3 timing or module checks never enter sweep."""

# SPDX-License-Identifier: GPL-3.0-only

from pathlib import Path
import re
import unittest


MAIN_DIR = Path(__file__).resolve().parents[1] / "main"
SEARCH_CPP = (MAIN_DIR / "P1DepthSearch.cpp").read_text(encoding="utf-8")
POLICY_H = (MAIN_DIR / "P1B3PreorderPolicy.h").read_text(encoding="utf-8")


class P1B3PreorderFailClosedGuardTests(unittest.TestCase):
    def test_no_found_or_cancel_only_else_branch_in_run_tree(self):
        run_tree = SEARCH_CPP.split("bool run_tree(", 1)[1].split("void run()", 1)[0]
        self.assertNotIn(
            "else if (pending == State::Found",
            run_tree,
            "run_tree must never ignore non-Found/non-cancel B3 failures",
        )

    def test_both_sweep_depth3_transitions_gate_on_preorder_tree_b3_or_fail(self):
        run_tree = SEARCH_CPP.split("bool run_tree(", 1)[1].split("void run()", 1)[0]
        calls = list(re.finditer(
            r"if\s*\(\s*!preorder_tree_b3_or_fail\(\s*record,\s*part,\s*shuffle,\s*next\s*\)\s*\)\s*return\s+false\s*;",
            run_tree,
        ))
        self.assertEqual(
            len(calls),
            2,
            "Expected fail-closed preorder_tree_b3_or_fail gate at both RankB2->SweepDepth3 and after_sweep->SweepDepth3",
        )
        # First call must precede first tree_store.save(next); second call must precede second tree_store.save(next)
        saves = [m.start() for m in re.finditer(r"tree_store\.save\(next\)", run_tree)]
        self.assertEqual(len(saves), 2)
        self.assertLess(calls[0].end(), saves[0])
        self.assertLess(calls[1].end(), saves[1])

    def test_preorder_timed_trial_does_not_suppress_faults_via_allow_fallback(self):
        helper = SEARCH_CPP.split("bool preorder_tree_b3_or_fail(", 1)[1]
        helper = helper.split("bool probe_b0_shuffle_snr(", 1)[0]
        self.assertIn("timed_trial(pin, shuffle, part, ticks_out, spacing_us)",
                      " ".join(helper.split()))
        self.assertNotIn("spacing_us, true", helper)
        self.assertIn("ensure_fault_set();", POLICY_H)
        self.assertIn("if (!check_same_part()) return false;", POLICY_H)


if __name__ == "__main__":
    unittest.main()
