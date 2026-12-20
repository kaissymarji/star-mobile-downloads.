#include "CemIdentityProbePolicy.h"
#include "protocol.hpp"

#include <cassert>

int main() {
    static_assert(CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE == 0,
                  "the unverified identity probe must default OFF");
    p2::Frame reply{p2::kRxId, true, 8,
                    {0x50, 0x96, 0x12, 0x34, 0x56, 0x78, 0x90, 0xab}};
    assert(p2::is_raw_5096_reply(reply));
    // An accepted envelope says nothing about the meaning or uniqueness of
    // the six opaque payload bytes.
    reply.id = p2::kTxId;
    assert(!p2::is_raw_5096_reply(reply));
    reply.id = p2::kRxId;
    reply.extended = false;
    assert(!p2::is_raw_5096_reply(reply));
    reply.extended = true;
    reply.length = 7;
    assert(!p2::is_raw_5096_reply(reply));
    reply.length = 8;
    reply.data[1] = 0x8e;
    assert(!p2::is_raw_5096_reply(reply));
    reply.data[1] = 0x96;
    reply.data[0] = 0xff;
    assert(!p2::is_raw_5096_reply(reply));

    cem_identity_probe::Gate gate{true, true, true, true, true, true,
                                  true};
    assert(cem_identity_probe::permitted(gate));
    gate.native_usb = false;
    assert(!cem_identity_probe::permitted(gate));
    gate.native_usb = true;
    gate.platform_selected = false;
    assert(!cem_identity_probe::permitted(gate));
    gate.platform_selected = true;
    gate.bench_mode = false;
    assert(!cem_identity_probe::permitted(gate));
    gate.bench_mode = true;
    gate.workers_idle = false;
    assert(!cem_identity_probe::permitted(gate));
    gate.workers_idle = true;
    gate.auto_resume_disarmed = false;
    assert(!cem_identity_probe::permitted(gate));
    gate.auto_resume_disarmed = true;
    gate.transport_released = false;
    assert(!cem_identity_probe::permitted(gate));
    gate.transport_released = true;
    gate.credential_session_clear = false;
    assert(!cem_identity_probe::permitted(gate));
}
