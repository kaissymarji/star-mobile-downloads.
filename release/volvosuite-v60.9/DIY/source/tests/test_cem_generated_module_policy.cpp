#include "CemGeneratedModulePolicy.h"

#include <cassert>

using namespace cem_generated_module;

constexpr bool lossless_p1_tokens() {
    char first[18]{}, distinct_part[18]{}, distinct_session[18]{}, limit[18]{};
    return make_p1(1u, 2u, first) &&
           make_p1(1000001u, 2u, distinct_part) &&
           make_p1(1u, 65538u, distinct_session) &&
           make_p1(UINT32_MAX, UINT32_MAX, limit) &&
           std::string_view(first) == "P1-00000010000002" &&
           std::string_view(distinct_part).substr(3, 7) == "000LFLT" &&
           std::string_view(first) != distinct_part &&
           std::string_view(first) != distinct_session &&
           std::string_view(limit) == "P1-1Z141Z31Z141Z3" &&
           p1(first) && p1(distinct_part) && p1(limit);
}

static_assert(lossless_p1_tokens());
static_assert(p1("P1-1Z141Z31Z141Z3")); // full uint32 part and session
static_assert(p1("P1-123456-ABCD"));       // firmware fallback
static_assert(p1("P1-123456ABCDEF12"));    // Windows fallback
static_assert(p1("P1-ABCDEF01234567"));    // PIN-vault fallback
static_assert(p1("P1-0012345678-001"));    // older Windows fallback
static_assert(p2("P2-123ABCD-00XYZ1"));    // firmware fallback
static_assert(p2("P2-ABCDEF01234567"));    // Windows fallback
static_assert(!p1("SHOP-P1-CEM-01"));
static_assert(!p2("SHOP-P2-CEM-01"));
static_assert(!p1("ID1000000196554"));
static_assert(!p2("ID1000000196554"));

int main() {
    char invalid[18]{};
    assert(!make_p1(0, 1, invalid));
    assert(!p1("P1-123456-ABCDZ"));
    assert(!p2("P2-123ABCD-00XYZ!"));
    assert(!p1("MANUAL-UNIT-A"));
    assert(!p2("MANUAL-UNIT-B"));
}
