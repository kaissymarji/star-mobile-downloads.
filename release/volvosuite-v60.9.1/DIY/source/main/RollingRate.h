// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>

// A bounded rolling attempt rate. One point every 100 ms is enough for a
// responsive display without placing a sample in the search hot path.
class RollingRate3s {
public:
    static constexpr int64_t WindowUs = 3000000;
    static constexpr int64_t SampleIntervalUs = 100000;
    static constexpr size_t Capacity = 40;

    void reset() { first_ = 0; count_ = 0; }

    uint32_t observe(int64_t now_us, uint64_t attempts) {
        if (count_ && (now_us < newest().at_us ||
                       attempts < newest().attempts)) reset();
        if (count_ && now_us - newest().at_us < SampleIntervalUs)
            return rate(now_us);
        const size_t at = (first_ + count_) % Capacity;
        if (count_ == Capacity) {
            first_ = (first_ + 1) % Capacity;
            samples_[(first_ + count_ - 1) % Capacity] = {now_us, attempts};
        } else {
            samples_[at] = {now_us, attempts};
            ++count_;
        }
        while (count_ > 2 && now_us - oldest().at_us > WindowUs) {
            first_ = (first_ + 1) % Capacity;
            --count_;
        }
        return rate(now_us);
    }

    uint32_t rate(int64_t now_us) const {
        if (count_ < 2 || now_us <= oldest().at_us) return 0;
        const int64_t span = now_us - oldest().at_us;
        if (span > WindowUs + SampleIntervalUs) return 0;
        const uint64_t delta = newest().attempts - oldest().attempts;
        const uint64_t scaled = delta * 1000000u / static_cast<uint64_t>(span);
        return scaled > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(scaled);
    }

private:
    struct Sample { int64_t at_us; uint64_t attempts; };
    const Sample &oldest() const { return samples_[first_]; }
    const Sample &newest() const {
        return samples_[(first_ + count_ - 1) % Capacity];
    }
    Sample samples_[Capacity]{};
    size_t first_ = 0;
    size_t count_ = 0;
};
