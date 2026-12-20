// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>

namespace p1_depth_status_cache {

// Idle status polling can reuse a FRAM snapshot until a worker or an
// archive import may have changed the record. An explicit invalidation is
// required for archive imports because they do not start a worker.
template <typename Record>
class DiscoveryCache {
public:
    bool copy_if_current(bool worker_running, uint32_t live_session,
                         uint32_t live_generation, Record &out,
                         uint32_t &generation) {
        if (worker_running || (valid_ && live_session &&
            (live_session != record_.session_id ||
             live_generation != generation_)))
            valid_ = false;
        if (!valid_) return false;
        out = record_;
        generation = generation_;
        return true;
    }

    void store(const Record &record, uint32_t generation) {
        record_ = record;
        generation_ = generation;
        valid_ = true;
    }

    void invalidate() { valid_ = false; }

private:
    Record record_{};
    uint32_t generation_ = 0;
    bool valid_ = false;
};

} // namespace p1_depth_status_cache
