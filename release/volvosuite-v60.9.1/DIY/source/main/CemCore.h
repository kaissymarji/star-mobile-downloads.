// Derived P3 seed/key algorithm: vtl/volvo-cem-cracker, GPL-3.0-only.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace cem {

bool validVin(const char *vin);
bool rawPinFromIndex(uint32_t index, uint8_t pin[5]);
bool decimalPinBytes(const char *decimal, uint8_t pin[5]);
void p3Hash(const uint8_t seed[3], const uint8_t pin[5], uint8_t key[3]);
bool firstBcdAlias(const uint8_t seed[3], const uint8_t acceptedKey[3], char decimal[11]);
uint32_t crc32(const uint8_t *data, size_t size);

enum class VinStep { Ignored, More, Done, Error };

class VinIsoTp {
public:
    VinIsoTp();
    VinStep feed(const uint8_t frame[8]);
    bool done() const { return done_; }
    const char *vin() const { return done_ ? vin_ : ""; }
    void reset();
private:
    uint8_t payload_[27];
    uint8_t length_;
    uint8_t used_;
    uint8_t nextSeq_;
    bool started_;
    bool done_;
    char vin_[18];
};

} // namespace cem
