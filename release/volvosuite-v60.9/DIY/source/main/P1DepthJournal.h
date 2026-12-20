// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "p2_fram_journal.h"
#include "P1Shuffle.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

// A P1-only append log in 0x7900..0x7fff. P2's 0x5000..0x5fff journal is
// never addressed here. Two committed headers protect the next sweep offset
// and the rank-cell count. A score cell is durable only after the newer header
// commits, so an interrupted I2C write can at worst replay that cell. The
// older P1S3 profile overlaps this range; P1FramOwner arbitrates replacement.
namespace p1_depth_journal {

constexpr uint16_t Begin = 0x7900;
constexpr uint16_t HeaderBytes = 92;
constexpr uint16_t Header0 = Begin;
constexpr uint16_t Header1 = Header0 + HeaderBytes;
constexpr uint16_t Scores = Header1 + HeaderBytes;
constexpr uint16_t ScoreCellBytes = 4;
constexpr uint16_t ScoreCells = 400;
constexpr uint16_t End = Scores + ScoreCellBytes * ScoreCells;
constexpr uint16_t ArchiveImportMarker = End;
constexpr uint8_t ArchiveImportActive = 0x5d;
constexpr std::size_t ArchiveMaxBytes = HeaderBytes +
                                        ScoreCellBytes * ScoreCells + 64u + 7u;
constexpr uint8_t Commit = 0xa7;
constexpr uint8_t Version = 1;
constexpr uint32_t Magic = 0x35533150u; // P1S5, distinct from old P1S3/S4.
// A branch reuses the P1S5 header without changing the on-wire format.
// Branch records have no rank cells: rank_seed binds the originating rank
// session, score_crc binds its profile fingerprint, and rank_position holds
// packed BCD B2 (zero for depth two). The header CRC covers all three.
constexpr uint8_t BranchModeBit = 0x80u;
constexpr uint8_t BeamSweepBit = 0x40u;
constexpr uint8_t BeamRankDepthMarker = 4u;
constexpr uint8_t RankFastMask = 0x1cu;
static_assert(Begin >= p2::kP2JournalEndExclusive);
static_assert(End <= 0x8000);
static_assert(ArchiveImportMarker < 0x8000);

enum class Phase : uint8_t {
    Rank = 1, Sweep = 2, Incomplete = 3, Found = 4,
    Exhausted = 5, Cancelled = 6, Error = 7, Inconclusive = 8
};
enum class LoadStatus : uint8_t { Empty, Loaded, Legacy, Corrupt, Unavailable };

struct Record {
    Phase phase = Phase::Rank;
    // Bits 0..1: requested depth (0=auto, 2, 3). Bits 2..4: Fast rank
    // spacing for B0/B1/B2. Bits 5..6: requested pacing (0=auto, 1=safe,
    // 2=fast). This keeps every position's timing tier bound to the record.
    uint8_t requested_depth = 0;
    uint8_t active_depth = 0; // Rank: 0 legacy/B0, 4 beam; Sweep: 2 or 3.
    uint8_t rank_position = 0; // Logical B0, B1, B2.
    uint16_t completed_cells = 0; // 100 candidates x 2 passes x 2 blocks.
    uint32_t session_id = 0;
    uint32_t part = 0;
    uint32_t profile_fingerprint = 0;
    char module_id[18]{};
    char profile_id[17]{};
    p1_shuffle::Shuffle shuffle = p1_shuffle::Identity;
    std::array<uint8_t, 2> prefix{}; // Packed BCD B0/B1.
    uint32_t rank_seed = 1; // Deterministic cell order on resume.
    uint32_t score_crc = 0;
    uint32_t next_suffix = 0; // 0..1e6 or 0..1e8.
    uint32_t elapsed_seconds = 0;
};

inline bool valid_token(const char *text, unsigned capacity) {
    if (!text || !capacity) return false;
    bool terminated = false;
    unsigned length = 0;
    for (unsigned i = 0; i < capacity; ++i) {
        const char c = text[i];
        if (!c) { terminated = true; continue; }
        if (terminated || !((c >= 'A' && c <= 'Z') ||
                            (c >= 'a' && c <= 'z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
        ++length;
    }
    return terminated && length > 0;
}
inline bool valid_bcd(uint8_t value) {
    return (value >> 4) <= 9 && (value & 15u) <= 9;
}
constexpr uint32_t suffix_space(uint8_t depth) {
    return depth == 2 ? 100000000u : depth == 3 ? 1000000u : 0u;
}
constexpr uint8_t depth_value(uint8_t packed) { return packed & 3u; }
constexpr bool branch_mode(uint8_t packed) {
    return (packed & BranchModeBit) != 0;
}
constexpr bool beam_sweep_position(uint8_t position) {
    return (position & BeamSweepBit) != 0;
}
constexpr uint8_t rank_position_value(uint8_t position) {
    return beam_sweep_position(position) ? position & 3u : position;
}
constexpr uint8_t beam_cursor(uint8_t position) {
    return static_cast<uint8_t>((position >> 2u) & 3u);
}
constexpr uint8_t packed_beam_position(uint8_t rank_position,
                                       uint8_t cursor) {
    return static_cast<uint8_t>(BeamSweepBit |
        (rank_position & 3u) | ((cursor & 3u) << 2u));
}
constexpr uint8_t pacing_value(uint8_t packed) {
    return (packed >> 5) & 3u;
}
constexpr bool rank_fast(uint8_t packed, unsigned position) {
    return position < 3 && (packed & (1u << (position + 2u))) != 0;
}
constexpr uint8_t with_rank_fast(uint8_t packed, unsigned position,
                                 bool fast) {
    return position < 3 ? static_cast<uint8_t>(fast ?
        packed | (1u << (position + 2u)) :
        packed & ~(1u << (position + 2u))) : packed;
}
inline bool valid(const Record &r) {
    if (!r.session_id || !r.part || !r.profile_fingerprint ||
        !valid_token(r.module_id, sizeof(r.module_id)) ||
        !valid_token(r.profile_id, sizeof(r.profile_id)) ||
        !p1_shuffle::valid(r.shuffle) || !r.rank_seed ||
        r.completed_cells > ScoreCells ||
        (depth_value(r.requested_depth) != 0 &&
         depth_value(r.requested_depth) != 2 &&
         depth_value(r.requested_depth) != 3) ||
        pacing_value(r.requested_depth) > 3 ||
        !valid_bcd(r.prefix[0]) || !valid_bcd(r.prefix[1])) return false;
    if (branch_mode(r.requested_depth)) {
        if ((r.requested_depth & 0x1cu) ||
            depth_value(r.requested_depth) != r.active_depth ||
            !r.score_crc || r.completed_cells != 0 ||
            (r.active_depth == 3 && !valid_bcd(r.rank_position)) ||
            (r.active_depth == 2 && r.rank_position != 0) ||
            r.next_suffix > suffix_space(r.active_depth)) return false;
        return r.phase == Phase::Sweep || r.phase == Phase::Incomplete ||
               r.phase == Phase::Found || r.phase == Phase::Exhausted ||
               r.phase == Phase::Cancelled || r.phase == Phase::Error;
    }
    if (r.phase == Phase::Rank || r.phase == Phase::Inconclusive ||
        (r.phase == Phase::Found && r.active_depth == 0))
        return (r.active_depth == 0 ||
                r.active_depth == BeamRankDepthMarker) &&
               r.rank_position <= 2 &&
               r.next_suffix == 0;
    if (r.phase == Phase::Sweep || r.phase == Phase::Incomplete ||
        r.phase == Phase::Found || r.phase == Phase::Exhausted ||
        r.phase == Phase::Cancelled || r.phase == Phase::Error)
        return (r.active_depth == 2 || r.active_depth == 3) &&
               (rank_position_value(r.rank_position) == 2 ||
                (r.active_depth == 2 &&
                 rank_position_value(r.rank_position) == 1)) &&
               (!beam_sweep_position(r.rank_position) ||
                beam_cursor(r.rank_position) < 3) &&
               r.completed_cells == ScoreCells &&
               r.next_suffix <= suffix_space(r.active_depth);
    return false;
}

namespace detail {
using Bytes = std::array<uint8_t, HeaderBytes>;
inline void put16(uint8_t *p, uint16_t x) {
    p[0] = static_cast<uint8_t>(x);
    p[1] = static_cast<uint8_t>(x >> 8);
}
inline void put32(uint8_t *p, uint32_t x) {
    for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(x >> (8u * i));
}
inline uint16_t get16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | (uint16_t(p[1]) << 8));
}
inline uint32_t get32(const uint8_t *p) {
    uint32_t x = 0;
    for (unsigned i = 0; i < 4; ++i) x |= uint32_t(p[i]) << (8u * i);
    return x;
}
inline uint32_t crc_update(uint32_t state, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        state ^= p[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            state = (state >> 1) ^ ((state & 1u) ? 0xedb88320u : 0u);
    }
    return state;
}
inline uint32_t crc(const uint8_t *p, size_t n) {
    return ~crc_update(0xffffffffu, p, n);
}
inline uint32_t append_crc(uint32_t previous, const uint8_t *p, size_t n) {
    return ~crc_update(~previous, p, n);
}
inline uint16_t cell_tag(uint32_t session, uint32_t seed) {
    return static_cast<uint16_t>((session >> 16) ^ session ^
                                 (seed >> 16) ^ seed);
}
inline std::array<uint8_t, ScoreCellBytes> cell(int16_t value,
                                                uint16_t tag) {
    std::array<uint8_t, ScoreCellBytes> out{};
    put16(out.data(), static_cast<uint16_t>(value));
    put16(out.data() + 2, tag);
    return out;
}
inline Bytes encode(const Record &r, uint32_t generation) {
    Bytes out{};
    out[0] = Commit;
    put32(out.data() + 1, Magic);
    out[5] = Version;
    put32(out.data() + 6, generation);
    out[10] = static_cast<uint8_t>(r.phase);
    out[11] = r.requested_depth;
    out[12] = r.active_depth;
    out[13] = r.rank_position;
    put16(out.data() + 14, r.completed_cells);
    put32(out.data() + 16, r.session_id);
    put32(out.data() + 20, r.part);
    put32(out.data() + 24, r.profile_fingerprint);
    std::memcpy(out.data() + 28, r.module_id, 18);
    std::memcpy(out.data() + 46, r.profile_id, 17);
    std::memcpy(out.data() + 63, r.shuffle.data(), 6);
    std::memcpy(out.data() + 69, r.prefix.data(), 2);
    put32(out.data() + 71, r.rank_seed);
    put32(out.data() + 75, r.score_crc);
    put32(out.data() + 79, r.next_suffix);
    put32(out.data() + 83, r.elapsed_seconds);
    put32(out.data() + 87, crc(out.data() + 1, 86));
    return out;
}
inline bool decode(const Bytes &in, Record &r, uint32_t &generation) {
    if (in[0] != Commit || get32(in.data() + 1) != Magic ||
        in[5] != Version ||
        get32(in.data() + 87) != crc(in.data() + 1, 86)) return false;
    generation = get32(in.data() + 6);
    if (!generation) return false;
    r = Record{};
    r.phase = static_cast<Phase>(in[10]);
    r.requested_depth = in[11];
    r.active_depth = in[12];
    r.rank_position = in[13];
    r.completed_cells = get16(in.data() + 14);
    r.session_id = get32(in.data() + 16);
    r.part = get32(in.data() + 20);
    r.profile_fingerprint = get32(in.data() + 24);
    std::memcpy(r.module_id, in.data() + 28, 18);
    std::memcpy(r.profile_id, in.data() + 46, 17);
    std::memcpy(r.shuffle.data(), in.data() + 63, 6);
    std::memcpy(r.prefix.data(), in.data() + 69, 2);
    r.rank_seed = get32(in.data() + 71);
    r.score_crc = get32(in.data() + 75);
    r.next_suffix = get32(in.data() + 79);
    r.elapsed_seconds = get32(in.data() + 83);
    return valid(r);
}
} // namespace detail

class Journal {
public:
    explicit Journal(p2::FramBytes &bytes) : bytes_(bytes) {}
    uint32_t generation() const { return generation_; }
    const Record &current() const { return current_; }

    LoadStatus load(Record &out,
                    std::array<int16_t, ScoreCells> *scores = nullptr) {
        // An interrupted host restore must never masquerade as an empty or
        // older same-module record. The encrypted host archive can be retried.
        uint8_t importing = 0;
        if (!bytes_.read(ArchiveImportMarker, &importing, 1))
            return LoadStatus::Unavailable;
        if (importing == ArchiveImportActive) {
            active_ = -1;
            generation_ = 0;
            current_ = Record{};
            return LoadStatus::Corrupt;
        }
        struct Candidate { bool valid = false; bool legacy = false;
                           uint32_t generation = 0; Record record{}; };
        const auto read_candidate = [&](uint16_t address) -> Candidate {
            Candidate c{};
            detail::Bytes bytes{};
            if (!bytes_.read(address, bytes.data(), bytes.size())) {
                unavailable_ = true; return c;
            }
            if (bytes[0] == Commit &&
                (detail::get32(bytes.data() + 1) == 0x33533150u ||
                 detail::get32(bytes.data() + 1) == 0x34533150u))
                c.legacy = true;
            c.valid = detail::decode(bytes, c.record, c.generation);
            if (!c.valid) return c;
            uint32_t checksum = 0;
            const uint16_t tag = detail::cell_tag(c.record.session_id,
                                                   c.record.rank_seed);
            for (uint16_t i = 0; i < c.record.completed_cells; ++i) {
                std::array<uint8_t, ScoreCellBytes> cell{};
                if (!bytes_.read(static_cast<uint16_t>(Scores +
                                  i * ScoreCellBytes), cell.data(),
                                  cell.size())) {
                    unavailable_ = true; c.valid = false; return c;
                }
                if (detail::get16(cell.data() + 2) != tag) {
                    c.valid = false; return c;
                }
                checksum = detail::append_crc(checksum, cell.data(),
                                               cell.size());
            }
            c.valid = branch_mode(c.record.requested_depth) ||
                checksum == c.record.score_crc;
            return c;
        };
        unavailable_ = false;
        const Candidate a = read_candidate(Header0);
        const Candidate b = read_candidate(Header1);
        if (unavailable_) return LoadStatus::Unavailable;
        if (!a.valid && !b.valid) {
            if (a.legacy || b.legacy) return LoadStatus::Legacy;
            detail::Bytes first{}, second{};
            bytes_.read(Header0, first.data(), first.size());
            bytes_.read(Header1, second.data(), second.size());
            const bool blank = (first[0] == 0 || first[0] == 0xff) &&
                               (second[0] == 0 || second[0] == 0xff);
            return blank ? LoadStatus::Empty : LoadStatus::Corrupt;
        }
        if (a.valid && b.valid && a.generation == b.generation)
            return LoadStatus::Corrupt;
        const bool choose_b = b.valid && (!a.valid ||
                                           b.generation > a.generation);
        const Candidate &chosen = choose_b ? b : a;
        active_ = choose_b ? 1 : 0;
        generation_ = chosen.generation;
        current_ = chosen.record;
        out = current_;
        if (scores) {
            scores->fill(0);
            for (uint16_t i = 0; i < current_.completed_cells; ++i) {
                std::array<uint8_t, ScoreCellBytes> cell{};
                if (!bytes_.read(static_cast<uint16_t>(Scores +
                                  i * ScoreCellBytes), cell.data(),
                                  cell.size())) return LoadStatus::Unavailable;
                (*scores)[i] = static_cast<int16_t>(
                    detail::get16(cell.data()));
            }
        }
        return LoadStatus::Loaded;
    }

    bool clear() {
        return erase_through(0x8000u);
    }

    // The companion beam slot is restored before the P1S5 header. Mark the
    // transaction first so a power cut cannot expose a valid header with a
    // missing or stale beam plan. import_archive clears this marker only
    // after both header and score log pass readback.
    bool mark_archive_import_active() {
        const uint8_t marker = ArchiveImportActive;
        uint8_t checked = 0;
        return bytes_.write(ArchiveImportMarker, &marker, 1) &&
               bytes_.read(ArchiveImportMarker, &checked, 1) &&
               checked == marker;
    }

    // A portable, committed P1S5 header followed by exactly the score cells
    // named by that header. This is the complete resumable state for one P1
    // module/session/profile; the host must encrypt it before allowing a swap.
    LoadStatus export_archive(uint8_t *out, std::size_t capacity,
                              std::size_t &length, Record &record,
                              uint32_t &generation) {
        length = 0;
        generation = 0;
        if (!out) return LoadStatus::Unavailable;
        const LoadStatus loaded = load(record);
        if (loaded != LoadStatus::Loaded) return loaded;
        const std::size_t bytes = HeaderBytes +
            std::size_t(record.completed_cells) * ScoreCellBytes;
        if (capacity < bytes) return LoadStatus::Unavailable;
        const uint16_t active_header = active_ == 0 ? Header0 : Header1;
        if (!bytes_.read(active_header, out, HeaderBytes) ||
            (bytes > HeaderBytes && !bytes_.read(Scores,
                out + HeaderBytes, bytes - HeaderBytes)))
            return LoadStatus::Unavailable;
        detail::Bytes header{};
        std::memcpy(header.data(), out, HeaderBytes);
        Record checked{};
        uint32_t checked_generation = 0;
        if (!detail::decode(header, checked, checked_generation) ||
            checked_generation != generation_ ||
            !archive_scores_valid(out, bytes, checked))
            return LoadStatus::Corrupt;
        generation = generation_;
        length = bytes;
        return LoadStatus::Loaded;
    }

    // Validation precedes the first FRAM write. An import may replace an old
    // P1 record only after its complete host archive is safely saved. During
    // the shared score-log rewrite a marker makes any power-cut state Corrupt,
    // so the host can retry from its archive; P2/P3 addresses are untouched.
    bool import_archive(const uint8_t *bytes, std::size_t length,
                        const Record &expected) {
        if (!bytes || length < HeaderBytes || length > ArchiveMaxBytes)
            return false;
        detail::Bytes header{};
        std::memcpy(header.data(), bytes, HeaderBytes);
        Record imported{};
        uint32_t source_generation = 0;
        if (!detail::decode(header, imported, source_generation) ||
            !archive_scores_valid(bytes, length, imported) ||
            (imported.phase != Phase::Rank &&
             imported.phase != Phase::Sweep &&
             imported.phase != Phase::Incomplete) ||
            imported.part != expected.part ||
            imported.session_id != expected.session_id ||
            imported.profile_fingerprint != expected.profile_fingerprint ||
            std::memcmp(imported.module_id, expected.module_id, 18) != 0 ||
            std::memcmp(imported.profile_id, expected.profile_id, 17) != 0 ||
            imported.shuffle != expected.shuffle)
            return false;
        const uint8_t active_marker = ArchiveImportActive;
        uint8_t checked_marker = 0;
        if (!bytes_.write(ArchiveImportMarker, &active_marker, 1) ||
            !bytes_.read(ArchiveImportMarker, &checked_marker, 1) ||
            checked_marker != active_marker)
            return false;
        active_ = -1;
        generation_ = 0;
        current_ = Record{};
        if (!erase_through(End)) return false;
        const std::size_t score_bytes = length - HeaderBytes;
        for (std::size_t at = 0; at < score_bytes; at += 64) {
            uint8_t readback[64]{};
            const std::size_t count = score_bytes - at < sizeof(readback) ?
                score_bytes - at : sizeof(readback);
            if (!bytes_.write(static_cast<uint16_t>(Scores + at),
                              bytes + HeaderBytes + at, count) ||
                !bytes_.read(static_cast<uint16_t>(Scores + at),
                             readback, count) ||
                std::memcmp(readback, bytes + HeaderBytes + at,
                            count) != 0) return false;
        }
        if (!save_header(imported)) return false;
        const uint8_t clear_marker = 0;
        if (!bytes_.write(ArchiveImportMarker, &clear_marker, 1) ||
            !bytes_.read(ArchiveImportMarker, &checked_marker, 1) ||
            checked_marker != clear_marker)
            return false;
        Record readback{};
        if (load(readback) != LoadStatus::Loaded ||
            readback.session_id != imported.session_id ||
            readback.part != imported.part ||
            readback.profile_fingerprint != imported.profile_fingerprint ||
            readback.completed_cells != imported.completed_cells ||
            readback.score_crc != imported.score_crc ||
            readback.next_suffix != imported.next_suffix ||
            readback.phase != imported.phase) return false;
        return true;
    }

private:
    static bool archive_scores_valid(const uint8_t *bytes,
                                     std::size_t length, const Record &r) {
        if (length != HeaderBytes +
                      std::size_t(r.completed_cells) * ScoreCellBytes)
            return false;
        if (branch_mode(r.requested_depth)) return true;
        uint32_t checksum = 0;
        const uint16_t tag = detail::cell_tag(r.session_id, r.rank_seed);
        for (uint16_t i = 0; i < r.completed_cells; ++i) {
            const uint8_t *cell = bytes + HeaderBytes +
                                  std::size_t(i) * ScoreCellBytes;
            if (detail::get16(cell + 2) != tag) return false;
            checksum = detail::append_crc(checksum, cell, ScoreCellBytes);
        }
        return checksum == r.score_crc;
    }

    bool erase_through(uint32_t end_exclusive) {
        std::array<uint8_t, 64> zeros{}, checked{};
        for (uint32_t at = Begin; at < end_exclusive; at += zeros.size()) {
            const std::size_t count = end_exclusive - at < zeros.size() ?
                end_exclusive - at : zeros.size();
            if (!bytes_.write(static_cast<uint16_t>(at), zeros.data(),
                              count) ||
                !bytes_.read(static_cast<uint16_t>(at), checked.data(),
                             count) ||
                std::memcmp(checked.data(), zeros.data(), count) != 0)
                return false;
        }
        generation_ = 0;
        active_ = -1;
        current_ = Record{};
        unavailable_ = false;
        return true;
    }

public:

    bool begin(const Record &fresh) {
        if (!valid(fresh) || fresh.completed_cells != 0 ||
            (!branch_mode(fresh.requested_depth) && fresh.score_crc != 0) ||
            !clear()) return false;
        return save_header(fresh);
    }

    bool append_score(int16_t value,
                      uint32_t elapsed_seconds = UINT32_MAX) {
        if (active_ < 0 || branch_mode(current_.requested_depth) ||
            current_.phase != Phase::Rank ||
            current_.completed_cells >= ScoreCells) return false;
        const auto cell = detail::cell(value, detail::cell_tag(
            current_.session_id, current_.rank_seed));
        const uint16_t address = static_cast<uint16_t>(Scores +
            current_.completed_cells * ScoreCellBytes);
        std::array<uint8_t, ScoreCellBytes> checked{};
        if (!bytes_.write(address, cell.data(), cell.size()) ||
            !bytes_.read(address, checked.data(), checked.size()) ||
            checked != cell) return false;
        Record next = current_;
        ++next.completed_cells;
        next.score_crc = detail::append_crc(next.score_crc, cell.data(),
                                             cell.size());
        if (elapsed_seconds != UINT32_MAX)
            next.elapsed_seconds = elapsed_seconds;
        return save_header(next);
    }

    bool update(const Record &next) {
        if (active_ < 0 || !valid(next) ||
            next.session_id != current_.session_id ||
            next.part != current_.part ||
            next.profile_fingerprint != current_.profile_fingerprint ||
            std::memcmp(next.module_id, current_.module_id, 18) != 0 ||
            std::memcmp(next.profile_id, current_.profile_id, 17) != 0 ||
            next.shuffle != current_.shuffle) return false;
        // Score log may be reset only when advancing a finished rank position.
        const bool advance_rank = current_.phase == Phase::Rank &&
            current_.completed_cells == ScoreCells &&
            next.phase == Phase::Rank &&
            next.rank_position == current_.rank_position + 1u &&
            next.completed_cells == 0 && next.score_crc == 0 &&
            next.rank_seed != current_.rank_seed &&
            next.requested_depth == current_.requested_depth;
        const bool restart_rank_safe = current_.phase == Phase::Rank &&
            next.phase == Phase::Rank &&
            next.rank_position == current_.rank_position &&
            next.completed_cells == 0 && next.score_crc == 0 &&
            next.rank_seed != current_.rank_seed &&
            rank_fast(current_.requested_depth,
                      current_.rank_position) &&
            !rank_fast(next.requested_depth, next.rank_position) &&
            (next.requested_depth &
             ~(1u << (next.rank_position + 2u))) ==
            (current_.requested_depth &
             ~(1u << (current_.rank_position + 2u)));
        const bool same_log = next.rank_seed == current_.rank_seed &&
            next.completed_cells == current_.completed_cells &&
            next.score_crc == current_.score_crc &&
            next.requested_depth == current_.requested_depth;
        // A fresh session is committed before its first timing preflight so
        // an unexpectedly positive trial can close a Found record. Arm the
        // calibrated Fast tier only while this new rank log is still empty.
        // No depth, profile, session, shuffle, prefix, or score may change.
        const bool arm_preflight_fast =
            current_.phase == Phase::Rank && next.phase == Phase::Rank &&
            !branch_mode(current_.requested_depth) &&
            current_.active_depth == 0 && next.active_depth == 0 &&
            current_.rank_position == 0 && next.rank_position == 0 &&
            current_.completed_cells == 0 && next.completed_cells == 0 &&
            current_.score_crc == 0 && next.score_crc == 0 &&
            current_.next_suffix == 0 && next.next_suffix == 0 &&
            current_.rank_seed == next.rank_seed &&
            current_.prefix == next.prefix &&
            (current_.requested_depth & RankFastMask) == 0 &&
            next.requested_depth ==
                static_cast<uint8_t>(current_.requested_depth | RankFastMask) &&
            next.elapsed_seconds >= current_.elapsed_seconds;
        if (!advance_rank && !restart_rank_safe && !same_log &&
            !arm_preflight_fast) return false;
        // A terminal decision closes the record. Only an incomplete sweep
        // may be reopened by an explicit, identity-bound resume.
        if (current_.phase == Phase::Found ||
            current_.phase == Phase::Exhausted ||
            current_.phase == Phase::Inconclusive ||
            current_.phase == Phase::Error ||
            current_.phase == Phase::Cancelled) return false;
        if (current_.phase == Phase::Rank) {
            if (next.phase != Phase::Rank &&
                next.phase != Phase::Sweep &&
                next.phase != Phase::Inconclusive &&
                next.phase != Phase::Found) return false;
        } else if (next.phase != Phase::Sweep &&
                   next.phase != Phase::Incomplete &&
                   next.phase != Phase::Found &&
                   next.phase != Phase::Exhausted) return false;
        if (current_.active_depth && next.active_depth &&
            !(current_.phase == Phase::Rank &&
              current_.active_depth == BeamRankDepthMarker &&
              (next.active_depth == 2 || next.active_depth == 3))) {
            const bool completed_three_then_fallback =
                current_.active_depth == 3 && next.active_depth == 2 &&
                current_.next_suffix == suffix_space(3) &&
                next.next_suffix == suffix_space(3);
            if (next.active_depth != current_.active_depth &&
                !completed_three_then_fallback) return false;
            if (next.next_suffix < current_.next_suffix) return false;
        }
        return save_header(next);
    }

    // A committed beam-plan slot is written first. The caller has already
    // checked that it selects next.prefix; this transition discards the old
    // parent's finished 400-cell log and starts a new conditional rank.
    bool advance_beam_parent(const Record &next) {
        if (active_ < 0 || !valid(next) ||
            current_.phase != Phase::Rank ||
            current_.completed_cells != ScoreCells ||
            next.phase != Phase::Rank ||
            (next.rank_position != current_.rank_position &&
             next.rank_position != current_.rank_position + 1u) ||
            next.completed_cells != 0 || next.score_crc != 0 ||
            next.rank_seed == current_.rank_seed ||
            next.next_suffix != 0 ||
            next.active_depth != BeamRankDepthMarker ||
            next.session_id != current_.session_id ||
            next.part != current_.part ||
            next.profile_fingerprint != current_.profile_fingerprint ||
            std::memcmp(next.module_id, current_.module_id, 18) != 0 ||
            std::memcmp(next.profile_id, current_.profile_id, 17) != 0 ||
            next.shuffle != current_.shuffle ||
            next.requested_depth != current_.requested_depth)
            return false;
        return save_header(next);
    }

    // At a completed beam prefix, the beam sidecar advances first. If power
    // fails before this header commits, the old completed prefix is replayed
    // from its exact offset and the sidecar reconciles to the next prefix.
    bool switch_beam_prefix(const Record &next) {
        if (active_ < 0 || !valid(next) ||
            (current_.phase != Phase::Sweep &&
             current_.phase != Phase::Incomplete) ||
            current_.next_suffix != suffix_space(current_.active_depth) ||
            next.phase != Phase::Sweep ||
            next.active_depth != current_.active_depth ||
            next.next_suffix != 0 ||
            next.completed_cells != current_.completed_cells ||
            next.score_crc != current_.score_crc ||
            next.rank_seed != current_.rank_seed ||
            (!beam_sweep_position(current_.rank_position) ||
             !beam_sweep_position(next.rank_position) ||
             rank_position_value(next.rank_position) !=
                 rank_position_value(current_.rank_position) ||
             beam_cursor(next.rank_position) !=
                 beam_cursor(current_.rank_position) + 1u) ||
            next.session_id != current_.session_id ||
            next.part != current_.part ||
            next.profile_fingerprint != current_.profile_fingerprint ||
            std::memcmp(next.module_id, current_.module_id, 18) != 0 ||
            std::memcmp(next.profile_id, current_.profile_id, 17) != 0 ||
            next.shuffle != current_.shuffle ||
            next.requested_depth != current_.requested_depth)
            return false;
        return save_header(next);
    }

    // P1B7 traverses conditional parents depth first. After every suffix
    // under one B0+B1 parent has been exhausted, its already committed tree
    // slot selects the next parent. Only a fully exhausted, nonterminal sweep
    // may return to ranking; a stopped slice cannot skip its remaining space.
    bool return_to_beam_rank(const Record &next) {
        if (active_ < 0 || !valid(next) ||
            (current_.phase != Phase::Sweep &&
             current_.phase != Phase::Incomplete) ||
            !beam_sweep_position(current_.rank_position) ||
            current_.next_suffix != suffix_space(current_.active_depth) ||
            next.phase != Phase::Rank ||
            next.active_depth != BeamRankDepthMarker ||
            (next.rank_position != 1 && next.rank_position != 2) ||
            next.completed_cells != 0 || next.score_crc != 0 ||
            next.next_suffix != 0 ||
            next.rank_seed == current_.rank_seed ||
            next.elapsed_seconds < current_.elapsed_seconds ||
            next.session_id != current_.session_id ||
            next.part != current_.part ||
            next.profile_fingerprint != current_.profile_fingerprint ||
            std::memcmp(next.module_id, current_.module_id, 18) != 0 ||
            std::memcmp(next.profile_id, current_.profile_id, 17) != 0 ||
            next.shuffle != current_.shuffle ||
            next.requested_depth != current_.requested_depth)
            return false;
        return save_header(next);
    }

private:
    bool save_header(const Record &record) {
        if (!valid(record) || generation_ == UINT32_MAX) return false;
        const uint16_t address = active_ == 0 ? Header1 : Header0;
        const auto header = detail::encode(record, generation_ + 1u);
        detail::Bytes checked{};
        const uint8_t invalid = 0;
        if (!bytes_.write(address, &invalid, 1) ||
            !bytes_.write(static_cast<uint16_t>(address + 1),
                          header.data() + 1, header.size() - 1) ||
            !bytes_.read(static_cast<uint16_t>(address + 1),
                         checked.data() + 1, checked.size() - 1) ||
            std::memcmp(header.data() + 1, checked.data() + 1,
                        header.size() - 1) != 0 ||
            !bytes_.write(address, &Commit, 1)) return false;
        if (!bytes_.read(address, checked.data(), checked.size()) ||
            !detail::decode(checked, current_check_, generation_check_) ||
            generation_check_ != generation_ + 1u) return false;
        current_ = record;
        ++generation_;
        active_ = active_ == 0 ? 1 : 0;
        return true;
    }
    p2::FramBytes &bytes_;
    Record current_{};
    Record current_check_{};
    uint32_t generation_ = 0;
    uint32_t generation_check_ = 0;
    int8_t active_ = -1;
    bool unavailable_ = false;
};
} // namespace p1_depth_journal
