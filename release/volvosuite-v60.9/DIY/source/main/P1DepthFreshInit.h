// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1DepthJournal.h"

// Fresh-session FRAM writes are verified by each store. A transient I2C
// failure may be retried once because clearing a sidecar or beginning a new
// journal is idempotent. Keep the stages separate so the live fault identifies
// the failing address range; never proceed to rank trials on a failed write.
namespace p1_depth_fresh_init {

// The provisional module label can be longer than a later live identity
// token. Journal validation requires every byte after the NUL terminator to
// be zero, so replacing a token must clear the fixed-width field first.
template <std::size_t Destination, std::size_t Source>
bool replace_module_token(char (&destination)[Destination],
                          const char (&source)[Source]) {
    static_assert(Destination >= Source);
    std::size_t length = 0;
    while (length < Source && source[length]) ++length;
    if (length == 0 || length == Source || length >= Destination)
        return false;
    std::memset(destination, 0, Destination);
    std::memcpy(destination, source, length);
    return p1_depth_journal::valid_token(destination, Destination);
}

enum class Fault : uint8_t {
    None, InvalidRecord, BeamClear, TreeClear, JournalBegin
};

inline const char *fault_name(Fault fault) {
    switch (fault) {
    case Fault::None: return "";
    case Fault::InvalidRecord: return "p1_depth_checkpoint_record_invalid";
    case Fault::BeamClear: return "p1_depth_beam_clear_failed";
    case Fault::TreeClear: return "p1_depth_tree_clear_failed";
    case Fault::JournalBegin: return "p1_depth_journal_begin_failed";
    }
    return "p1_depth_checkpoint_init_unknown";
}

template <class Operation, class Delay>
bool once_then_retry(Operation operation, Delay delay) {
    if (operation()) return true;
    delay();
    return operation();
}

template <class BeamStore, class TreeStore, class JournalStore, class Delay>
Fault begin(const p1_depth_journal::Record &record, BeamStore &beam,
            TreeStore &tree, JournalStore &journal, Delay delay) {
    if (!p1_depth_journal::valid(record)) return Fault::InvalidRecord;
    if (!once_then_retry([&] { return beam.clear(); }, delay))
        return Fault::BeamClear;
    if (!once_then_retry([&] { return tree.clear(); }, delay))
        return Fault::TreeClear;
    if (!once_then_retry([&] { return journal.begin(record); }, delay))
        return Fault::JournalBegin;
    return Fault::None;
}

} // namespace p1_depth_fresh_init
