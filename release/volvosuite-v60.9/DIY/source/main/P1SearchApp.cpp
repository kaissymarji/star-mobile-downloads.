// SPDX-License-Identifier: GPL-3.0-only
// Compatibility shell for retired P1 diagnostics and the explicit legacy
// P1JR erase command. The production P1 worker is P1AltSearchApp and uses
// only the P1S3 FRAM slots for search checkpoints. P1S5 overlaps those
// addresses; P1AltSearchApp checks ownership before clearing or writing.
#include "P1SearchApp.h"
#include "p2_fram_journal.h"

#include <array>
#include <cstring>

namespace p1_app {
namespace {
bool fram_ready = false;
}

void set_storage_ready(bool ready) { fram_ready = ready; }
bool worker_idle() { return true; }
bool request_stop() { return false; }
B0Diagnostic b0_diagnostic(uint32_t) { return {}; }
PulseAudit pulse_audit(uint32_t, bool, bool) { return {}; }
void grid_diagnostic(uint32_t, GridDiagnostic &out,
                     GridProgressCallback, const void *) { out = {}; }
void holdout_diagnostic(uint32_t, HoldoutDiagnostic &out,
                        GridProgressCallback, const void *) { out = {}; }
void twopass_diagnostic(uint32_t, TwoPassDiagnostic &out,
                        GridProgressCallback, const void *) { out = {}; }
void request_b0_diagnostic_cancel() {}
FramDiagnostic fram_diagnostic() {
    FramDiagnostic out{};
    std::strncpy(out.error, "p1_fram_diagnostic_retired",
                 sizeof(out.error) - 1);
    return out;
}
StartCode start(const char *, bool, bool, bool, uint32_t, bool) {
    return StartCode::TimingFailed;
}
bool reset_checkpoint(bool) {
    // Explicit one-time wipe of the old P1JR journal only. P2 begins at
    // 0x5000. Never invoked at boot, identify, or search start.
    if (!fram_ready) return false;
    p2::IdfFramBytes bytes{I2C_NUM_0};
    std::array<uint8_t, 64> zeros{};
    std::array<uint8_t, 64> check{};
    for (uint16_t address = 0x4100; address < 0x5000;
         address = static_cast<uint16_t>(address + zeros.size())) {
        if (!bytes.write(address, zeros.data(), zeros.size()) ||
            !bytes.read(address, check.data(), check.size()) ||
            check != zeros) return false;
    }
    return true;
}
void clear_speed_state() {}
bool select_pacing(p1_pacing::Mode) { return false; }
Status snapshot() { return {}; }
bool reveal(char[13], uint32_t *, char[18]) { return false; }
const char *start_code_name(StartCode) { return "p1_legacy_search_retired"; }

} // namespace p1_app
