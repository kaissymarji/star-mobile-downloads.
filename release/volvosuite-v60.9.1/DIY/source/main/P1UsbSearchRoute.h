// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstring>

namespace p1_usb_search_route {

enum class Engine { Depth, Shuffled3 };

inline void space(const char *&at) {
    while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n') ++at;
}

inline bool string(const char *&at, const char *&begin, size_t &length,
                   bool &escaped) {
    if (*at++ != '"') return false;
    begin = at;
    escaped = false;
    while (*at && *at != '"') {
        if (static_cast<unsigned char>(*at) < 0x20) return false;
        if (*at == '\\') {
            escaped = true;
            ++at;
            if (!*at) return false;
        }
        ++at;
    }
    if (*at != '"') return false;
    length = static_cast<size_t>(at - begin);
    ++at;
    return true;
}

inline bool value(const char *&at, unsigned depth) {
    if (depth > 12) return false;
    space(at);
    if (*at == '"') {
        const char *begin = nullptr;
        size_t length = 0;
        bool escaped = false;
        return string(at, begin, length, escaped);
    }
    if (*at == '{') {
        ++at;
        space(at);
        if (*at == '}') { ++at; return true; }
        while (*at) {
            const char *begin = nullptr;
            size_t length = 0;
            bool escaped = false;
            if (!string(at, begin, length, escaped)) return false;
            space(at);
            if (*at++ != ':' || !value(at, depth + 1)) return false;
            space(at);
            if (*at == '}') { ++at; return true; }
            if (*at++ != ',') return false;
            space(at);
        }
        return false;
    }
    if (*at == '[') {
        ++at;
        space(at);
        if (*at == ']') { ++at; return true; }
        while (*at) {
            if (!value(at, depth + 1)) return false;
            space(at);
            if (*at == ']') { ++at; return true; }
            if (*at++ != ',') return false;
        }
        return false;
    }
    const char *literal = nullptr;
    if (std::strncmp(at, "true", 4) == 0) literal = "true";
    else if (std::strncmp(at, "false", 5) == 0) literal = "false";
    else if (std::strncmp(at, "null", 4) == 0) literal = "null";
    if (literal) { at += std::strlen(literal); return true; }
    const char *start = at;
    if (*at == '-') ++at;
    if (*at == '0') ++at;
    else {
        if (*at < '1' || *at > '9') return false;
        while (*at >= '0' && *at <= '9') ++at;
    }
    if (*at == '.') {
        ++at;
        if (*at < '0' || *at > '9') return false;
        while (*at >= '0' && *at <= '9') ++at;
    }
    if (*at == 'e' || *at == 'E') {
        ++at;
        if (*at == '+' || *at == '-') ++at;
        if (*at < '0' || *at > '9') return false;
        while (*at >= '0' && *at <= '9') ++at;
    }
    return at != start;
}

// An omitted or legacy-named fresh start uses the two-pass depth worker.
// The old shuffled3 engine remains available only for an existing P1-S3
// resume. Scan top-level fields so a string value or a nested object cannot
// choose the search engine.
inline bool select(const char *json, bool resume, Engine &engine) {
    if (!json) return false;
    const char *at = json;
    space(at);
    if (*at++ != '{') return false;
    bool found = false;
    engine = resume ? Engine::Shuffled3 : Engine::Depth;
    space(at);
    if (*at == '}') { ++at; space(at); return *at == 0; }
    while (*at) {
        const char *key = nullptr;
        size_t key_length = 0;
        bool key_escaped = false;
        if (!string(at, key, key_length, key_escaped)) return false;
        space(at);
        if (*at++ != ':') return false;
        space(at);
        const bool profile_key = !key_escaped &&
            key_length == sizeof("searchProfile") - 1 &&
            std::memcmp(key, "searchProfile", key_length) == 0;
        if (profile_key) {
            if (found) return false;
            found = true;
            const char *name = nullptr;
            size_t name_length = 0;
            bool name_escaped = false;
            if (!string(at, name, name_length, name_escaped) ||
                name_escaped) return false;
            if (name_length == 5 &&
                std::memcmp(name, "depth", 5) == 0)
                engine = Engine::Depth;
            else if (name_length == 9 &&
                     std::memcmp(name, "shuffled3", 9) == 0)
                engine = resume ? Engine::Shuffled3 : Engine::Depth;
            else return false;
        } else if (!value(at, 1)) return false;
        space(at);
        if (*at == '}') { ++at; space(at); return *at == 0; }
        if (*at++ != ',') return false;
        space(at);
    }
    return false;
}

inline bool legacy_direct_op(const char *op) {
    return op && (!std::strcmp(op, "p1start") ||
                  !std::strcmp(op, "p1start0") ||
                  !std::strcmp(op, "p1resume"));
}

inline bool resume_op(const char *op) {
    return op && (!std::strcmp(op, "p1resume") ||
                  !std::strcmp(op, "p1depthresume"));
}

} // namespace p1_usb_search_route
