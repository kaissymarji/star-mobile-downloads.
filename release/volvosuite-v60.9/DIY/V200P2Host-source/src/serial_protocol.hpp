// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>

namespace v200p2 {

enum class SerialExpected { Pong, Armed, Result };

// USB CDC may deliver READY after a host opens the port, and a delayed PONG
// from a prior retry may arrive before ARMED. Scan a bounded number of lines,
// but never silently accept a mismatched sequence or a sensor ERROR.
inline bool scan_serial_lines(const std::function<bool(std::string &)> &read,
                              SerialExpected expected, uint32_t sequence,
                              std::string &matched, std::string &error) {
    for (unsigned i = 0; i < 16; ++i) {
        std::string line;
        if (!read(line)) { error = "serial reply timeout"; return false; }
        if (line == "READY" || line.rfind("READY ", 0) == 0 ||
            (line == "PONG 1" && expected != SerialExpected::Pong))
            continue;
        if (expected == SerialExpected::Pong && line == "PONG 1") {
            matched = line; return true;
        }
        std::istringstream input(line);
        std::string kind, token;
        input >> kind >> token;
        if (kind == "ERROR") { error = line; return false; }
        if (kind == "ARMED" || kind == "RESULT") {
            uint32_t got = 0;
            try {
                size_t used = 0;
                const unsigned long parsed = std::stoul(token, &used, 10);
                if (used != token.size() || parsed > UINT32_MAX) throw std::out_of_range("seq");
                got = static_cast<uint32_t>(parsed);
            } catch (...) { error = "malformed serial sequence"; return false; }
            if (got != sequence) { error = "serial sequence mismatch"; return false; }
            if (expected == SerialExpected::Armed && kind == "ARMED") {
                matched = line; return true;
            }
            if (expected == SerialExpected::Result && kind == "RESULT") {
                matched = line; return true;
            }
            if (expected == SerialExpected::Result && kind == "ARMED")
                continue; // delayed duplicate acknowledgment of this ARM.
        }
        error = "unexpected serial line: " + line;
        return false;
    }
    error = "too many stale serial lines";
    return false;
}

} // namespace v200p2
