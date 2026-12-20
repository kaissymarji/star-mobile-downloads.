"""Guard P1 depth Resume before the dispatcher can touch CAN or launch work."""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[3]
MAIN = (ROOT / "DIY" / "source" / "main" / "main.cpp").read_text(
    encoding="utf-8")


class DepthResumeDispatchTests(unittest.TestCase):
    def test_branch_start_and_resume_require_confirmation_before_bus_or_worker(self):
        branch = MAIN.split('if (strcmp(op, "p1depthbranchstart")', 1)[1]
        branch = branch.split("const bool direct_search_op", 1)[0]
        gate = branch.index("p1_depth_resume::check(true,")
        self.assertIn("parseP2SameCemConfirmation(command.json)",
                      branch[gate:gate + 200])
        self.assertIn("selected.expected_part", branch[gate:gate + 200])
        self.assertLess(gate, branch.index("clearP1Session()"))
        self.assertLess(gate, branch.index("p1_depth_app::resume_branch("))
        self.assertIn("return;", branch[gate:branch.index("clearP1Session()")])

    def test_depth_resume_rejects_before_bus_or_worker(self):
        depth = MAIN.split('if (strcmp(op, "p1depthstart")', 1)[1]
        depth = depth.split('if (strcmp(op, "p1depthstatus")', 1)[0]
        gate = depth.index("p1_depth_resume::check(resume,")
        self.assertIn("parseP2SameCemConfirmation(command.json)",
                      depth[gate:gate + 200])
        self.assertIn("config.expected_part", depth[gate:gate + 200])
        self.assertLess(gate, depth.index("clearP1Session()"))
        self.assertLess(gate, depth.index("p1_depth_app::resume("))
        self.assertIn("return;", depth[gate:depth.index("clearP1Session()")])

    def test_both_monitor_flows_send_confirmation(self):
        for source in ("EspMonitorDialog.cs", "monitor/P1Monitor.cs"):
            with self.subTest(source=source):
                text = (ROOT / "source" / source).read_text(encoding="utf-8")
                self.assertIn('command.Add("confirm", true);', text)


if __name__ == "__main__":
    unittest.main()
