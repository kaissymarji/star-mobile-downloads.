"""Prove the embedded GPL HC12 loader matches the checked P1 V200 HEX source."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import unittest


SOURCE = Path(__file__).resolve().parents[1]
GENERATOR = SOURCE / "tools" / "generate_p1_loader.py"
spec = importlib.util.spec_from_file_location("generate_p1_loader", GENERATOR)
assert spec and spec.loader
loader = importlib.util.module_from_spec(spec)
spec.loader.exec_module(loader)


class LoaderSourceTests(unittest.TestCase):
    def test_checked_source_and_generated_header_match(self) -> None:
        records = loader.records_from_checked_hex()
        self.assertEqual(len(records), 64)
        self.assertEqual(sum(len(data) for _, data in records), 2034)
        records_9x = loader.records_from_checked_hex(
            loader.SOURCE_HCS12X, loader.EXPECTED_HCS12X_SHA256, 66, 2094)
        self.assertEqual(len(records_9x), 66)
        self.assertEqual(sum(len(data) for _, data in records_9x), 2094)
        self.assertEqual(loader.TARGET.read_text(encoding="utf-8"),
                         loader.render(records, records_9x))


if __name__ == "__main__":
    unittest.main()
