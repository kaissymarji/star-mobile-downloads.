/* SPDX-License-Identifier: GPL-3.0 */
/*
 * Copyright (C) 2026 Rick Hale Parker RickParker22@gmail.com
 * This work is licensed under the terms of the GNU GPL, version 3.
 */
#ifndef P2_FRAM_JOURNAL_H
#define P2_FRAM_JOURNAL_H

#include "p2_search.h"

#include <cstddef>
#include <cstdint>

namespace p2 {

constexpr uint16_t kP2JournalSlot0 = 0x5000;
constexpr uint16_t kP2JournalSlot1 = 0x5800;
constexpr uint16_t kP2JournalSlotBytes = 0x0800;
constexpr uint16_t kP2JournalEndExclusive = 0x6000;

// MB85RC256V has 32 KiB of byte-addressable FRAM. This interface makes the
// journal testable without Wire and allows an existing FRAM driver to be used.
class FramBytes {
 public:
  virtual ~FramBytes() = default;
  virtual bool read(uint16_t address, uint8_t* data, std::size_t length) = 0;
  virtual bool write(uint16_t address, const uint8_t* data,
                     std::size_t length) = 0;
};

// Two independent 2 KiB slots. A write invalidates only the inactive slot,
// writes a versioned/CRC-protected record, verifies its bytes, and commits a
// one-byte marker last. The previous slot remains valid throughout.
class P2FramJournal final : public CheckpointStore {
 public:
  explicit P2FramJournal(FramBytes& fram);
  LoadStatus load(Checkpoint& state) override;
  bool save(const Checkpoint& state) override;
  // Export the complete committed record, including version, generation and
  // CRC. Call only while the search worker is idle; pages from different
  // generations must never be combined by a host.
  LoadStatus export_archive(uint8_t* record, std::size_t capacity,
                            std::size_t& length, Checkpoint& state,
                            uint64_t& generation);
  // Parse through the same CRC/version validator as a FRAM load, then append
  // as a new atomic generation. The caller must freshly identify the CEM and
  // obtain explicit same-physical-module confirmation before invoking this.
  bool import_archive(const uint8_t* record, std::size_t length,
                      const ModuleBinding& binding,
                      uint32_t expected_fingerprint);
  // Read the v6 mode tag before any live CAN exchange on archive import.
  // Unknown includes all older records, which cannot be resumed safely.
  static ConnectionMode archive_connection_mode(const uint8_t* record,
                                                std::size_t length);
  // Explicitly start a new P2 search; clears only 0x5000..0x5fff.
  bool clear();

 private:
  FramBytes& fram_;
  bool initialized_ = false;
  bool corrupt_ = false;
  int8_t activeSlot_ = -1;
  uint64_t generation_ = 0;
};

} // namespace p2

#ifdef ARDUINO
class TwoWire;
namespace p2 {

// ESP32/Arduino I2C implementation for MB85RC256V. Call wire.begin(SDA,SCL)
// and set its clock in firmware setup before constructing/using the journal.
class WireFramBytes final : public FramBytes {
 public:
  explicit WireFramBytes(TwoWire& wire, uint8_t i2cAddress = 0x50);
  bool read(uint16_t address, uint8_t* data, std::size_t length) override;
  bool write(uint16_t address, const uint8_t* data,
             std::size_t length) override;

 private:
  TwoWire& wire_;
  uint8_t i2cAddress_;
};

} // namespace p2
#endif

#ifdef ESP_PLATFORM
#include "driver/i2c.h"
namespace p2 {

// ESP-IDF adapter for an MB85RC256V on a bus already initialized by firmware.
// This shares the existing P3 I2C_NUM_0 driver; it does not install it again.
class IdfFramBytes final : public FramBytes {
 public:
  explicit IdfFramBytes(i2c_port_t port = I2C_NUM_0,
                        uint8_t i2cAddress = 0x50);
  bool read(uint16_t address, uint8_t* data, std::size_t length) override;
  bool write(uint16_t address, const uint8_t* data,
             std::size_t length) override;

 private:
  i2c_port_t port_;
  uint8_t i2cAddress_;
};

} // namespace p2
#endif
#endif // P2_FRAM_JOURNAL_H
