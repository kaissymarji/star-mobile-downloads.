// SPDX-License-Identifier: GPL-3.0-only
#include "P1MemoryIdentity.h"

#include <cassert>
#include <cstring>
#include <initializer_list>

int main() {
    p1_memory_identity::Labels labels{};
    // The same selection rule applies whether the live-verified credential
    // came from a saved NVS record or the previous RAM session.
    for (const char *credential : {"SAVED-CEM", "SESSION-CEM"}) {
        assert(p1_memory_identity::select("CURRENT-CEM", nullptr,
                                          credential, &labels));
        assert(std::strcmp(labels.current, "CURRENT-CEM") == 0);
        assert(std::strcmp(labels.credential, credential) == 0);
        assert(labels.supplied && labels.credential_differs);
        assert(p1_memory_identity::select(nullptr, "P1-ABCDEF12345678",
                                          credential, &labels));
        assert(std::strcmp(labels.current, "P1-ABCDEF12345678") == 0);
        assert(std::strcmp(labels.credential, credential) == 0);
        assert(!labels.supplied && labels.credential_differs);
    }
    assert(p1_memory_identity::select("CURRENT-CEM", nullptr,
                                      "CURRENT-CEM", &labels));
    assert(!labels.credential_differs);
    assert(p1_memory_identity::select("CURRENT-CEM", nullptr,
                                      nullptr, &labels));
    assert(labels.credential[0] == 0);
    assert(!p1_memory_identity::select("BAD LABEL", nullptr,
                                       "SAVED-CEM", &labels));
    assert(!p1_memory_identity::select(nullptr, nullptr,
                                       "SAVED-CEM", &labels));
}
