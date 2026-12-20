#include "P2AutoResumeBinding.h"

#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    constexpr char Fingerprint[] = "ID1000000123456";
    constexpr char Generated[] = "P2-12345678901234";
    constexpr char Profile[] = "P2-COMBINED-S4";
    static_assert(sizeof(Fingerprint) == 16);
    static_assert(sizeof(Generated) == 18);
    assert(p2_auto_binding::valid_module(Fingerprint));
    assert(p2_auto_binding::valid_module(Generated));
    assert(p2_auto_binding::valid_token(Profile, 17));

    char stored_fingerprint[18]{};
    std::memcpy(stored_fingerprint, Fingerprint, sizeof(Fingerprint));
    assert(p2_auto_binding::matches_nvs_string(Fingerprint,
                                               stored_fingerprint, 16));
    assert(!p2_auto_binding::matches_nvs_string(Fingerprint,
                                                stored_fingerprint, 18));
    stored_fingerprint[7] = '9';
    assert(!p2_auto_binding::matches_nvs_string(Fingerprint,
                                                stored_fingerprint, 16));

    char stored_generated[18]{};
    std::memcpy(stored_generated, Generated, sizeof(Generated));
    assert(p2_auto_binding::matches_nvs_string(Generated, stored_generated,
                                               sizeof(Generated)));
    char stored_profile[17]{};
    std::memcpy(stored_profile, Profile, sizeof(Profile));
    assert(p2_auto_binding::matches_nvs_string(Profile, stored_profile,
                                               sizeof(Profile)));

    assert(!p2_auto_binding::valid_token("", 18));
    assert(!p2_auto_binding::valid_token("BAD TOKEN", 18));
    assert(!p2_auto_binding::valid_module("A"));
    assert(!p2_auto_binding::valid_module("ID1000000000000"));
    char unterminated[18];
    std::memset(unterminated, 'A', sizeof(unterminated));
    assert(!p2_auto_binding::valid_token(unterminated,
                                         sizeof(unterminated)));
    std::puts("P2 dynamic auto-resume NVS binding: OK");
}
