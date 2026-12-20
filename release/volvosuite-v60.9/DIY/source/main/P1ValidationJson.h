// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>

namespace p1_validation_json {

struct Callbacks {
    void *ctx = nullptr;
    void (*respond)(void *ctx, const char *json, bool sensitive) = nullptr;
    void (*respond_error)(void *ctx, const char *op, const char *error) = nullptr;
};

bool try_handle_command(const char *op, const char *command_json,
                        bool workers_idle, const Callbacks &cb);

} // namespace p1_validation_json
