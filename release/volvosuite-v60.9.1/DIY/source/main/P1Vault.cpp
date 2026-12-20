// SPDX-License-Identifier: GPL-3.0-only
#include "P1Vault.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

namespace p1_vault {

namespace {

constexpr uint32_t LegacyMagic = 0x31564e50u; // PNV1
constexpr uint32_t Magic = 0x32564e50u;       // PNV2
constexpr uint8_t LegacyVersion = 1;
constexpr uint8_t Version = 2;

#pragma pack(push, 1)
struct LegacyBlob {
    uint32_t magic;
    uint8_t version;
    uint32_t part;
    char label[18];
    uint8_t pin[6];
    uint64_t uptime_us;
    uint64_t unix_sec;
    uint32_t crc;
};
struct Blob {
    uint32_t magic;
    uint8_t version;
    uint32_t part;
    char label[18];
    uint32_t session_id;
    char profile_id[17];
    uint8_t pin[6];
    uint64_t uptime_us;
    uint64_t unix_sec;
    uint32_t crc;
};
#pragma pack(pop)

uint32_t crc32(const uint8_t *bytes, std::size_t length) {
    uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

bool valid_label(const char label[18]) {
    if (!label || label[17] != 0) return false;
    bool any = false, terminated = false;
    for (unsigned i = 0; i < 17; ++i) {
        const char c = label[i];
        if (!c) { terminated = true; continue; }
        if (terminated || !((c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') ||
                            c == '-' || c == '_')) return false;
        any = true;
    }
    return any;
}

bool valid_profile(const char profile[17]) {
    if (!profile || profile[16] != 0) return false;
    bool any = false, terminated = false;
    for (unsigned i = 0; i < 16; ++i) {
        const char c = profile[i];
        if (!c) { terminated = true; continue; }
        if (terminated || !((c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') ||
                            c == '-' || c == '_')) return false;
        any = true;
    }
    return any;
}

void put32(uint8_t *at, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        at[i] = static_cast<uint8_t>(value >> (i * 8u));
}

bool key_for_legacy(uint32_t part, const char label[18], char key[16]) {
    if (!part || !valid_label(label) || !key) return false;
    uint8_t input[sizeof(part) + 17]{};
    put32(input, part);
    std::memcpy(input + 4, label, 17);
    const uint32_t digest = crc32(input, sizeof(input));
    return std::snprintf(key, 16, "p1%08lx",
                         static_cast<unsigned long>(digest)) == 10;
}

bool key_for(uint32_t part, const char label[18], uint32_t session_id,
             const char profile_id[17], char key[16]) {
    if (!part || !valid_label(label) || !session_id ||
        !valid_profile(profile_id) || !key) return false;
    uint8_t input[4 + 17 + 4 + 17]{};
    put32(input, part);
    std::memcpy(input + 4, label, 17);
    put32(input + 21, session_id);
    std::memcpy(input + 25, profile_id, 17);
    const uint32_t digest = crc32(input, sizeof(input));
    return std::snprintf(key, 16, "p1%08lx",
                         static_cast<unsigned long>(digest)) == 10;
}

bool valid_blob(const LegacyBlob &blob, uint32_t part,
                const char label[18]) {
    if (blob.magic != LegacyMagic || blob.version != LegacyVersion ||
        blob.part != part || !valid_label(blob.label) ||
        std::memcmp(blob.label, label, 18) != 0 ||
        blob.crc != crc32(reinterpret_cast<const uint8_t *>(&blob),
                          offsetof(LegacyBlob, crc))) return false;
    for (uint8_t byte : blob.pin)
        if (!p1_wire::valid_bcd(byte)) return false;
    return true;
}

bool valid_blob(const Blob &blob, uint32_t part, const char label[18],
                uint32_t session_id, const char profile_id[17]) {
    if (blob.magic != Magic || blob.version != Version ||
        blob.part != part || !valid_label(blob.label) ||
        std::memcmp(blob.label, label, 18) != 0 ||
        blob.session_id != session_id ||
        !valid_profile(blob.profile_id) ||
        std::memcmp(blob.profile_id, profile_id, 17) != 0 ||
        blob.crc != crc32(reinterpret_cast<const uint8_t *>(&blob),
                          offsetof(Blob, crc))) return false;
    for (uint8_t byte : blob.pin)
        if (!p1_wire::valid_bcd(byte)) return false;
    return true;
}

void copy_record(const LegacyBlob &blob, Record *record) {
    *record = Record{};
    record->part = blob.part;
    std::memcpy(record->module_label, blob.label, 18);
    for (unsigned i = 0; i < 6; ++i) record->pin[i] = blob.pin[i];
    record->saved_uptime_us = blob.uptime_us;
    record->saved_unix_sec = blob.unix_sec;
}

void copy_record(const Blob &blob, Record *record) {
    *record = Record{};
    record->part = blob.part;
    std::memcpy(record->module_label, blob.label, 18);
    record->session_id = blob.session_id;
    std::memcpy(record->profile_id, blob.profile_id, 17);
    for (unsigned i = 0; i < 6; ++i) record->pin[i] = blob.pin[i];
    record->saved_uptime_us = blob.uptime_us;
    record->saved_unix_sec = blob.unix_sec;
}

} // namespace

bool load(nvs_handle_t pins, uint32_t part, const char module_label[18],
          Record *record) {
    if (!record || !valid_label(module_label)) return false;
    // This compatibility lookup is intentionally unbound. Every caller must
    // prove the returned PIN against the live CEM before using it. Prefer a
    // session-bound V2 record, but still recall a read-only V1 candidate.
    Record legacy{};
    bool have_legacy = false;
    for (uint32_t ordinal = 0; ordinal != UINT32_MAX; ++ordinal) {
        Record candidate{};
        if (!load_by_part(pins, part, ordinal, &candidate)) break;
        if (std::memcmp(candidate.module_label, module_label, 18) != 0)
            continue;
        if (candidate.session_id) { *record = candidate; return true; }
        legacy = candidate;
        have_legacy = true;
    }
    if (have_legacy) *record = legacy;
    return have_legacy;
}

bool load_bound(nvs_handle_t pins, uint32_t part,
                const char module_label[18], uint32_t session_id,
                const char profile_id[17], Record *record) {
    if (!record) return false;
    char key[16]{};
    if (!key_for(part, module_label, session_id, profile_id, key))
        return false;
    Blob blob{};
    std::size_t length = sizeof(blob);
    if (nvs_get_blob(pins, key, &blob, &length) != ESP_OK ||
        length != sizeof(blob) ||
        !valid_blob(blob, part, module_label, session_id, profile_id))
        return false;
    copy_record(blob, record);
    return true;
}

bool load_by_part(nvs_handle_t pins, uint32_t part, uint32_t ordinal,
                  Record *record) {
    if (!part || !record) return false;
    nvs_iterator_t iterator = nullptr;
    esp_err_t status = nvs_entry_find_in_handle(pins, NVS_TYPE_BLOB,
                                                 &iterator);
    uint32_t matched = 0;
    while (status == ESP_OK) {
        nvs_entry_info_t info{};
        if (nvs_entry_info(iterator, &info) == ESP_OK &&
            info.key[0] == 'p' && info.key[1] == '1') {
            Blob blob{};
            std::size_t length = sizeof(blob);
            char expected_key[16]{};
            bool valid = false;
            Record candidate{};
            if (nvs_get_blob(pins, info.key, &blob, &length) == ESP_OK &&
                length == sizeof(blob) && blob.part == part &&
                key_for(part, blob.label, blob.session_id,
                        blob.profile_id, expected_key) &&
                std::strcmp(expected_key, info.key) == 0 &&
                valid_blob(blob, part, blob.label, blob.session_id,
                           blob.profile_id)) {
                copy_record(blob, &candidate);
                valid = true;
            } else if (length == sizeof(LegacyBlob)) {
                LegacyBlob old{};
                std::memcpy(&old, &blob, sizeof(old));
                if (old.part == part &&
                    key_for_legacy(part, old.label, expected_key) &&
                    std::strcmp(expected_key, info.key) == 0 &&
                    valid_blob(old, part, old.label)) {
                    copy_record(old, &candidate);
                    valid = true;
                }
            }
            if (valid) {
                if (matched++ == ordinal) {
                    *record = candidate;
                    nvs_release_iterator(iterator);
                    return true;
                }
            }
        }
        status = nvs_entry_next(&iterator);
    }
    nvs_release_iterator(iterator);
    return false;
}

bool save(nvs_handle_t pins, const Record &record) {
    char key[16]{};
    if (!key_for(record.part, record.module_label, record.session_id,
                 record.profile_id, key) ||
        !p1_wire::valid_pin(record.pin)) return false;
    Blob previous{};
    std::size_t length = sizeof(previous);
    const esp_err_t existing = nvs_get_blob(pins, key, &previous, &length);
    if (existing == ESP_OK) {
        if (length != sizeof(previous) ||
            !valid_blob(previous, record.part, record.module_label,
                        record.session_id, record.profile_id) ||
            std::memcmp(previous.pin, record.pin.data(), 6) != 0)
            return false;
    } else if (existing != ESP_ERR_NVS_NOT_FOUND) return false;
    Blob blob{};
    blob.magic = Magic;
    blob.version = Version;
    blob.part = record.part;
    std::memcpy(blob.label, record.module_label, 18);
    blob.session_id = record.session_id;
    std::memcpy(blob.profile_id, record.profile_id, 17);
    for (unsigned i = 0; i < 6; ++i) blob.pin[i] = record.pin[i];
    blob.uptime_us = record.saved_uptime_us;
    blob.unix_sec = record.saved_unix_sec;
    blob.crc = crc32(reinterpret_cast<const uint8_t *>(&blob),
                     offsetof(Blob, crc));
    if (nvs_set_blob(pins, key, &blob, sizeof(blob)) != ESP_OK ||
        nvs_commit(pins) != ESP_OK) return false;
    Blob readback{};
    length = sizeof(readback);
    return nvs_get_blob(pins, key, &readback, &length) == ESP_OK &&
           length == sizeof(readback) &&
           std::memcmp(&blob, &readback, sizeof(blob)) == 0;
}

} // namespace p1_vault
