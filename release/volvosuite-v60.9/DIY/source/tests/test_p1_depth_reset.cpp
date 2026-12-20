#include "../main/P1DepthReset.h"

#include <array>
#include <cassert>
#include <cstring>

class MemoryFram final : public p2::FramBytes {
public:
    std::array<uint8_t, 0x8000> data{};
    bool read(uint16_t at, uint8_t *out, std::size_t size) override {
        if (at + size > data.size()) return false;
        std::memcpy(out, data.data() + at, size);
        return true;
    }
    bool write(uint16_t at, const uint8_t *in, std::size_t size) override {
        if (at + size > data.size()) return false;
        std::memcpy(data.data() + at, in, size);
        return true;
    }
};

int main() {
    using namespace p1_depth_journal;
    MemoryFram fram{};
    Journal journal(fram);
    p1_beam::Store beam(fram);
    p1_tree::Store tree(fram);
    Record saved{};
    saved.part = 12345678;
    saved.session_id = 42;
    saved.profile_fingerprint = 0x1234abcd;
    saved.rank_seed = 7;
    std::memcpy(saved.module_id, "P1-UNIT-X", 10);
    std::memcpy(saved.profile_id, "P1-DEPTH-S2", 12);
    assert(valid(saved) && journal.begin(saved));
    for (uint32_t at = p2::kP2JournalSlot0;
         at < p2::kP2JournalEndExclusive; ++at)
        fram.data[at] = static_cast<uint8_t>(at * 37u + 0x5au);
    fram.data[p1_beam::Slot0] = 0xaa;
    const auto original = fram.data;

    auto reset = [&](uint32_t part, const char *module, uint32_t session,
                     const char *profile, uint32_t fingerprint, bool idle) {
        return p1_depth_reset::clear(fram, journal, beam, tree, part, module,
                                     session, profile, fingerprint, idle);
    };
    using Code = p1_depth_reset::Code;
    assert(reset(saved.part, saved.module_id, saved.session_id,
                 saved.profile_id, saved.profile_fingerprint, false) ==
           Code::Busy);
    assert(reset(saved.part, saved.module_id, saved.session_id + 1,
                 saved.profile_id, saved.profile_fingerprint, true) ==
           Code::Mismatch);
    assert(reset(saved.part, "OTHER-UNIT", saved.session_id,
                 saved.profile_id, saved.profile_fingerprint, true) ==
           Code::Mismatch);
    assert(reset(saved.part, saved.module_id, saved.session_id,
                 "OTHER-PROFILE", saved.profile_fingerprint, true) ==
           Code::Mismatch);
    assert(fram.data == original);

    assert(reset(saved.part, saved.module_id, saved.session_id,
                 saved.profile_id, saved.profile_fingerprint, true) ==
           Code::Ok);
    Record loaded{};
    assert(journal.load(loaded) == LoadStatus::Empty);
    for (uint32_t at = p2::kP2JournalSlot0;
         at < p2::kP2JournalEndExclusive; ++at)
        assert(fram.data[at] == original[at]);
    for (uint16_t at = p1_beam::Slot0; at < p1_beam::End; ++at)
        assert(fram.data[at] == 0);
    assert(reset(saved.part, saved.module_id, saved.session_id,
                 saved.profile_id, saved.profile_fingerprint, true) ==
           Code::Missing);

    saved.phase = Phase::Found;
    assert(valid(saved) && journal.begin(saved));
    const auto found = fram.data;
    assert(reset(saved.part, saved.module_id, saved.session_id,
                 saved.profile_id, saved.profile_fingerprint, true) ==
           Code::FoundProtected);
    assert(fram.data == found);
}
