// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "CemCore.h"
#include "E2Frames.h"
#include "P1DepthSearch.h"
#include "P1PrefixSweep.h"
#include "P2SearchApp.h"
#include "SearchMode.h"
#include "p1_alt_profile.hpp"
#include "p1_protocol.hpp"
#include "P1Shuffle.h"
#include "p2_bench.hpp"
#include "p2_search.h"

#include <array>
#include <cstddef>
#include <cstdint>

// Platform selection is distinct from the P3 Safe/Fast search mode. A legacy
// NVS image has no platform key: display P3, but inhibit all P3 CAN traffic
// until a deliberate rearm writes the new key.
enum class Platform : uint8_t { P3 = 1, P2 = 2, P1 = 3 };
inline const char *platformName(Platform value) {
    return value == Platform::P3 ? "p3" :
           value == Platform::P2 ? "p2" : "p1";
}

inline constexpr size_t CommandJsonCapacity = 512;
inline constexpr size_t CommandOpCapacity = 32;

struct P1PinInput {
    bool provided = false;
    bool logical_order = false;
    bool manual_shuffle = false;
    bool known_shuffle = false;
    p1_wire::Pin wire{};
};

bool p1PinFromText(const char *text, p1_wire::Pin *pin);
bool parseP1Pin(const char *json, p1_wire::Pin *pin);
bool parseP1Unsigned(const char *json, const char *key, uint32_t *value);
bool parseP1ReferencePrefix(const char *json, uint8_t position,
                            std::array<uint8_t, 2> &prefix);

bool parseCommand(const char *json, char op[CommandOpCapacity], int *index);
bool parseModeValue(const char *json, cem::SearchMode &mode);
bool parseP3PacingValue(const char *json, cem::P3PacingRequest &requested);
bool parseSameVinConfirmation(const char *json);
bool parsePlatformValue(const char *json, Platform &value);
bool parseConnectionModeValue(const char *json, p2_bench::ConnectionMode &value);
bool parseP1Shuffle(const char *json, p1_shuffle::Shuffle &shuffle,
                    bool &present);
bool parseP1PinInput(const char *json, uint32_t live_part, P1PinInput *out);
bool parseP2ModuleLabel(const char *json, char out[18]);
bool parseP1ModuleLabel(const char *json, char out[18]);
bool parseP1AdaptiveModuleId(const char *json, char out[18]);
bool parseP1DepthModuleIdentity(const char *json, char out[18],
                                bool require_label);
bool parseP1DepthOption4(const char *json, const char *key,
                         const char *first, const char *second,
                         const char *third, const char *fourth,
                         uint8_t &value);
bool parseP1DepthOption(const char *json, const char *key,
                        const char *first, const char *second,
                        const char *third, uint8_t &value);
bool parseP1ThreeBytePrefix(const char *json, p1_prefix_sweep::Prefix &prefix);
bool parseP1DepthBranchPrefix(const char *json, uint8_t depth,
                              std::array<uint8_t, 3> &prefix);
bool parseP1DepthOriginProfile(const char *json, char out[17]);
bool parseP2SameCemConfirmation(const char *json);
bool parseP2ForceFlag(const char *json);
bool parseP2ExpectedPart(const char *json, uint32_t &part);
const char *p2ProbeCaptureFaultName(p2_bench::CaptureFault fault);
bool parseP2ProbePattern(const char *json, p2_bench::PaceProbePattern &pattern);
bool parseP2CemType(const char *json, p2_app::CemTypeSelection &selection);
bool parseP2Shuffle(const char *json, p2::Shuffle &shuffle, bool &present);
bool parseP2SearchPacing(const char *json,
                         p2_app::SearchPacingSelection &selection);
bool parseP2RankProfile(const char *json,
                        p2_app::RankProfileSelection &selection);
bool parseP2PacingMode(const char *json, p2_app::PacingMode &selection);

bool parseBoundedUint(const char *json, const char *key,
                      uint32_t minimum, uint32_t maximum,
                      uint32_t fallback, uint32_t &out);
bool parseArchiveGeneration(const char *json, uint64_t &out);
bool parseArchiveProfile(const char *json, char out[17]);
bool parseArchiveHex(const char *json, char out[257]);
bool parseArchiveDiscard(const char *json);
