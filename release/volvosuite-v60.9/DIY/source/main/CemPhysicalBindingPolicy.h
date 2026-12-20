// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <string_view>
#include "CemFingerprintPolicy.h"
#include "CemGeneratedModulePolicy.h"

// A 50 90 -> 50 96 reply has matched the printed serial on two P1 CEMs.
// Parsing a BCD reply alone does not establish that it is a unique physical
// identifier on every CEM. This pure policy keeps that distinction explicit.
// It does not transmit CAN frames, start a search, or read/write a checkpoint.
namespace cem_physical_binding {

enum class SerialSource : uint8_t { None, Bootloader5090 };
enum class SerialEvidence : uint8_t {
    None,
    ParsedCandidate,  // Valid BCD reply, no independent physical confirmation.
    LabelMatched,     // The serial was independently matched to this unit.
};

struct Context {
    uint32_t part = 0;       // Fresh electronic part; never an allowlist key.
    uint32_t session_id = 0;
    std::string_view profile_id{};
};

struct Live {
    Context context{};
    std::string_view serial_token{}; // SN1 + all twelve packed-BCD digits.
    SerialSource serial_source = SerialSource::None;
    SerialEvidence serial_evidence = SerialEvidence::None;
    bool part_rechecked = false; // Same electronic part after the 50 96 reply.
    std::string_view fingerprint_token{}; // ID1 + raw 12 BCD digits.
    bool fingerprint_repeat_confirmed = false;
};

struct Saved {
    Context context{};
    std::string_view module_token{}; // Journal field: 17-char manual or 15-char bound token.
};

constexpr bool serial_token_valid(std::string_view token) {
    if (token.size() != 15 || token[0] != 'S' || token[1] != 'N' ||
        token[2] != '1') return false;
    bool nonzero = false;
    for (unsigned i = 3; i < 15; ++i) {
        if (token[i] < '0' || token[i] > '9') return false;
        nonzero = nonzero || token[i] != '0';
    }
    return nonzero;
}

constexpr bool serial_namespace(std::string_view token) {
    return token.size() >= 3 && token[0] == 'S' && token[1] == 'N' &&
           token[2] == '1';
}

constexpr bool module_token_valid(std::string_view token) {
    if (token.empty() || token.size() > 17) return false;
    for (char c : token) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    }
    return true;
}

constexpr bool fingerprint_namespace(std::string_view token) {
    return token.size() >= 3 && token[0] == 'I' && token[1] == 'D' &&
           token[2] == '1';
}

constexpr bool fingerprint_token_valid(std::string_view token) {
    if (token.size() != 15 || !fingerprint_namespace(token)) return false;
    bool nonzero = false;
    for (unsigned i = 3; i < 15; ++i) {
        if (token[i] < '0' || token[i] > '9') return false;
        nonzero = nonzero || token[i] != '0';
    }
    return nonzero;
}

constexpr bool observed_serial(const Live &live) {
    return live.serial_source == SerialSource::Bootloader5090 &&
           live.serial_evidence != SerialEvidence::None &&
           live.part_rechecked &&
           serial_token_valid(live.serial_token);
}

constexpr bool independently_verified_serial(const Live &live) {
    return observed_serial(live) &&
           live.serial_evidence == SerialEvidence::LabelMatched;
}

enum class FreshCode : uint8_t {
    NoLivePart,
    UseManualOrGeneratedToken,
    UseObservedFingerprint,
    UseIndependentlyVerifiedSerial,
};

// Serial absence, unsupported replies, and inconsistent candidates never
// block a fresh search on a nonzero electronic part. A repeated raw reply
// yields only an observed fingerprint; it is not a verified serial.
constexpr FreshCode fresh(const Live &live) {
    if (!live.context.part) return FreshCode::NoLivePart;
    if (independently_verified_serial(live))
        return FreshCode::UseIndependentlyVerifiedSerial;
    if (live.fingerprint_repeat_confirmed && live.part_rechecked &&
        fingerprint_token_valid(live.fingerprint_token))
        return FreshCode::UseObservedFingerprint;
    return FreshCode::UseManualOrGeneratedToken;
}

enum class ResumeCode : uint8_t {
    InvalidSavedToken,
    NoLivePart,
    PartMismatch,
    SessionMismatch,
    ProfileMismatch,
    SerialUnavailable,
    SerialMismatch,
    FingerprintUnavailable,
    FingerprintMismatch,
    GeneratedSessionToken,
    ConfirmLegacyToken,
    ConfirmObservedFingerprint,
    ConfirmUnverifiedSerial,
    IndependentlyVerifiedSerialMatch,
};

// This is only a binding decision. In particular, a matching serial does not
// override any existing operator confirmation or transport-safety requirement.
constexpr ResumeCode resume(const Saved &saved, const Live &live) {
    if (!module_token_valid(saved.module_token))
        return ResumeCode::InvalidSavedToken;
    // Never downgrade a damaged serial-keyed record to manual confirmation.
    if (serial_namespace(saved.module_token) &&
        !serial_token_valid(saved.module_token))
        return ResumeCode::InvalidSavedToken;
    if (fingerprint_namespace(saved.module_token) &&
        !fingerprint_token_valid(saved.module_token))
        return ResumeCode::InvalidSavedToken;
    if (cem_generated_module::p1(saved.module_token) ||
        cem_generated_module::p2(saved.module_token))
        return ResumeCode::GeneratedSessionToken;
    if (!live.context.part) return ResumeCode::NoLivePart;
    if (saved.context.part != live.context.part)
        return ResumeCode::PartMismatch;
    if (!saved.context.session_id ||
        saved.context.session_id != live.context.session_id)
        return ResumeCode::SessionMismatch;
    if (saved.context.profile_id.empty() ||
        saved.context.profile_id != live.context.profile_id)
        return ResumeCode::ProfileMismatch;
    if (fingerprint_token_valid(saved.module_token)) {
        if (!live.fingerprint_repeat_confirmed || !live.part_rechecked ||
            !fingerprint_token_valid(live.fingerprint_token))
            return ResumeCode::FingerprintUnavailable;
        if (saved.module_token != live.fingerprint_token)
            return ResumeCode::FingerprintMismatch;
        return ResumeCode::ConfirmObservedFingerprint;
    }
    if (!serial_token_valid(saved.module_token))
        return ResumeCode::ConfirmLegacyToken;
    if (!observed_serial(live)) return ResumeCode::SerialUnavailable;
    if (saved.module_token != live.serial_token)
        return ResumeCode::SerialMismatch;
    return independently_verified_serial(live) ?
        ResumeCode::IndependentlyVerifiedSerialMatch :
        ResumeCode::ConfirmUnverifiedSerial;
}

} // namespace cem_physical_binding
