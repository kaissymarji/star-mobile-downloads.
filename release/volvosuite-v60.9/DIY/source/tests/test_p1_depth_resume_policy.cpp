#include "P1DepthResumePolicy.h"

#include <cassert>
#include <cstdio>

int main() {
    using p1_depth_resume::Decision;
    using p1_depth_resume::check;

    assert(check(false, false, 0) == Decision::Allow);
    assert(check(true, false, 0) == Decision::ConfirmationRequired);
    assert(check(true, false, 12345678) == Decision::ConfirmationRequired);
    assert(check(true, true, 0) == Decision::LivePartRequired);
    assert(check(true, true, 12345678) == Decision::Allow);
    std::puts("P1 depth resume confirmation policy: OK");
}
