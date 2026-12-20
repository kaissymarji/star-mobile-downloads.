// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "P1DepthJournal.h"
#include "P1S3Journal.h"

#include <array>
#include <cstdint>

// P1S3 and P1S5 use overlapping FRAM addresses. Inspect every possible
// committed header before either profile clears the region. The alternate
// P1S3 slot is not a P1S5 header address, so checking only one journal's
// load result can mistake a valid other-profile record for empty storage.
namespace p1_fram_owner {

enum class Kind : uint8_t {
    Empty, S3, S5, Mixed, Unknown, Unavailable
};

constexpr uint32_t LegacyS4Magic = 0x34533150u;
static_assert(p1_s3::Slot0 == p1_depth_journal::Header0);
static_assert(p1_s3::Slot1 != p1_depth_journal::Header1);
static_assert(p1_s3::End == 0x8000);

inline uint32_t magic(const std::array<uint8_t, 5> &header) {
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i)
        value |= uint32_t(header[i + 1]) << (8u * i);
    return value;
}

inline bool blank(const std::array<uint8_t, 5> &header) {
    bool zero = true, erased = true;
    for (uint8_t value : header) {
        zero &= value == 0;
        erased &= value == 0xff;
    }
    return zero || erased;
}

inline Kind inspect(p2::FramBytes &bytes) {
    constexpr std::array<uint16_t, 3> addresses{{
        p1_s3::Slot0, p1_depth_journal::Header1, p1_s3::Slot1
    }};
    bool s3 = false, s5 = false, other = false;
    uint8_t import_marker = 0;
    if (!bytes.read(p1_depth_journal::ArchiveImportMarker,
                    &import_marker, 1))
        return Kind::Unavailable;
    // A power cut during P1S5 restore can leave both headers blank while
    // its persistent transaction marker remains active. P1S3 must not erase
    // that recoverable import state.
    s5 = import_marker == p1_depth_journal::ArchiveImportActive;
    for (uint16_t address : addresses) {
        std::array<uint8_t, 5> header{};
        if (!bytes.read(address, header.data(), header.size()))
            return Kind::Unavailable;
        const uint32_t found = magic(header);
        s3 |= found == p1_s3::Magic || found == LegacyS4Magic;
        s5 |= found == p1_depth_journal::Magic;
        other |= !blank(header);
    }
    if (s3 && s5) return Kind::Mixed;
    if (s3) return Kind::S3;
    if (s5) return Kind::S5;
    return other ? Kind::Unknown : Kind::Empty;
}

constexpr bool can_write_s3(Kind owner) {
    return owner == Kind::Empty || owner == Kind::S3;
}

constexpr bool can_replace_s5(Kind owner, bool explicit_discard) {
    return owner == Kind::Empty || owner == Kind::S5 ||
           (explicit_discard && owner != Kind::Unavailable);
}

} // namespace p1_fram_owner
