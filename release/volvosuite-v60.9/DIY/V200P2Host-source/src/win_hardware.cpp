// SPDX-License-Identifier: GPL-3.0-only
#include "win_hardware.hpp"
#include "serial_protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>
#include <thread>
#include <type_traits>

namespace v200p2 {
namespace {
constexpr const char *kDriver = "C:\\Windows\\SysWOW64\\VCIV200432.dll";
constexpr uint32_t kCan = 5;
constexpr uint32_t kCanIdBoth = 0x800;
constexpr uint32_t kCan29 = 0x100;
constexpr uint32_t kPassFilter = 1;
constexpr uint32_t kTxMsgType = 1;
constexpr uint32_t kTimeout = 9;
constexpr uint32_t kBufferEmpty = 0x10;
constexpr uint32_t kReadVbatt = 3;

#pragma pack(push, 1)
struct PassThruMsg {
    uint32_t protocol, rx_status, tx_flags, timestamp, data_size, extra_data_index;
    uint8_t data[4128];
};
#pragma pack(pop)
static_assert(sizeof(PassThruMsg) == 4152, "J2534 message layout mismatch");

using OpenFn = uint32_t (__stdcall *)(void *, uint32_t *);
using CloseFn = uint32_t (__stdcall *)(uint32_t);
using ConnectFn = uint32_t (__stdcall *)(uint32_t, uint32_t, uint32_t,
                                         uint32_t, uint32_t *);
using DisconnectFn = uint32_t (__stdcall *)(uint32_t);
using FilterFn = uint32_t (__stdcall *)(uint32_t, uint32_t,
                                       PassThruMsg *, PassThruMsg *,
                                       PassThruMsg *, uint32_t *);
using StopFilterFn = uint32_t (__stdcall *)(uint32_t, uint32_t);
using ReadFn = uint32_t (__stdcall *)(uint32_t, PassThruMsg *,
                                     uint32_t *, uint32_t);
using WriteFn = uint32_t (__stdcall *)(uint32_t, PassThruMsg *,
                                      uint32_t *, uint32_t);
using VersionFn = uint32_t (__stdcall *)(uint32_t, char *, char *, char *);
using IoctlFn = uint32_t (__stdcall *)(uint32_t, uint32_t, void *, uint32_t *);
using LastErrorFn = uint32_t (__stdcall *)(char *);

template<class T> T load(HMODULE module, const char *symbol) {
    static_assert(std::is_trivially_copyable<T>::value, "J2534 entry type");
    static_assert(sizeof(T) == sizeof(FARPROC), "J2534 pointer width");
    const FARPROC address = GetProcAddress(module, symbol);
    T entry{};
    std::memcpy(&entry, &address, sizeof(entry));
    return entry;
}

std::string status_text(const char *operation, uint32_t code) {
    std::ostringstream out;
    out << operation << " returned J2534 status 0x" << std::hex << code;
    return out.str();
}

PassThruMsg make_msg(const Frame &frame) {
    PassThruMsg msg{};
    msg.protocol = kCan;
    msg.tx_flags = frame.extended ? kCan29 : 0;
    msg.data_size = 4u + frame.length;
    msg.extra_data_index = msg.data_size;
    msg.data[0] = static_cast<uint8_t>(frame.id >> 24);
    msg.data[1] = static_cast<uint8_t>(frame.id >> 16);
    msg.data[2] = static_cast<uint8_t>(frame.id >> 8);
    msg.data[3] = static_cast<uint8_t>(frame.id);
    std::copy(frame.data, frame.data + frame.length, msg.data + 4);
    return msg;
}

bool parse_msg(const PassThruMsg &msg, Frame &frame) {
    if (msg.protocol != kCan || msg.data_size < 4 || msg.data_size > 12 ||
        (msg.rx_status & kTxMsgType)) return false;
    frame.id = (uint32_t(msg.data[0]) << 24) | (uint32_t(msg.data[1]) << 16) |
               (uint32_t(msg.data[2]) << 8) | msg.data[3];
    frame.extended = (msg.rx_status & kCan29) != 0;
    frame.length = static_cast<uint8_t>(msg.data_size - 4);
    std::fill(frame.data, frame.data + 8, 0);
    std::copy(msg.data + 4, msg.data + msg.data_size, frame.data);
    return true;
}
} // namespace

bool read_adapter_info(AdapterInfo &info, std::string &error) {
    HMODULE lib = LoadLibraryA(kDriver);
    if (!lib) { error = "V200 x86 J2534 DLL could not load"; return false; }
    const auto open = load<OpenFn>(lib, "PassThruOpen");
    const auto close = load<CloseFn>(lib, "PassThruClose");
    const auto version = load<VersionFn>(lib, "PassThruReadVersion");
    const auto ioctl = load<IoctlFn>(lib, "PassThruIoctl");
    if (!open || !close || !version || !ioctl) {
        error = "V200 J2534 DLL is missing required exports";
        FreeLibrary(lib);
        return false;
    }
    uint32_t device = 0;
    const uint32_t opened = open(nullptr, &device);
    if (opened) {
        error = status_text("PassThruOpen", opened);
        FreeLibrary(lib);
        return false;
    }
    char fw[128]{}, dll[128]{}, api[128]{};
    const uint32_t checked = version(device, fw, dll, api);
    uint32_t millivolts = 0;
    const uint32_t voltage = ioctl(device, kReadVbatt, nullptr, &millivolts);
    close(device);
    FreeLibrary(lib);
    if (checked) { error = status_text("PassThruReadVersion", checked); return false; }
    info.firmware = fw;
    info.dll = dll;
    info.api = api;
    info.voltage_valid = voltage == 0;
    info.millivolts = millivolts;
    return true;
}

bool V200Can::open() {
    close();
    library_ = LoadLibraryA(kDriver);
    if (!library_) { error_ = "V200 x86 J2534 DLL could not load"; return false; }
    open_fn_ = reinterpret_cast<void *>(GetProcAddress(library_, "PassThruOpen"));
    close_fn_ = reinterpret_cast<void *>(GetProcAddress(library_, "PassThruClose"));
    connect_fn_ = reinterpret_cast<void *>(GetProcAddress(library_, "PassThruConnect"));
    disconnect_fn_ = reinterpret_cast<void *>(GetProcAddress(library_, "PassThruDisconnect"));
    filter_fn_ = reinterpret_cast<void *>(GetProcAddress(library_, "PassThruStartMsgFilter"));
    stop_filter_fn_ = reinterpret_cast<void *>(GetProcAddress(library_, "PassThruStopMsgFilter"));
    read_fn_ = reinterpret_cast<void *>(GetProcAddress(library_, "PassThruReadMsgs"));
    write_fn_ = reinterpret_cast<void *>(GetProcAddress(library_, "PassThruWriteMsgs"));
    last_error_fn_ = reinterpret_cast<void *>(GetProcAddress(library_, "PassThruGetLastError"));
    if (!open_fn_ || !close_fn_ || !connect_fn_ || !disconnect_fn_ ||
        !filter_fn_ || !stop_filter_fn_ || !read_fn_ || !write_fn_ || !last_error_fn_) {
        error_ = "V200 J2534 DLL is missing required exports";
        close();
        return false;
    }
    uint32_t status = reinterpret_cast<OpenFn>(open_fn_)(nullptr, &device_);
    if (status) { error_ = detail("PassThruOpen", status); close(); return false; }
    opened_ = true;
    status = reinterpret_cast<ConnectFn>(connect_fn_)(device_, kCan,
                                                      kCanIdBoth, 500000, &channel_);
    if (status) { error_ = detail("PassThruConnect", status); close(); return false; }
    connected_ = true;
    PassThruMsg mask{}, pattern{};
    mask.protocol = pattern.protocol = kCan;
    mask.data_size = pattern.data_size = 4;
    mask.extra_data_index = pattern.extra_data_index = 4;
    // P2 programming replies use a 29-bit CAN identifier. J2534 applies
    // CAN_29BIT_ID to filters as well as transmitted messages; a zero flag
    // selects 11-bit receive frames and silently hides the P2 replies.
    mask.tx_flags = pattern.tx_flags = kCan29;
    if (filter_mode_ != FilterMode::All) {
        std::fill(mask.data, mask.data + 4, 0xff);
        pattern.data[3] = 3;
        if (filter_mode_ == FilterMode::Id3)
            mask.tx_flags = pattern.tx_flags = 0;
    }
    status = reinterpret_cast<FilterFn>(filter_fn_)(channel_, kPassFilter,
                                                    &mask, &pattern, nullptr, &filter_);
    if (status) { error_ = detail("PassThruStartMsgFilter", status); close(); return false; }
    filtered_ = true;
    return true;
}

std::string V200Can::detail(const char *operation, uint32_t status) const {
    std::string message = status_text(operation, status);
    if (!last_error_fn_) return message;
    char buffer[256]{};
    if (reinterpret_cast<LastErrorFn>(last_error_fn_)(buffer) == 0 && buffer[0])
        message += std::string("; driver: ") + buffer;
    return message;
}

void V200Can::close() {
    if (filtered_ && stop_filter_fn_)
        reinterpret_cast<StopFilterFn>(stop_filter_fn_)(channel_, filter_);
    if (connected_ && disconnect_fn_)
        reinterpret_cast<DisconnectFn>(disconnect_fn_)(channel_);
    if (opened_ && close_fn_)
        reinterpret_cast<CloseFn>(close_fn_)(device_);
    if (library_) FreeLibrary(library_);
    library_ = nullptr;
    device_ = channel_ = filter_ = 0;
    opened_ = connected_ = filtered_ = false;
}

bool V200Can::send(const Frame &frame) {
    if (!connected_ || frame.length != 8 || frame.id > 0x1fffffffu) {
        error_ = "invalid V200 CAN TX frame";
        return false;
    }
    PassThruMsg msg = make_msg(frame);
    uint32_t count = 1;
    const uint32_t status = reinterpret_cast<WriteFn>(write_fn_)(channel_, &msg,
                                                                 &count, 50);
    if (status || count != 1) {
        ++stats_.tx_error;
        error_ = status ? detail("PassThruWriteMsgs", status) :
            "PassThruWriteMsgs returned zero written messages";
        return false;
    }
    ++stats_.tx_ok;
    if (frame.extended) ++stats_.tx_extended;
    return true;
}

void V200Can::observe_message(uint32_t status, const uint8_t *data, uint32_t size) {
    ++stats_.rx_total;
    if (status & kTxMsgType) ++stats_.tx_echo;
    if (size < 4 || size > 12) return;
    const uint32_t id = (uint32_t(data[0]) << 24) | (uint32_t(data[1]) << 16) |
                        (uint32_t(data[2]) << 8) | data[3];
    bool known = false;
    for (uint32_t i = 0; i < stats_.distinct_ids; ++i) {
        if (stats_.ids[i] == id) { ++stats_.id_counts[i]; known = true; break; }
    }
    if (!known) {
        if (stats_.distinct_ids < stats_.ids.size()) {
            const uint32_t i = stats_.distinct_ids++;
            stats_.ids[i] = id;
            stats_.id_counts[i] = 1;
        } else ++stats_.extra_ids;
    }
    if (!(status & kTxMsgType)) {
        if (id == 3) {
            ++stats_.rx_id3;
            if (status & kCan29) ++stats_.rx_id3_extended;
            if (size == 12 && data[4] == 0x50 && data[5] == 0x8e)
                ++stats_.rx_part_reply;
        } else ++stats_.rx_other;
    }
}

bool V200Can::receive(Frame &frame, uint32_t timeout_ms) {
    if (!connected_) { error_ = "V200 CAN channel is closed"; return false; }
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeout_ms);
    do {
        PassThruMsg msg{};
        uint32_t count = 1;
        const uint32_t status = reinterpret_cast<ReadFn>(read_fn_)(channel_, &msg,
                                                &count, std::min<uint32_t>(timeout_ms, 10));
        if (status == 0 && count == 1) {
            observe_message(msg.rx_status, msg.data, msg.data_size);
            if (parse_msg(msg, frame)) return true;
            continue;
        }
        if (status != 0 && status != kTimeout && status != kBufferEmpty) {
            ++stats_.rx_error;
            error_ = detail("PassThruReadMsgs", status);
            return false;
        }
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

void V200Can::drain() {
    if (!connected_) return;
    for (unsigned i = 0; i < 1024; ++i) {
        PassThruMsg msg{};
        uint32_t count = 1;
        const uint32_t status = reinterpret_cast<ReadFn>(read_fn_)(channel_, &msg,
                                                                    &count, 0);
        if (status || count != 1) break;
        observe_message(msg.rx_status, msg.data, msg.data_size);
    }
}

bool TeensyTap::write_line(const std::string &line) {
    if (serial_ == INVALID_HANDLE_VALUE) { error_ = "Teensy serial is closed"; return false; }
    const std::string output = line + "\n";
    DWORD written = 0;
    if (!WriteFile(serial_, output.data(), static_cast<DWORD>(output.size()),
                   &written, nullptr) || written != output.size()) {
        error_ = "Teensy serial write failed";
        return false;
    }
    return true;
}

bool TeensyTap::read_line(std::string &line, uint32_t deadline_ms) {
    line.clear();
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(deadline_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        char c = 0;
        DWORD count = 0;
        if (!ReadFile(serial_, &c, 1, &count, nullptr)) {
            error_ = "Teensy serial read failed";
            return false;
        }
        if (!count) continue;
        if (c == '\n') return true;
        if (c != '\r') line.push_back(c);
        if (line.size() > 255) { error_ = "Teensy line is too long"; return false; }
    }
    error_ = "Teensy reply timed out";
    return false;
}

bool TeensyTap::open() {
    close();
    const std::string name = "\\\\.\\" + port_;
    serial_ = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                          nullptr, OPEN_EXISTING, 0, nullptr);
    if (serial_ == INVALID_HANDLE_VALUE) { error_ = "could not open " + port_; return false; }
    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(serial_, &dcb)) { error_ = "GetCommState failed"; close(); return false; }
    dcb.BaudRate = CBR_115200;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    if (!SetCommState(serial_, &dcb)) { error_ = "SetCommState failed"; close(); return false; }
    COMMTIMEOUTS timeouts{};
    timeouts.ReadIntervalTimeout = 20;
    timeouts.ReadTotalTimeoutConstant = 20;
    timeouts.WriteTotalTimeoutConstant = 200;
    if (!SetCommTimeouts(serial_, &timeouts)) {
        error_ = "SetCommTimeouts failed"; close(); return false;
    }
    PurgeComm(serial_, PURGE_RXCLEAR | PURGE_TXCLEAR);
    for (unsigned attempt = 0; attempt < 5; ++attempt) {
        if (!write_line("PING")) { close(); return false; }
        const auto deadline = std::chrono::steady_clock::now() +
            std::chrono::milliseconds(700);
        auto reader = [&](std::string &line) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            const uint32_t left = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            return read_line(line, std::max<uint32_t>(left, 1));
        };
        std::string matched, scan_error;
        if (scan_serial_lines(reader, SerialExpected::Pong, 0,
                              matched, scan_error)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    error_ = "Teensy timing firmware did not answer PING";
    close();
    return false;
}

void TeensyTap::close() {
    if (serial_ != INVALID_HANDLE_VALUE) CloseHandle(serial_);
    serial_ = INVALID_HANDLE_VALUE;
}

bool TeensyTap::arm(uint32_t sequence) {
    if (!write_line("ARM " + std::to_string(sequence))) return false;
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(1000);
    auto reader = [&](std::string &line) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        const uint32_t left = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        return read_line(line, std::max<uint32_t>(left, 1));
    };
    std::string matched;
    return scan_serial_lines(reader, SerialExpected::Armed, sequence,
                             matched, error_);
}

bool TeensyTap::result(uint32_t sequence, TapResult &value) {
    if (!write_line("RESULT " + std::to_string(sequence))) return false;
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(1000);
    auto reader = [&](std::string &candidate) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        const uint32_t left = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        return read_line(candidate, std::max<uint32_t>(left, 1));
    };
    std::string line;
    if (!scan_serial_lines(reader, SerialExpected::Result, sequence,
                           line, error_)) return false;
    std::istringstream input(line);
    std::string label, fault, status_hex, extra;
    uint32_t got = 0, valid = 0, gap = 0, edges = 0, req = 0, reply = 0;
    if (!(input >> label >> got >> valid >> gap >> edges >> fault >> req >> reply >> status_hex) ||
        (input >> extra) || label != "RESULT" || got != sequence ||
        valid > 1 || req > 1 || reply > 1 || status_hex.size() > 2) {
        error_ = "malformed or mismatched Teensy RESULT";
        return false;
    }
    try {
        const unsigned status = std::stoul(status_hex, nullptr, 16);
        if (status > 255) throw std::out_of_range("status");
        value.reply_status = static_cast<uint8_t>(status);
    } catch (...) { error_ = "invalid Teensy reply status"; return false; }
    value.valid = valid != 0;
    value.gap_ns = gap;
    value.edges = edges;
    value.fault = fault;
    value.request_seen = req != 0;
    value.reply_seen = reply != 0;
    return true;
}

} // namespace v200p2
