// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#ifndef CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE
#define CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE 0
#endif

namespace cem_identity_probe {

struct Gate {
    bool native_usb = false;
    bool platform_selected = false;
    bool bench_mode = false;
    bool workers_idle = false;
    bool auto_resume_disarmed = false;
    bool transport_released = false;
    bool credential_session_clear = false;
};

constexpr bool permitted(const Gate &gate) {
    return gate.native_usb && gate.platform_selected && gate.bench_mode &&
           gate.workers_idle && gate.auto_resume_disarmed &&
           gate.transport_released && gate.credential_session_clear;
}

} // namespace cem_identity_probe
