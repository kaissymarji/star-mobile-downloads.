// SPDX-License-Identifier: GPL-3.0-only
// Exercises the production P1 NVS codec with an in-memory NVS implementation.
#include "../main/P1Vault.h"

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

struct FakeNvs {
    std::map<std::string, std::vector<uint8_t>> entries;
    std::map<std::string, std::vector<uint8_t>> durable;
    bool fail_commit = false;
};
struct FakeIterator {
    FakeNvs *nvs = nullptr;
    std::vector<std::string> keys;
    std::size_t index = 0;
};

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key,
                       void *value, std::size_t *length) {
    if (!handle || !key || !length) return ESP_ERR_NVS_NOT_FOUND;
    const auto found = handle->entries.find(key);
    if (found == handle->entries.end()) return ESP_ERR_NVS_NOT_FOUND;
    const std::size_t required = found->second.size();
    if (!value || *length < required) {
        *length = required;
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    std::memcpy(value, found->second.data(), required);
    *length = required;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key,
                       const void *value, std::size_t length) {
    if (!handle || !key || !value || !length) return ESP_ERR_NVS_NOT_FOUND;
    const auto *first = static_cast<const uint8_t *>(value);
    handle->entries[key] = std::vector<uint8_t>(first, first + length);
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle) {
    if (!handle || handle->fail_commit) return ESP_ERR_NVS_NOT_FOUND;
    handle->durable = handle->entries;
    return ESP_OK;
}

esp_err_t nvs_entry_find_in_handle(nvs_handle_t handle, nvs_type_t type,
                                    nvs_iterator_t *iterator) {
    if (!handle || type != NVS_TYPE_BLOB || !iterator ||
        handle->entries.empty()) return ESP_ERR_NVS_NOT_FOUND;
    auto *created = new FakeIterator{};
    created->nvs = handle;
    for (const auto &entry : handle->entries)
        created->keys.push_back(entry.first);
    *iterator = created;
    return ESP_OK;
}

esp_err_t nvs_entry_info(nvs_iterator_t iterator, nvs_entry_info_t *info) {
    if (!iterator || !info || iterator->index >= iterator->keys.size())
        return ESP_ERR_NVS_NOT_FOUND;
    *info = nvs_entry_info_t{};
    std::snprintf(info->key, sizeof(info->key), "%s",
                  iterator->keys[iterator->index].c_str());
    return ESP_OK;
}

esp_err_t nvs_entry_next(nvs_iterator_t *iterator) {
    if (!iterator || !*iterator) return ESP_ERR_NVS_NOT_FOUND;
    ++(*iterator)->index;
    return (*iterator)->index < (*iterator)->keys.size() ?
        ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

void nvs_release_iterator(nvs_iterator_t iterator) { delete iterator; }

namespace {

uint32_t crc32(const uint8_t *bytes, std::size_t length) {
    uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

void label(char out[18], const char *value) {
    std::memset(out, 0, 18);
    assert(std::strlen(value) <= 17);
    std::memcpy(out, value, std::strlen(value));
}

void profile(char out[17], const char *value) {
    std::memset(out, 0, 17);
    assert(std::strlen(value) <= 16);
    std::memcpy(out, value, std::strlen(value));
}

#pragma pack(push, 1)
struct LegacyBlob {
    uint32_t magic;
    uint8_t version;
    uint32_t part;
    char module[18];
    uint8_t pin[6];
    uint64_t uptime_us;
    uint64_t unix_sec;
    uint32_t crc;
};
#pragma pack(pop)

void seed_legacy(FakeNvs &nvs, uint32_t part) {
    LegacyBlob old{};
    old.magic = 0x31564e50u;
    old.version = 1;
    old.part = part;
    label(old.module, "P1-ABCDEF12345678");
    const uint8_t pin[6] = {0x15, 0x54, 0x01, 0x03, 0x30, 0x39};
    std::memcpy(old.pin, pin, sizeof(pin));
    old.uptime_us = 1234;
    old.unix_sec = 5678;
    old.crc = crc32(reinterpret_cast<const uint8_t *>(&old),
                    offsetof(LegacyBlob, crc));
    uint8_t key_input[4 + 17]{};
    for (unsigned i = 0; i < 4; ++i)
        key_input[i] = static_cast<uint8_t>(part >> (8u * i));
    std::memcpy(key_input + 4, old.module, 17);
    char key[16]{};
    std::snprintf(key, sizeof(key), "p1%08lx",
                  static_cast<unsigned long>(crc32(key_input,
                                                    sizeof(key_input))));
    const auto *first = reinterpret_cast<const uint8_t *>(&old);
    nvs.entries[key] = std::vector<uint8_t>(first, first + sizeof(old));
}

} // namespace

int main() {
    FakeNvs nvs{};
    constexpr uint32_t part = 23456789u; // Invented test part, never a gate.
    p1_vault::Record first{};
    first.part = part;
    label(first.module_label, "UNIT-A");
    first.session_id = 101;
    profile(first.profile_id, "P1-KNOWN-PIN");
    first.pin = {{0x15, 0x54, 0x01, 0x03, 0x30, 0x39}};
    first.saved_uptime_us = 1000;
    assert(p1_vault::save(&nvs, first));
    assert(nvs.entries.size() == 1);

    p1_vault::Record loaded{};
    assert(p1_vault::load_bound(&nvs, part, first.module_label,
                                101, first.profile_id, &loaded));
    assert(loaded.session_id == 101 && loaded.pin == first.pin &&
           std::strcmp(loaded.module_label, "UNIT-A") == 0 &&
           std::strcmp(loaded.profile_id, "P1-KNOWN-PIN") == 0);
    // A worker that commits before publishing Found survives an immediate
    // reset with no RAM PIN cache or main-loop polling opportunity.
    nvs.entries.clear();
    nvs.entries = nvs.durable;
    assert(p1_vault::load_bound(&nvs, part, first.module_label,
                                first.session_id, first.profile_id, &loaded));
    assert(loaded.pin == first.pin);
    p1_vault::Record interrupted = first;
    label(interrupted.module_label, "ID1000000196554");
    interrupted.session_id = 303;
    profile(interrupted.profile_id, "P1-KNOWN-PIN");
    interrupted.pin.fill(0); // The all-zero control PIN follows this path.
    FakeNvs reset_window_nvs{};
    reset_window_nvs.fail_commit = true;
    assert(!p1_vault::save(&reset_window_nvs, interrupted));
    reset_window_nvs.entries = reset_window_nvs.durable;
    reset_window_nvs.fail_commit = false;
    assert(!p1_vault::load_bound(&reset_window_nvs, part,
                                 interrupted.module_label,
                                 interrupted.session_id,
                                 interrupted.profile_id, &loaded));
    assert(p1_vault::save(&reset_window_nvs, interrupted));
    reset_window_nvs.entries = reset_window_nvs.durable;
    assert(p1_vault::load_bound(&reset_window_nvs, part,
                                interrupted.module_label,
                                interrupted.session_id,
                                interrupted.profile_id, &loaded));
    assert(loaded.pin == interrupted.pin);
    assert(!p1_vault::load_bound(&nvs, part, first.module_label,
                                 102, first.profile_id, &loaded));
    char other_profile[17]{};
    profile(other_profile, "P1-S3-ACK80");
    assert(!p1_vault::load_bound(&nvs, part, first.module_label,
                                 101, other_profile, &loaded));

    p1_vault::Record second = first;
    second.session_id = 102;
    second.pin[0] = 0x64;
    assert(p1_vault::save(&nvs, second));
    assert(nvs.entries.size() == 2); // Same part/label, different session.
    assert(p1_vault::load_bound(&nvs, part, second.module_label,
                                102, second.profile_id, &loaded));
    assert(loaded.pin == second.pin);
    assert(p1_vault::load_bound(&nvs, part, first.module_label,
                                101, first.profile_id, &loaded));
    assert(loaded.pin == first.pin);
    p1_vault::Record other_profile_record = first;
    profile(other_profile_record.profile_id, "P1-S3-ACK80");
    other_profile_record.pin[0] = 0x72;
    assert(p1_vault::save(&nvs, other_profile_record));
    assert(nvs.entries.size() == 3); // Same part/label/session, new profile.
    assert(p1_vault::load_bound(&nvs, part, first.module_label,
                                101, other_profile_record.profile_id,
                                &loaded));
    assert(loaded.pin == other_profile_record.pin);
    nvs.entries.clear(); // Simulate reset before the next main-loop poll.
    nvs.entries = nvs.durable;
    assert(p1_vault::load_bound(&nvs, part, first.module_label,
                                101, other_profile_record.profile_id,
                                &loaded));
    assert(loaded.pin == other_profile_record.pin);
    p1_vault::Record other_physical = first;
    label(other_physical.module_label, "UNIT-B");
    other_physical.pin[0] = 0x86;
    assert(p1_vault::save(&nvs, other_physical));
    assert(nvs.entries.size() == 4); // Same part/session/profile, new unit.
    assert(p1_vault::load_bound(&nvs, part, other_physical.module_label,
                                101, other_physical.profile_id, &loaded));
    assert(loaded.pin == other_physical.pin);
    p1_vault::Record conflicting = first;
    conflicting.pin[0] = 0x99;
    assert(!p1_vault::save(&nvs, conflicting)); // Exact tuple cannot change PIN.
    assert(p1_vault::load_bound(&nvs, part, first.module_label,
                                101, first.profile_id, &loaded));
    assert(loaded.pin == first.pin);

    p1_vault::Record invalid = first;
    invalid.session_id = 0;
    assert(!p1_vault::save(&nvs, invalid));
    invalid = first;
    invalid.profile_id[0] = 'p';
    assert(!p1_vault::save(&nvs, invalid));
    invalid = first;
    invalid.module_label[7] = 'X'; // Bytes after the NUL are ambiguous.
    assert(!p1_vault::save(&nvs, invalid));
    invalid = first;
    invalid.module_label[0] = 0;
    assert(!p1_vault::save(&nvs, invalid));

    p1_vault::Record long_label = first;
    label(long_label.module_label, "P1-1234567890ABCD");
    long_label.session_id = 103;
    assert(p1_vault::save(&nvs, long_label));

    seed_legacy(nvs, part);
    bool saw_legacy = false, saw_first = false, saw_second = false;
    for (uint32_t i = 0;; ++i) {
        p1_vault::Record item{};
        if (!p1_vault::load_by_part(&nvs, part, i, &item)) break;
        if (item.session_id == 0) {
            saw_legacy = true;
            assert(item.profile_id[0] == 0 &&
                   std::strcmp(item.module_label,
                               "P1-ABCDEF12345678") == 0);
            assert(!p1_vault::save(&nvs, item)); // PNV1 is read-only.
        } else if (item.session_id == 101) saw_first = true;
        else if (item.session_id == 102) saw_second = true;
    }
    assert(saw_legacy && saw_first && saw_second);
    char legacy_label[18]{};
    label(legacy_label, "P1-ABCDEF12345678");
    assert(!p1_vault::load_bound(&nvs, part, legacy_label,
                                 101, first.profile_id, &loaded));
    assert(p1_vault::load(&nvs, part, legacy_label, &loaded));
    assert(loaded.session_id == 0 && loaded.pin == first.pin);
    assert(p1_vault::load(&nvs, part, first.module_label, &loaded));
    assert(loaded.session_id != 0);

    std::puts("P1 vault bound NVS and legacy recall: OK");
}
