#include "../main/P1DepthFreshInit.h"

#include <cassert>
#include <cstring>

namespace {

struct ClearStore {
    int calls = 0;
    int fail_calls = 0;
    bool clear() { return ++calls > fail_calls; }
};

struct JournalStore {
    int calls = 0;
    int fail_calls = 0;
    bool begin(const p1_depth_journal::Record &record) {
        assert(p1_depth_journal::valid(record));
        return ++calls > fail_calls;
    }
};

p1_depth_journal::Record sample() {
    p1_depth_journal::Record record{};
    record.session_id = 7;
    record.part = 12345678;
    record.profile_fingerprint = 42;
    std::memcpy(record.module_id, "MODULE-1", 9);
    std::memcpy(record.profile_id, "P1-DEPTH-S2", 12);
    return record;
}

} // namespace

int main() {
    using p1_depth_fresh_init::Fault;
    const auto record = sample();
    assert(p1_depth_journal::valid(record));

    // A shorter live ID1 token must erase the tail of a provisional label.
    // A stale nonzero tail made both the v37 journal begin and v38's explicit
    // record validation reject an otherwise sound fresh session.
    {
        auto replaced = record;
        std::memcpy(replaced.module_id, "P1-69072078C692F4", 18);
        char live_token[16] = "ID1000000196554";
        std::memcpy(replaced.module_id, live_token, sizeof(live_token));
        assert(!p1_depth_journal::valid(replaced));
        assert(p1_depth_fresh_init::replace_module_token(
            replaced.module_id, live_token));
        assert(p1_depth_journal::valid(replaced));
    }
    {
        auto replaced = record;
        char live_token[16];
        std::memset(live_token, 'X', sizeof(live_token));
        std::memcpy(live_token, "ID123456", 9); // NUL plus stale source tail.
        assert(p1_depth_fresh_init::replace_module_token(
            replaced.module_id, live_token));
        assert(p1_depth_journal::valid(replaced));
        assert(std::strcmp(replaced.module_id, "ID123456") == 0);
    }

    {
        ClearStore beam{}, tree{};
        JournalStore journal{};
        int delays = 0;
        assert(p1_depth_fresh_init::begin(record, beam, tree, journal,
            [&] { ++delays; }) == Fault::None);
        assert(beam.calls == 1 && tree.calls == 1 &&
               journal.calls == 1 && delays == 0);
    }
    for (int stage = 0; stage < 3; ++stage) {
        ClearStore beam{}, tree{};
        JournalStore journal{};
        int delays = 0;
        if (stage == 0) beam.fail_calls = 1;
        if (stage == 1) tree.fail_calls = 1;
        if (stage == 2) journal.fail_calls = 1;
        assert(p1_depth_fresh_init::begin(record, beam, tree, journal,
            [&] { ++delays; }) == Fault::None);
        assert(beam.calls == 1 + (stage == 0));
        assert(tree.calls == 1 + (stage == 1));
        assert(journal.calls == 1 + (stage == 2));
        assert(delays == 1);
    }
    for (int stage = 0; stage < 3; ++stage) {
        ClearStore beam{}, tree{};
        JournalStore journal{};
        int delays = 0;
        if (stage == 0) beam.fail_calls = 2;
        if (stage == 1) tree.fail_calls = 2;
        if (stage == 2) journal.fail_calls = 2;
        const auto expected = stage == 0 ? Fault::BeamClear :
                              stage == 1 ? Fault::TreeClear :
                                           Fault::JournalBegin;
        assert(p1_depth_fresh_init::begin(record, beam, tree, journal,
            [&] { ++delays; }) == expected);
        assert(beam.calls == (stage == 0 ? 2 : 1));
        assert(tree.calls == (stage == 0 ? 0 : stage == 1 ? 2 : 1));
        assert(journal.calls == (stage == 2 ? 2 : 0));
        assert(delays == 1);
        assert(std::strlen(p1_depth_fresh_init::fault_name(expected)) > 0);
    }
    {
        auto invalid = record;
        invalid.part = 0;
        ClearStore beam{}, tree{};
        JournalStore journal{};
        int delays = 0;
        assert(p1_depth_fresh_init::begin(invalid, beam, tree, journal,
            [&] { ++delays; }) == Fault::InvalidRecord);
        assert(beam.calls == 0 && tree.calls == 0 &&
               journal.calls == 0 && delays == 0);
    }
}
