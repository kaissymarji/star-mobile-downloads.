#include "CemPhysicalBindingPolicy.h"
#include "CemSerialProbePolicy.h"

#include <cassert>
#include <iostream>

namespace {

using namespace cem_physical_binding;

constexpr p2::Frame first_reply{p2::kRxId, true, 8,
    {0x50, 0x96, 0x00, 0x00, 0x00, 0x19, 0x65, 0x54}};
constexpr p2::Frame second_reply{p2::kRxId, true, 8,
    {0x50, 0x96, 0x00, 0x00, 0x04, 0x95, 0x13, 0x41}};
constexpr auto first = cem_serial_probe::parse(first_reply);
constexpr auto second = cem_serial_probe::parse(second_reply);
static_assert(first.format_valid() && second.format_valid());
static_assert(serial_token_valid(first.token));
static_assert(serial_token_valid(second.token));
static_assert(!serial_token_valid("SN1000000000000"));
static_assert(!serial_token_valid("SN100000019655X"));
static_assert(!serial_token_valid("SN100000019655"));

constexpr Context context{12345678u, 42u, "P1-TEST-PROFILE"};
constexpr Live candidate{context, first.token,
    SerialSource::Bootloader5090, SerialEvidence::ParsedCandidate, true};
constexpr Live label_matched{context, first.token,
    SerialSource::Bootloader5090, SerialEvidence::LabelMatched, true};
constexpr Saved serial_saved{context, first.token};
constexpr Saved legacy_saved{context, "PHYSICAL-UNIT-A"};
constexpr Saved fingerprint_saved{context, "ID1000000196554"};
constexpr Live observed_fingerprint{context, {}, SerialSource::None,
    SerialEvidence::None, true, "ID1000000196554", true};

static_assert(fresh(candidate) == FreshCode::UseManualOrGeneratedToken);
static_assert(fresh(label_matched) ==
              FreshCode::UseIndependentlyVerifiedSerial);
static_assert(resume(serial_saved, candidate) ==
              ResumeCode::ConfirmUnverifiedSerial);
static_assert(resume(serial_saved, label_matched) ==
              ResumeCode::IndependentlyVerifiedSerialMatch);
static_assert(resume(legacy_saved, label_matched) ==
              ResumeCode::ConfirmLegacyToken);
static_assert(resume(Saved{context, "P1-123456ABCDEF12"}, candidate) ==
              ResumeCode::GeneratedSessionToken);
static_assert(resume(Saved{context, "P2-ABCDEF01234567"}, candidate) ==
              ResumeCode::GeneratedSessionToken);
static_assert(fingerprint_token_valid(fingerprint_saved.module_token));
static_assert(fresh(observed_fingerprint) == FreshCode::UseObservedFingerprint);
static_assert(resume(fingerprint_saved, observed_fingerprint) ==
              ResumeCode::ConfirmObservedFingerprint);

} // namespace

int main() {
    using namespace cem_physical_binding;

    // Any nonzero part starts fresh even without a serial, with a malformed
    // candidate, or with an unsupported source/evidence combination.
    for (uint32_t part : {1u, 12345678u, 4294967295u}) {
        Live live{{part, 9u, "P2-TEST-PROFILE"}, {},
                  SerialSource::None, SerialEvidence::None, false};
        assert(fresh(live) == FreshCode::UseManualOrGeneratedToken);
        live.serial_token = "SN1NOT-A-SERIAL";
        live.serial_source = SerialSource::Bootloader5090;
        live.serial_evidence = SerialEvidence::LabelMatched;
        assert(fresh(live) == FreshCode::UseManualOrGeneratedToken);
    }
    Live no_part = label_matched;
    no_part.context.part = 0;
    assert(fresh(no_part) == FreshCode::NoLivePart);

    Live swapped = candidate;
    swapped.serial_token = second.token;
    assert(resume(serial_saved, swapped) == ResumeCode::SerialMismatch);
    swapped.serial_evidence = SerialEvidence::LabelMatched;
    assert(resume(serial_saved, swapped) == ResumeCode::SerialMismatch);
    // A legacy label cannot be upgraded implicitly from a serial observation.
    assert(resume(legacy_saved, swapped) == ResumeCode::ConfirmLegacyToken);

    Live absent = candidate;
    absent.serial_source = SerialSource::None;
    assert(resume(serial_saved, absent) == ResumeCode::SerialUnavailable);
    absent = candidate;
    absent.serial_evidence = SerialEvidence::None;
    assert(resume(serial_saved, absent) == ResumeCode::SerialUnavailable);
    absent = candidate;
    absent.serial_token = "";
    assert(resume(serial_saved, absent) == ResumeCode::SerialUnavailable);
    absent = candidate;
    absent.part_rechecked = false;
    assert(fresh(absent) == FreshCode::UseManualOrGeneratedToken);
    assert(resume(serial_saved, absent) == ResumeCode::SerialUnavailable);

    Live changed = candidate;
    changed.context.part++;
    assert(resume(serial_saved, changed) == ResumeCode::PartMismatch);
    changed = candidate;
    changed.context.session_id++;
    assert(resume(serial_saved, changed) == ResumeCode::SessionMismatch);
    changed = candidate;
    changed.context.profile_id = "OTHER-PROFILE";
    assert(resume(serial_saved, changed) == ResumeCode::ProfileMismatch);

    Saved bad = serial_saved;
    bad.module_token = "";
    assert(resume(bad, candidate) == ResumeCode::InvalidSavedToken);
    bad.module_token = "MORE-THAN-SEVENTEEN-CHARS";
    assert(resume(bad, candidate) == ResumeCode::InvalidSavedToken);
    bad.module_token = "SN100000019655X";
    assert(resume(bad, candidate) == ResumeCode::InvalidSavedToken);
    bad.module_token = "SN1000000000000";
    assert(resume(bad, candidate) == ResumeCode::InvalidSavedToken);
    bad = serial_saved;
    bad.context.session_id = 0;
    assert(resume(bad, candidate) == ResumeCode::SessionMismatch);

    Live raw_swapped = observed_fingerprint;
    raw_swapped.fingerprint_token = "ID1000004951341";
    assert(resume(fingerprint_saved, raw_swapped) ==
           ResumeCode::FingerprintMismatch);
    raw_swapped = observed_fingerprint;
    raw_swapped.fingerprint_repeat_confirmed = false;
    assert(resume(fingerprint_saved, raw_swapped) ==
           ResumeCode::FingerprintUnavailable);
    raw_swapped = observed_fingerprint;
    raw_swapped.part_rechecked = false;
    assert(fresh(raw_swapped) == FreshCode::UseManualOrGeneratedToken);
    assert(resume(fingerprint_saved, raw_swapped) ==
           ResumeCode::FingerprintUnavailable);
    bad = fingerprint_saved;
    bad.module_token = "ID100000019655X";
    assert(resume(bad, observed_fingerprint) ==
           ResumeCode::InvalidSavedToken);
    bad.module_token = "ID1000000000000";
    assert(resume(bad, observed_fingerprint) ==
           ResumeCode::InvalidSavedToken);

    std::cout << "CEM physical binding: serial evidence, swap, migration OK\n";
}
