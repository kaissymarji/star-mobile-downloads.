/* SPDX-License-Identifier: GPL-3.0 */
/*
 * Copyright (C) 2026 Rick Hale Parker RickParker22@gmail.com
 * This work is licensed under the terms of the GNU GPL, version 3.
 */
#include "p2_fram_journal.h"

#include <algorithm>
#include <array>
#include <cstring>

#ifdef ARDUINO
#include <Wire.h>
#endif
#ifdef ESP_PLATFORM
#include "driver/i2c.h"
#include "freertos/FreeRTOS.h"
#endif

namespace p2 {
namespace {

constexpr uint8_t kCommit = 0xa5;
constexpr uint8_t kLegacyVersion = 1;
constexpr uint8_t kV2Version = 2;
constexpr uint8_t kV3Version = 3;
constexpr uint8_t kV4Version = 4;
constexpr uint8_t kV5Version = 5;
constexpr uint8_t kVersion = 6;
constexpr std::size_t kHeaderBytes = 20;
constexpr std::size_t kLegacyBasePayloadBytes = 64;
constexpr std::size_t kLegacyRankPayloadBytes = 964;
constexpr std::size_t kV2BasePayloadBytes = kLegacyBasePayloadBytes + 9;
constexpr std::size_t kV2RankPayloadBytes = kLegacyRankPayloadBytes + 9;
constexpr std::size_t kIdentityBytes = 4 + 4 + 17 + 1 + 1;
constexpr std::size_t kV3BasePayloadBytes = kV2BasePayloadBytes + kIdentityBytes;
constexpr std::size_t kV3RankPayloadBytes = kV2RankPayloadBytes + kIdentityBytes;
constexpr std::size_t kCombinedRankBytes = 8 + 100 * 4 +
    2 * 3 * kPinLength + 2 * 3 * 8;
constexpr std::size_t kV4BasePayloadBytes = kV3BasePayloadBytes + kCombinedRankBytes;
constexpr std::size_t kV4RankPayloadBytes = kV3RankPayloadBytes + kCombinedRankBytes;
constexpr std::size_t kShuffleBytes = kPinLength + 1;
constexpr std::size_t kV5BasePayloadBytes = kV4BasePayloadBytes + kShuffleBytes;
constexpr std::size_t kV5RankPayloadBytes = kV4RankPayloadBytes + kShuffleBytes;
constexpr std::size_t kBasePayloadBytes = kV5BasePayloadBytes + 1;
constexpr std::size_t kRankPayloadBytes = kV5RankPayloadBytes + 1;
static_assert(kHeaderBytes + kRankPayloadBytes < kP2JournalSlotBytes,
              "P2 checkpoint must fit in one FRAM slot");
using Header = std::array<uint8_t, kHeaderBytes>;
using Payload = std::array<uint8_t, kRankPayloadBytes>;

bool validProfileId(const std::array<char, 17>& id) {
  bool ended = false;
  unsigned length = 0;
  for (char value : id) {
    if (!value) { ended = true; continue; }
    if (ended || !((value >= 'A' && value <= 'Z') ||
                   (value >= '0' && value <= '9') ||
                   value == '-' || value == '_')) return false;
    ++length;
  }
  return ended && length > 0 && length < id.size();
}

bool validModuleIdentity(const ModuleIdentity& id) {
  bool sawValue = false;
  bool ended = false;
  for (uint8_t value : id) {
    if (value == 0) {
      ended = true;
      continue;
    }
    if (ended) return false;
    if (!((value >= 'A' && value <= 'Z') ||
          (value >= '0' && value <= '9') ||
          value == '-' || value == '_')) return false;
    sawValue = true;
  }
  return sawValue;
}

void put8(Payload& out, std::size_t& at, uint8_t value) {
  out[at++] = value;
}
void put32(Payload& out, std::size_t& at, uint32_t value) {
  for (uint8_t i = 0; i < 4; ++i) {
    put8(out, at, static_cast<uint8_t>(value));
    value >>= 8;
  }
}
void put64(Payload& out, std::size_t& at, uint64_t value) {
  for (uint8_t i = 0; i < 8; ++i) {
    put8(out, at, static_cast<uint8_t>(value));
    value >>= 8;
  }
}
uint8_t get8(const Payload& in, std::size_t& at) {
  return in[at++];
}
uint32_t get32(const Payload& in, std::size_t& at) {
  uint32_t value = 0;
  for (uint8_t i = 0; i < 4; ++i) value |= uint32_t(get8(in, at)) << (8 * i);
  return value;
}
uint64_t get64(const Payload& in, std::size_t& at) {
  uint64_t value = 0;
  for (uint8_t i = 0; i < 8; ++i) value |= uint64_t(get8(in, at)) << (8 * i);
  return value;
}

Payload encode(const Checkpoint& s) {
  Payload out{};
  std::size_t at = 0;
  put32(out, at, s.magic);
  put32(out, at, s.configFingerprint);
  for (uint8_t value : s.moduleIdentity) put8(out, at, value);
  put8(out, at, static_cast<uint8_t>(s.stage));
  put8(out, at, s.position);
  put8(out, at, s.round);
  put8(out, at, s.nextCandidate);
  put64(out, at, s.attempts);
  put64(out, at, s.bruteIndex);
  put32(out, at, s.profileAverageUs);
  put32(out, at, s.histogramMinUs);
  put32(out, at, s.histogramMaxUs);
  for (uint8_t value : s.pin) put8(out, at, value);
  put8(out, at, static_cast<uint8_t>(s.terminalStatus));
  put64(out, at, s.activeElapsedUs);
  put8(out, at, s.elapsedKnown ? 1 : 0);
  put32(out, at, s.livePart);
  put32(out, at, s.sessionId);
  for (char value : s.profileId)
    put8(out, at, static_cast<uint8_t>(value));
  put8(out, at, s.releaseVerified ? 1 : 0);
  put8(out, at, s.manualCemType ? 1 : 0);
  put8(out, at, s.rankPass);
  put8(out, at, s.rankParent);
  put8(out, at, s.rankBeamCount);
  put8(out, at, s.nextBeamCount);
  put8(out, at, s.rankDepth);
  put8(out, at, s.verifyAcceptCount);
  put8(out, at, static_cast<uint8_t>(s.verifyOrigin));
  put8(out, at, s.rankThirdWeak ? 1 : 0);
  for (uint32_t value : s.firstPassScores) put32(out, at, value);
  for (const Pin& pin : s.rankBeam)
    for (uint8_t value : pin) put8(out, at, value);
  for (const Pin& pin : s.nextBeam)
    for (uint8_t value : pin) put8(out, at, value);
  for (uint64_t value : s.rankBeamScores) put64(out, at, value);
  for (uint64_t value : s.nextBeamScores) put64(out, at, value);
  for (uint8_t value : s.shuffle) put8(out, at, value);
  put8(out, at, s.manualShuffle ? 1 : 0);
  put8(out, at, static_cast<uint8_t>(s.connectionMode));
  if (s.stage == CheckpointStage::Rank) {
    for (uint8_t value : s.candidateOrder) put8(out, at, value);
    for (uint64_t value : s.weightedGapScores) put64(out, at, value);
  }
  return out;
}

Checkpoint decode(const Payload& in, std::size_t length, uint8_t version) {
  Checkpoint s;
  std::size_t at = 0;
  s.magic = get32(in, at);
  s.configFingerprint = get32(in, at);
  for (uint8_t& value : s.moduleIdentity) value = get8(in, at);
  s.stage = static_cast<CheckpointStage>(get8(in, at));
  s.position = get8(in, at);
  s.round = get8(in, at);
  s.nextCandidate = get8(in, at);
  s.attempts = get64(in, at);
  s.bruteIndex = get64(in, at);
  s.profileAverageUs = get32(in, at);
  s.histogramMinUs = get32(in, at);
  s.histogramMaxUs = get32(in, at);
  for (uint8_t& value : s.pin) value = get8(in, at);
  s.terminalStatus = static_cast<ResultStatus>(get8(in, at));
  if (version >= kV2Version) {
    s.activeElapsedUs = get64(in, at);
    s.elapsedKnown = get8(in, at) == 1;
  }
  if (version >= kV3Version) {
    s.livePart = get32(in, at);
    s.sessionId = get32(in, at);
    for (char &value : s.profileId)
      value = static_cast<char>(get8(in, at));
    s.releaseVerified = get8(in, at) == 1;
    s.manualCemType = get8(in, at) == 1;
  }
  if (version >= kV4Version) {
    s.rankPass = get8(in, at);
    s.rankParent = get8(in, at);
    s.rankBeamCount = get8(in, at);
    s.nextBeamCount = get8(in, at);
    s.rankDepth = get8(in, at);
    s.verifyAcceptCount = get8(in, at);
    s.verifyOrigin = static_cast<CheckpointStage>(get8(in, at));
    s.rankThirdWeak = get8(in, at) == 1;
    for (uint32_t& value : s.firstPassScores) value = get32(in, at);
    for (Pin& pin : s.rankBeam)
      for (uint8_t& value : pin) value = get8(in, at);
    for (Pin& pin : s.nextBeam)
      for (uint8_t& value : pin) value = get8(in, at);
    for (uint64_t& value : s.rankBeamScores) value = get64(in, at);
    for (uint64_t& value : s.nextBeamScores) value = get64(in, at);
  }
  if (version >= kV5Version) {
    for (uint8_t& value : s.shuffle) value = get8(in, at);
    s.manualShuffle = get8(in, at) == 1;
  } else if (version == kV4Version) {
    const bool selected_low = s.magic == kP2LCheckpointMagic ||
                              s.magic == kP2LTurboCheckpointMagic;
    s.shuffle = selected_low ? kP2LShuffle : kP2HShuffle;
  }
  if (version == kVersion)
    s.connectionMode = static_cast<ConnectionMode>(get8(in, at));
  if (length == kRankPayloadBytes || length == kV4RankPayloadBytes ||
      length == kV5RankPayloadBytes || length == kV3RankPayloadBytes ||
      length == kV2RankPayloadBytes ||
      length == kLegacyRankPayloadBytes) {
    for (uint8_t& value : s.candidateOrder) value = get8(in, at);
    for (uint64_t& value : s.weightedGapScores) value = get64(in, at);
  }
  return s;
}

uint32_t crcByte(uint32_t crc, uint8_t value) {
  crc ^= value;
  for (uint8_t i = 0; i < 8; ++i) {
    crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
  }
  return crc;
}
uint32_t recordCrc(const Header& header, const Payload& payload,
                   std::size_t length) {
  uint32_t crc = 0xffffffffu;
  for (std::size_t i = 1; i < 16; ++i) crc = crcByte(crc, header[i]);
  for (std::size_t i = 0; i < length; ++i) crc = crcByte(crc, payload[i]);
  return ~crc;
}

Header makeHeader(uint64_t generation, const Payload& payload,
                  std::size_t length) {
  Header h{};
  h[1] = 'P'; h[2] = '2'; h[3] = 'J'; h[4] = 'R';
  h[5] = kVersion;
  h[6] = static_cast<uint8_t>(length);
  h[7] = static_cast<uint8_t>(length >> 8);
  for (uint8_t i = 0; i < 8; ++i) {
    h[8 + i] = static_cast<uint8_t>(generation);
    generation >>= 8;
  }
  const uint32_t crc = recordCrc(h, payload, length);
  for (uint8_t i = 0; i < 4; ++i) h[16 + i] = static_cast<uint8_t>(crc >> (8 * i));
  return h;
}

enum class SlotStatus : uint8_t { Blank, Valid, Invalid, ReadFailed };
struct Slot {
  SlotStatus status = SlotStatus::Invalid;
  Checkpoint checkpoint{};
  uint64_t generation = 0;
};

uint16_t baseFor(int slot) {
  return slot == 0 ? kP2JournalSlot0 : kP2JournalSlot1;
}

Slot readSlot(FramBytes& fram, int slotIndex) {
  Slot result;
  const uint16_t base = baseFor(slotIndex);
  Header h{};
  if (!fram.read(base, h.data(), h.size())) {
    result.status = SlotStatus::ReadFailed;
    return result;
  }
  const bool allZero = std::all_of(h.begin(), h.end(),
                                   [](uint8_t v) { return v == 0; });
  const bool allFf = std::all_of(h.begin(), h.end(),
                                 [](uint8_t v) { return v == 0xff; });
  if (allZero || allFf) {
    result.status = SlotStatus::Blank;
    return result;
  }
  const std::size_t payloadLength =
      std::size_t(h[6]) | (std::size_t(h[7]) << 8);
  if (h[0] != kCommit || h[1] != 'P' || h[2] != '2' ||
      h[3] != 'J' || h[4] != 'R' ||
      !((h[5] == kVersion &&
         (payloadLength == kBasePayloadBytes ||
          payloadLength == kRankPayloadBytes)) ||
        (h[5] == kV5Version &&
         (payloadLength == kV5BasePayloadBytes ||
          payloadLength == kV5RankPayloadBytes)) ||
        (h[5] == kV2Version &&
         (payloadLength == kV2BasePayloadBytes ||
          payloadLength == kV2RankPayloadBytes)) ||
        (h[5] == kV4Version &&
         (payloadLength == kV4BasePayloadBytes ||
          payloadLength == kV4RankPayloadBytes)) ||
        (h[5] == kV3Version &&
         (payloadLength == kV3BasePayloadBytes ||
          payloadLength == kV3RankPayloadBytes)) ||
        (h[5] == kLegacyVersion &&
         (payloadLength == kLegacyBasePayloadBytes ||
          payloadLength == kLegacyRankPayloadBytes)))) {
    return result;
  }
  Payload payload{};
  if (!fram.read(static_cast<uint16_t>(base + kHeaderBytes),
                 payload.data(), payloadLength)) {
    result.status = SlotStatus::ReadFailed;
    return result;
  }
  if (h[5] >= kV2Version &&
      payload[kLegacyBasePayloadBytes + 8] > 1)
    return result;
  const bool rankRecord = payload[25] == static_cast<uint8_t>(CheckpointStage::Rank);
  const bool rankLength = payloadLength == kRankPayloadBytes ||
                          payloadLength == kV5RankPayloadBytes ||
                          payloadLength == kV4RankPayloadBytes ||
                          payloadLength == kV3RankPayloadBytes ||
                          payloadLength == kV2RankPayloadBytes ||
                          payloadLength == kLegacyRankPayloadBytes;
  if (rankRecord != rankLength) return result;
  const uint32_t storedCrc = uint32_t(h[16]) | (uint32_t(h[17]) << 8) |
                             (uint32_t(h[18]) << 16) | (uint32_t(h[19]) << 24);
  if (storedCrc != recordCrc(h, payload, payloadLength)) return result;
  std::size_t genAt = 8;
  for (uint8_t i = 0; i < 8; ++i) {
    result.generation |= uint64_t(h[genAt++]) << (8 * i);
  }
  if (result.generation == 0) return result;
  result.checkpoint = decode(payload, payloadLength, h[5]);
  if (h[5] >= kV3Version &&
      (!result.checkpoint.livePart || !result.checkpoint.sessionId ||
       !validModuleIdentity(result.checkpoint.moduleIdentity) ||
       !validProfileId(result.checkpoint.profileId) ||
       payload[kV2BasePayloadBytes + kIdentityBytes - 2] > 1 ||
       payload[kV2BasePayloadBytes + kIdentityBytes - 1] > 1))
    return result;
  if (h[5] >= kV4Version) {
    const std::size_t flags = kV3BasePayloadBytes;
    if (payload[flags] > 1 || payload[flags + 1] > 2 ||
        payload[flags + 2] > 3 || payload[flags + 3] > 3 ||
        (payload[flags + 4] != 2 && payload[flags + 4] != 3) ||
        payload[flags + 5] > 2 || payload[flags + 6] > 4 ||
        payload[flags + 7] > 1)
      return result;
  }
  if (h[5] >= kV5Version &&
      (!valid_shuffle(result.checkpoint.shuffle) ||
       payload[kV4BasePayloadBytes + kPinLength] > 1))
    return result;
  if (h[5] == kVersion &&
      result.checkpoint.connectionMode != ConnectionMode::Bench &&
      result.checkpoint.connectionMode != ConnectionMode::Obd2)
    return result;
  result.status = SlotStatus::Valid;
  return result;
}

// Present one portable committed record to the normal two-slot reader. This
// deliberately reuses every version, length, field and CRC check made for a
// physical FRAM record before imported bytes can reach a real journal.
class ArchiveRecordView final : public FramBytes {
 public:
  ArchiveRecordView(const uint8_t* bytes, std::size_t length)
      : bytes_(bytes), length_(length) {}
  bool read(uint16_t address, uint8_t* data, std::size_t length) override {
    if (address >= kP2JournalSlot1 &&
        std::size_t(address - kP2JournalSlot1) + length <=
            kP2JournalSlotBytes) {
      std::memset(data, 0xff, length);
      return true;
    }
    if (address < kP2JournalSlot0 ||
        std::size_t(address - kP2JournalSlot0) + length > length_)
      return false;
    std::memcpy(data, bytes_ + address - kP2JournalSlot0, length);
    return true;
  }
  bool write(uint16_t, const uint8_t*, std::size_t) override { return false; }

 private:
  const uint8_t* bytes_;
  std::size_t length_;
};

} // namespace

P2FramJournal::P2FramJournal(FramBytes& fram) : fram_(fram) {}

ConnectionMode P2FramJournal::archive_connection_mode(
        const uint8_t* record, std::size_t length) {
  constexpr std::size_t modeAt = kHeaderBytes + kV5BasePayloadBytes;
  if (!record || length <= modeAt || record[5] != kVersion ||
      length != kHeaderBytes + std::size_t(record[6]) +
                (std::size_t(record[7]) << 8) ||
      (length != kHeaderBytes + kBasePayloadBytes &&
       length != kHeaderBytes + kRankPayloadBytes))
    return ConnectionMode::Unknown;
  ArchiveRecordView view(record, length);
  P2FramJournal checked(view);
  Checkpoint decoded{};
  if (checked.load(decoded) != LoadStatus::Loaded)
    return ConnectionMode::Unknown;
  return decoded.connectionMode;
}

LoadStatus P2FramJournal::load(Checkpoint& state) {
  const Slot a = readSlot(fram_, 0);
  const Slot b = readSlot(fram_, 1);
  // A failed read can hide the newer slot. Retry rather than using an older
  // slot or treating the journal as blank/corrupt.
  initialized_ = a.status != SlotStatus::ReadFailed &&
                 b.status != SlotStatus::ReadFailed;
  corrupt_ = false;
  activeSlot_ = -1;
  generation_ = 0;
  if (!initialized_) return LoadStatus::Unavailable;
  if (a.status == SlotStatus::Valid || b.status == SlotStatus::Valid) {
    const bool chooseB = b.status == SlotStatus::Valid &&
                         (a.status != SlotStatus::Valid || b.generation > a.generation);
    const Slot& chosen = chooseB ? b : a;
    activeSlot_ = chooseB ? 1 : 0;
    generation_ = chosen.generation;
    state = chosen.checkpoint;
    return LoadStatus::Loaded;
  }
  if (a.status == SlotStatus::Blank && b.status == SlotStatus::Blank) {
    return LoadStatus::Empty;
  }
  corrupt_ = true;
  return LoadStatus::Corrupt;
}

LoadStatus P2FramJournal::export_archive(uint8_t* record,
        std::size_t capacity, std::size_t& length, Checkpoint& state,
        uint64_t& generation) {
  length = 0;
  generation = 0;
  if (!record) return LoadStatus::Unavailable;
  const LoadStatus loaded = load(state);
  if (loaded != LoadStatus::Loaded) return loaded;
  const uint16_t base = baseFor(activeSlot_);
  Header header{};
  if (!fram_.read(base, header.data(), header.size()))
    return LoadStatus::Unavailable;
  const std::size_t payloadLength = std::size_t(header[6]) |
                                    (std::size_t(header[7]) << 8);
  const bool current = header[5] == kVersion &&
      (payloadLength == kBasePayloadBytes ||
       payloadLength == kRankPayloadBytes);
  const bool prior = header[5] == kV3Version &&
      (payloadLength == kV3BasePayloadBytes ||
       payloadLength == kV3RankPayloadBytes);
  const bool prior_combined = header[5] == kV4Version &&
      (payloadLength == kV4BasePayloadBytes ||
       payloadLength == kV4RankPayloadBytes);
  const bool prior_shuffle = header[5] == kV5Version &&
      (payloadLength == kV5BasePayloadBytes ||
       payloadLength == kV5RankPayloadBytes);
  if ((!current && !prior && !prior_combined && !prior_shuffle) ||
      capacity < kHeaderBytes + payloadLength)
    return LoadStatus::Corrupt;
  length = kHeaderBytes + payloadLength;
  if (!fram_.read(base, record, length)) {
    length = 0;
    return LoadStatus::Unavailable;
  }
  ArchiveRecordView view(record, length);
  P2FramJournal checked(view);
  Checkpoint decoded{};
  if (checked.load(decoded) != LoadStatus::Loaded ||
      checked.generation_ != generation_ ||
      decoded.livePart != state.livePart ||
      decoded.sessionId != state.sessionId ||
      decoded.configFingerprint != state.configFingerprint) {
    length = 0;
    return LoadStatus::Corrupt;
  }
  generation = generation_;
  return LoadStatus::Loaded;
}

bool P2FramJournal::import_archive(const uint8_t* record,
        std::size_t length, const ModuleBinding& binding,
        uint32_t expected_fingerprint) {
  if (!record || length < kHeaderBytes ||
      length > kP2JournalSlotBytes || !binding.resumeConfirmed ||
      !binding.livePart || !binding.sessionId || !expected_fingerprint ||
      record[5] != kVersion ||
      length != kHeaderBytes + std::size_t(record[6]) +
                (std::size_t(record[7]) << 8))
    return false;
  ArchiveRecordView view(record, length);
  P2FramJournal checked(view);
  Checkpoint imported{};
  if (checked.load(imported) != LoadStatus::Loaded ||
      imported.livePart != binding.livePart ||
      imported.moduleIdentity != binding.identity ||
      imported.sessionId != binding.sessionId ||
      imported.profileId != binding.profileId ||
      imported.connectionMode != binding.connectionMode ||
      imported.configFingerprint != expected_fingerprint ||
      imported.stage == CheckpointStage::Complete)
    return false;
  const bool selected_low = imported.magic == kP2LCheckpointMagic ||
                            imported.magic == kP2LTurboCheckpointMagic;
  const bool selected_high = imported.magic == kP2HCheckpointMagic ||
                             imported.magic == kP2HTurboCheckpointMagic;
  RankProfile rankProfile{};
  if ((!selected_low && !selected_high) ||
      !valid_shuffle(imported.shuffle) ||
      !rank_profile_from_id(imported.profileId.data(), &rankProfile) ||
      imported.configFingerprint != checkpoint_fingerprint(
          rank_profile_config(rankProfile), imported.shuffle,
          imported.magic == kP2LTurboCheckpointMagic ||
          imported.magic == kP2HTurboCheckpointMagic ?
              PacingProfile::Turbo0us500usIdle : PacingProfile::Safe10ms,
          imported.connectionMode) ||
      !valid_resume_checkpoint(imported, rank_profile_config(rankProfile)))
    return false;
  if (!save(imported)) return false;
  Checkpoint roundtrip{};
  return load(roundtrip) == LoadStatus::Loaded &&
      roundtrip.livePart == imported.livePart &&
      roundtrip.moduleIdentity == imported.moduleIdentity &&
      roundtrip.sessionId == imported.sessionId &&
      roundtrip.profileId == imported.profileId &&
      roundtrip.connectionMode == imported.connectionMode &&
      roundtrip.configFingerprint == imported.configFingerprint &&
      roundtrip.shuffle == imported.shuffle &&
      roundtrip.manualShuffle == imported.manualShuffle &&
      roundtrip.stage == imported.stage &&
      roundtrip.position == imported.position &&
      roundtrip.round == imported.round &&
      roundtrip.nextCandidate == imported.nextCandidate &&
      roundtrip.attempts == imported.attempts &&
      roundtrip.bruteIndex == imported.bruteIndex;
}

bool P2FramJournal::save(const Checkpoint& state) {
  if (!state.livePart || !state.sessionId ||
      !validModuleIdentity(state.moduleIdentity) ||
      !validProfileId(state.profileId) || !valid_shuffle(state.shuffle) ||
      (state.connectionMode != ConnectionMode::Bench &&
       state.connectionMode != ConnectionMode::Obd2) ||
      (state.releaseVerified &&
       (state.stage != CheckpointStage::Complete ||
        state.terminalStatus != ResultStatus::Verified))) return false;
  if (!initialized_) {
    Checkpoint ignored;
    const LoadStatus loaded = load(ignored);
    if (loaded != LoadStatus::Loaded && loaded != LoadStatus::Empty)
      return false;
  }
  if (corrupt_) return false;
  if (generation_ == UINT64_MAX) return false;
  const int target = activeSlot_ == 0 ? 1 : 0;
  const uint16_t base = baseFor(target);
  const Payload payload = encode(state);
  const std::size_t payloadLength = state.stage == CheckpointStage::Rank
      ? kRankPayloadBytes : kBasePayloadBytes;
  const Header h = makeHeader(generation_ + 1, payload, payloadLength);

  // Invalidate only the inactive slot before writing anything else. A power
  // cut at every subsequent point leaves the previous committed slot intact.
  const uint8_t invalid = 0;
  if (!fram_.write(base, &invalid, 1)) return false;
  if (!fram_.write(static_cast<uint16_t>(base + 1), h.data() + 1,
                   h.size() - 1)) return false;
  if (!fram_.write(static_cast<uint16_t>(base + kHeaderBytes),
                   payload.data(), payloadLength)) return false;

  Header hRead{};
  Payload pRead{};
  if (!fram_.read(static_cast<uint16_t>(base + 1), hRead.data() + 1,
                  h.size() - 1) ||
      !fram_.read(static_cast<uint16_t>(base + kHeaderBytes),
                  pRead.data(), payloadLength) ||
      !std::equal(h.begin() + 1, h.end(), hRead.begin() + 1) ||
      !std::equal(payload.begin(), payload.begin() + payloadLength,
                  pRead.begin())) {
    return false;
  }
  if (!fram_.write(base, &kCommit, 1)) return false;
  const Slot committed = readSlot(fram_, target);
  if (committed.status != SlotStatus::Valid ||
      committed.generation != generation_ + 1) {
    return false;
  }
  activeSlot_ = static_cast<int8_t>(target);
  ++generation_;
  return true;
}

bool P2FramJournal::clear() {
  const Header blank{};
  for (int slot = 0; slot < 2; ++slot) {
    const uint16_t base = baseFor(slot);
    // Invalidate the marker before clearing the rest of this slot's header.
    if (!fram_.write(base, blank.data(), 1) ||
        !fram_.write(static_cast<uint16_t>(base + 1), blank.data() + 1,
                     blank.size() - 1)) {
      return false;
    }
    Header readback{};
    if (!fram_.read(base, readback.data(), readback.size()) ||
        readback != blank) {
      return false;
    }
  }
  initialized_ = true;
  corrupt_ = false;
  activeSlot_ = -1;
  generation_ = 0;
  return true;
}

#ifdef ARDUINO
WireFramBytes::WireFramBytes(TwoWire& wire, uint8_t i2cAddress)
    : wire_(wire), i2cAddress_(i2cAddress) {}

bool WireFramBytes::read(uint16_t address, uint8_t* data,
                         std::size_t length) {
  if (uint32_t(address) + length > 32768) return false;
  std::size_t done = 0;
  while (done < length) {
    const uint16_t at = static_cast<uint16_t>(address + done);
    const uint8_t chunk = static_cast<uint8_t>(
        std::min<std::size_t>(24, length - done));
    wire_.beginTransmission(i2cAddress_);
    wire_.write(static_cast<uint8_t>(at >> 8));
    wire_.write(static_cast<uint8_t>(at));
    if (wire_.endTransmission(false) != 0 ||
        wire_.requestFrom(i2cAddress_, chunk, true) != chunk) {
      return false;
    }
    for (uint8_t i = 0; i < chunk; ++i) {
      if (!wire_.available()) return false;
      data[done + i] = static_cast<uint8_t>(wire_.read());
    }
    done += chunk;
  }
  return true;
}

bool WireFramBytes::write(uint16_t address, const uint8_t* data,
                          std::size_t length) {
  if (uint32_t(address) + length > 32768) return false;
  std::size_t done = 0;
  while (done < length) {
    const uint16_t at = static_cast<uint16_t>(address + done);
    const std::size_t chunk = std::min<std::size_t>(24, length - done);
    wire_.beginTransmission(i2cAddress_);
    wire_.write(static_cast<uint8_t>(at >> 8));
    wire_.write(static_cast<uint8_t>(at));
    const std::size_t accepted = wire_.write(data + done, chunk);
    const uint8_t result = wire_.endTransmission();
    if (accepted != chunk || result != 0) {
      return false;
    }
    done += chunk;
  }
  return true;
}
#endif

#ifdef ESP_PLATFORM
IdfFramBytes::IdfFramBytes(i2c_port_t port, uint8_t i2cAddress)
    : port_(port), i2cAddress_(i2cAddress) {}

bool IdfFramBytes::read(uint16_t address, uint8_t* data,
                        std::size_t length) {
  if (!data || uint32_t(address) + length > 32768u) return false;
  while (length) {
    const std::size_t chunk = std::min<std::size_t>(64, length);
    const uint8_t addr[2] = {static_cast<uint8_t>(address >> 8),
                             static_cast<uint8_t>(address)};
    if (i2c_master_write_read_device(port_, i2cAddress_, addr, sizeof(addr),
                                     data, chunk, pdMS_TO_TICKS(100)) != ESP_OK) {
      return false;
    }
    address = static_cast<uint16_t>(address + chunk);
    data += chunk;
    length -= chunk;
  }
  return true;
}

bool IdfFramBytes::write(uint16_t address, const uint8_t* data,
                         std::size_t length) {
  if (!data || uint32_t(address) + length > 32768u) return false;
  while (length) {
    const std::size_t chunk = std::min<std::size_t>(28, length);
    uint8_t packet[30] = {static_cast<uint8_t>(address >> 8),
                          static_cast<uint8_t>(address)};
    std::memcpy(packet + 2, data, chunk);
    if (i2c_master_write_to_device(port_, i2cAddress_, packet, chunk + 2,
                                    pdMS_TO_TICKS(100)) != ESP_OK) {
      return false;
    }
    address = static_cast<uint16_t>(address + chunk);
    data += chunk;
    length -= chunk;
  }
  return true;
}
#endif

} // namespace p2
