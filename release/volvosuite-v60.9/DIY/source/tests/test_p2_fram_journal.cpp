// SPDX-License-Identifier: GPL-3.0-only
#include "p2_fram_journal.h"
#include "P2SearchApp.h"

#include <array>
#include <cassert>
#include <cstring>

namespace {

class MemoryFram final : public p2::FramBytes {
 public:
  std::array<uint8_t, 32768> bytes{};
  bool read(uint16_t address, uint8_t* data, std::size_t length) override {
    if (std::size_t(address) + length > bytes.size()) return false;
    std::memcpy(data, bytes.data() + address, length);
    return true;
  }
  bool write(uint16_t address, const uint8_t* data, std::size_t length) override {
    if (std::size_t(address) + length > bytes.size()) return false;
    std::memcpy(bytes.data() + address, data, length);
    return true;
  }
};

uint32_t crcByte(uint32_t crc, uint8_t value) {
  crc ^= value;
  for (unsigned i = 0; i < 8; ++i)
    crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
  return crc;
}

void refreshCrc(uint8_t* slot, std::size_t payloadLength) {
  uint32_t crc = 0xffffffffu;
  for (std::size_t i = 1; i < 16; ++i) crc = crcByte(crc, slot[i]);
  for (std::size_t i = 0; i < payloadLength; ++i)
    crc = crcByte(crc, slot[20 + i]);
  crc = ~crc;
  for (std::size_t i = 0; i < 4; ++i)
    slot[16 + i] = static_cast<uint8_t>(crc >> (8 * i));
}

void makePriorV4(MemoryFram& fram, bool rank) {
  constexpr std::size_t v4Base = 592, v6Base = 600;
  constexpr std::size_t rankTail = 900;
  uint8_t* slot = fram.bytes.data() + p2::kP2JournalSlot0;
  assert(slot[0] == 0xa5 && slot[5] == 6);
  const std::size_t length = std::size_t(slot[6]) |
                             (std::size_t(slot[7]) << 8);
  assert(length == v6Base + (rank ? rankTail : 0));
  if (rank)
    std::memmove(slot + 20 + v4Base, slot + 20 + v6Base, rankTail);
  slot[5] = 4;
  const std::size_t priorLength = length - 8;
  slot[6] = static_cast<uint8_t>(priorLength);
  slot[7] = static_cast<uint8_t>(priorLength >> 8);
  refreshCrc(slot, priorLength);
}

void makePriorV5(MemoryFram& fram, bool rank) {
  constexpr std::size_t v5Base = 599, v6Base = 600;
  constexpr std::size_t rankTail = 900;
  uint8_t* slot = fram.bytes.data() + p2::kP2JournalSlot0;
  assert(slot[0] == 0xa5 && slot[5] == 6);
  const std::size_t length = std::size_t(slot[6]) |
                             (std::size_t(slot[7]) << 8);
  assert(length == v6Base + (rank ? rankTail : 0));
  if (rank)
    std::memmove(slot + 20 + v5Base, slot + 20 + v6Base, rankTail);
  slot[5] = 5;
  const std::size_t priorLength = length - 1;
  slot[6] = static_cast<uint8_t>(priorLength);
  slot[7] = static_cast<uint8_t>(priorLength >> 8);
  refreshCrc(slot, priorLength);
}

void makeLegacyV2(MemoryFram& fram) {
  constexpr std::size_t kV2BaseLength = 73;
  uint8_t* slot = fram.bytes.data() + p2::kP2JournalSlot0;
  assert(slot[0] == 0xa5 && slot[5] == 6);
  slot[5] = 2;
  slot[6] = static_cast<uint8_t>(kV2BaseLength);
  slot[7] = 0;
  uint32_t crc = 0xffffffffu;
  for (std::size_t i = 1; i < 16; ++i) crc = crcByte(crc, slot[i]);
  for (std::size_t i = 0; i < kV2BaseLength; ++i)
    crc = crcByte(crc, slot[20 + i]);
  crc = ~crc;
  for (std::size_t i = 0; i < 4; ++i)
    slot[16 + i] = static_cast<uint8_t>(crc >> (8 * i));
}

void makePriorV3(MemoryFram& fram) {
  constexpr std::size_t kV3BaseLength = 100;
  uint8_t* slot = fram.bytes.data() + p2::kP2JournalSlot0;
  assert(slot[0] == 0xa5 && slot[5] == 6);
  slot[5] = 3;
  slot[6] = static_cast<uint8_t>(kV3BaseLength);
  slot[7] = 0;
  uint32_t crc = 0xffffffffu;
  for (std::size_t i = 1; i < 16; ++i) crc = crcByte(crc, slot[i]);
  for (std::size_t i = 0; i < kV3BaseLength; ++i)
    crc = crcByte(crc, slot[20 + i]);
  crc = ~crc;
  for (std::size_t i = 0; i < 4; ++i)
    slot[16 + i] = static_cast<uint8_t>(crc >> (8 * i));
}

p2::Checkpoint record() {
  p2::Checkpoint state;
  state.magic = p2::kP2HCheckpointMagic;
  state.configFingerprint = p2::checkpoint_fingerprint(
      p2::Config{}, p2::kP2HShuffle);
  state.moduleIdentity.fill('A');
  state.livePart = 1u;  // Synthetic electronic identity, not a CEM allowlist.
  state.sessionId = 7u;
  std::memcpy(state.profileId.data(), p2::kP2ProfileId,
              sizeof(p2::kP2ProfileId));
  state.stage = p2::CheckpointStage::Complete;
  state.terminalStatus = p2::ResultStatus::Verified;
  state.pin = {{0x11, 0x22, 0x33, 0x44, 0x55, 0x66}};
  state.activeElapsedUs = 1234567;
  state.elapsedKnown = true;
  state.connectionMode = p2::ConnectionMode::Bench;
  return state;
}

void makeRankCheckpoint(p2::Checkpoint& state) {
  state.stage = p2::CheckpointStage::Rank;
  state.terminalStatus = p2::ResultStatus::Stopped;
  state.rankDepth = 3;
  state.rankBeamCount = 1;
  state.rankParent = 0;
  state.profileAverageUs = 1000;
  state.histogramMinUs = 500;
  state.histogramMaxUs = 1500;
  for (uint8_t i = 0; i < 100; ++i)
    state.candidateOrder[i] = p2::toBcd(i);
}

void testCurrentRecord() {
  MemoryFram fram;
  p2::P2FramJournal journal(fram);
  p2::Checkpoint saved = record();
  assert(journal.save(saved));
  p2::Checkpoint loaded;
  p2::P2FramJournal rebooted(fram);
  assert(rebooted.load(loaded) == p2::LoadStatus::Loaded);
  assert(loaded.livePart == saved.livePart);
  assert(loaded.sessionId == saved.sessionId);
  assert(loaded.profileId == saved.profileId);
  assert(loaded.moduleIdentity == saved.moduleIdentity);
  assert(loaded.pin == saved.pin && loaded.activeElapsedUs == saved.activeElapsedUs);
  assert(!loaded.releaseVerified);
  assert(!loaded.manualCemType);
  saved.releaseVerified = true;
  saved.manualCemType = true;
  // Preflight positives can commit a terminal Verified record before Rank.
  assert(p2::valid_resume_checkpoint(saved, p2::Config{}));
  assert(rebooted.save(saved));
  p2::P2FramJournal releaseReboot(fram);
  assert(releaseReboot.load(loaded) == p2::LoadStatus::Loaded);
  assert(loaded.releaseVerified);
  assert(loaded.manualCemType);
  saved.sessionId = 8u;
  assert(releaseReboot.save(saved));
  p2::P2FramJournal secondReboot(fram);
  assert(secondReboot.load(loaded) == p2::LoadStatus::Loaded);
  assert(loaded.sessionId == 8u);
}

void testShortIdentityRoundtrip() {
  MemoryFram fram;
  p2::P2FramJournal journal(fram);
  p2::Checkpoint saved = record();
  saved.moduleIdentity.fill(0);
  const char* token = "ID1000005524163";
  std::memcpy(saved.moduleIdentity.data(), token, std::strlen(token));
  saved.stage = p2::CheckpointStage::Profile;
  saved.terminalStatus = p2::ResultStatus::Stopped;
  assert(journal.save(saved));
  p2::Checkpoint loaded;
  p2::P2FramJournal rebooted(fram);
  assert(rebooted.load(loaded) == p2::LoadStatus::Loaded);
  assert(loaded.moduleIdentity == saved.moduleIdentity);
  saved.moduleIdentity[16] = 'X';
  assert(!rebooted.save(saved));
}

void testMissingIdentityRejected() {
  MemoryFram fram;
  p2::P2FramJournal journal(fram);
  p2::Checkpoint saved = record();
  saved.moduleIdentity.fill(0);
  assert(!journal.save(saved));
  saved = record();
  saved.moduleIdentity[0] = ' ';
  assert(!journal.save(saved));
  saved = record();
  saved.livePart = 0;
  assert(!journal.save(saved));
  saved = record();
  saved.sessionId = 0;
  assert(!journal.save(saved));
  saved = record();
  saved.profileId.fill(0);
  assert(!journal.save(saved));
  saved = record();
  saved.stage = p2::CheckpointStage::Rank;
  saved.releaseVerified = true;
  assert(!journal.save(saved));
  saved = record();
  saved.shuffle = {{0, 0, 2, 3, 4, 5}};
  assert(!journal.save(saved));
}

void testCustomShuffleAndPriorV4Migration() {
  MemoryFram fram, other;
  p2::P2FramJournal journal(fram), restored(other);
  p2::Checkpoint selected = record();
  makeRankCheckpoint(selected);
  selected.shuffle = {{5, 2, 1, 4, 0, 3}}; // Synthetic explicit order.
  selected.manualShuffle = true;
  selected.configFingerprint = p2::checkpoint_fingerprint(
      p2::Config{}, selected.shuffle);
  assert(journal.save(selected));
  p2::Checkpoint loaded{};
  assert(journal.load(loaded) == p2::LoadStatus::Loaded &&
         loaded.shuffle == selected.shuffle && loaded.manualShuffle);
  std::array<uint8_t, p2::kP2JournalSlotBytes> archive{};
  std::size_t length = 0;
  uint64_t generation = 0;
  assert(journal.export_archive(archive.data(), archive.size(), length,
                                loaded, generation) == p2::LoadStatus::Loaded);
  assert(p2::P2FramJournal::archive_connection_mode(archive.data(), length) ==
         p2::ConnectionMode::Bench);
  assert(p2::P2FramJournal::archive_connection_mode(archive.data(),
         length - 1) == p2::ConnectionMode::Unknown);
  archive[619] = static_cast<uint8_t>(p2::ConnectionMode::Obd2);
  assert(p2::P2FramJournal::archive_connection_mode(archive.data(), length) ==
         p2::ConnectionMode::Unknown); // Changed mode invalidates CRC.
  archive[619] = static_cast<uint8_t>(p2::ConnectionMode::Bench);
  assert(archive[5] == 6 && length == 1520);
  p2::ModuleBinding binding{};
  binding.identity = selected.moduleIdentity;
  binding.livePart = selected.livePart;
  binding.sessionId = selected.sessionId;
  binding.profileId = selected.profileId;
  binding.resumeConfirmed = true;
  assert(restored.import_archive(archive.data(), length, binding,
                                 selected.configFingerprint));
  p2::Checkpoint imported{};
  assert(restored.load(imported) == p2::LoadStatus::Loaded &&
         imported.shuffle == selected.shuffle && imported.manualShuffle);
  const p2_app::RevealIdentity revealed =
      p2_app::reveal_identity_from_checkpoint(imported);
  assert(revealed.part == selected.livePart &&
         revealed.session_id == selected.sessionId &&
         revealed.profile_fingerprint == selected.configFingerprint &&
         std::memcmp(revealed.module, selected.moduleIdentity.data(), 17) == 0 &&
         std::strcmp(revealed.profile_id, selected.profileId.data()) == 0 &&
         std::memcmp(revealed.shuffle, selected.shuffle.data(), 6) == 0 &&
         revealed.manual_shuffle);

  // A historical v4 record has no shuffle field. Its previously published
  // fingerprint and H/L magic unambiguously reconstruct the shared default.
  MemoryFram oldFram, converted;
  p2::P2FramJournal old(oldFram), convertedJournal(converted);
  p2::Checkpoint legacy = selected;
  legacy.shuffle = p2::kP2HShuffle;
  legacy.manualShuffle = false;
  legacy.configFingerprint = p2::checkpoint_fingerprint(
      p2::Config{}, legacy.shuffle);
  assert(old.save(legacy));
  makePriorV4(oldFram, true);
  assert(old.load(loaded) == p2::LoadStatus::Loaded &&
         loaded.shuffle == p2::kP2HShuffle && !loaded.manualShuffle);
  assert(old.export_archive(archive.data(), archive.size(), length,
                            loaded, generation) == p2::LoadStatus::Loaded);
  assert(archive[5] == 4 && length == 1512);
  assert(!convertedJournal.import_archive(archive.data(), length, binding,
                                          legacy.configFingerprint));
  assert(convertedJournal.load(imported) == p2::LoadStatus::Empty);
}

void testLegacyRevealIsReadOnly() {
  MemoryFram fram;
  p2::P2FramJournal journal(fram);
  const p2::Checkpoint saved = record();
  assert(journal.save(saved));
  makeLegacyV2(fram);
  p2::P2FramJournal rebooted(fram);
  p2::Checkpoint legacy;
  assert(rebooted.load(legacy) == p2::LoadStatus::Loaded);
  assert(legacy.stage == p2::CheckpointStage::Complete);
  assert(legacy.terminalStatus == p2::ResultStatus::Verified);
  assert(legacy.pin == saved.pin);
  assert(legacy.livePart == 0 && legacy.sessionId == 0);
  assert(!rebooted.save(legacy));
  // The old v2 record can be read, but cannot be exported as a bound archive.
  // An archive request must fail without changing either FRAM slot.
  const auto before = fram.bytes;
  std::array<uint8_t, p2::kP2JournalSlotBytes> archive{};
  std::size_t length = 99;
  uint64_t generation = 99;
  assert(rebooted.export_archive(archive.data(), archive.size(), length,
                                 legacy, generation) == p2::LoadStatus::Corrupt);
  assert(length == 0 && generation == 0 && fram.bytes == before);
  assert(rebooted.load(legacy) == p2::LoadStatus::Loaded);
}

void testPriorV5HasNoConnectionBinding() {
  MemoryFram fram, other;
  p2::P2FramJournal journal(fram), restored(other);
  p2::Checkpoint saved = record();
  makeRankCheckpoint(saved);
  assert(journal.save(saved));
  makePriorV5(fram, true);
  p2::Checkpoint old{};
  assert(journal.load(old) == p2::LoadStatus::Loaded);
  assert(old.connectionMode == p2::ConnectionMode::Unknown);
  assert(!journal.save(old));
  std::array<uint8_t, p2::kP2JournalSlotBytes> archive{};
  std::size_t length = 0;
  uint64_t generation = 0;
  assert(journal.export_archive(archive.data(), archive.size(), length,
                                old, generation) == p2::LoadStatus::Loaded);
  assert(archive[5] == 5 && length == 1519);
  p2::ModuleBinding binding{};
  binding.identity = saved.moduleIdentity;
  binding.livePart = saved.livePart;
  binding.sessionId = saved.sessionId;
  binding.profileId = saved.profileId;
  binding.resumeConfirmed = true;
  assert(!restored.import_archive(archive.data(), length, binding,
                                  saved.configFingerprint));
}

void testRobustProfileAndConnectionModeAreBound() {
  MemoryFram fram, other;
  p2::P2FramJournal journal(fram), restored(other);
  p2::Checkpoint saved = record();
  makeRankCheckpoint(saved);
  saved.connectionMode = p2::ConnectionMode::Obd2;
  saved.profileId.fill(0);
  std::memcpy(saved.profileId.data(), p2::kP2RobustProfileId,
              sizeof(p2::kP2RobustProfileId));
  saved.configFingerprint = p2::checkpoint_fingerprint(
      p2::rank_profile_config(p2::RankProfile::Robust), saved.shuffle,
      p2::PacingProfile::Safe10ms, saved.connectionMode);
  assert(journal.save(saved));
  p2::Checkpoint loaded{};
  assert(journal.load(loaded) == p2::LoadStatus::Loaded &&
         loaded.connectionMode == p2::ConnectionMode::Obd2 &&
         loaded.profileId == saved.profileId);
  std::array<uint8_t, p2::kP2JournalSlotBytes> archive{};
  std::size_t length = 0;
  uint64_t generation = 0;
  assert(journal.export_archive(archive.data(), archive.size(), length,
                                loaded, generation) == p2::LoadStatus::Loaded);
  assert(p2::P2FramJournal::archive_connection_mode(archive.data(), length) ==
         p2::ConnectionMode::Obd2);
  assert(p2::P2FramJournal::archive_connection_mode(archive.data(),
         length - 1) == p2::ConnectionMode::Unknown);
  p2::ModuleBinding binding{};
  binding.identity = saved.moduleIdentity;
  binding.livePart = saved.livePart;
  binding.sessionId = saved.sessionId;
  binding.profileId = saved.profileId;
  binding.resumeConfirmed = true;
  assert(!restored.import_archive(archive.data(), length, binding,
                                  saved.configFingerprint));
  binding.connectionMode = p2::ConnectionMode::Obd2;
  assert(restored.import_archive(archive.data(), length, binding,
                                 saved.configFingerprint));
  assert(restored.load(loaded) == p2::LoadStatus::Loaded &&
         loaded.connectionMode == saved.connectionMode &&
         loaded.profileId == saved.profileId);
}

void testLegacyS3ArchiveKeepsV7Fingerprint() {
  MemoryFram sourceBytes, targetBytes;
  p2::P2FramJournal source(sourceBytes), target(targetBytes);
  p2::Checkpoint saved = record();
  makeRankCheckpoint(saved);
  saved.profileId.fill(0);
  std::memcpy(saved.profileId.data(), p2::kP2LegacyProfileId,
              sizeof(p2::kP2LegacyProfileId));
  saved.configFingerprint = p2::checkpoint_fingerprint(
      p2::rank_profile_config(p2::RankProfile::LegacyStandard),
      saved.shuffle, p2::PacingProfile::Safe10ms, saved.connectionMode);
  assert(source.save(saved));
  std::array<uint8_t, p2::kP2JournalSlotBytes> archive{};
  std::size_t length = 0;
  uint64_t generation = 0;
  p2::Checkpoint exported{};
  assert(source.export_archive(archive.data(), archive.size(), length,
                               exported, generation) == p2::LoadStatus::Loaded);
  p2::ModuleBinding selected{};
  selected.identity = saved.moduleIdentity;
  selected.livePart = saved.livePart;
  selected.sessionId = saved.sessionId;
  selected.profileId = saved.profileId;
  selected.resumeConfirmed = true;
  selected.connectionMode = saved.connectionMode;
  assert(target.import_archive(archive.data(), length, selected,
                               saved.configFingerprint));
  p2::Checkpoint restored{};
  assert(target.load(restored) == p2::LoadStatus::Loaded &&
         restored.profileId == saved.profileId &&
         restored.configFingerprint == saved.configFingerprint &&
         p2::valid_resume_checkpoint(restored,
             p2::rank_profile_config(p2::RankProfile::LegacyStandard)));
  selected.profileId.fill(0);
  std::memcpy(selected.profileId.data(), p2::kP2ProfileId,
              sizeof(p2::kP2ProfileId));
  assert(!target.import_archive(archive.data(), length, selected,
                                saved.configFingerprint));
}

void testPriorV3CanArchiveButCannotImportToCurrentProfile() {
  MemoryFram fram, other;
  p2::P2FramJournal journal(fram), target(other);
  p2::Checkpoint saved = record();
  assert(journal.save(saved));
  makePriorV3(fram);
  p2::Checkpoint loaded{};
  assert(journal.load(loaded) == p2::LoadStatus::Loaded);
  assert(loaded.livePart == saved.livePart &&
         loaded.sessionId == saved.sessionId);
  std::array<uint8_t, p2::kP2JournalSlotBytes> archive{};
  std::size_t length = 0;
  uint64_t generation = 0;
  assert(journal.export_archive(archive.data(), archive.size(), length,
                                loaded, generation) == p2::LoadStatus::Loaded);
  assert(archive[5] == 3 && generation == 1 && length == 120);
  assert(p2::P2FramJournal::archive_connection_mode(archive.data(), length) ==
         p2::ConnectionMode::Unknown);
  p2::ModuleBinding binding{};
  binding.identity = saved.moduleIdentity;
  binding.livePart = saved.livePart;
  binding.sessionId = saved.sessionId;
  binding.profileId = saved.profileId;
  binding.resumeConfirmed = true;
  assert(!target.import_archive(archive.data(), length, binding,
                                saved.configFingerprint));
}

void testCombinedRankRoundtripAndModuleArchive() {
  MemoryFram first, second;
  p2::P2FramJournal source(first), destination(second);
  p2::Checkpoint selected = record();
  makeRankCheckpoint(selected);
  selected.position = 2;
  selected.round = 1;
  selected.nextCandidate = 27;
  selected.attempts = 12345;
  selected.rankPass = 1;
  selected.rankParent = 1;
  selected.rankBeamCount = 3;
  selected.nextBeamCount = 2;
  selected.rankDepth = 3;
  selected.verifyAcceptCount = 0;
  selected.verifyOrigin = p2::CheckpointStage::BruteForce;
  selected.rankThirdWeak = true;
  selected.firstPassScores[15] = 987654u;
  selected.rankBeam[0] = {{0x15, 0x20, 0, 0, 0, 0}};
  selected.rankBeam[1] = {{0x16, 0x20, 0, 0, 0, 0}};
  selected.rankBeam[2] = {{0x17, 0x20, 0, 0, 0, 0}};
  selected.nextBeam[0] = {{0x15, 0x20, 0x21, 0, 0, 0}};
  selected.nextBeam[1] = {{0x15, 0x20, 0x22, 0, 0, 0}};
  selected.rankBeamScores[0] = 123456789u;
  selected.nextBeamScores[1] = 234567890u;
  for (uint8_t i = 0; i < 100; ++i)
    selected.candidateOrder[i] = p2::toBcd(i);
  selected.weightedGapScores[15] = 7654321u;
  assert(source.save(selected));
  std::array<uint8_t, p2::kP2JournalSlotBytes> archive{};
  std::size_t length = 0;
  uint64_t generation = 0;
  p2::Checkpoint exported{};
  assert(source.export_archive(archive.data(), archive.size(), length,
                               exported, generation) == p2::LoadStatus::Loaded);
  assert(length > 1000 && length < archive.size());
  assert(generation == 1 && archive[5] == 6);
  assert(exported.rankDepth == 3 && exported.rankThirdWeak);
  p2::Checkpoint other = record();
  other.livePart = 2;
  other.moduleIdentity.fill('B');
  other.sessionId = 8;
  assert(destination.save(other));
  p2::ModuleBinding binding{};
  binding.identity = selected.moduleIdentity;
  binding.livePart = selected.livePart;
  binding.sessionId = selected.sessionId;
  binding.profileId = selected.profileId;
  binding.resumeConfirmed = true;
  assert(!destination.import_archive(archive.data(), length, binding,
                                     selected.configFingerprint + 1));
  p2::Checkpoint stillOther{};
  assert(destination.load(stillOther) == p2::LoadStatus::Loaded);
  assert(stillOther.livePart == other.livePart);
  archive[30] ^= 1;
  assert(!destination.import_archive(archive.data(), length, binding,
                                     selected.configFingerprint));
  archive[30] ^= 1;
  // A CRC-valid archive can still have an impossible Rank cursor/order.
  // Reject it before it replaces the other module's committed journal.
  archive[620] = 0xff; // First v6 Rank candidate-order byte.
  refreshCrc(archive.data(), length - 20);
  assert(!destination.import_archive(archive.data(), length, binding,
                                     selected.configFingerprint));
  assert(destination.load(stillOther) == p2::LoadStatus::Loaded &&
         stillOther.livePart == other.livePart);
  archive[620] = p2::toBcd(0);
  refreshCrc(archive.data(), length - 20);
  archive[546] = 0xfa; // First selected child prefix, outside BCD.
  refreshCrc(archive.data(), length - 20);
  assert(!destination.import_archive(archive.data(), length, binding,
                                     selected.configFingerprint));
  assert(destination.load(stillOther) == p2::LoadStatus::Loaded &&
         stillOther.livePart == other.livePart);
  archive[546] = 0x15;
  refreshCrc(archive.data(), length - 20);
  archive[546] = 0x16; // Valid BCD, but this parent was not ranked yet.
  refreshCrc(archive.data(), length - 20);
  assert(!destination.import_archive(archive.data(), length, binding,
                                     selected.configFingerprint));
  assert(destination.load(stillOther) == p2::LoadStatus::Loaded &&
         stillOther.livePart == other.livePart);
  archive[546] = 0x15;
  refreshCrc(archive.data(), length - 20);
  archive[124] = 2; // A rank phase cannot skip the third ranked byte.
  refreshCrc(archive.data(), length - 20);
  assert(!destination.import_archive(archive.data(), length, binding,
                                     selected.configFingerprint));
  assert(destination.load(stillOther) == p2::LoadStatus::Loaded &&
         stillOther.livePart == other.livePart);
  archive[124] = 3;
  refreshCrc(archive.data(), length - 20);
  binding.resumeConfirmed = false;
  assert(!destination.import_archive(archive.data(), length, binding,
                                     selected.configFingerprint));
  binding.resumeConfirmed = true;
  assert(destination.import_archive(archive.data(), length, binding,
                                    selected.configFingerprint));
  p2::Checkpoint restored{};
  assert(destination.load(restored) == p2::LoadStatus::Loaded);
  assert(restored.livePart == selected.livePart &&
         restored.sessionId == selected.sessionId &&
         restored.moduleIdentity == selected.moduleIdentity &&
         restored.rankPass == selected.rankPass &&
         restored.rankParent == selected.rankParent &&
         restored.rankDepth == selected.rankDepth &&
         restored.rankThirdWeak == selected.rankThirdWeak &&
         restored.verifyOrigin == selected.verifyOrigin &&
         restored.firstPassScores == selected.firstPassScores &&
         restored.rankBeam == selected.rankBeam &&
         restored.nextBeam == selected.nextBeam &&
         restored.rankBeamScores == selected.rankBeamScores &&
         restored.nextBeamScores == selected.nextBeamScores &&
         restored.weightedGapScores == selected.weightedGapScores);
}

void testImportEmittedNonterminalStagesAndManualBinding() {
  const std::array<p2::CheckpointStage, 6> stages{{
      p2::CheckpointStage::Profile, p2::CheckpointStage::Rank,
      p2::CheckpointStage::BruteForce, p2::CheckpointStage::Verify,
      p2::CheckpointStage::Verify, p2::CheckpointStage::Verify}};
  const std::array<p2::CheckpointStage, 6> origins{{
      p2::CheckpointStage::Profile, p2::CheckpointStage::Rank,
      p2::CheckpointStage::BruteForce, p2::CheckpointStage::Profile,
      p2::CheckpointStage::Rank, p2::CheckpointStage::BruteForce}};
  for (std::size_t scenario = 0; scenario < stages.size(); ++scenario) {
    MemoryFram from, to;
    p2::P2FramJournal source(from), target(to);
    p2::Checkpoint state = record();
    state.stage = stages[scenario];
    state.terminalStatus = p2::ResultStatus::InvalidConfig;
    state.releaseVerified = false;
    state.pin.fill(0);
    state.manualCemType = true;
    state.manualShuffle = true;
    state.shuffle = {{5, 2, 1, 4, 0, 3}};
    state.configFingerprint = p2::checkpoint_fingerprint(
        p2::Config{}, state.shuffle);
    if (state.stage == p2::CheckpointStage::Verify)
      state.verifyOrigin = origins[scenario];
    if (state.stage == p2::CheckpointStage::Rank ||
        (state.stage == p2::CheckpointStage::Verify &&
         state.verifyOrigin == p2::CheckpointStage::Rank))
      makeRankCheckpoint(state);
    if (state.stage == p2::CheckpointStage::BruteForce ||
        (state.stage == p2::CheckpointStage::Verify &&
         state.verifyOrigin == p2::CheckpointStage::BruteForce)) {
      state.rankDepth = 3;
      state.rankBeamCount = 1;
      state.rankBeam[0] = {{0x11, 0x22, 0x33, 0, 0, 0}};
      state.position = 3;
      state.bruteIndex = 42;
      state.profileAverageUs = 1000;
      state.histogramMinUs = 500;
      state.histogramMaxUs = 1500;
    }
    if (stages[scenario] == p2::CheckpointStage::Verify) {
      state.stage = p2::CheckpointStage::Verify;
      state.verifyOrigin = origins[scenario];
      state.verifyAcceptCount = 1; // A persisted partial positive is allowed.
      state.pin = {{0x11, 0x22, 0x33, 0x44, 0x55, 0x66}};
    }
    assert(p2::valid_resume_checkpoint(state, p2::Config{}));
    assert(source.save(state));
    std::array<uint8_t, p2::kP2JournalSlotBytes> archive{};
    std::size_t length = 0;
    uint64_t generation = 0;
    p2::Checkpoint exported{};
    assert(source.export_archive(archive.data(), archive.size(), length,
                                 exported, generation) == p2::LoadStatus::Loaded);
    p2::ModuleBinding binding{};
    binding.identity = state.moduleIdentity;
    binding.livePart = state.livePart;
    binding.sessionId = state.sessionId;
    binding.profileId = state.profileId;
    binding.resumeConfirmed = true;
    // The import caller cannot know manual source flags independently before
    // decoding the archive. Resume later adopts these validated saved fields.
    assert(target.import_archive(archive.data(), length, binding,
                                 state.configFingerprint));
    p2::Checkpoint restored{};
    assert(target.load(restored) == p2::LoadStatus::Loaded);
    assert(restored.stage == state.stage &&
           restored.verifyOrigin == state.verifyOrigin &&
           restored.manualCemType && restored.manualShuffle &&
           restored.bruteIndex == state.bruteIndex &&
           restored.moduleIdentity == state.moduleIdentity);
  }
}

void testBruteForceB3PreorderPersistsIn620ByteRecord() {
  MemoryFram sourceFram, targetFram;
  p2::P2FramJournal source(sourceFram), target(targetFram);
  p2::Checkpoint state = record();
  state.stage = p2::CheckpointStage::BruteForce;
  state.position = 3;
  state.round = 0;
  state.rankDepth = 3;
  state.rankBeamCount = 1;
  state.rankBeam[0] = {{0x45, 0x19, 0x08, 0x00, 0x00, 0x00}};
  state.bruteIndex = 4096;
  state.profileAverageUs = 290;
  state.histogramMinUs = 250;
  state.histogramMaxUs = 350;
  for (uint8_t i = 0; i < 100u; ++i) {
    state.firstPassScores[i] = 0xb35a0000u | p2::toBcd(static_cast<uint8_t>(99u - i));
  }
  assert(p2::valid_resume_checkpoint(state, p2::rank_profile_config(p2::RankProfile::Standard)));
  assert(source.save(state));

  std::array<uint8_t, p2::kP2JournalSlotBytes> archive{};
  std::size_t length = 0;
  uint64_t generation = 0;
  p2::Checkpoint exported{};
  assert(source.export_archive(archive.data(), archive.size(), length,
                               exported, generation) == p2::LoadStatus::Loaded);
  assert(length == 620u);
  assert(exported.firstPassScores == state.firstPassScores);

  p2::ModuleBinding binding{};
  binding.identity = state.moduleIdentity;
  binding.livePart = state.livePart;
  binding.sessionId = state.sessionId;
  binding.profileId = state.profileId;
  binding.resumeConfirmed = true;
  binding.connectionMode = state.connectionMode;
  assert(target.import_archive(archive.data(), length, binding,
                               state.configFingerprint));
  p2::Checkpoint restored{};
  assert(target.load(restored) == p2::LoadStatus::Loaded);
  assert(restored.stage == p2::CheckpointStage::BruteForce);
  assert(restored.firstPassScores == state.firstPassScores);
}

}  // namespace

int main() {
  testCurrentRecord();
  testShortIdentityRoundtrip();
  testMissingIdentityRejected();
  testLegacyRevealIsReadOnly();
  testPriorV5HasNoConnectionBinding();
  testRobustProfileAndConnectionModeAreBound();
  testLegacyS3ArchiveKeepsV7Fingerprint();
  testCustomShuffleAndPriorV4Migration();
  testPriorV3CanArchiveButCannotImportToCurrentProfile();
  testCombinedRankRoundtripAndModuleArchive();
  testImportEmittedNonterminalStagesAndManualBinding();
  testBruteForceB3PreorderPersistsIn620ByteRecord();
}
