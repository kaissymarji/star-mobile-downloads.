// SPDX-License-Identifier: GPL-3.0-only
// Disk-journal migration and identity binding for the optional V200 helper.
#include "host.hpp"
#include "state_path.hpp"

#include <windows.h>
#include <array>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {
int failures = 0;
void require(bool ok, const char *message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
}

std::string temporary_base(const char *suffix) {
    return std::string("tests\\journal_") +
        std::to_string(GetCurrentProcessId()) + suffix;
}
void cleanup(const std::string &base) {
    for (const char *suffix : {".a", ".b", ".a.tmp", ".b.tmp"})
        std::remove((base + suffix).c_str());
}

struct Port final : p2::TimingCanPort {
    unsigned calls = 0;
    p2::Exchange exchange(const p2::CanFrame &, uint32_t, uint32_t) override {
        ++calls;
        return {};
    }
};
struct Random final : p2::RandomSource {
    uint32_t next(uint32_t lo, uint32_t) override { return lo; }
};
struct Stop final : p2::Observer {
    bool beforeAttempt(const p2::Progress &) override { return false; }
};
p2::ModuleBinding binding(uint32_t part, uint32_t session) {
    p2::ModuleBinding out{};
    constexpr char label[] = "UNIT-V200-ONE";
    for (unsigned i = 0; i < sizeof(label) - 1; ++i)
        out.identity[i] = static_cast<uint8_t>(label[i]);
    out.livePart = part;
    out.sessionId = session;
    for (unsigned i = 0; i < sizeof(p2::kHostProfileId); ++i)
        out.profileId[i] = p2::kHostProfileId[i];
    out.resumeConfirmed = true;
    return out;
}

void test_paired_status_classification() {
    p2::Exchange response{};
    response.status = p2::ExchangeStatus::Ok;
    response.maxGapUs = 100;
    response.reply.id = p2::kUnlockReplyId;
    response.reply.data[0] = p2::kCemHighSpeedId;
    response.reply.data[1] = 0xb9;
    response.reply.data[2] = 0x00;
    require(p2::classifyExchange(response) == p2::AttemptKind::Accepted,
            "paired 50 B9 00 is accepted");
    response.reply.data[2] = 0x02;
    require(p2::classifyExchange(response) == p2::AttemptKind::Rejected,
            "paired 50 B9 02 is a documented rejection");
    for (uint8_t status : {uint8_t{0x01}, uint8_t{0x03},
                           uint8_t{0x7f}, uint8_t{0xff}}) {
        response.reply.data[2] = status;
        require(p2::classifyExchange(response) ==
                    p2::AttemptKind::NonPairedReply,
                "unexpected paired status must fault instead of advancing");
    }
}

void test_scoped_checkpoint_paths() {
    const std::string root = "tests";
    const auto first = v200p2::scoped_checkpoint_path(
        root, 1, "P2-UNIT-000000001", 77, p2::kHostProfileId);
    const auto second = v200p2::scoped_checkpoint_path(
        root, 1, "P2-UNIT-000000002", 77, p2::kHostProfileId);
    const auto next_session = v200p2::scoped_checkpoint_path(
        root, 1, "P2-UNIT-000000001", 78, p2::kHostProfileId);
    const auto other_profile = v200p2::scoped_checkpoint_path(
        root, 1, "P2-UNIT-000000001", 77, "P2-OTHER-V1");
    require(!first.empty() && first != second && first != next_session &&
            first != other_profile,
            "same-part modules, sessions, and profiles have different default paths");
    require(v200p2::scoped_checkpoint_path(
        root, 1, "..\\bad", 77, p2::kHostProfileId).empty(),
        "malformed module label cannot make a checkpoint path");
    require(v200p2::scoped_checkpoint_path(
        root, 1, "P2-UNIT-000000001", 77, "../OTHER").empty(),
        "malformed profile cannot make a checkpoint path");
}

void test_bound_journal_rejects_module_swap() {
    const std::string path = temporary_base("_bound");
    cleanup(path);
    v200p2::DiskJournal journal(path);
    Port port;
    Random random;
    Stop stop;
    const p2::ModuleBinding original = binding(1, 77);
    p2::Search first(port, random, stop, {}, p2::kP2HShuffle, original);
    require(first.run(journal).status == p2::ResultStatus::Stopped,
            "new bound session saves its first journal");
    p2::Checkpoint stored{};
    require(journal.load(stored) == p2::LoadStatus::Loaded &&
            stored.magic == p2::kBoundCheckpointMagic &&
            stored.livePart == 1 && stored.sessionId == 77 &&
            std::string(stored.profileId.data()) == p2::kHostProfileId,
            "disk record round-trips live part, session and profile");
    p2::Search same(port, random, stop, {}, p2::kP2HShuffle, original);
    require(same.run(journal).status == p2::ResultStatus::Stopped,
            "same tuple resumes after explicit same-module confirmation");
    p2::Search otherPart(port, random, stop, {}, p2::kP2HShuffle,
                         binding(0xffffffffu, 77));
    require(otherPart.run(journal).status == p2::ResultStatus::CheckpointError,
            "same label cannot resume on a different live part");
    p2::Search otherSession(port, random, stop, {}, p2::kP2HShuffle,
                            binding(1, 78));
    require(otherSession.run(journal).status == p2::ResultStatus::CheckpointError,
            "same part cannot resume a different session token");
    p2::ModuleBinding otherProfile = original;
    otherProfile.profileId[0] = 'X';
    p2::Search profile(port, random, stop, {}, p2::kP2HShuffle, otherProfile);
    require(profile.run(journal).status == p2::ResultStatus::CheckpointError,
            "same module cannot resume a different profile");
    require(port.calls == 0, "identity rejection sends no CAN trials");
    cleanup(path);
}

void put32(std::vector<uint8_t> &bytes, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
}
void put64(std::vector<uint8_t> &bytes, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i)
        bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
}
uint32_t crc32(const std::vector<uint8_t> &bytes) {
    uint32_t crc = 0xffffffffu;
    for (uint8_t value : bytes) {
        crc ^= value;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void test_legacy_status_readable_but_not_resumable() {
    const std::string path = temporary_base("_legacy");
    cleanup(path);
    std::vector<uint8_t> payload(964);
    payload[0] = static_cast<uint8_t>(p2::kLegacyCheckpointMagic);
    payload[1] = static_cast<uint8_t>(p2::kLegacyCheckpointMagic >> 8);
    payload[2] = static_cast<uint8_t>(p2::kLegacyCheckpointMagic >> 16);
    payload[3] = static_cast<uint8_t>(p2::kLegacyCheckpointMagic >> 24);
    std::vector<uint8_t> record{'P', '2', 'V', '1'};
    put64(record, 1);
    put32(record, static_cast<uint32_t>(payload.size()));
    record.insert(record.end(), payload.begin(), payload.end());
    put32(record, crc32(record));
    {
        std::ofstream file(path + ".a", std::ios::binary);
        file.write(reinterpret_cast<const char *>(record.data()),
                   static_cast<std::streamsize>(record.size()));
    }
    v200p2::DiskJournal journal(path);
    p2::Checkpoint legacy{};
    require(journal.load(legacy) == p2::LoadStatus::Loaded &&
            legacy.magic == p2::kLegacyCheckpointMagic &&
            legacy.livePart == 0 && legacy.sessionId == 0,
            "legacy record remains readable for status inspection");
    Port port;
    Random random;
    Stop stop;
    p2::Search search(port, random, stop, {}, p2::kP2HShuffle,
                      binding(1, 77));
    require(search.run(journal).status == p2::ResultStatus::CheckpointError &&
            port.calls == 0,
            "unbound legacy checkpoint cannot resume or transmit");
    require(!journal.save(legacy),
            "journal cannot rewrite an unbound legacy record as P2V2");
    std::ifstream saved(path + ".a", std::ios::binary | std::ios::ate);
    require(saved.tellg() == static_cast<std::streamoff>(record.size()),
            "legacy checkpoint was not overwritten on rejected resume");
    cleanup(path);
}
} // namespace

int main() {
    test_paired_status_classification();
    test_scoped_checkpoint_paths();
    test_bound_journal_rejects_module_swap();
    test_legacy_status_readable_but_not_resumable();
    return failures ? 1 : 0;
}
