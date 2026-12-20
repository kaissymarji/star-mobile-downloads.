// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <string_view>

// Generated fallback tokens identify a search session, not a physical CEM.
// Reserve the exact formats used by the firmware and Windows hosts so an
// ID1-unavailable checkpoint cannot silently resume on another same-part CEM.
namespace cem_generated_module {

constexpr char Base36Digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

// Seven base-36 digits represent every uint32_t value without truncation.
// The two fields preserve the full electronic part and search session ID.
constexpr bool make_p1(uint32_t part, uint32_t session, char out[18]) {
    if (!out || !part) return false;
    out[0] = 'P';
    out[1] = '1';
    out[2] = '-';
    for (unsigned field = 0; field < 2; ++field) {
        uint32_t value = field == 0 ? part : session;
        for (int digit = 6; digit >= 0; --digit) {
            out[3 + field * 7 + digit] = Base36Digits[value % 36u];
            value /= 36u;
        }
    }
    out[17] = '\0';
    return true;
}

constexpr bool chars(std::string_view text, std::string_view alphabet) {
    for (char c : text)
        if (alphabet.find(c) == std::string_view::npos) return false;
    return true;
}

constexpr bool p1(std::string_view token) {
    if (token.substr(0, 3) != "P1-") return false;
    // Current search fallback: complete 32-bit part + session, base 36.
    if (token.size() == 17 &&
        chars(token.substr(3, 14), Base36Digits)) return true;
    // Firmware: P1-<six decimal>-<four hex>.
    if (token.size() == 14 && token[9] == '-' &&
        chars(token.substr(3, 6), "0123456789") &&
        chars(token.substr(10, 4), "0123456789ABCDEF")) return true;
    // Earlier Windows search and PIN-vault fallback P1-<fourteen hex>
    // are included in the current base-36 shape above.
    // Earlier Windows builds: P1-<ten decimal>-001.
    return token.size() == 17 && token.substr(13) == "-001" &&
        chars(token.substr(3, 10), "0123456789");
}

constexpr bool p2(std::string_view token) {
    if (token.substr(0, 3) != "P2-") return false;
    // Firmware: P2-<seven base36>-<six base36>.
    if (token.size() == 17 && token[10] == '-' &&
        chars(token.substr(3, 7), "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ") &&
        chars(token.substr(11, 6), "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"))
        return true;
    // Windows: P2-<fourteen hex>.
    return token.size() == 17 &&
        chars(token.substr(3, 14), "0123456789ABCDEF");
}

} // namespace cem_generated_module
