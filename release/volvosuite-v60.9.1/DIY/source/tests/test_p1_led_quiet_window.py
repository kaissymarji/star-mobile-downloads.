"""Guard the P1 rank timing path from concurrent RGB RMT transmissions."""

from pathlib import Path


ROOT = Path(__file__).resolve().parents[1] / "main"
worker = (ROOT / "P1DepthSearch.cpp").read_text(encoding="utf-8")
main = (ROOT / "main.cpp").read_text(encoding="utf-8")

trial = worker.split("TrialResult timed_trial(", 1)[1].split(
    "bool matched_pair(", 1
)[0]
rank = worker.split("TrialResult rank_block(", 1)[1].split(
    "bool quantize(", 1
)[0]

assert "led_tick" not in trial
assert rank.index("for (unsigned j = 0; j < 4; ++j)") < rank.index(
    "values[duo] ="
) < rank.index("if (led_tick) led_tick();")
assert "if (!p1_depth_app::running()) ledUpdate();" in main
