// SPDX-License-Identifier: GPL-3.0-only
#include "E2Frames.h"
#include <string.h>

namespace e2 {
Collector::Collector(int segment) : segment_(segment) {
    if (segment < 0 || segment >= Segments) { valid_ = false; segment_ = 0; }
    next_[0] = next_[1] = StartFrame[segment_];
    started_[0] = started_[1] = segment_ != 0;
}

int Collector::expected() const {
    return FrameCount[segment_] * 2 + (segment_ == 0 || segment_ == 4 ? 2 : 0);
}

bool Collector::feed(uint32_t canId, uint8_t dlc, const uint8_t d[8]) {
    if (!valid_ || complete_ || canId != 0x72E || dlc != 8 || !d || d[0] != 0xE2) {
        valid_ = false; return false;
    }
    const int p = activePass_;
    const uint16_t end = StartFrame[segment_] + FrameCount[segment_];
    if (d[1] == 0x50 || d[1] == 0x45) {
        if (d[2] != p || d[3] != 0x20 || d[4] || d[5] || d[6] || d[7]) {
            valid_ = false; return false;
        }
        if (d[1] == 0x50) {
            if (segment_ != 0 || started_[p] || next_[p] != 0) {
                valid_ = false; return false;
            }
            started_[p] = true;
        } else if (segment_ != 4 || !started_[p] || next_[p] != end) {
            valid_ = false; return false;
        }
    } else {
        const uint16_t index = uint16_t(d[2]) << 8 | d[3];
        if (!started_[p] || d[1] != p || index != next_[p] || index >= end) {
            valid_ = false; return false;
        }
        memcpy(pass_[p] + (index - StartFrame[segment_]) * 4u, d + 4, 4);
        next_[p]++;
    }
    count_++;
    if (count_ > expected()) { valid_ = false; return false; }
    const bool passDone = next_[p] == end && (segment_ != 4 || d[1] == 0x45);
    if (passDone) {
        if (p == 0) activePass_ = 1;
        else {
            if (count_ != expected() ||
                memcmp(pass_[0], pass_[1], FrameCount[segment_] * 4u) != 0) {
                valid_ = false; return false;
            }
            complete_ = true;
        }
    }
    return true;
}
}
