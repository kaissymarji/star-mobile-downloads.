// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1DepthJournal.h"
#include "P1DepthPolicy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

// P3's retest marker ends at 0x6080 and its journal starts at 0x6100.
// The intervening 128 bytes hold two atomic P1 beam slots. No P2/P3 or
// existing P1S5 address is remapped. A beam is bound to the complete P1S5
// physical-module/session/profile tuple; it is never selected by part alone.
namespace p1_beam {

constexpr uint16_t Slot0 = 0x6080;
constexpr uint16_t Slot1 = 0x60c0;
constexpr uint16_t End = 0x6100;
constexpr unsigned SlotBytes = 64;
constexpr uint8_t Commit = 0xb6;
constexpr uint8_t Version = 1;
constexpr uint32_t Magic = 0x36423150u; // P1B6
constexpr unsigned Width = 3;
static_assert(Slot1 == Slot0 + SlotBytes && End == Slot1 + SlotBytes);

enum class Stage : uint8_t {
    RankB1 = 1, RankB2 = 2, SweepDepth2 = 3, SweepDepth3 = 4
};
enum class Load : uint8_t { Empty, Loaded, Corrupt, Unavailable };

struct Entry {
    std::array<uint8_t, 3> prefix{}; // Packed BCD, unused bytes zero.
    uint16_t cost = 0;              // Cumulative normalized two-pass gap.
};

inline bool operator==(const Entry &a, const Entry &b) {
    return a.prefix == b.prefix && a.cost == b.cost;
}

struct Plan {
    uint32_t part = 0, session = 0, fingerprint = 0, identity_hash = 0;
    Stage stage = Stage::RankB1;
    uint8_t cursor = 0; // Current conditional parent or sweep prefix.
    uint8_t beam_count = 0, next_count = 0;
    std::array<Entry, Width> beam{}, next{};
};

inline uint32_t identity_hash(const p1_depth_journal::Record &r) {
    uint32_t h = 2166136261u;
    const auto add = [&](uint8_t byte) { h = (h ^ byte) * 16777619u; };
    for (char c : r.module_id) add(static_cast<uint8_t>(c));
    for (char c : r.profile_id) add(static_cast<uint8_t>(c));
    for (uint8_t byte : r.shuffle) add(byte);
    return h ? h : 1u;
}

inline bool bound(const Plan &p, const p1_depth_journal::Record &r) {
    return p.part == r.part && p.session == r.session_id &&
           p.fingerprint == r.profile_fingerprint &&
           p.identity_hash == identity_hash(r);
}

inline bool valid(const Plan &p) {
    if (!p.part || !p.session || !p.fingerprint || !p.identity_hash ||
        p.beam_count == 0 || p.beam_count > Width ||
        p.next_count > Width || p.cursor > p.beam_count ||
        (p.stage != Stage::RankB1 && p.stage != Stage::RankB2 &&
         p.stage != Stage::SweepDepth2 &&
         p.stage != Stage::SweepDepth3) ||
        ((p.stage == Stage::SweepDepth2 ||
          p.stage == Stage::SweepDepth3) && p.next_count != 0)) return false;
    const unsigned bytes = p.stage == Stage::RankB1 ? 1u :
                           p.stage == Stage::RankB2 ||
                           p.stage == Stage::SweepDepth2 ? 2u : 3u;
    for (unsigned i = 0; i < p.beam_count; ++i)
        for (unsigned b = 0; b < 3; ++b)
            if (b < bytes ?
                !p1_depth_journal::valid_bcd(p.beam[i].prefix[b]) :
                p.beam[i].prefix[b] != 0) return false;
    for (unsigned i = 0; i < p.next_count; ++i)
        for (unsigned b = 0; b < 3; ++b)
            if (b < bytes + 1u ?
                !p1_depth_journal::valid_bcd(p.next[i].prefix[b]) :
                p.next[i].prefix[b] != 0) return false;
    return true;
}

inline std::array<uint8_t, SlotBytes> encode(const Plan &p,
                                             uint32_t generation) {
    std::array<uint8_t, SlotBytes> out{};
    out[0] = Commit;
    p1_depth_journal::detail::put32(out.data() + 1, Magic);
    out[5] = Version;
    p1_depth_journal::detail::put32(out.data() + 6, generation);
    p1_depth_journal::detail::put32(out.data() + 10, p.part);
    p1_depth_journal::detail::put32(out.data() + 14, p.session);
    p1_depth_journal::detail::put32(out.data() + 18, p.fingerprint);
    p1_depth_journal::detail::put32(out.data() + 22, p.identity_hash);
    out[26] = static_cast<uint8_t>(p.stage);
    out[27] = p.cursor;
    out[28] = p.beam_count;
    out[29] = p.next_count;
    for (unsigned i = 0; i < Width; ++i) {
        for (unsigned b = 0; b < 3; ++b) {
            out[30 + i * 5 + b] = p.beam[i].prefix[b];
            out[45 + i * 5 + b] = p.next[i].prefix[b];
        }
        p1_depth_journal::detail::put16(out.data() + 33 + i * 5,
                                         p.beam[i].cost);
        p1_depth_journal::detail::put16(out.data() + 48 + i * 5,
                                         p.next[i].cost);
    }
    p1_depth_journal::detail::put32(out.data() + 60,
        p1_depth_journal::detail::crc(out.data() + 1, 59));
    return out;
}

inline bool decode(const uint8_t *raw, Plan &p, uint32_t &generation) {
    if (!raw || raw[0] != Commit ||
        p1_depth_journal::detail::get32(raw + 1) != Magic ||
        raw[5] != Version ||
        p1_depth_journal::detail::get32(raw + 60) !=
            p1_depth_journal::detail::crc(raw + 1, 59)) return false;
    generation = p1_depth_journal::detail::get32(raw + 6);
    if (!generation) return false;
    p = Plan{};
    p.part = p1_depth_journal::detail::get32(raw + 10);
    p.session = p1_depth_journal::detail::get32(raw + 14);
    p.fingerprint = p1_depth_journal::detail::get32(raw + 18);
    p.identity_hash = p1_depth_journal::detail::get32(raw + 22);
    p.stage = static_cast<Stage>(raw[26]);
    p.cursor = raw[27];
    p.beam_count = raw[28];
    p.next_count = raw[29];
    for (unsigned i = 0; i < Width; ++i) {
        for (unsigned b = 0; b < 3; ++b) {
            p.beam[i].prefix[b] = raw[30 + i * 5 + b];
            p.next[i].prefix[b] = raw[45 + i * 5 + b];
        }
        p.beam[i].cost = p1_depth_journal::detail::get16(raw + 33 + i * 5);
        p.next[i].cost = p1_depth_journal::detail::get16(raw + 48 + i * 5);
    }
    return valid(p);
}

inline bool before(const Entry &a, const Entry &b) {
    if (a.cost != b.cost) return a.cost < b.cost;
    return a.prefix < b.prefix;
}

inline bool same_parent(Stage stage, const Entry &a, const Entry &b) {
    return a.prefix[0] == b.prefix[0] &&
           (stage == Stage::RankB1 || a.prefix[1] == b.prefix[1]);
}

inline bool insert(Plan &p, const Entry &entry) {
    if (p.stage == Stage::SweepDepth2 ||
        p.stage == Stage::SweepDepth3 || p.next_count > Width) return false;
    for (unsigned i = 0; i < p.next_count; ++i)
        if (p.next[i].prefix == entry.prefix) return true;
    // A globally cheapest three-child beam can discard a B0 runner-up
    // before that parent reaches B2/sweep. Keep the best child of each
    // processed parent; use remaining capacity for the next cheapest
    // children. RankB1 parents are B0, RankB2 parents are B0+B1.
    std::array<Entry, Width + 1u> options{};
    unsigned count = p.next_count;
    for (unsigned i = 0; i < count; ++i) options[i] = p.next[i];
    options[count++] = entry;
    for (unsigned i = 1; i < count; ++i) {
        const Entry cur = options[i];
        unsigned j = i;
        while (j > 0 && before(cur, options[j - 1u])) {
            options[j] = options[j - 1u];
            --j;
        }
        options[j] = cur;
    }
    std::array<Entry, Width> selected{};
    unsigned selected_count = 0;
    for (unsigned i = 0; i < count; ++i) {
        bool represented = false;
        for (unsigned j = 0; j < selected_count; ++j)
            represented |= same_parent(p.stage, options[i], selected[j]);
        if (!represented) {
            if (selected_count == Width) return false;
            selected[selected_count++] = options[i];
        }
    }
    for (unsigned i = 0; i < count && selected_count < Width; ++i) {
        bool included = false;
        for (unsigned j = 0; j < selected_count; ++j)
            included |= options[i].prefix == selected[j].prefix;
        if (!included) selected[selected_count++] = options[i];
    }
    for (unsigned i = 1; i < selected_count; ++i) {
        const Entry cur = selected[i];
        unsigned j = i;
        while (j > 0 && before(cur, selected[j - 1u])) {
            selected[j] = selected[j - 1u];
            --j;
        }
        selected[j] = cur;
    }
    p.next = selected;
    p.next_count = static_cast<uint8_t>(selected_count);
    return true;
}

inline double pooled_score(const p1_depth::CandidateEvidence &entry) {
    double sum = 0;
    for (double value : entry.block_mean_us) sum += value;
    return sum / entry.block_mean_us.size();
}

inline uint16_t beam_cost(uint16_t parent_cost, double leader,
                          double candidate) {
    constexpr double ScoreScale = 64.0; // 1/64 us journal resolution.
    const double delta = std::max(0.0, leader - candidate);
    const double scaled = delta * ScoreScale + parent_cost;
    return static_cast<uint16_t>(std::min(65535.0,
        std::floor(scaled + 0.5)));
}

// This is the exact conditional expansion used by the on-chip worker for
// both B1 and B2. It preserves a route through each ranked parent even when
// the first parent's next-byte scores occupy every globally cheapest slot.
inline bool append_conditional_top(
        Plan &plan, const p1_depth::Decision &decision,
        const std::array<p1_depth::CandidateEvidence,
                         p1_depth::Candidates> &evidence,
        unsigned position) {
    if (plan.cursor >= plan.beam_count || position < 1 || position > 2)
        return false;
    const auto &parent = plan.beam[plan.cursor];
    const double leader = pooled_score(evidence[decision.leader]);
    for (unsigned i = 0; i < Width; ++i) {
        const uint8_t candidate = decision.top_candidates[i];
        auto next = parent;
        next.prefix[position] = p1_depth::bcd(candidate);
        next.cost = beam_cost(parent.cost, leader,
            pooled_score(evidence[candidate]));
        if (!insert(plan, next)) return false;
    }
    return true;
}

class Store {
public:
    explicit Store(p2::FramBytes &bytes) : bytes_(bytes) {}

    Load load(const p1_depth_journal::Record &record, Plan &out) {
        bound_record_ = record;
        std::array<uint8_t, SlotBytes> a{}, b{};
        if (!bytes_.read(Slot0, a.data(), a.size()) ||
            !bytes_.read(Slot1, b.data(), b.size())) return Load::Unavailable;
        Plan pa{}, pb{};
        uint32_t ga = 0, gb = 0;
        const bool decoded_a = decode(a.data(), pa, ga);
        const bool decoded_b = decode(b.data(), pb, gb);
        const bool va = decoded_a && bound(pa, record);
        const bool vb = decoded_b && bound(pb, record);
        if (!va && !vb) {
            active_ = -1;
            generation_ = 0;
            current_ = Plan{};
            const auto corrupted_same = [&](const auto &slot) {
                return slot[0] == Commit &&
                    p1_depth_journal::detail::get32(slot.data() + 1) ==
                        Magic &&
                    p1_depth_journal::detail::get32(slot.data() + 10) ==
                        record.part &&
                    p1_depth_journal::detail::get32(slot.data() + 14) ==
                        record.session_id &&
                    p1_depth_journal::detail::get32(slot.data() + 18) ==
                        record.profile_fingerprint &&
                    p1_depth_journal::detail::get32(slot.data() + 22) ==
                        identity_hash(record);
            };
            return corrupted_same(a) || corrupted_same(b) ?
                Load::Corrupt : Load::Empty;
        }
        if (va && vb && ga == gb) {
            active_ = -1;
            generation_ = 0;
            current_ = Plan{};
            return Load::Corrupt;
        }
        const bool use_b = vb && (!va || gb > ga);
        out = use_b ? pb : pa;
        current_ = out;
        generation_ = use_b ? gb : ga;
        active_ = use_b ? 1 : 0;
        return Load::Loaded;
    }

    bool save(const Plan &plan) {
        if (!valid(plan) || generation_ == UINT32_MAX) return false;
        const uint16_t addr = active_ == 0 ? Slot1 : Slot0;
        const auto slot = encode(plan, generation_ + 1u);
        std::array<uint8_t, SlotBytes> readback{};
        const uint8_t invalid = 0;
        if (!bytes_.write(addr, &invalid, 1) ||
            !bytes_.write(static_cast<uint16_t>(addr + 1),
                          slot.data() + 1, slot.size() - 1) ||
            !bytes_.read(static_cast<uint16_t>(addr + 1),
                         readback.data() + 1, readback.size() - 1) ||
            std::memcmp(readback.data() + 1, slot.data() + 1,
                        slot.size() - 1) != 0 ||
            !bytes_.write(addr, &Commit, 1) ||
            !bytes_.read(addr, readback.data(), readback.size()))
            return false;
        Plan checked{};
        uint32_t seen = 0;
        if (!decode(readback.data(), checked, seen) ||
            seen != generation_ + 1u || !bound(checked, bound_record_))
            return false;
        current_ = plan;
        generation_ = seen;
        active_ = active_ == 0 ? 1 : 0;
        return true;
    }

    void bind(const p1_depth_journal::Record &record) {
        bound_record_ = record;
    }

    bool clear() {
        std::array<uint8_t, SlotBytes> zeros{}, checked{};
        if (!bytes_.write(Slot0, zeros.data(), zeros.size()) ||
            !bytes_.write(Slot1, zeros.data(), zeros.size()) ||
            !bytes_.read(Slot0, checked.data(), checked.size()) ||
            checked != zeros ||
            !bytes_.read(Slot1, checked.data(), checked.size()) ||
            checked != zeros) return false;
        active_ = -1;
        generation_ = 0;
        current_ = Plan{};
        return true;
    }

    bool export_slot(const p1_depth_journal::Record &record,
                     uint8_t out[SlotBytes]) {
        Plan plan{};
        if (!out || load(record, plan) != Load::Loaded) return false;
        const uint16_t addr = active_ == 0 ? Slot0 : Slot1;
        if (!bytes_.read(addr, out, SlotBytes)) return false;
        uint32_t seen = 0;
        Plan checked{};
        return decode(out, checked, seen) &&
               seen == generation_ && bound(checked, record);
    }

    bool import_slot(const p1_depth_journal::Record &record,
                     const uint8_t raw[SlotBytes]) {
        Plan imported{};
        uint32_t generation = 0;
        if (!raw || !decode(raw, imported, generation) ||
            !bound(imported, record) || !clear()) return false;
        std::array<uint8_t, SlotBytes> readback{};
        const uint8_t invalid = 0;
        if (!bytes_.write(Slot0, &invalid, 1) ||
            !bytes_.write(Slot0 + 1, raw + 1, SlotBytes - 1) ||
            !bytes_.read(Slot0 + 1, readback.data() + 1,
                         SlotBytes - 1) ||
            std::memcmp(raw + 1, readback.data() + 1,
                        SlotBytes - 1) != 0 ||
            !bytes_.write(Slot0, &Commit, 1)) return false;
        Plan checked{};
        return load(record, checked) == Load::Loaded &&
               checked.stage == imported.stage &&
               checked.cursor == imported.cursor &&
               checked.beam == imported.beam;
    }

    uint32_t generation() const { return generation_; }
    const Plan &current() const { return current_; }

private:
    p2::FramBytes &bytes_;
    p1_depth_journal::Record bound_record_{};
    Plan current_{};
    uint32_t generation_ = 0;
    int8_t active_ = -1;
};

} // namespace p1_beam

// P1B7 traverses the full conditional Top-3 tree depth first. Only the
// current parent's three children need to remain in FRAM: a new B1 rank is
// taken after the previous B0 subtree is exhausted, and a new B2 rank after
// the previous B0+B1 subtree is exhausted. The older P1B6 format above is
// retained byte-for-byte for checkpoints already in the field.
namespace p1_tree {

constexpr uint32_t Magic = 0x37423150u; // P1B7
constexpr uint8_t Version = 2;
constexpr uint8_t B1Ready = 1u;
constexpr uint8_t B2Ready = 2u;
using Stage = p1_beam::Stage;
using Load = p1_beam::Load;

struct Plan {
    uint32_t part = 0, session = 0, fingerprint = 0, identity_hash = 0;
    Stage stage = Stage::RankB1;
    uint8_t root = 0, b1_cursor = 0, b2_cursor = 0, flags = 0;
    std::array<uint8_t, 3> b0{}, b1{}, b2{}; // Packed BCD, scored order.
    uint64_t completed_calls = 0; // Durable minimum before current stage.
    uint8_t b3_top_count = 0; // 0..11 prioritized B3 BCDs persisted in bytes 48..59.
    std::array<uint8_t, 11> b3_top{};
};

inline bool bound(const Plan &p, const p1_depth_journal::Record &r) {
    return p.part == r.part && p.session == r.session_id &&
        p.fingerprint == r.profile_fingerprint &&
        p.identity_hash == p1_beam::identity_hash(r);
}

inline bool valid(const Plan &p) {
    if (!p.part || !p.session || !p.fingerprint || !p.identity_hash ||
        p.root >= p1_beam::Width || p.b1_cursor >= p1_beam::Width ||
        p.b2_cursor >= p1_beam::Width || (p.flags & ~3u) ||
        (p.stage != Stage::RankB1 && p.stage != Stage::RankB2 &&
         p.stage != Stage::SweepDepth2 &&
         p.stage != Stage::SweepDepth3) ||
        (p.stage == Stage::RankB1 &&
         (p.flags || p.b1_cursor || p.b2_cursor)) ||
        (p.stage == Stage::RankB2 &&
         (p.flags != B1Ready || p.b2_cursor)) ||
        ((p.stage == Stage::SweepDepth2 ||
          p.stage == Stage::SweepDepth3) && !(p.flags & B1Ready)) ||
        (p.stage == Stage::SweepDepth3 &&
         p.flags != (B1Ready | B2Ready)) ||
        (p.stage == Stage::SweepDepth2 &&
         (p.flags != B1Ready || p.b2_cursor)))
        return false;
    for (uint8_t byte : p.b0)
        if (!p1_depth_journal::valid_bcd(byte)) return false;
    for (uint8_t byte : p.b1)
        if (!p1_depth_journal::valid_bcd(byte)) return false;
    for (uint8_t byte : p.b2)
        if (!p1_depth_journal::valid_bcd(byte)) return false;
    if (p.b3_top_count > p.b3_top.size() ||
        ((p.stage == Stage::RankB1 || p.stage == Stage::RankB2) &&
         p.b3_top_count != 0))
        return false;
    for (unsigned i = 0; i < p.b3_top.size(); ++i) {
        if (i < p.b3_top_count) {
            if (!p1_depth_journal::valid_bcd(p.b3_top[i])) return false;
            for (unsigned j = 0; j < i; ++j)
                if (p.b3_top[j] == p.b3_top[i]) return false;
        } else if (p.b3_top[i] != 0) return false;
    }
    for (unsigned i = 0; i < p1_beam::Width; ++i)
        for (unsigned j = i + 1u; j < p1_beam::Width; ++j)
            if (p.b0[i] == p.b0[j] ||
                ((p.flags & B1Ready) && p.b1[i] == p.b1[j]) ||
                ((p.flags & B2Ready) && p.b2[i] == p.b2[j]))
                return false;
    return true;
}

inline bool more_paths(const Plan &p) {
    return (p.stage == Stage::SweepDepth3 &&
            p.b2_cursor + 1u < p1_beam::Width) ||
        p.b1_cursor + 1u < p1_beam::Width ||
        p.root + 1u < p1_beam::Width;
}

inline bool after_rank(Plan &p, uint8_t position,
                       const p1_depth::Decision &decision,
                       bool requested_depth_two,
                       uint32_t rank_calls,
                       bool tree_sweeps_top3_b2 = false) {
    if (!valid(p) || !p1_depth::canExploreTopK(decision) ||
        !rank_calls ||
        (position == 1 && p.stage != Stage::RankB1) ||
        (position == 2 && p.stage != Stage::RankB2) ||
        (position != 1 && position != 2)) return false;
    p.completed_calls += rank_calls;
    p.b3_top_count = 0;
    p.b3_top = {};
    if (position == 1) {
        for (unsigned i = 0; i < p1_beam::Width; ++i)
            p.b1[i] = p1_depth::bcd(decision.top_candidates[i]);
        p.b1_cursor = 0;
        p.b2_cursor = 0;
        p.flags = B1Ready;
        p.stage = requested_depth_two ? Stage::SweepDepth2 : Stage::RankB2;
    } else {
        const bool depth_two = (tree_sweeps_top3_b2 ?
            p1_depth::sweepDepthAfterB2Tournament(decision) :
            p1_depth::sweepDepthAfterB2(decision)) == 2;
        p.b2_cursor = 0;
        p.flags = depth_two ? B1Ready : B1Ready | B2Ready;
        p.stage = depth_two ? Stage::SweepDepth2 : Stage::SweepDepth3;
        for (unsigned i = 0; i < p1_beam::Width; ++i)
            p.b2[i] = p1_depth::bcd(decision.top_candidates[i]);
    }
    return valid(p);
}

inline bool after_sweep(Plan &p, uint32_t completed_space,
                        bool requested_depth_two) {
    if (!valid(p) ||
        (p.stage != Stage::SweepDepth2 &&
         p.stage != Stage::SweepDepth3) ||
        completed_space != p1_depth::suffixSpace(
            p.stage == Stage::SweepDepth2 ? 2u : 3u) ||
        !more_paths(p)) return false;
    p.completed_calls += completed_space;
    p.b3_top_count = 0;
    p.b3_top = {};
    if (p.stage == Stage::SweepDepth3 &&
        p.b2_cursor + 1u < p1_beam::Width) {
        ++p.b2_cursor;
    } else if (p.b1_cursor + 1u < p1_beam::Width) {
        ++p.b1_cursor;
        p.b2_cursor = 0;
        p.flags = B1Ready;
        p.stage = requested_depth_two ? Stage::SweepDepth2 : Stage::RankB2;
    } else {
        ++p.root;
        p.b1_cursor = 0;
        p.b2_cursor = 0;
        p.flags = 0;
        p.stage = Stage::RankB1;
    }
    return valid(p);
}

inline std::array<uint8_t, p1_beam::SlotBytes> encode(
        const Plan &p, uint32_t generation) {
    std::array<uint8_t, p1_beam::SlotBytes> out{};
    out[0] = p1_beam::Commit;
    p1_depth_journal::detail::put32(out.data() + 1, Magic);
    out[5] = Version;
    p1_depth_journal::detail::put32(out.data() + 6, generation);
    p1_depth_journal::detail::put32(out.data() + 10, p.part);
    p1_depth_journal::detail::put32(out.data() + 14, p.session);
    p1_depth_journal::detail::put32(out.data() + 18, p.fingerprint);
    p1_depth_journal::detail::put32(out.data() + 22, p.identity_hash);
    out[26] = static_cast<uint8_t>(p.stage);
    out[27] = p.root;
    out[28] = p.b1_cursor;
    out[29] = p.b2_cursor;
    out[30] = p.flags;
    std::memcpy(out.data() + 31, p.b0.data(), p.b0.size());
    std::memcpy(out.data() + 34, p.b1.data(), p.b1.size());
    std::memcpy(out.data() + 37, p.b2.data(), p.b2.size());
    for (unsigned i = 0; i < 8; ++i)
        out[40 + i] = static_cast<uint8_t>(p.completed_calls >> (8u * i));
    out[48] = p.b3_top_count;
    for (unsigned i = 0; i < p.b3_top.size(); ++i)
        out[49 + i] = i < p.b3_top_count ? p.b3_top[i] : 0;
    p1_depth_journal::detail::put32(out.data() + 60,
        p1_depth_journal::detail::crc(out.data() + 1, 59));
    return out;
}

inline bool decode(const uint8_t *raw, Plan &p, uint32_t &generation) {
    if (!raw || raw[0] != p1_beam::Commit ||
        p1_depth_journal::detail::get32(raw + 1) != Magic ||
        raw[5] != Version ||
        p1_depth_journal::detail::get32(raw + 60) !=
            p1_depth_journal::detail::crc(raw + 1, 59)) return false;
    generation = p1_depth_journal::detail::get32(raw + 6);
    if (!generation) return false;
    p = Plan{};
    p.part = p1_depth_journal::detail::get32(raw + 10);
    p.session = p1_depth_journal::detail::get32(raw + 14);
    p.fingerprint = p1_depth_journal::detail::get32(raw + 18);
    p.identity_hash = p1_depth_journal::detail::get32(raw + 22);
    p.stage = static_cast<Stage>(raw[26]);
    p.root = raw[27];
    p.b1_cursor = raw[28];
    p.b2_cursor = raw[29];
    p.flags = raw[30];
    std::memcpy(p.b0.data(), raw + 31, p.b0.size());
    std::memcpy(p.b1.data(), raw + 34, p.b1.size());
    std::memcpy(p.b2.data(), raw + 37, p.b2.size());
    for (unsigned i = 0; i < 8; ++i)
        p.completed_calls |= uint64_t(raw[40 + i]) << (8u * i);
    p.b3_top_count = raw[48];
    for (unsigned i = 0; i < p.b3_top.size(); ++i)
        p.b3_top[i] = raw[49 + i];
    return valid(p);
}

class Store {
public:
    explicit Store(p2::FramBytes &bytes) : bytes_(bytes) {}

    Load load(const p1_depth_journal::Record &record, Plan &out) {
        bound_record_ = record;
        std::array<uint8_t, p1_beam::SlotBytes> a{}, b{};
        if (!bytes_.read(p1_beam::Slot0, a.data(), a.size()) ||
            !bytes_.read(p1_beam::Slot1, b.data(), b.size()))
            return Load::Unavailable;
        Plan pa{}, pb{};
        uint32_t ga = 0, gb = 0;
        const bool va = decode(a.data(), pa, ga) && bound(pa, record);
        const bool vb = decode(b.data(), pb, gb) && bound(pb, record);
        if (!va && !vb) {
            active_ = -1;
            generation_ = 0;
            current_ = Plan{};
            const auto corrupted_same = [&](const auto &slot) {
                return slot[0] == p1_beam::Commit &&
                    p1_depth_journal::detail::get32(slot.data() + 1) ==
                        Magic &&
                    p1_depth_journal::detail::get32(slot.data() + 10) ==
                        record.part &&
                    p1_depth_journal::detail::get32(slot.data() + 14) ==
                        record.session_id &&
                    p1_depth_journal::detail::get32(slot.data() + 18) ==
                        record.profile_fingerprint &&
                    p1_depth_journal::detail::get32(slot.data() + 22) ==
                        p1_beam::identity_hash(record);
            };
            return corrupted_same(a) || corrupted_same(b) ?
                Load::Corrupt : Load::Empty;
        }
        if (va && vb && ga == gb) return Load::Corrupt;
        const bool use_b = vb && (!va || gb > ga);
        out = use_b ? pb : pa;
        current_ = out;
        generation_ = use_b ? gb : ga;
        active_ = use_b ? 1 : 0;
        return Load::Loaded;
    }

    void bind(const p1_depth_journal::Record &record) {
        bound_record_ = record;
    }

    bool save(const Plan &plan) {
        if (!valid(plan) || !bound(plan, bound_record_) ||
            generation_ == UINT32_MAX) return false;
        const uint16_t addr = active_ == 0 ? p1_beam::Slot1 : p1_beam::Slot0;
        const auto slot = encode(plan, generation_ + 1u);
        std::array<uint8_t, p1_beam::SlotBytes> readback{};
        const uint8_t invalid = 0;
        if (!bytes_.write(addr, &invalid, 1) ||
            !bytes_.write(static_cast<uint16_t>(addr + 1),
                          slot.data() + 1, slot.size() - 1) ||
            !bytes_.read(static_cast<uint16_t>(addr + 1),
                         readback.data() + 1, readback.size() - 1) ||
            std::memcmp(readback.data() + 1, slot.data() + 1,
                        slot.size() - 1) != 0 ||
            !bytes_.write(addr, &p1_beam::Commit, 1) ||
            !bytes_.read(addr, readback.data(), readback.size()))
            return false;
        Plan checked{};
        uint32_t seen = 0;
        if (!decode(readback.data(), checked, seen) ||
            seen != generation_ + 1u || !bound(checked, bound_record_))
            return false;
        current_ = plan;
        generation_ = seen;
        active_ = active_ == 0 ? 1 : 0;
        return true;
    }

    bool clear() {
        std::array<uint8_t, p1_beam::SlotBytes> zero{}, readback{};
        if (!bytes_.write(p1_beam::Slot0, zero.data(), zero.size()) ||
            !bytes_.write(p1_beam::Slot1, zero.data(), zero.size()) ||
            !bytes_.read(p1_beam::Slot0, readback.data(), readback.size()) ||
            readback != zero ||
            !bytes_.read(p1_beam::Slot1, readback.data(), readback.size()) ||
            readback != zero) return false;
        active_ = -1;
        generation_ = 0;
        current_ = Plan{};
        return true;
    }

    bool export_slot(const p1_depth_journal::Record &record,
                     uint8_t out[p1_beam::SlotBytes]) {
        Plan plan{};
        if (!out || load(record, plan) != Load::Loaded) return false;
        const uint16_t addr = active_ == 0 ? p1_beam::Slot0 : p1_beam::Slot1;
        if (!bytes_.read(addr, out, p1_beam::SlotBytes)) return false;
        Plan checked{};
        uint32_t seen = 0;
        return decode(out, checked, seen) && seen == generation_ &&
            bound(checked, record);
    }

    bool import_slot(const p1_depth_journal::Record &record,
                     const uint8_t raw[p1_beam::SlotBytes]) {
        Plan imported{};
        uint32_t generation = 0;
        if (!raw || !decode(raw, imported, generation) ||
            !bound(imported, record) || !clear()) return false;
        std::array<uint8_t, p1_beam::SlotBytes> readback{};
        const uint8_t invalid = 0;
        if (!bytes_.write(p1_beam::Slot0, &invalid, 1) ||
            !bytes_.write(p1_beam::Slot0 + 1, raw + 1,
                          p1_beam::SlotBytes - 1) ||
            !bytes_.read(p1_beam::Slot0 + 1, readback.data() + 1,
                         p1_beam::SlotBytes - 1) ||
            std::memcmp(raw + 1, readback.data() + 1,
                        p1_beam::SlotBytes - 1) != 0 ||
            !bytes_.write(p1_beam::Slot0, &p1_beam::Commit, 1)) return false;
        Plan checked{};
        return load(record, checked) == Load::Loaded &&
            checked.part == imported.part &&
            checked.session == imported.session &&
            checked.stage == imported.stage &&
            checked.root == imported.root &&
            checked.b1_cursor == imported.b1_cursor &&
            checked.b2_cursor == imported.b2_cursor;
    }

    const Plan &current() const { return current_; }
    uint32_t generation() const { return generation_; }

private:
    p2::FramBytes &bytes_;
    p1_depth_journal::Record bound_record_{};
    Plan current_{};
    uint32_t generation_ = 0;
    int8_t active_ = -1;
};

} // namespace p1_tree
