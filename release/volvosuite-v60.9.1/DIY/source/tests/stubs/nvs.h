// SPDX-License-Identifier: GPL-3.0-only
// Host-only NVS declarations for exercising the production P1 vault codec.
#pragma once

#include <cstddef>

using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0;
constexpr esp_err_t ESP_ERR_NVS_NOT_FOUND = 1;
constexpr esp_err_t ESP_ERR_NVS_INVALID_LENGTH = 2;

struct FakeNvs;
struct FakeIterator;
using nvs_handle_t = FakeNvs *;
using nvs_iterator_t = FakeIterator *;
enum nvs_type_t { NVS_TYPE_BLOB = 1 };
struct nvs_entry_info_t { char key[16]{}; };

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key,
                       void *value, std::size_t *length);
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key,
                       const void *value, std::size_t length);
esp_err_t nvs_commit(nvs_handle_t handle);
esp_err_t nvs_entry_find_in_handle(nvs_handle_t handle, nvs_type_t type,
                                    nvs_iterator_t *iterator);
esp_err_t nvs_entry_info(nvs_iterator_t iterator, nvs_entry_info_t *info);
esp_err_t nvs_entry_next(nvs_iterator_t *iterator);
void nvs_release_iterator(nvs_iterator_t iterator);
