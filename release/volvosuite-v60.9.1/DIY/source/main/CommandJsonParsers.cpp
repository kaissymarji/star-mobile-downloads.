// SPDX-License-Identifier: GPL-3.0-only
#include "CommandJsonParsers.h"
#include "CemFingerprintPolicy.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

bool p1PinFromText(const char *text, p1_wire::Pin *pin) {
    if (!text || !pin || std::strlen(text) < 13) return false;
    for (unsigned i = 0; i < 12; ++i)
        if (text[i] < '0' || text[i] > '9') return false;
    if (text[12] != '"' && text[12] != 0) return false;
    for (unsigned i = 0; i < 6; ++i)
        (*pin)[i] = static_cast<uint8_t>(
                ((text[2 * i] - '0') << 4) | (text[2 * i + 1] - '0'));
    return true;
}

bool parseP1Pin(const char *json, p1_wire::Pin *pin) {
    if (!json || !pin) return false;
    const char *field = std::strstr(json, "\"pin\"");
    if (!field || !(field = std::strchr(field + 5, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    return *field++ == '"' && p1PinFromText(field, pin);
}

bool parseP1Unsigned(const char *json, const char *key,
                            uint32_t *value) {
    if (!json || !key || !value) return false;
    char needle[32]{};
    if (std::snprintf(needle, sizeof(needle), "\"%s\"", key) <= 0)
        return false;
    const char *field = std::strstr(json, needle);
    if (!field || !(field = std::strchr(field + std::strlen(needle), ':')))
        return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field < '0' || *field > '9') return false;
    uint64_t parsed = 0;
    do {
        parsed = parsed * 10 + static_cast<unsigned>(*field++ - '0');
        if (parsed > UINT32_MAX) return false;
    } while (*field >= '0' && *field <= '9');
    if (*field != ',' && *field != '}' && *field != ' ' &&
        *field != '\t') return false;
    *value = static_cast<uint32_t>(parsed);
    return true;
}

bool parseP1ReferencePrefix(const char *json, uint8_t position,
                                   std::array<uint8_t, 2> &prefix) {
    const char *field = std::strstr(json, "\"prefix\"");
    if (!field) return position == 0;
    field = std::strchr(field + 8, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    for (unsigned i = 0; i < position * 2u; ++i)
        if (field[i] < '0' || field[i] > '9') return false;
    if (field[position * 2u] != '"') return false;
    for (unsigned i = 0; i < position; ++i)
        prefix[i] = static_cast<uint8_t>(
                ((field[2u * i] - '0') << 4) |
                (field[2u * i + 1u] - '0'));
    return true;
}


bool parseCommand(const char *json, char op[CommandOpCapacity], int *index) {
    if (!json || !op || !index) return false;
    const char *field = strstr(json, "\"op\"");
    if (!field) return false;
    field = strchr(field + 4, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    int count = 0;
    while (*field && *field != '"' && count <
           static_cast<int>(CommandOpCapacity - 1)) op[count++] = *field++;
    if (*field != '"' || count == 0) return false;
    op[count] = 0;
    *index = -1;
    const char *page = strstr(json, "\"i\"");
    if (page) {
        page = strchr(page + 3, ':');
        if (!page) return false;
        char *end = nullptr;
        long parsed = strtol(page + 1, &end, 10);
        if (end == page + 1 || parsed < 0 || parsed >= e2::Chunks)
            return false;
        *index = static_cast<int>(parsed);
    }
    return true;
}

bool parseModeValue(const char *json, cem::SearchMode &mode) {
    if (!json) return false;
    const char *field = strstr(json, "\"value\"");
    if (!field) return false;
    field = strchr(field + 7, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    if (strncmp(field, "safe\"", 5) == 0) {
        mode = cem::SearchMode::Safe;
        return true;
    }
    if (strncmp(field, "fast\"", 5) == 0) {
        mode = cem::SearchMode::Fast;
        return true;
    }
    if (strncmp(field, "turbo\"", 6) == 0) {
        mode = cem::SearchMode::Turbo;
        return true;
    }
    return false;
}

bool parseP3PacingValue(const char *json,
                               cem::P3PacingRequest &requested) {
    if (!json) return false;
    const char *field = strstr(json, "\"mode\"");
    if (!field || !(field = strchr(field + 6, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    if (strncmp(field, "auto\"", 5) == 0) {
        requested = cem::P3PacingRequest::Auto;
        return true;
    }
    if (strncmp(field, "safe\"", 5) == 0) {
        requested = cem::P3PacingRequest::Safe;
        return true;
    }
    return false;
}

bool parseSameVinConfirmation(const char *json) {
    if (!json) return false;
    const char *field = strstr(json, "\"confirm\"");
    if (!field || !(field = strchr(field + 9, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    return strncmp(field, "\"same_vin\"", 10) == 0;
}

bool parsePlatformValue(const char *json, Platform &value) {
    if (!json) return false;
    const char *field = strstr(json, "\"value\"");
    if (!field) return false;
    field = strchr(field + 7, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    if (strncmp(field, "p1\"", 3) == 0) {
        value = Platform::P1;
        return true;
    }
    if (strncmp(field, "p3\"", 3) == 0) {
        value = Platform::P3;
        return true;
    }
    if (strncmp(field, "p2\"", 3) == 0) {
        value = Platform::P2;
        return true;
    }
    return false;
}

bool parseConnectionModeValue(const char *json,
                                     p2_bench::ConnectionMode &value) {
    if (!json) return false;
    const char *field = strstr(json, "\"value\"");
    if (!field || !(field = strchr(field + 7, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    if (strncmp(field, "bench\"", 6) == 0) {
        value = p2_bench::ConnectionMode::Bench;
        return true;
    }
    if (strncmp(field, "obd2\"", 5) == 0) {
        value = p2_bench::ConnectionMode::Obd2;
        return true;
    }
    return false;
}

bool parseP1Shuffle(const char *json, p1_shuffle::Shuffle &shuffle,
                           bool &present) {
    present = false;
    if (!json) return false;
    const char *field = strstr(json, "\"p1Shuffle\"");
    if (!field) return true;
    if (strstr(field + sizeof("\"p1Shuffle\"") - 1,
               "\"p1Shuffle\"")) return false;
    present = true;
    field = strchr(field + sizeof("\"p1Shuffle\"") - 1, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '[') return false;
    for (unsigned i = 0; i < 6; ++i) {
        while (*field == ' ' || *field == '\t') ++field;
        if (*field < '0' || *field > '5') return false;
        shuffle[i] = static_cast<uint8_t>(*field++ - '0');
        while (*field == ' ' || *field == '\t') ++field;
        if (i < 5) { if (*field++ != ',') return false; }
        else if (*field++ != ']') return false;
    }
    return p1_shuffle::valid(shuffle);
}

bool parseP1PinInput(const char *json, uint32_t live_part,
                            P1PinInput *out) {
    if (!json || !out || !live_part) return false;
    *out = {};
    const bool has_pin = strstr(json, "\"pin\"") != nullptr;
    const char *order = strstr(json, "\"pinOrder\"");
    if (!has_pin) return order == nullptr;
    p1_wire::Pin supplied{};
    if (!parseP1Pin(json, &supplied) || !p1_wire::valid_pin(supplied))
        return false;
    if (order) {
        order = strchr(order + sizeof("\"pinOrder\"") - 1, ':');
        if (!order) return false;
        ++order;
        while (*order == ' ' || *order == '\t') ++order;
        if (strncmp(order, "\"wire\"", 6) == 0) {}
        else if (strncmp(order, "\"logical\"", 9) == 0)
            out->logical_order = true;
        else return false;
    }
    p1_shuffle::Shuffle override_shuffle{};
    bool override_present = false;
    if (!parseP1Shuffle(json, override_shuffle, override_present))
        return false;
    const p1_shuffle::Selection selected = p1_shuffle::select(
            live_part, override_present ? &override_shuffle : nullptr);
    out->provided = true;
    out->manual_shuffle = override_present;
    out->known_shuffle = selected.known_part;
    out->wire = out->logical_order ?
            p1_alt::toWire(supplied, selected.shuffle) : supplied;
    return selected.valid && p1_wire::valid_pin(out->wire);
}

bool parseP2ModuleLabel(const char *json, char out[18]) {
    if (!json || !out) return false;
    const char *field = strstr(json, "\"module\"");
    if (!field || !(field = strchr(field + 8, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    size_t size = 0;
    while (field[size] && field[size] != '"') {
        if (size >= 17) return false;
        const char c = field[size];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_')) return false;
        out[size] = c;
        ++size;
    }
    out[size] = 0;
    // The original 17-character manual label stays valid. ID1 is a 15-byte
    // firmware-observed fingerprint and is accepted only on resume/import.
    return field[size] == '"' &&
           (size == 17 || (size == 15 &&
                           cem_fingerprint::token_valid(out)));
}

bool parseP1ModuleLabel(const char *json, char out[18]) {
    if (!json || !out) return false;
    const char *field = strstr(json, "\"module\"");
    if (!field || !(field = strchr(field + 8, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    size_t size = 0;
    while (*field && *field != '"') {
        const char c = *field++;
        if (size >= 17 || !((c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') ||
                            c == '-' || c == '_')) return false;
        out[size++] = c;
    }
    if (!size || *field++ != '"') return false;
    out[size] = 0;
    while (*field == ' ' || *field == '\t') ++field;
    return *field == ',' || *field == '}';
}

bool parseP1AdaptiveModuleId(const char *json, char out[18]) {
    if (!json || !out) return false;
    out[0] = 0;
    const char *field = strstr(json, "\"moduleId\"");
    if (!field) return true; // Bounded diagnostics need no persistent label.
    if (!(field = strchr(field + 10, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    size_t size = 0;
    while (*field && *field != '"') {
        const char c = *field++;
        if (size >= 17 || !((c >= 'A' && c <= 'Z') ||
                            (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
        out[size++] = c;
    }
    if (!size || *field++ != '"') return false;
    out[size] = 0;
    while (*field == ' ' || *field == '\t') ++field;
    return *field == ',' || *field == '}';
}

// Direct P1 starts historically send "module" while the depth worker uses
// "moduleId". Both names refer to the same physical module label; never
// silently prefer one if a client sends conflicting identities.
bool parseP1DepthModuleIdentity(const char *json, char out[18],
                                       bool require_label) {
    if (!parseP1AdaptiveModuleId(json, out)) return false;
    if (strstr(json, "\"module\"")) {
        char legacy_label[18]{};
        if (!parseP1ModuleLabel(json, legacy_label) ||
            (out[0] && strcmp(out, legacy_label) != 0)) return false;
        if (!out[0]) memcpy(out, legacy_label, sizeof(legacy_label));
    }
    return !require_label || out[0] != 0;
}

bool parseP1DepthOption4(const char *json, const char *key,
                                const char *first, const char *second,
                                const char *third, const char *fourth,
                                uint8_t &value) {
    char needle[32]{};
    if (!json || snprintf(needle, sizeof(needle), "\"%s\"", key) <= 0)
        return false;
    const char *field = strstr(json, needle);
    if (!field) { value = 0; return true; }
    field = strchr(field + strlen(needle), ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    const char *options[4] = {first, second, third, fourth};
    for (uint8_t i = 0; i < 4; ++i) {
        if (!options[i]) continue;
        const size_t n = strlen(options[i]);
        if (strncmp(field, options[i], n) != 0 || field[n] != '"') continue;
        field += n + 1;
        while (*field == ' ' || *field == '\t') ++field;
        if (*field != ',' && *field != '}') return false;
        value = i;
        return true;
    }
    return false;
}

bool parseP1DepthOption(const char *json, const char *key,
                               const char *first, const char *second,
                               const char *third, uint8_t &value) {
    char needle[32]{};
    if (!json || snprintf(needle, sizeof(needle), "\"%s\"", key) <= 0)
        return false;
    const char *field = strstr(json, needle);
    if (!field) { value = 0; return true; }
    field = strchr(field + strlen(needle), ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    const char *options[3] = {first, second, third};
    for (uint8_t i = 0; i < 3; ++i) {
        const size_t n = strlen(options[i]);
        if (strncmp(field, options[i], n) != 0 || field[n] != '"') continue;
        field += n + 1;
        while (*field == ' ' || *field == '\t') ++field;
        if (*field != ',' && *field != '}') return false;
        value = i;
        return true;
    }
    return false;
}

bool parseP1ThreeBytePrefix(
        const char *json, p1_prefix_sweep::Prefix &prefix) {
    if (!json) return false;
    const char *field = strstr(json, "\"prefix\"");
    if (!field || strstr(field + sizeof("\"prefix\"") - 1,
                         "\"prefix\"")) return false;
    field = strchr(field + sizeof("\"prefix\"") - 1, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    const char *digits = field;
    for (unsigned i = 0; i < 6; ++i)
        if (field[i] < '0' || field[i] > '9') return false;
    if (field[6] != '"') return false;
    field += 7;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field != ',' && *field != '}') return false;
    for (unsigned i = 0; i < 3; ++i)
        prefix[i] = static_cast<uint8_t>(
            ((digits[2 * i] - '0') << 4) |
            (digits[2 * i + 1] - '0'));
    return p1_prefix_sweep::valid_prefix(prefix);
}

bool parseP1DepthBranchPrefix(
        const char *json, uint8_t depth,
        std::array<uint8_t, 3> &prefix) {
    if (!json || (depth != 2 && depth != 3)) return false;
    const char *field = strstr(json, "\"branchPrefix\"");
    if (!field || strstr(field + sizeof("\"branchPrefix\"") - 1,
                         "\"branchPrefix\"")) return false;
    field = strchr(field + sizeof("\"branchPrefix\"") - 1, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    const char *digits = field;
    for (unsigned i = 0; i < depth * 2u; ++i)
        if (field[i] < '0' || field[i] > '9') return false;
    if (field[depth * 2u] != '"') return false;
    field += depth * 2u + 1u;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field != ',' && *field != '}') return false;
    prefix = {};
    for (unsigned i = 0; i < depth; ++i)
        prefix[i] = static_cast<uint8_t>(
            ((digits[2u * i] - '0') << 4) |
            (digits[2u * i + 1u] - '0'));
    return true;
}

bool parseP1DepthOriginProfile(const char *json, char out[17]) {
    if (!json || !out) return false;
    const char *field = strstr(json, "\"originProfileId\"");
    if (!field || strstr(field + sizeof("\"originProfileId\"") - 1,
                         "\"originProfileId\"")) return false;
    field = strchr(field + sizeof("\"originProfileId\"") - 1, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    const size_t length = strlen(p1_depth_app::ProfileId);
    if (strncmp(field, p1_depth_app::ProfileId, length) ||
        field[length] != '"') return false;
    field += length + 1u;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field != ',' && *field != '}') return false;
    snprintf(out, 17, "%s", p1_depth_app::ProfileId);
    return true;
}

bool parseP2SameCemConfirmation(const char *json) {
    if (!json) return false;
    const char *field = strstr(json, "\"confirm\"");
    if (!field || !(field = strchr(field + 9, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    return strncmp(field, "true", 4) == 0 &&
           (field[4] == ',' || field[4] == '}' || field[4] == ' ');
}

bool parseP2ForceFlag(const char *json) {
    if (!json) return false;
    const char *field = strstr(json, "\"force\"");
    if (!field || !(field = strchr(field + 7, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    return strncmp(field, "true", 4) == 0 &&
           (field[4] == ',' || field[4] == '}' || field[4] == ' ');
}

bool parseP2ExpectedPart(const char *json, uint32_t &part) {
    part = 0;
    if (!json) return false;
    const char *field = strstr(json, "\"expectedPart\"");
    if (!field) return true;
    field = strchr(field + 14, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field < '0' || *field > '9') return false;
    char *end = nullptr;
    const unsigned long long parsed = strtoull(field, &end, 10);
    while (*end == ' ' || *end == '\t') ++end;
    if ((*end != ',' && *end != '}') || parsed == 0 ||
        parsed > UINT32_MAX) return false;
    part = static_cast<uint32_t>(parsed);
    return true;
}

const char *p2ProbeCaptureFaultName(p2_bench::CaptureFault fault) {
    using p2_bench::CaptureFault;
    switch (fault) {
        case CaptureFault::None: return "none";
        case CaptureFault::Init: return "init";
        case CaptureFault::Start: return "start";
        case CaptureFault::Timeout: return "timeout";
        case CaptureFault::Incomplete: return "incomplete";
        case CaptureFault::InvalidGap: return "invalid_gap";
        case CaptureFault::Reset: return "reset";
        case CaptureFault::AcceptanceAmbiguous: return "acceptance_ambiguous";
    }
    return "unknown";
}

bool parseP2ProbePattern(const char *json,
                                p2_bench::PaceProbePattern &pattern) {
    pattern = p2_bench::PaceProbePattern::Fixed;
    if (!json) return false;
    const char *field = strstr(json, "\"pattern\"");
    if (!field) return true;
    field = strchr(field + strlen("\"pattern\""), ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    const bool fixed = strncmp(field, "fixed\"", 6) == 0;
    const bool varied = strncmp(field, "varied\"", 7) == 0;
    if (!fixed && !varied) return false;
    const char after = field[varied ? 7 : 6];
    if (after != ',' && after != '}' && after != ' ' && after != '\t')
        return false;
    pattern = varied ? p2_bench::PaceProbePattern::Varied :
                       p2_bench::PaceProbePattern::Fixed;
    return true;
}

bool parseP2CemType(const char *json,
                           p2_app::CemTypeSelection &selection) {
    selection = p2_app::CemTypeSelection::Auto;
    if (!json) return false;
    const char *field = strstr(json, "\"cemType\"");
    if (!field) return true;
    field = strchr(field + 9, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    const bool h = strncmp(field, "CEM-H\"", 6) == 0;
    const bool l = strncmp(field, "CEM-L\"", 6) == 0;
    if (!h && !l) return false;
    const char after = field[6];
    if (after != ',' && after != '}' && after != ' ' && after != '\t')
        return false;
    selection = h ? p2_app::CemTypeSelection::H :
                    p2_app::CemTypeSelection::L;
    return true;
}

// Logical PIN byte -> 50 BE wire byte. A part number never chooses this
// override; the operator can bind an otherwise unlisted CEM explicitly.
bool parseP2Shuffle(const char *json, p2::Shuffle &shuffle,
                           bool &present) {
    present = false;
    if (!json) return false;
    const char *field = strstr(json, "\"p2Shuffle\"");
    if (!field) return true;
    if (strstr(field + sizeof("\"p2Shuffle\"") - 1,
               "\"p2Shuffle\"")) return false;
    present = true;
    field = strchr(field + sizeof("\"p2Shuffle\"") - 1, ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '[') return false;
    uint8_t seen = 0;
    for (unsigned i = 0; i < shuffle.size(); ++i) {
        while (*field == ' ' || *field == '\t') ++field;
        if (*field < '0' || *field > '5') return false;
        const uint8_t value = static_cast<uint8_t>(*field++ - '0');
        if (seen & (1u << value)) return false;
        seen = static_cast<uint8_t>(seen | (1u << value));
        shuffle[i] = value;
        while (*field == ' ' || *field == '\t') ++field;
        if (i + 1 < shuffle.size()) {
            if (*field++ != ',') return false;
        } else if (*field++ != ']') return false;
    }
    while (*field == ' ' || *field == '\t') ++field;
    return seen == 0x3fu && (*field == ',' || *field == '}');
}

bool parseP2SearchPacing(const char *json,
                                p2_app::SearchPacingSelection &selection) {
    selection = p2_app::SearchPacingSelection::Auto;
    if (!json) return false;
    const char *field = strstr(json, "\"rankPacing\"");
    if (!field) return true;
    field = strchr(field + strlen("\"rankPacing\""), ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    const bool safe = strncmp(field, "safe\"", 5) == 0;
    const bool fast = strncmp(field, "fast\"", 5) == 0;
    const bool turbo = strncmp(field, "turbo\"", 6) == 0;
    const bool automatic = strncmp(field, "auto\"", 5) == 0;
    if (!safe && !fast && !turbo && !automatic) return false;
    const char after = field[turbo ? 6 : 5];
    if (after != ',' && after != '}' && after != ' ' && after != '\t')
        return false;
    selection = turbo ? p2_app::SearchPacingSelection::Turbo :
                fast ? p2_app::SearchPacingSelection::Fast :
                safe ? p2_app::SearchPacingSelection::Safe :
                       p2_app::SearchPacingSelection::Auto;
    return true;
}

bool parseP2RankProfile(const char *json,
                               p2_app::RankProfileSelection &selection) {
    selection = p2_app::RankProfileSelection::Auto;
    if (!json) return false;
    const char *field = strstr(json, "\"rankProfile\"");
    if (!field) return true;
    if (strstr(field + strlen("\"rankProfile\""), "\"rankProfile\""))
        return false;
    field = strchr(field + strlen("\"rankProfile\""), ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    const bool standard = strncmp(field, "standard\"", 9) == 0;
    const bool robust = strncmp(field, "robust\"", 7) == 0;
    if (!standard && !robust) return false;
    const char after = field[standard ? 9 : 7];
    if (after != ',' && after != '}' && after != ' ' && after != '\t')
        return false;
    selection = robust ? p2_app::RankProfileSelection::Robust :
                         p2_app::RankProfileSelection::Standard;
    return true;
}

bool parseP2PacingMode(const char *json,
                             p2_app::PacingMode &selection) {
    if (!json) return false;
    const char *field = strstr(json, "\"mode\"");
    if (!field || !(field = strchr(field + strlen("\"mode\""), ':')))
        return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    if (strncmp(field, "auto\"", 5) == 0)
        selection = p2_app::PacingMode::Auto;
    else if (strncmp(field, "turbo\"", 6) == 0)
        selection = p2_app::PacingMode::Turbo;
    else if (strncmp(field, "fast\"", 5) == 0)
        selection = p2_app::PacingMode::Fast;
    else if (strncmp(field, "safe\"", 5) == 0)
        selection = p2_app::PacingMode::Safe;
    else return false;
    return true;
}


bool parseBoundedUint(const char *json, const char *key,
                             uint32_t minimum, uint32_t maximum,
                             uint32_t fallback, uint32_t &out) {
    char pattern[16];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *field = strstr(json, pattern);
    if (!field) { out = fallback; return true; }
    field = strchr(field + strlen(pattern), ':');
    if (!field) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field < '0' || *field > '9') return false;
    char *end = nullptr;
    const unsigned long parsed = strtoul(field, &end, 10);
    while (*end == ' ' || *end == '\t') ++end;
    if ((*end != ',' && *end != '}') ||
        parsed < minimum || parsed > maximum) return false;
    out = static_cast<uint32_t>(parsed);
    return true;
}

bool parseArchiveGeneration(const char *json, uint64_t &out) {
    const char *field = strstr(json, "\"generation\"");
    if (!field || !(field = strchr(field + 12, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field < '0' || *field > '9') return false;
    char *end = nullptr;
    const unsigned long long value = strtoull(field, &end, 10);
    while (*end == ' ' || *end == '\t') ++end;
    if (value == 0 || (*end != ',' && *end != '}')) return false;
    out = static_cast<uint64_t>(value);
    return true;
}

bool parseArchiveProfile(const char *json, char out[17]) {
    const char *field = strstr(json, "\"profileId\"");
    if (!field || !(field = strchr(field + 11, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    std::size_t size = 0;
    while (*field && *field != '"') {
        if (size >= 16 || !((*field >= 'A' && *field <= 'Z') ||
              (*field >= '0' && *field <= '9') || *field == '-' ||
              *field == '_')) return false;
        out[size++] = *field++;
    }
    if (!size || *field++ != '"') return false;
    out[size] = 0;
    while (*field == ' ' || *field == '\t') ++field;
    return *field == ',' || *field == '}';
}

bool parseArchiveHex(const char *json, char out[257]) {
    const char *field = strstr(json, "\"hex\"");
    if (!field || !(field = strchr(field + 5, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    if (*field++ != '"') return false;
    std::size_t size = 0;
    while (*field && *field != '"') {
        if (size >= 256 || !((*field >= '0' && *field <= '9') ||
              (*field >= 'a' && *field <= 'f') ||
              (*field >= 'A' && *field <= 'F'))) return false;
        out[size++] = *field++;
    }
    if (!size || (size & 1) || *field++ != '"') return false;
    out[size] = 0;
    while (*field == ' ' || *field == '\t') ++field;
    return *field == ',' || *field == '}';
}

bool parseArchiveDiscard(const char *json) {
    const char *field = strstr(json, "\"discardArchive\"");
    if (!field || !(field = strchr(field + 16, ':'))) return false;
    ++field;
    while (*field == ' ' || *field == '\t') ++field;
    return strncmp(field, "true", 4) == 0 &&
           (field[4] == ',' || field[4] == '}' || field[4] == ' ');
}
