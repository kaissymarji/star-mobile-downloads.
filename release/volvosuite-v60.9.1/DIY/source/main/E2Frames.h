// Strict paired-pass decoder for the tested P3 CEM RAM loader.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace e2 {
constexpr int Segments = 5;
constexpr int ImageBytes = 8192;
constexpr int ChunkBytes = 32;
constexpr int Chunks = ImageBytes / ChunkBytes;
constexpr uint16_t StartFrame[Segments] = {0, 512, 1024, 1536, 1792};
constexpr uint16_t FrameCount[Segments] = {512, 512, 512, 256, 256};

class Collector {
public:
    explicit Collector(int segment);
    bool feed(uint32_t canId, uint8_t dlc, const uint8_t data[8]);
    bool complete() const { return complete_; }
    bool valid() const { return valid_; }
    int count() const { return count_; }
    int expected() const;
    size_t length() const { return FrameCount[segment_] * 4u; }
    const uint8_t *bytes() const { return pass_[0]; }
private:
    int segment_;
    uint8_t pass_[2][2048] = {};
    uint16_t next_[2] = {};
    bool started_[2] = {};
    int activePass_ = 0;
    int count_ = 0;
    bool complete_ = false;
    bool valid_ = true;
};
}
