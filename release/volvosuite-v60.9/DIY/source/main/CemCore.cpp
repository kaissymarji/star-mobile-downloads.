// Derived P3 seed/key algorithm: vtl/volvo-cem-cracker, GPL-3.0-only.
// SPDX-License-Identifier: GPL-3.0-only
#include "CemCore.h"

#include <string.h>

namespace cem {

bool validVin(const char *vin) {
    if (!vin || strlen(vin) != 17) return false;
    for (int i = 0; i < 17; ++i) {
        const char c = vin[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'H') ||
              (c >= 'J' && c <= 'N') || c == 'P' || c == 'R' ||
              (c >= 'S' && c <= 'Z'))) return false;
    }
    return true;
}

bool rawPinFromIndex(uint32_t index, uint8_t pin[5]) {
    if (!pin || index > 0xFFFFFFu) return false;
    pin[0] = 0; pin[1] = 0;
    pin[2] = static_cast<uint8_t>(index >> 16);
    pin[3] = static_cast<uint8_t>(index >> 8);
    pin[4] = static_cast<uint8_t>(index);
    return true;
}

bool decimalPinBytes(const char *decimal, uint8_t pin[5]) {
    if (!decimal || strlen(decimal) != 10) return false;
    for (int i = 0; i < 5; ++i) {
        char a = decimal[2 * i], b = decimal[2 * i + 1];
        if (a < '0' || a > '9' || b < '0' || b > '9') return false;
        pin[i] = static_cast<uint8_t>(((a - '0') << 4) | (b - '0'));
    }
    return true;
}

void p3Hash(const uint8_t seed[3], const uint8_t pin[5], uint8_t key[3]) {
    uint64_t k = 0;
    for (int i = 0; i < 3; ++i) k |= uint64_t(seed[i]) << (8 * i);
    for (int i = 0; i < 5; ++i) k |= uint64_t(pin[i]) << (8 * (i + 3));
    uint32_t state = 0x00C541A9;
    for (int i = 0; i < 64; ++i) {
        if (((uint64_t(state) ^ k) & 1u) != 0) state ^= 0x01212050;
        state >>= 1;
        k >>= 1;
    }
    uint8_t n[6];
    for (int i = 0; i < 6; ++i) n[i] = static_cast<uint8_t>((state >> (4 * i)) & 15);
    key[0] = static_cast<uint8_t>((n[2] << 4) | n[1]);
    key[1] = static_cast<uint8_t>((n[3] << 4) | n[5]);
    key[2] = static_cast<uint8_t>((n[0] << 4) | n[4]);
}

static uint32_t pack(const uint8_t key[3]) {
    return uint32_t(key[0]) | (uint32_t(key[1]) << 8) | (uint32_t(key[2]) << 16);
}

static uint8_t bcd(int value) {
    return static_cast<uint8_t>(((value / 10) << 4) | (value % 10));
}

static bool isBcd(uint8_t value) {
    return (value >> 4) <= 9 && (value & 15) <= 9;
}

bool firstBcdAlias(const uint8_t seed[3], const uint8_t acceptedKey[3], char decimal[11]) {
    uint32_t values[24] = {};
    uint32_t masks[24] = {};
    uint8_t zeroPin[5] = {};
    uint8_t key[3];
    p3Hash(seed, zeroPin, key);
    const uint32_t base = pack(key);
    for (int bit = 0; bit < 24; ++bit) {
        uint8_t pin[5] = {};
        pin[2] = static_cast<uint8_t>(1u << bit);
        pin[3] = static_cast<uint8_t>((1u << bit) >> 8);
        pin[4] = static_cast<uint8_t>((1u << bit) >> 16);
        p3Hash(seed, pin, key);
        uint32_t value = pack(key) ^ base;
        uint32_t mask = 1u << bit;
        bool inserted = false;
        for (int outputBit = 23; outputBit >= 0; --outputBit) {
            if (((value >> outputBit) & 1u) == 0) continue;
            if (values[outputBit]) {
                value ^= values[outputBit];
                mask ^= masks[outputBit];
            } else {
                values[outputBit] = value;
                masks[outputBit] = mask;
                inserted = true;
                break;
            }
        }
        if (!inserted) return false;
    }
    const uint32_t target = pack(acceptedKey);
    for (int first = 0; first < 100; ++first) {
        for (int second = 0; second < 100; ++second) {
            uint8_t pin[5] = {bcd(first), bcd(second), 0, 0, 0};
            p3Hash(seed, pin, key);
            uint32_t delta = target ^ pack(key);
            uint32_t bits = 0;
            for (int outputBit = 23; outputBit >= 0; --outputBit) {
                if (((delta >> outputBit) & 1u) == 0) continue;
                if (!values[outputBit]) return false;
                delta ^= values[outputBit];
                bits ^= masks[outputBit];
            }
            if (delta != 0) return false;
            pin[2] = static_cast<uint8_t>(bits);
            pin[3] = static_cast<uint8_t>(bits >> 8);
            pin[4] = static_cast<uint8_t>(bits >> 16);
            if (!isBcd(pin[2]) || !isBcd(pin[3]) || !isBcd(pin[4])) continue;
            p3Hash(seed, pin, key);
            if (memcmp(key, acceptedKey, 3) != 0) return false;
            for (int i = 0; i < 5; ++i) {
                decimal[2 * i] = char('0' + (pin[i] >> 4));
                decimal[2 * i + 1] = char('0' + (pin[i] & 15));
            }
            decimal[10] = 0;
            return true;
        }
    }
    return false;
}

uint32_t crc32(const uint8_t *data, size_t size) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
    return ~crc;
}

VinIsoTp::VinIsoTp() { reset(); }

void VinIsoTp::reset() {
    memset(payload_, 0, sizeof(payload_));
    memset(vin_, 0, sizeof(vin_));
    length_ = 0;
    used_ = 0;
    nextSeq_ = 1;
    started_ = false;
    done_ = false;
}

VinStep VinIsoTp::feed(const uint8_t frame[8]) {
    if (!frame || done_) return VinStep::Error;
    if (!started_) {
        if (frame[0] != 0x10) return VinStep::Ignored;
        if ((frame[1] != 20 && frame[1] != 27) ||
            frame[2] != 0x62 || frame[3] != 0xF1 || frame[4] != 0x90)
            return VinStep::Error;
        length_ = frame[1];
        memcpy(payload_, frame + 2, 6);
        used_ = 6;
        started_ = true;
        return VinStep::More;
    }
    if (frame[0] != static_cast<uint8_t>(0x20 | nextSeq_)) return VinStep::Error;
    size_t count = length_ - used_;
    if (count > 7) count = 7;
    memcpy(payload_ + used_, frame + 1, count);
    used_ += static_cast<uint8_t>(count);
    ++nextSeq_;
    if (used_ < length_) return VinStep::More;
    for (int i = 20; i < length_; ++i) if (payload_[i] != 0) return VinStep::Error;
    memcpy(vin_, payload_ + 3, 17);
    vin_[17] = 0;
    if (!validVin(vin_)) return VinStep::Error;
    done_ = true;
    return VinStep::Done;
}

} // namespace cem
