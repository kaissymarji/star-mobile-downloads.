#include "P2WorkerTeardownPolicy.h"
#include "P2SearchApp.h"

#include <cassert>
#include <cstring>
#include <cstdio>

int main() {
    using namespace p2_worker_teardown;
    const p2_app::Status idle{};
    assert(!idle.transport_release_checked && !idle.transport_released);
    Observation good{};
    good.exit_attempted = true;
    const Result complete = assess(good);
    assert(complete.transport_released && complete.exit_tx_confirmed &&
           complete.released);
    assert(std::strcmp(diagnostic("", complete), "") == 0);

    Observation already_stopped{};
    const Result no_second_exit = assess(already_stopped);
    assert(no_second_exit.transport_released &&
           !no_second_exit.exit_tx_confirmed && !no_second_exit.released);
    assert(std::strcmp(diagnostic("verify_identity_failed", no_second_exit),
                       "verify_identity_failed") == 0);
    assert(std::strcmp(diagnostic("", no_second_exit),
                       "p2_exit_tx_unconfirmed") == 0);

    Observation exit_failed = good;
    exit_failed.exit_tx_fault = true;
    const Result failed_exit = assess(exit_failed);
    assert(failed_exit.transport_released && !failed_exit.exit_tx_confirmed);
    assert(std::strcmp(diagnostic("", failed_exit),
                       "p2_exit_tx_unconfirmed") == 0);

    Observation bus_still_owned = good;
    bus_still_owned.can_ready = true;
    const Result failed_transport = assess(bus_still_owned);
    assert(!failed_transport.transport_released &&
           failed_transport.exit_tx_confirmed && !failed_transport.released);
    assert(std::strcmp(diagnostic("", failed_transport),
                       "p2_transport_release_failed") == 0);
    assert(std::strcmp(diagnostic("verify_identity_failed", failed_transport),
                       "verify_identity_failed") == 0);

    // Driver teardown can fail even if its ready flags end up false. The
    // checked result, rather than idle flags alone, controls the UI echo.
    Observation driver_teardown_failed = good;
    driver_teardown_failed.local_release_fault = true;
    const Result failed_driver_release = assess(driver_teardown_failed);
    assert(!failed_driver_release.transport_released &&
           failed_driver_release.exit_tx_confirmed &&
           !failed_driver_release.released);
    assert(std::strcmp(diagnostic("", failed_driver_release),
                       "p2_transport_release_failed") == 0);

    std::puts("P2 worker teardown diagnostics passed");
}
