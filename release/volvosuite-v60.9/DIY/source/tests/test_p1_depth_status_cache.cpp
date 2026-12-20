// SPDX-License-Identifier: GPL-3.0-only
#include "P1DepthStatusCache.h"

#include <cassert>
#include <cstdint>

struct Record {
    uint32_t session_id = 0;
    uint32_t part = 0;
};

int main() {
    p1_depth_status_cache::DiscoveryCache<Record> cache;
    Record reported{};
    uint32_t generation = 0;
    assert(!cache.copy_if_current(false, 0, 0, reported, generation));

    cache.store(Record{17, 23456789}, 3);
    // An idle firmware status has no live worker session. The cached record
    // can be used until a same-boot archive import explicitly invalidates it.
    assert(cache.copy_if_current(false, 0, 0, reported, generation));
    assert(reported.session_id == 17 && generation == 3);
    cache.invalidate();
    assert(!cache.copy_if_current(false, 0, 0, reported, generation));
    cache.store(Record{29, 34567890}, 9);
    assert(cache.copy_if_current(false, 0, 0, reported, generation));
    assert(reported.session_id == 29 && reported.part == 34567890 &&
           generation == 9);

    // Starting a worker and observing a changed live tuple both invalidate.
    assert(!cache.copy_if_current(true, 29, 9, reported, generation));
    cache.store(Record{29, 34567890}, 9);
    assert(!cache.copy_if_current(false, 29, 10, reported, generation));
    cache.store(Record{29, 34567890}, 10);
    assert(!cache.copy_if_current(false, 30, 10, reported, generation));
}
