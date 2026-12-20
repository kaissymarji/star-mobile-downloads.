// SPDX-License-Identifier: GPL-3.0-only
#include "host.hpp"
#include "utf8_path.hpp"

#include <windows.h>
#include <algorithm>
#include <vector>

namespace v200p2 {
namespace {
using Bytes = std::vector<uint8_t>;
constexpr uint8_t kLegacyMagic[4] = {'P', '2', 'V', '1'};
constexpr uint8_t kBoundMagic[4] = {'P', '2', 'V', '2'};
constexpr size_t kLegacyPayloadBytes = 964;
constexpr size_t kBoundPayloadBytes = kLegacyPayloadBytes + 4 + 4 + 17;
constexpr size_t kRecordOverhead = 20;

void put8(Bytes &out, uint8_t value) { out.push_back(value); }
void put32(Bytes &out, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) put8(out, static_cast<uint8_t>(value >> (8 * i)));
}
void put64(Bytes &out, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) put8(out, static_cast<uint8_t>(value >> (8 * i)));
}

struct Reader {
    const Bytes &bytes;
    size_t offset = 0;
    bool ok = true;
    uint8_t u8() {
        if (offset >= bytes.size()) { ok = false; return 0; }
        return bytes[offset++];
    }
    uint32_t u32() {
        uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i) value |= uint32_t(u8()) << (8 * i);
        return value;
    }
    uint64_t u64() {
        uint64_t value = 0;
        for (unsigned i = 0; i < 8; ++i) value |= uint64_t(u8()) << (8 * i);
        return value;
    }
};

uint32_t crc32(const uint8_t *data, size_t size) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

Bytes serialize_checkpoint(const p2::Checkpoint &s) {
    Bytes out;
    out.reserve(1000);
    put32(out, s.magic);
    put32(out, s.configFingerprint);
    for (uint8_t b : s.moduleIdentity) put8(out, b);
    put32(out, s.livePart);
    put32(out, s.sessionId);
    for (char b : s.profileId) put8(out, static_cast<uint8_t>(b));
    put8(out, static_cast<uint8_t>(s.stage));
    put8(out, s.position);
    put8(out, s.round);
    put8(out, s.nextCandidate);
    put64(out, s.attempts);
    put64(out, s.bruteIndex);
    put32(out, s.profileAverageUs);
    put32(out, s.histogramMinUs);
    put32(out, s.histogramMaxUs);
    for (uint8_t b : s.pin) put8(out, b);
    put8(out, static_cast<uint8_t>(s.terminalStatus));
    for (uint8_t b : s.candidateOrder) put8(out, b);
    for (uint64_t n : s.weightedGapScores) put64(out, n);
    return out;
}

bool deserialize_checkpoint(const Bytes &bytes, p2::Checkpoint &s) {
    const bool legacy = bytes.size() == kLegacyPayloadBytes;
    if (!legacy && bytes.size() != kBoundPayloadBytes) return false;
    Reader r{bytes};
    p2::Checkpoint out{};
    out.magic = r.u32();
    out.configFingerprint = r.u32();
    for (uint8_t &b : out.moduleIdentity) b = r.u8();
    if (!legacy) {
        out.livePart = r.u32();
        out.sessionId = r.u32();
        for (char &b : out.profileId) b = static_cast<char>(r.u8());
    }
    out.stage = static_cast<p2::CheckpointStage>(r.u8());
    out.position = r.u8();
    out.round = r.u8();
    out.nextCandidate = r.u8();
    out.attempts = r.u64();
    out.bruteIndex = r.u64();
    out.profileAverageUs = r.u32();
    out.histogramMinUs = r.u32();
    out.histogramMaxUs = r.u32();
    for (uint8_t &b : out.pin) b = r.u8();
    out.terminalStatus = static_cast<p2::ResultStatus>(r.u8());
    for (uint8_t &b : out.candidateOrder) b = r.u8();
    for (uint64_t &n : out.weightedGapScores) n = r.u64();
    if (!r.ok || r.offset != bytes.size() ||
        out.magic != (legacy ? p2::kLegacyCheckpointMagic :
                              p2::kBoundCheckpointMagic) ||
        (!legacy && (!out.livePart || !out.sessionId ||
                     out.profileId.back() != 0))) return false;
    s = out;
    return true;
}

Bytes make_record(const p2::Checkpoint &s, uint64_t generation) {
    const Bytes payload = serialize_checkpoint(s);
    Bytes record;
    record.reserve(payload.size() + 20);
    for (uint8_t b : kBoundMagic) put8(record, b);
    put64(record, generation);
    put32(record, static_cast<uint32_t>(payload.size()));
    record.insert(record.end(), payload.begin(), payload.end());
    put32(record, crc32(record.data(), record.size()));
    return record;
}

bool read_record(const std::string &path, p2::Checkpoint &state, uint64_t &generation) {
    const std::wstring wide = utf8_to_wide(path);
    if (wide.empty()) return false;
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) ||
        (size.QuadPart != static_cast<LONGLONG>(
             kLegacyPayloadBytes + kRecordOverhead) &&
         size.QuadPart != static_cast<LONGLONG>(
             kBoundPayloadBytes + kRecordOverhead))) {
        CloseHandle(file);
        return false;
    }
    Bytes bytes(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const bool complete = ReadFile(file, bytes.data(),
            static_cast<DWORD>(bytes.size()), &read, nullptr) &&
            read == bytes.size();
    CloseHandle(file);
    const bool legacy = bytes.size() == kLegacyPayloadBytes + kRecordOverhead;
    const uint8_t *magic = legacy ? kLegacyMagic : kBoundMagic;
    if (!complete || !std::equal(magic, magic + 4, bytes.begin()))
        return false;
    Reader r{bytes};
    for (unsigned i = 0; i < 4; ++i) r.u8();
    const uint64_t gen = r.u64();
    const uint32_t payload_len = r.u32();
    if (payload_len != (legacy ? kLegacyPayloadBytes : kBoundPayloadBytes) ||
        gen == 0 ||
        crc32(bytes.data(), bytes.size() - 4) !=
        (uint32_t(bytes[bytes.size()-4]) |
         uint32_t(bytes[bytes.size()-3]) << 8 |
         uint32_t(bytes[bytes.size()-2]) << 16 |
         uint32_t(bytes[bytes.size()-1]) << 24)) return false;
    Bytes payload(bytes.begin() + 16, bytes.end() - 4);
    if (!deserialize_checkpoint(payload, state)) return false;
    generation = gen;
    return true;
}

bool exists(const std::string &path) {
    const std::wstring wide = utf8_to_wide(path);
    return !wide.empty() && GetFileAttributesW(wide.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool write_all(const std::string &path, const Bytes &data) {
    const std::wstring wide = utf8_to_wide(path);
    if (wide.empty()) return false;
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                              nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool good = WriteFile(file, data.data(), static_cast<DWORD>(data.size()),
                                &written, nullptr) && written == data.size() &&
                      FlushFileBuffers(file);
    CloseHandle(file);
    return good;
}
} // namespace

DiskJournal::DiskJournal(std::string base_path) : base_path_(std::move(base_path)) {}

p2::LoadStatus DiskJournal::load(p2::Checkpoint &state) {
    const std::string a = base_path_ + ".a";
    const std::string b = base_path_ + ".b";
    p2::Checkpoint first{}, second{};
    uint64_t ga = 0, gb = 0;
    const bool va = read_record(a, first, ga);
    const bool vb = read_record(b, second, gb);
    loaded_ = true;
    if (!va && !vb) {
        if (exists(a) || exists(b)) {
            error_ = "both checkpoint slots are invalid";
            return p2::LoadStatus::Corrupt;
        }
        generation_ = 0;
        return p2::LoadStatus::Empty;
    }
    if (va && (!vb || ga >= gb)) { state = first; generation_ = ga; }
    else { state = second; generation_ = gb; }
    return p2::LoadStatus::Loaded;
}

bool DiskJournal::save(const p2::Checkpoint &state) {
    // A caller cannot convert an unbound P2V1 record into a P2V2 slot by
    // merely writing it again. This guard runs before either journal file is
    // opened, preserving legacy status inspection and the other slot.
    const p2::ModuleIdentity empty{};
    if (state.magic != p2::kBoundCheckpointMagic ||
        state.moduleIdentity == empty || !state.livePart ||
        !state.sessionId || !state.profileId[0] ||
        state.profileId.back() != 0) {
        error_ = "checkpoint lacks live module, session or profile binding";
        return false;
    }
    if (!loaded_) {
        p2::Checkpoint ignored{};
        if (load(ignored) == p2::LoadStatus::Corrupt) return false;
    }
    if (generation_ == UINT64_MAX) { error_ = "checkpoint generation exhausted"; return false; }
    const uint64_t next = generation_ + 1;
    const std::string slot = base_path_ + ((next & 1) ? ".a" : ".b");
    const std::string temporary = slot + ".tmp";
    const Bytes record = make_record(state, next);
    if (!write_all(temporary, record)) {
        error_ = "checkpoint temporary write failed";
        return false;
    }
    const std::wstring temporary_wide = utf8_to_wide(temporary);
    const std::wstring slot_wide = utf8_to_wide(slot);
    if (temporary_wide.empty() || slot_wide.empty() ||
        !MoveFileExW(temporary_wide.c_str(), slot_wide.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error_ = "checkpoint slot rename failed";
        return false;
    }
    p2::Checkpoint verify{};
    uint64_t verified_generation = 0;
    if (!read_record(slot, verify, verified_generation) ||
        verified_generation != next ||
        serialize_checkpoint(verify) != serialize_checkpoint(state)) {
        error_ = "checkpoint readback failed";
        return false;
    }
    generation_ = next;
    return true;
}

} // namespace v200p2
