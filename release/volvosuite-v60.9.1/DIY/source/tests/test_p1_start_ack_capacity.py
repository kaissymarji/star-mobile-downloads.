"""Guard the response-size regression that once orphaned a running P1 worker."""

# SPDX-License-Identifier: GPL-3.0-only

import ast
import pathlib
import re
import unittest


SOURCE = (pathlib.Path(__file__).resolve().parents[1] / "main" / "main.cpp").read_text()
FORMAT = re.compile(
    r'(?:std::)?snprintf\(response, sizeof\(response\),\s*'
    r'((?:"(?:\\.|[^"\\])*"\s*)+)'
)
SPEC = re.compile(r"%(?:[-+0 #]*\d*(?:\.\d+)?[hlLzjt]*[a-zA-Z])")
STRING = re.compile(r'"(?:\\.|[^"\\])*"')


def format_bound(error_name, widths):
    marker = SOURCE.index(error_name)
    start = SOURCE.rfind("char response[", 0, marker)
    capacity = int(re.match(r"char response\[(\d+)\]", SOURCE[start:]).group(1))
    match = FORMAT.search(SOURCE[start:marker])
    assert match is not None, error_name
    fmt = "".join(ast.literal_eval(s) for s in STRING.findall(match.group(1)))
    specs = SPEC.findall(fmt)
    assert len(specs) == len(widths), (error_name, specs)
    return capacity, len(SPEC.sub("", fmt)) + sum(widths)


class StartAcknowledgementCapacityTests(unittest.TestCase):
    def test_all_post_start_replies_fit_maximum_fields(self):
        # Widths include a 17-character label and 10-digit uint32 session.
        cases = {
            "p1_branch_start_overflow": [
                14, 10, 17, 10, 12, 10, 10, 16, 10, 3, 3, 3, 3
            ],
            "p1_depth_start_overflow": [
                13, 10, 17, 17, 5, 10, 10, 11, 10, 5, 5
            ],
            "p1_adaptive_start_overflow": [10, 17, 6, 4],
            "p1_all100_start_overflow": [
                10, 12, 17, 17, 12, 3, 4, 4, 6, 4
            ],
            "p1_pace_start_overflow": [10, 17, 3, 4, 3, 3, 5, 3],
            "p1_prefix_start_overflow": [10, 17, 7, 7, 5],
        }
        for error, widths in cases.items():
            with self.subTest(error=error):
                capacity, maximum = format_bound(error, widths)
                self.assertLess(maximum, capacity)

    def test_all100_status_and_five_row_page_fit_status_capacity(self):
        capacity = int(re.search(
            r"StatusJsonCapacity = (\d+)", SOURCE
        ).group(1))
        status = SOURCE[SOURCE.index('if (strcmp(op, "p1all100stat") == 0)'):]
        match = FORMAT.search(status)
        fmt = "".join(ast.literal_eval(s) for s in STRING.findall(match.group(1)))
        specs = SPEC.findall(fmt)
        # Every bounded string is shorter than 47 bytes; uint32 fits 10
        # digits and measured timing values fit comfortably in 20 columns.
        status_max = len(SPEC.sub("", fmt)) + sum(
            47 if spec == "%s" else 20 if spec == "%.5f" else 10
            for spec in specs
        )
        self.assertLess(status_max, capacity)

        # Five candidate rows are returned per page. This bound includes
        # generous 20-column floats for all five timing values in each row.
        page_max = 199 + 5 * (79 + 1 + 3 + 3 + 3 + 5 * 20) + 13
        self.assertLess(page_max, capacity)

    def test_lost_ack_can_discover_session_without_control(self):
        dispatch = SOURCE.index('if (strcmp(op, "p1active") == 0)')
        busy_gate = SOURCE.index("if (p1_rank_validation::running()", dispatch)
        self.assertLess(dispatch, busy_gate)
        route = SOURCE[dispatch:busy_gate]
        self.assertIn("native_usb_required", route)
        self.assertIn("wrong_platform", route)
        reply = SOURCE[SOURCE.index("respondP1Active() {"):dispatch]
        self.assertIn('"sessionId"', reply.replace('\\"', '"'))
        self.assertIn("writeUsbAll(response", reply)
        self.assertNotIn("request_cancel", reply)


if __name__ == "__main__":
    unittest.main()
