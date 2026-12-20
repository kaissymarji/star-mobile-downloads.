// SPDX-License-Identifier: GPL-3.0-only
#include "host.hpp"
#include "state_path.hpp"
#include "utf8_path.hpp"
#include "win_hardware.hpp"

#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <vector>

namespace {
struct Options {
    bool info = false, identify = false, identify_debug = false;
    bool status = false, search = false, preflight = false, exit_bus = false;
    bool verify_stdin = false;
    unsigned listen_seconds = 0;
    v200p2::FilterMode filter = v200p2::FilterMode::All;
    bool confirm_same_module = false;
    std::string module, teensy, state, stop_file, verify;
    uint32_t expected_part = 0, session_id = 0;
};

std::atomic<bool> stop_requested{false};
BOOL WINAPI ctrl_handler(DWORD code) {
    if (code == CTRL_C_EVENT || code == CTRL_BREAK_EVENT ||
        code == CTRL_CLOSE_EVENT) {
        stop_requested = true;
        return TRUE;
    }
    return FALSE;
}

std::string escape(const std::string &value) {
    std::string out;
    for (char c : value) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (static_cast<unsigned char>(c) < 32) continue;
        out.push_back(c);
    }
    return out;
}

void error_line(const std::string &reason) {
    std::cout << "{\"event\":\"error\",\"reason\":\"" << escape(reason)
              << "\"}" << std::endl;
}

std::string default_state_root() {
    wchar_t buffer[4096]{};
    const DWORD count = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, 4096);
    if (!count || count >= 4096) return {};
    const std::wstring directory = std::wstring(buffer) + L"\\V200P2Host";
    CreateDirectoryW(directory.c_str(), nullptr);
    return v200p2::wide_to_utf8(directory);
}

std::string legacy_default_state() {
    const std::string root = default_state_root();
    return root.empty() ? std::string{} : root + "\\checkpoint";
}

bool parse_nonzero_u32(const std::string &text, uint32_t &value) {
    if (text.empty()) return false;
    for (char digit : text)
        if (digit < '0' || digit > '9') return false;
    try {
        const unsigned long long number = std::stoull(text);
        if (!number || number > std::numeric_limits<uint32_t>::max())
            return false;
        value = static_cast<uint32_t>(number);
        return true;
    } catch (...) { return false; }
}

bool suite_authorized() {
    wchar_t module[4096]{};
    const DWORD length = GetModuleFileNameW(nullptr, module, 4096);
    if (!length || length >= 4096) return false;
    std::wstring folder(module, length);
    const size_t exe_sep = folder.find_last_of(L"\\/");
    if (exe_sep == std::wstring::npos) return false;
    folder.resize(exe_sep);
    const size_t root_sep = folder.find_last_of(L"\\/");
    if (root_sep == std::wstring::npos) return false;
    const std::wstring gate = folder.substr(0, root_sep) + L"\\VolvoSuite.exe";
    if (GetFileAttributesW(gate.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    std::wstring command = L"\"" + gate + L"\" --authorize volvo_suite";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(gate.c_str(), &command[0], nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return false;
    const DWORD waited = WaitForSingleObject(process.hProcess, 30000);
    if (waited == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, INFINITE);
    }
    DWORD code = 1;
    const bool accepted = waited == WAIT_OBJECT_0 &&
        GetExitCodeProcess(process.hProcess, &code) && code == 0;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return accepted;
}

bool parse_args(int argc, char **argv, Options &o) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--info") o.info = true;
        else if (arg == "--identify") o.identify = true;
        else if (arg == "--identify-debug") o.identify_debug = true;
        else if (arg.rfind("--listen-debug=", 0) == 0) {
            try {
                const std::string value = arg.substr(15);
                size_t used = 0;
                const unsigned long seconds = std::stoul(value, &used, 10);
                if (used != value.size() || seconds < 1 || seconds > 30) return false;
                o.listen_seconds = static_cast<unsigned>(seconds);
            } catch (...) { return false; }
        }
        else if (arg == "--filter=all") o.filter = v200p2::FilterMode::All;
        else if (arg == "--filter=id3") o.filter = v200p2::FilterMode::Id3;
        else if (arg == "--filter=extid3") o.filter = v200p2::FilterMode::ExtendedId3;
        else if (arg == "--status") o.status = true;
        else if (arg == "--exit") o.exit_bus = true;
        else if (arg == "--search") o.search = true;
        else if (arg == "--preflight") o.preflight = true;
        else if (arg == "--confirm-same-module") o.confirm_same_module = true;
        else if (arg.rfind("--module=", 0) == 0) o.module = arg.substr(9);
        else if (arg.rfind("--part=", 0) == 0) {
            if (!parse_nonzero_u32(arg.substr(7), o.expected_part)) return false;
        }
        else if (arg.rfind("--session=", 0) == 0) {
            if (!parse_nonzero_u32(arg.substr(10), o.session_id)) return false;
        }
        else if (arg.rfind("--teensy=", 0) == 0) o.teensy = arg.substr(9);
        else if (arg.rfind("--state=", 0) == 0) o.state = arg.substr(8);
        else if (arg.rfind("--stop-file=", 0) == 0) o.stop_file = arg.substr(12);
        else if (arg.rfind("--verify=", 0) == 0) o.verify = arg.substr(9);
        else if (arg == "--verify-stdin") o.verify_stdin = true;
        else return false;
    }
    const int modes = int(o.info) + int(o.identify) + int(o.identify_debug) +
                      int(o.listen_seconds != 0) + int(o.status) +
                      int(o.search) + int(o.preflight) + int(o.exit_bus) +
                      int(!o.verify.empty() || o.verify_stdin);
    if (modes != 1) return false;
    if (o.status && o.state.empty()) {
        const bool scoped = !o.module.empty() || o.expected_part || o.session_id;
        if (scoped) {
            o.state = v200p2::scoped_checkpoint_path(default_state_root(),
                o.expected_part, o.module, o.session_id,
                p2::kHostProfileId);
        } else {
            // The old global default is inspectable, but never used for new
            // writes. Explicit --state also supports read-only migration.
            o.state = legacy_default_state();
        }
    }
    if (o.status && o.state.empty()) return false;
    if (o.search && (!v200p2::valid_module_label(o.module) || o.teensy.empty()))
        return false;
    if (o.status && !o.module.empty() &&
        !v200p2::valid_checkpoint_token(o.module, 17)) return false;
    if (!o.search && !o.status &&
        (!o.module.empty() || o.expected_part || o.session_id)) return false;
    if (o.preflight && o.teensy.empty()) return false;
    if (o.verify_stdin && !o.verify.empty()) return false;
    if (!o.teensy.empty() && o.teensy.rfind("COM", 0) != 0) return false;
    if (o.filter != v200p2::FilterMode::All &&
        !o.identify_debug && !o.listen_seconds) return false;
    return true;
}

const char *phase_name(p2::CheckpointStage stage) {
    switch (stage) {
        case p2::CheckpointStage::Profile: return "profile";
        case p2::CheckpointStage::Rank: return "rank";
        case p2::CheckpointStage::BruteForce: return "brute";
        case p2::CheckpointStage::Verify: return "verify";
        case p2::CheckpointStage::Complete: return "complete";
    }
    return "invalid";
}

const char *result_name(p2::ResultStatus status) {
    switch (status) {
        case p2::ResultStatus::Verified: return "verified";
        case p2::ResultStatus::Exhausted: return "exhausted";
        case p2::ResultStatus::VerificationFailed: return "verification_failed";
        case p2::ResultStatus::Stopped: return "stopped";
        case p2::ResultStatus::TransportError: return "transport_error";
        case p2::ResultStatus::CheckpointError: return "checkpoint_error";
        case p2::ResultStatus::ResumeConfirmationRequired: return "same_module_confirmation_required";
        case p2::ResultStatus::InvalidConfig: return "invalid_config";
    }
    return "unknown";
}

std::string label_of(const p2::Checkpoint &state) {
    return std::string(state.moduleIdentity.begin(), state.moduleIdentity.end());
}

void print_status(const p2::Checkpoint &state) {
    const bool legacy = state.magic == p2::kLegacyCheckpointMagic;
    std::cout << "{\"event\":\"status\",\"checkpoint\":true,\"module\":\""
              << escape(label_of(state)) << "\",\"phase\":\""
              << phase_name(state.stage) << "\",\"attempts\":" << state.attempts
              << ",\"bruteIndex\":" << state.bruteIndex
              << ",\"part\":" << state.livePart
              << ",\"sessionId\":" << state.sessionId
              << ",\"profileId\":\""
              << (legacy ? "legacy" : escape(state.profileId.data()))
              << "\",\"resumable\":"
              << (legacy || state.stage == p2::CheckpointStage::Complete ?
                  "false" : "true");
    if (state.stage == p2::CheckpointStage::Complete)
        std::cout << ",\"result\":\"" << result_name(state.terminalStatus) << "\"";
    if (state.stage == p2::CheckpointStage::Complete &&
        state.terminalStatus == p2::ResultStatus::Verified)
        std::cout << ",\"pin\":\"" << v200p2::pin_hex(state.pin) << "\"";
    std::cout << "}" << std::endl;
}

void print_traffic(const char *phase, const v200p2::TrafficStats &s,
                   const std::string &last_error) {
    std::cout << "{\"event\":\"canDebug\",\"phase\":\"" << phase
              << "\",\"txOk\":" << s.tx_ok
              << ",\"txExtended\":" << s.tx_extended
              << ",\"txError\":" << s.tx_error
              << ",\"rxTotal\":" << s.rx_total
              << ",\"txEcho\":" << s.tx_echo
              << ",\"rxId3\":" << s.rx_id3
              << ",\"rxId3Extended\":" << s.rx_id3_extended
              << ",\"rxPartReply\":" << s.rx_part_reply
              << ",\"rxOther\":" << s.rx_other
              << ",\"rxError\":" << s.rx_error
              << ",\"lastV200Error\":\"" << escape(last_error) << "\""
              << ",\"ids\":\"";
    for (uint32_t i = 0; i < s.distinct_ids; ++i) {
        if (i) std::cout << ',';
        std::cout << std::hex << std::uppercase << s.ids[i] << std::dec
                  << ':' << s.id_counts[i];
    }
    if (s.extra_ids) std::cout << ",other:" << s.extra_ids;
    std::cout << "\"}" << std::endl;
}

class Random final : public p2::RandomSource {
public:
    Random() : engine_(std::random_device{}()) {}
    uint32_t next(uint32_t low, uint32_t high) override {
        if (high <= low) return low;
        std::uniform_int_distribution<uint32_t> dist(low, high - 1);
        return dist(engine_);
    }
private:
    std::mt19937 engine_;
};

class Observer final : public p2::Observer {
public:
    explicit Observer(std::string stop_file) : stop_file_(std::move(stop_file)),
        started_(std::chrono::steady_clock::now()) {}
    bool beforeAttempt(const p2::Progress &p) override {
        if (stop_requested) return false;
        if (!stop_file_.empty()) {
            const std::wstring path = v200p2::utf8_to_wide(stop_file_);
            if (!path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
                return false;
        }
        if (!baseline_set_) { baseline_ = p.attempts; baseline_set_ = true; }
        const auto now = std::chrono::steady_clock::now();
        if (last_emit_ == std::chrono::steady_clock::time_point{} ||
            now - last_emit_ >= std::chrono::seconds(1)) {
            const double elapsed = std::max(1.0,
                std::chrono::duration<double>(now - started_).count());
            const char *phase = p.phase == p2::Phase::Profile ? "profile" :
                p.phase == p2::Phase::Rank ? "rank" :
                p.phase == p2::Phase::BruteForce ? "brute" : "verify";
            std::cout << "{\"event\":\"progress\",\"phase\":\"" << phase
                      << "\",\"attempts\":" << p.attempts
                      << ",\"position\":" << unsigned(p.position)
                      << ",\"round\":" << unsigned(p.round)
                      << ",\"bruteIndex\":" << p.bruteIndex
                      << ",\"bruteTotal\":" << p.bruteTotal
                      << ",\"speed\":" << int(v200p2::attempts_in_this_run(p.attempts, baseline_) / elapsed)
                      << "}" << std::endl;
            last_emit_ = now;
        }
        return true;
    }
private:
    std::string stop_file_;
    std::chrono::steady_clock::time_point started_, last_emit_{};
    uint64_t baseline_ = 0;
    bool baseline_set_ = false;
};

class HardwareLock {
public:
    HardwareLock() {
        handle_ = CreateMutexA(nullptr, FALSE, "Local\\V200CemAccessHardware_v1");
        if (handle_) acquired_ = WaitForSingleObject(handle_, 0) == WAIT_OBJECT_0;
    }
    ~HardwareLock() {
        if (acquired_) ReleaseMutex(handle_);
        if (handle_) CloseHandle(handle_);
    }
    bool acquired() const { return acquired_; }
private:
    HANDLE handle_ = nullptr;
    bool acquired_ = false;
};

int run(int argc, char **argv) {
    Options o;
    if (!parse_args(argc, argv, o)) {
        error_line("usage: --info | --identify | --exit | --verify-stdin | --identify-debug [--teensy=COMn] | --listen-debug=1..30 | --status | --preflight --teensy=COMn | --search --module=17CHARS --teensy=COMn");
        return 8;
    }
    if (o.verify_stdin) {
        if (!std::getline(std::cin, o.verify) || o.verify.size() != 12) {
            error_line("known PIN must be six BCD bytes on stdin");
            return 8;
        }
    }
    if (o.search || o.preflight) {
        error_line("V200 timing search is not enabled in this direct-tool release; use the ESP search");
        return 8;
    }
    if (!suite_authorized()) {
        error_line("Volvo Suite subscription authorization is required");
        return 6;
    }
    if (o.status) {
        v200p2::DiskJournal journal(o.state);
        p2::Checkpoint state{};
        const p2::LoadStatus loaded = journal.load(state);
        if (loaded == p2::LoadStatus::Empty) {
            std::cout << "{\"event\":\"status\",\"checkpoint\":false}" << std::endl;
            return 0;
        }
        if (loaded != p2::LoadStatus::Loaded) { error_line(journal.error()); return 5; }
        if ((o.expected_part && state.livePart != o.expected_part) ||
            (o.session_id && state.sessionId != o.session_id) ||
            (!o.module.empty() && label_of(state) != o.module) ||
            (o.session_id &&
             std::string(state.profileId.data()) != p2::kHostProfileId)) {
            error_line("checkpoint does not match requested module/session/profile");
            return 5;
        }
        print_status(state);
        return 0;
    }
    p2::Checkpoint priorSearchCheckpoint{};
    bool priorSearchLoaded = false;
    uint32_t search_session_id = o.session_id;
    HardwareLock lock;
    if (!lock.acquired()) { error_line("V200 is busy in another app"); return 6; }
    if (o.info) {
        v200p2::AdapterInfo info;
        std::string error;
        if (!v200p2::read_adapter_info(info, error)) { error_line(error); return 4; }
        std::cout << "{\"event\":\"adapter\",\"firmware\":\""
                  << escape(info.firmware) << "\",\"dll\":\""
                  << escape(info.dll) << "\",\"api\":\""
                  << escape(info.api) << "\",\"voltage\":\""
                  << (info.voltage_valid ? std::to_string(info.millivolts / 1000.0) + " V" : "unknown")
                  << "\",\"voltageMv\":"
                  << (info.voltage_valid ? std::to_string(info.millivolts) : "null")
                  << "}" << std::endl;
        return 0;
    }
    v200p2::V200Can can(o.filter);
    if (!can.open()) { error_line(can.error()); return 4; }
    if (o.listen_seconds) {
        const auto until = std::chrono::steady_clock::now() +
            std::chrono::seconds(o.listen_seconds);
        while (std::chrono::steady_clock::now() < until) {
            v200p2::Frame ignored{};
            can.receive(ignored, 10);
        }
        const char *phase = o.filter == v200p2::FilterMode::All ? "listen_all" :
            o.filter == v200p2::FilterMode::Id3 ? "listen_id3" : "listen_extid3";
        print_traffic(phase, can.stats(), can.error());
        return 0;
    }
    v200p2::TeensyTap tap(o.teensy);
    const bool use_tap = (o.search || o.preflight) ||
                         (o.identify_debug && !o.teensy.empty());
    if (use_tap && !tap.open()) {
        error_line(tap.error()); return 4;
    }
    if (o.identify_debug) {
        const auto until = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(300);
        while (std::chrono::steady_clock::now() < until) {
            v200p2::Frame ignored{};
            can.receive(ignored, 10);
        }
        print_traffic("passive_before", can.stats(), can.error());
        can.reset_stats();
    }
    v200p2::P2Session session(can, tap, stop_requested);
    if (o.exit_bus) {
        if (!session.wake_bus()) { error_line(session.error()); return 4; }
        std::cout << "{\"event\":\"exit\",\"status\":\"sent\"}" << std::endl;
        return 0;
    }
    if (o.identify_debug && !o.teensy.empty() && !tap.arm(1)) {
        error_line("Teensy bus witness could not arm: " + tap.error());
        return 4;
    }
    std::cout << "{\"event\":\"state\",\"phase\":\"identify\"}" << std::endl;
    uint32_t part = 0;
    const v200p2::IdentifyResult identity = session.identify(part);
    if (o.identify_debug) print_traffic("identify", can.stats(), can.error());
    if (o.identify_debug && !o.teensy.empty()) {
        v200p2::TapResult witness{};
        if (tap.result(1, witness)) {
            std::cout << "{\"event\":\"tapWitness\",\"valid\":"
                      << (witness.valid ? "true" : "false")
                      << ",\"edges\":" << witness.edges
                      << ",\"gapNs\":" << witness.gap_ns
                      << ",\"fault\":\"" << escape(witness.fault)
                      << "\"}" << std::endl;
        } else error_line("Teensy bus witness result: " + tap.error());
    }
    std::cout << "{\"event\":\"enterTiming\",\"minUs\":"
              << session.enter_min_us() << ",\"meanUs\":"
              << session.enter_mean_us() << ",\"maxUs\":"
              << session.enter_max_us() << "}" << std::endl;
    if (identity != v200p2::IdentifyResult::Ok) {
        error_line(session.error());
        return identity == v200p2::IdentifyResult::WrongPart ||
               identity == v200p2::IdentifyResult::NoReply ? 3 : 4;
    }
    if (o.search) {
        if (o.expected_part && o.expected_part != part) {
            session.leave();
            error_line("live electronic part differs from the requested session");
            return 5;
        }
        if (!search_session_id)
            search_session_id = std::random_device{}() | 1u;
        if (o.state.empty())
            o.state = v200p2::scoped_checkpoint_path(default_state_root(),
                part, o.module, search_session_id, p2::kHostProfileId);
        if (o.state.empty()) {
            session.leave();
            error_line("could not create a module/session/profile checkpoint path");
            return 5;
        }
        v200p2::DiskJournal journal(o.state);
        p2::Checkpoint state{};
        const p2::LoadStatus loaded = journal.load(state);
        if (loaded == p2::LoadStatus::Corrupt ||
            loaded == p2::LoadStatus::Unavailable) {
            session.leave(); error_line(journal.error()); return 5;
        }
        if (loaded == p2::LoadStatus::Loaded &&
            (label_of(state) != o.module || state.livePart != part ||
             (o.session_id && state.sessionId != o.session_id))) {
            session.leave();
            error_line("saved checkpoint belongs to another module/session");
            return 5;
        }
        if (loaded == p2::LoadStatus::Loaded &&
            state.magic == p2::kLegacyCheckpointMagic) {
            session.leave();
            error_line("legacy checkpoint is read-only; choose a new --state path for a new session");
            return 5;
        }
        priorSearchLoaded = loaded == p2::LoadStatus::Loaded;
        if (priorSearchLoaded) {
            priorSearchCheckpoint = state;
            search_session_id = state.sessionId;
        }
        if (priorSearchLoaded &&
            state.stage != p2::CheckpointStage::Complete &&
            !o.confirm_same_module) {
            session.leave();
            error_line("same physical CEM confirmation required before resume");
            return 5;
        }
    }
    // The 50 8E reply provides a part number, not a reliable L/H marker.
    // Report an unclassified P2 profile until a validated manual choice is
    // supplied by a caller. Identity never controls eligibility.
    std::cout << "{\"event\":\"identity\",\"part\":" << part
              << ",\"profile\":\"P2_CEM_AUTO\",\"cemType\":\"CEM-P2\"}"
              << std::endl;
    if (o.identify || o.identify_debug) { session.leave(); return 0; }
    if (o.search && priorSearchLoaded &&
        (priorSearchCheckpoint.livePart != part ||
         priorSearchCheckpoint.magic != p2::kBoundCheckpointMagic ||
         priorSearchCheckpoint.sessionId == 0 ||
         std::string(priorSearchCheckpoint.profileId.data()) !=
             p2::kHostProfileId)) {
        session.leave();
        error_line("saved checkpoint does not match this live electronic part and profile");
        return 5;
    }
    if (o.search && priorSearchLoaded &&
        priorSearchCheckpoint.stage == p2::CheckpointStage::Complete) {
        session.leave();
        print_status(priorSearchCheckpoint);
        return priorSearchCheckpoint.terminalStatus ==
            p2::ResultStatus::Verified ? 0 : 7;
    }
    if (!o.verify.empty()) {
        p2::Pin pin{};
        if (!v200p2::parse_pin_hex(o.verify, pin)) {
            session.leave(); error_line("PIN must be six BCD bytes in wire order"); return 8;
        }
        const bool verified = session.verify_known_pin(pin);
        session.leave();
        if (verified) {
            std::cout << "{\"event\":\"result\",\"status\":\"verified\"}" << std::endl;
            return 0;
        }
        error_line("PIN did not receive two fresh-session accepted replies: " + session.error());
        return 7;
    }
    std::cout << "{\"event\":\"state\",\"phase\":\"timing_preflight\"}" << std::endl;
    if (!session.preflight()) { error_line(session.error()); session.leave(); return 4; }
    if (o.preflight) {
        session.leave();
        std::cout << "{\"event\":\"preflight\",\"passed\":true,\"samples\":16}" << std::endl;
        return 0;
    }
    v200p2::DiskJournal journal(o.state);
    Random random;
    Observer observer(o.stop_file);
    p2::ModuleBinding binding{};
    std::copy(o.module.begin(), o.module.end(), binding.identity.begin());
    binding.livePart = part;
    binding.sessionId = search_session_id;
    std::copy(p2::kHostProfileId,
              p2::kHostProfileId + sizeof(p2::kHostProfileId),
              binding.profileId.begin());
    binding.deviceUnique = false;
    binding.resumeConfirmed = o.confirm_same_module;
    p2::Config host_config{};
    // The MCU's 10 ms verify timeout is too short for a USB J2534 round trip.
    // This value is part of the host checkpoint fingerprint and stays stable.
    host_config.verifyTimeoutMs = 1000;
    p2::Search search(session, random, observer, host_config,
                      p2::kP2HShuffle, binding);
    const p2::Result result = search.run(journal);
    session.leave();
    std::cout << "{\"event\":\"result\",\"status\":\""
              << result_name(result.status) << "\",\"attempts\":" << result.attempts;
    if (result.status == p2::ResultStatus::Verified)
        std::cout << ",\"pin\":\"" << v200p2::pin_hex(result.pinInWireOrder) << "\"";
    std::cout << "}" << std::endl;
    switch (result.status) {
        case p2::ResultStatus::Verified: return 0;
        case p2::ResultStatus::Stopped: return 2;
        case p2::ResultStatus::ResumeConfirmationRequired:
        case p2::ResultStatus::CheckpointError: return 5;
        case p2::ResultStatus::Exhausted:
        case p2::ResultStatus::VerificationFailed: return 7;
        default: return 4;
    }
}
} // namespace

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    SetConsoleCtrlHandler(ctrl_handler, TRUE);
    try {
        int wide_argc = 0;
        LPWSTR *wide_argv = CommandLineToArgvW(GetCommandLineW(), &wide_argc);
        if (!wide_argv) { error_line("cannot parse Windows command line"); return 8; }
        std::vector<std::string> args;
        std::vector<char *> pointers;
        for (int i = 0; i < wide_argc; ++i) {
            args.push_back(v200p2::wide_to_utf8(std::wstring(wide_argv[i])));
            if (args.back().empty() && wide_argv[i][0] != 0) {
                LocalFree(wide_argv);
                error_line("invalid Unicode command-line argument"); return 8;
            }
        }
        LocalFree(wide_argv);
        for (std::string &arg : args) pointers.push_back(const_cast<char *>(arg.c_str()));
        return run(static_cast<int>(pointers.size()), pointers.data());
    }
    catch (const std::exception &e) { error_line(e.what()); return 4; }
}
