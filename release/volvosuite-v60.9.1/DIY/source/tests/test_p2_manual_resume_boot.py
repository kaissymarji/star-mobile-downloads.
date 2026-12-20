"""Guard the P2 same-module confirmation boundary in embedded USB routing.

main.cpp depends on ESP-IDF and cannot run in the host unit harness. These
source assertions cover the boot/command wiring that a pure search test cannot.
"""

from pathlib import Path
import re
import unittest


MAIN = (Path(__file__).resolve().parents[1] / "main" / "main.cpp")
APP = (Path(__file__).resolve().parents[1] / "main" / "P2SearchApp.cpp")


class P2ManualResumeBootTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.main = MAIN.read_text(encoding="utf-8")
        cls.app = APP.read_text(encoding="utf-8")

    def test_legacy_nvs_arm_cannot_start_a_worker_on_boot(self) -> None:
        boot = self.main.split('extern "C" void app_main(void) {', 1)[1]
        boot = boot.split("framDriverReady = fram.begin();", 1)[0]
        self.assertIn('nvs_get_u8(cfgNvs, "p2_auto", &value)', boot)
        self.assertNotIn("p2AutoResumeArmed = true", boot)
        self.assertNotIn("p2_app::start(", boot)
        self.assertNotIn("setP2AutoResume(", boot)  # Preserve NVS on boot.
        self.assertNotIn("maybeAutoResumeP2(", self.main)
        self.assertNotRegex(self.main, r"setP2AutoResume\s*\(\s*true")

    def test_explicit_resume_still_checks_same_module_and_live_part(self) -> None:
        route = self.main.split('if (strcmp(op, "p2start") == 0', 1)[1]
        route = route.split('if (strcmp(op, "p2reveal") == 0', 1)[0]
        self.assertIn('strcmp(op, "p2resume") == 0', route)
        self.assertIn("parseP2SameCemConfirmation(command.json)", route)
        self.assertIn("p2_app::start(", route)
        self.assertIn("setP2AutoResume(false)", route)
        self.assertLess(route.index("setP2AutoResume(false)"),
                        route.index("p2_app::start("))
        disarm_failure = route.split("if (!setP2AutoResume(false))", 1)[1]
        disarm_failure = disarm_failure.split("if (replace)", 1)[0]
        self.assertNotIn("request_stop", disarm_failure)
        self.assertIn("if (!confirm_same_cem) return StartCode::ConfirmationRequired;",
                      self.app)
        self.assertIn("checkpoint.moduleIdentity != identity_from(module)",
                      self.app)
        self.assertIn("checkpoint.livePart != identity.part", self.app)

    def test_status_exposes_confirmation_without_poisoning_error(self) -> None:
        status = self.main.split("static void buildP2Status(", 1)[1]
        status = status.split("static void buildP1AltStatus(", 1)[0]
        self.assertIn("autoResumeRequiresConfirmation = checkpointResumable &&",
                      status)
        self.assertEqual(status.count('\\"autoResumeRequiresConfirmation\\"'), 2)
        self.assertNotIn("p2_auto_confirmation_required", status)


    def test_fresh_profile_capability_is_distinct_from_legacy_checkpoint(self) -> None:
        status = self.main.split("static void buildP2Status(", 1)[1]
        status = status.split("static void buildP1AltStatus(", 1)[0]
        identify = self.main.split('if (strcmp(op, "p2identify") == 0)', 1)[1]
        identify = identify.split('if (strcmp(op, "p2timing") == 0)', 1)[0]
        for response in (status, identify):
            for field in ("freshProfileId", "freshProfileSchema",
                          "freshProfileFingerprint"):
                self.assertIn(field, response)
            self.assertIn("p2::kP2ProfileId", response)
            self.assertIn("p2::kP2ProfileSchema", response)
            self.assertIn("p2::checkpoint_fingerprint(", response)
            self.assertIn("rank_profile_config(p2::RankProfile::Standard)", response)
        self.assertIn("p2::rank_profile_legacy(statusProfile)", status)
        self.assertIn("p2::rank_profile_legacy(offered_profile)", identify)


if __name__ == "__main__":
    unittest.main()
