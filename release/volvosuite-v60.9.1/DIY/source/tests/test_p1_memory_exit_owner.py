"""Guard the one-owner FF C8 rule for the firmware P1 memory workflow."""

from pathlib import Path
import unittest


MAIN = Path(__file__).resolve().parents[1] / "main" / "main.cpp"


class P1MemoryExitOwnerTests(unittest.TestCase):
    def test_firmware_memory_transfer_does_not_send_exit_before_shared_stop(self):
        source = MAIN.read_text(encoding="utf-8")
        self.assertNotIn("p1Transfer->exit_mode(", source)
        close = source.split("static p1_bench::StopResult closeP1Transfer()", 1)[1]
        close = close.split("static p1_bench::StopResult clearP1Session()", 1)[0]
        self.assertIn("p1_bench::stop_checked()", close)


if __name__ == "__main__":
    unittest.main()
