// SPDX-License-Identifier: GPL-3.0-only
#include "CommandJsonParsers.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
int failures = 0;
void expect(bool ok, const char *msg) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++failures;
  }
}
} // namespace

int main() {
  char op[CommandOpCapacity]{};
  int pageIndex = -1;
  expect(parseCommand("{\"op\":\"p2start\",\"i\":3}", op, &pageIndex) &&
         std::strcmp(op, "p2start") == 0 && pageIndex == 3,
         "parseCommand extracts op and valid chunk index");
  expect(!parseCommand("{\"op\":\"\"}", op, &pageIndex),
         "parseCommand rejects empty op");

  Platform plat = Platform::P3;
  expect(parsePlatformValue("{\"value\":\"p2\"}", plat) && plat == Platform::P2,
         "parsePlatformValue accepts p2");
  expect(!parsePlatformValue("{\"value\":\"p9\"}", plat),
         "parsePlatformValue rejects unknown platform");

  p2::Shuffle sh{};
  bool present = false;
  expect(parseP2Shuffle("{\"op\":\"p2start\",\"p2Shuffle\":[3,1,5,0,2,4]}", sh, present) &&
         present && sh == p2::kP2HShuffle,
         "parseP2Shuffle parses valid 6-byte permutation");
  expect(!parseP2Shuffle("{\"p2Shuffle\":[3,1,5,0,2,2]}", sh, present),
         "parseP2Shuffle rejects duplicate byte index");
  expect(!parseP2Shuffle("{\"p2Shuffle\":[0,1,2,3,4,5],\"p2Shuffle\":[0,1,2,3,4,5]}", sh, present),
         "parseP2Shuffle rejects duplicate key");

  uint32_t part = 0;
  expect(parseP2ExpectedPart("{\"expectedPart\":12345678}", part) && part == 12345678u,
         "parseP2ExpectedPart accepts arbitrary nonzero uint32 part");
  expect(!parseP2ExpectedPart("{\"expectedPart\":0}", part),
         "parseP2ExpectedPart rejects zero part");

  p2_app::SearchPacingSelection pacing = p2_app::SearchPacingSelection::Auto;
  expect(parseP2SearchPacing("{\"rankPacing\":\"fast\"}", pacing) &&
         pacing == p2_app::SearchPacingSelection::Fast,
         "parseP2SearchPacing accepts fast tier");

  p2_app::RankProfileSelection prof = p2_app::RankProfileSelection::Auto;
  expect(parseP2RankProfile("{\"rankProfile\":\"robust\"}", prof) &&
         prof == p2_app::RankProfileSelection::Robust,
         "parseP2RankProfile accepts robust profile");

  expect(parseP2SameCemConfirmation("{\"confirm\":true}") &&
         !parseP2SameCemConfirmation("{\"confirm\":false}"),
         "parseP2SameCemConfirmation enforces boolean true");

  if (failures) return 1;
  std::puts("CommandJsonParsers unit tests: OK");
  return 0;
}
