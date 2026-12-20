"""Power-cut model and source gates for isolated P3 same-CEM retest.

The model checks the ordering that makes a fresh scratch run recoverable.
Hardware I2C faults and a complete live search still require bench checks.
"""

from dataclasses import dataclass
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parent.parent
SRC = (ROOT / "main" / "main.cpp").read_text()
MARKER = (ROOT / "main" / "P3Retest.cpp").read_text()
HEADER = (ROOT / "main" / "P3Retest.h").read_text()


@dataclass(frozen=True)
class Slot:
    seq: int = 0
    vin: str = ""
    active: bool = False
    crc_valid: bool = False
    blank: bool = True


def choose(a: Slot, b: Slot) -> Slot | None:
    valid = [s for s in (a, b) if s.crc_valid]
    if valid:
        return max(valid, key=lambda s: s.seq)
    if a.blank or b.blank:
        return None  # inactive, rewritable first-commit fault
    raise ValueError("both marker slots corrupt")


class RetestRecoveryTests(unittest.TestCase):
    def test_fram_map_is_disjoint(self) -> None:
        self.assertIn("SlotA = 0x6000", HEADER)
        self.assertIn("SlotB = 0x6040", HEADER)
        self.assertIn("Base = 0x6100", HEADER)
        self.assertIn("Base + cem::Journal::UsedBytes <= 0x8000", HEADER)
        self.assertIn("kP2JournalEndExclusive = 0x6000", (
            ROOT / "main" / "p2_fram_journal.h").read_text())

    def test_first_marker_cut_is_inactive_and_repairable(self) -> None:
        blank = Slot()
        partial = Slot(seq=1, vin="VIN_A", active=True,
                       crc_valid=False, blank=False)
        for before_crc in (blank, partial):
            self.assertIsNone(choose(before_crc, blank))
        committed = Slot(seq=1, vin="VIN_A", active=True,
                         crc_valid=True, blank=False)
        self.assertEqual(choose(committed, blank), committed)
        self.assertIn("if (!blankA && !blankB) return false", MARKER)
        self.assertIn("activeSlot_ = blankA && !blankB ? 0 : 1", MARKER)

    def test_torn_deactivate_falls_back_to_active(self) -> None:
        active = Slot(1, "VIN_A", True, True, False)
        partial = Slot(2, "VIN_A", False, False, False)
        self.assertTrue(choose(active, partial).active)
        inactive = Slot(2, "VIN_A", False, True, False)
        self.assertFalse(choose(active, inactive).active)

    def test_new_vin_only_after_inactive_marker(self) -> None:
        old = Slot(2, "VIN_A", False, True, False)
        partial_new = Slot(3, "VIN_B", True, False, False)
        self.assertEqual(choose(partial_new, old).vin, "VIN_A")
        new = Slot(3, "VIN_B", True, True, False)
        self.assertEqual(choose(new, old).vin, "VIN_B")
        self.assertIn("hasRecord_ && active_ && strcmp(vin_, vin) != 0", MARKER)

    def test_first_journal_allocation_repair_is_scratch_only(self) -> None:
        self.assertIn("repairTornFirstAllocation", MARKER)
        self.assertIn("if (firstBlank || !otherBlank) return false", MARKER)
        self.assertIn("get32(first + 44) == cem::crc32(first, 44)", MARKER)
        self.assertIn("for (uint16_t address = 2 * cem::Journal::SlotBytes", MARKER)
        self.assertIn("if (byte != 0xFF) return false", MARKER)
        handler = SRC.split("static void respondP3Retest(", 1)[1].split(
            "static void respondP3Restore(", 1)[0]
        self.assertIn("if (!retestStorageReady && !retestMarker.active())", handler)
        self.assertLess(handler.index("!hasAcceptedPin(observed)"),
                        handler.index("retestWindow.repairTornFirstAllocation()"))

    def test_no_main_journal_or_pin_write_in_retest_branch(self) -> None:
        self.assertIn("if (!activeJournal->commit(copy))", SRC)
        self.assertIn("activeJournal = &retestJournal", SRC)
        self.assertIn("if (!retestActive && hasAcceptedPin(currentVin)", SRC)
        step = SRC.split("if (reply.kind == SecurityReply::Positive) {", 1)[1]
        retest = step.split("} else {", 1)[0]
        self.assertNotIn("storeCredential", retest)
        self.assertIn('stopWithState(State::Error, "retest_key_mismatch")', retest)
        self.assertIn("pending.last = retestActive ? candidate", SRC)
        self.assertIn("!cem::rawPinFromIndex(current->last, rawPin)", SRC)
        self.assertIn("if (retestActive) {\n            respondError(command, op, \"restore_retest_first\")", SRC)

    def test_start_restore_commit_order_and_fault_inhibit(self) -> None:
        start = SRC.split("static void respondP3Retest(", 1)[1].split(
            "static void respondP3Restore(", 1)[0]
        restore = SRC.split("static void respondP3Restore(", 1)[1].split(
            "static void respondP3VerifySaved(", 1)[0]
        self.assertLess(start.index("retestJournal.commit(reset)"),
                        start.index("retestMarker.set(observed, true)"))
        self.assertLess(start.index("retestMarker.set(observed, true)"),
                        start.index("running = current != nullptr"))
        self.assertLess(restore.index("saveRecord(stopped)"),
                        restore.index("retestMarker.set(retestMarker.vin(), false)"))
        self.assertIn("scratch_marker_and_disarm_failed", start)
        self.assertIn("scratch_marker_and_disarm_failed", restore)
        self.assertIn("State::Stopped : State::Error", restore)

    def test_usb_pin_no_boot_ble_still_button_and_secure(self) -> None:
        self.assertIn("command.origin == Origin::Ble && commandNeedsButton(op) && !unlocked()", SRC)
        self.assertIn("command.origin == Origin::Ble && commandNeedsButton(op) &&", SRC)
        self.assertIn("!secureBle(command.connection)", SRC)
        self.assertIn("platform == Platform::P3 && command.origin == Origin::Ftdi", SRC)
        self.assertIn("platform != Platform::P3 && !unlocked()", SRC)
        self.assertIn("if (command.origin != Origin::Usb)", SRC)


if __name__ == "__main__":
    unittest.main()
