// Standalone, isolated-bench Volvo P3 Delphi CEM access search.
// P3 hash derivation is GPL-3.0-only; see LICENSE and CemCore.cpp.
// SPDX-License-Identifier: GPL-3.0-only
#include "CemCore.h"
#include "Config.h"
#include "Journal.h"
#include "Recovery.h"
#include "SearchMode.h"
#include "E2Frames.h"
#include "E2Loaders.h"
#include "E2Store.h"
#include "P3Retest.h"
#include "P1Bench.h"
#include "P1AltSearchApp.h"
#include "P1S3Journal.h"
#include "P1RankValidation.h"
#include "P1AdaptiveRank.h"
#include "P1PrefixSweep.h"
#include "P1PacingPilot.h"
#include "P1All100Rank.h"
#include "P1StartAckGuard.h"
#include "P1DepthSearch.h"
#include "P1DepthProfile.h"
#include "P1DepthResumePolicy.h"
#include "P1DepthStatusCache.h"
#include "P1DepthUsbStatus.h"
#include "P1UsbSearchRoute.h"
#include "p1_alt_profile.hpp"
#include "P1Search.h"
#include "P1MatchedFiller.h"
#include "P1SearchApp.h"
#include "P1Transfer.h"
#include "P1MemoryIdentity.h"
#include "P1UsbCodec.h"
#include "P1Vault.h"
#include "p2_bench.hpp"
#include "CemIdentityProbePolicy.h"
#include "CemSerialProbePolicy.h"
#include "CemFingerprintPolicy.h"
#include "CemPhysicalBindingPolicy.h"
#include "CemGeneratedModulePolicy.h"
#include "CemFoundResultPolicy.h"
#include "p2_search.h"
#include "P2SearchApp.h"
#include "P2Pacing.h"
#include "P2AutoResumeBinding.h"
#include "RollingRate.h"
#include "CommandJsonParsers.h"
#include "P1StatusJson.h"
#include "P1ValidationJson.h"

#include <cstdio>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <ctime>
#include <new>

#include "driver/gpio.h"
#include "driver/i2c.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "driver/twai.h"
#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "mbedtls/sha256.h"

extern "C" {
#include "host/ble_hs.h"
#include "host/ble_att.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "store/config/ble_store_config.h"
void ble_store_config_init(void);
}

using cem::Record;
using cem::State;
static constexpr uint32_t CanRequest = 0x726;
static constexpr uint32_t CanResponse = 0x72E;
static constexpr uint32_t CanFunctional = 0x7DF;
static constexpr int64_t VinRetryUs = 2LL * 1000 * 1000;
static constexpr int64_t FramRetryUs = 5LL * 1000 * 1000;
static constexpr uint32_t CredentialMagic = 0x334E4950u; // PIN3

enum class Origin : uint8_t { Usb, Ftdi, Ble };
struct Command {
    Origin origin;
    uint16_t connection;
    bool input_overflow;
    char json[CommandJsonCapacity];
};

static QueueHandle_t commandQueue;
static nvs_handle_t cfgNvs;
static nvs_handle_t pinsNvs;
static bool nvsReady;
static bool storageReady;
static bool framDriverReady;
static bool armed;
// Legacy NVS auto-resume arms are ignored on boot. A part number and an
// operator label cannot prove that the same physical CEM is still attached;
// an explicit, confirmed P2 resume is required after any interruption.
static bool p2AutoResumeArmed;
static char p2AutoModule[18] = {};
static uint32_t p2AutoPart;
static uint32_t p2AutoSessionId;
static uint32_t p2AutoProfileFingerprint;
static char p2AutoProfileId[17] = {};
static std::atomic<bool> p1MemoryCancel{false};
static p1_bench::MemoryCanLink p1MemoryLink(p1MemoryCancel);
alignas(p1_transfer::Transfer) static uint8_t
        p1TransferStorage[sizeof(p1_transfer::Transfer)];
static p1_transfer::Transfer *p1Transfer = nullptr;
static int64_t p1TransferLastActivityUs = 0;
static constexpr int64_t P1TransferIdleTimeoutUs = 60000000;
static p1_wire::Pin p1SessionPin{};
static char p1SessionIdentityFingerprint[16]{};
static bool p1SessionCurrentPositive;
static uint32_t p1SessionPart = 0;
static uint32_t p1SessionId = 0;
// Tracks the depth worker selected through the direct P1 command family.
// A later Identify/Apply/legacy start clears it with the P1 session.
static uint32_t p1DirectDepthSessionId = 0;
static char p1SessionProfileId[17] = {};
static constexpr char P1KnownPinProfileId[] = "P1-KNOWN-PIN";
static constexpr char P1MemoryProfileId[] = "P1-MEMORY-V1";
static uint32_t p1ProfileFingerprint(const char *profile) {
    uint32_t value = 2166136261u;
    for (const unsigned char *at =
             reinterpret_cast<const unsigned char *>(profile); *at; ++at)
        value = (value ^ *at) * 16777619u;
    return value ? value : 1u;
}
static uint32_t p1ObservedMcuPart = 0;
static uint16_t p1ObservedMcuId = 0;
static char p1SessionModule[18] = {};
static bool p1SessionPinVerified = false;
// An idle Apply selection is volatile and bound to the freshly identified
// part. A different live part never inherits an operator's byte order.
static bool p1PendingShuffleManual = false;
static uint32_t p1PendingShufflePart = 0;
static p1_shuffle::Shuffle p1PendingShuffle = p1_shuffle::Identity;
static Platform platform = Platform::P3;
static bool platformPersisted;
static p2_bench::ConnectionMode connectionMode =
        p2_bench::ConnectionMode::Bench;
static const char *connectionModeName() {
    return connectionMode == p2_bench::ConnectionMode::Obd2 ? "obd2" : "bench";
}
static cem::SearchMode searchMode = cem::SearchMode::Safe;
static cem::P3PacingRequest p3PacingRequested =
        cem::P3PacingRequest::Auto;
static cem::P3AutoPacing p3AutoPacing;
static bool canReady;
static bool p3SawExtendedDuringVin;
static bool running;
static bool replayRequested;
static bool sessionReady;
static bool confirmRequested;
static bool probeRequested;
static uint32_t attempts;
// Counts explicit one-candidate Recovery.h replays in this boot. A full power
// cut cannot reveal how many trials in a Turbo window already completed.
static uint32_t replayCountBoot;
// A seed is only usable for the immediately following candidate in the
// current CEM session. This is RAM-only; reboot always requests a new seed.
static bool p3PrefetchValid;
static uint32_t p3PrefetchIndex;
static char p3PrefetchVin[18] = {};
static uint8_t p3PrefetchSeed[3] = {};

struct P3PerfWindow {
    uint32_t count = 0;
    int64_t firstStartedUs = 0;
    uint64_t seedTxUs = 0;
    uint64_t seedRxUs = 0;
    uint64_t keyTxUs = 0;
    uint64_t keyRxUs = 0;
    uint64_t framUs = 0;
    uint64_t totalUs = 0;
    uint32_t txFailed = 0;
    uint32_t rxMissed = 0;
    uint32_t rxOverrun = 0;
};
static P3PerfWindow p3PerfCurrent;
static P3PerfWindow p3PerfLast;
static uint32_t p3PerfLastRate;
static uint32_t p3PerfWindowNumber;
static RollingRate3s p3RollingRate;
static uint64_t p3RateAttempts;
static bool p3RateSessionActive;
// Per-VIN timing lives in a separate NVS blob; the P3 FRAM journal layout is
// unchanged. Periodic writes bound time lost in an unexpected power cut.
static constexpr int64_t P3ElapsedPersistIntervalUs = 60000000;
static uint64_t p3ElapsedBaseUs;
static int64_t p3ElapsedStartedUs;
static int64_t p3ElapsedLastSavedUs;
static bool p3ElapsedKnown;
static bool p3ElapsedRetest;
static char p3ElapsedVin[18] = {};
static void clearP3Prefetch();
static int64_t nextVinProbeUs;
static int64_t nextFramRetryUs;
static int64_t unlockUntilUs;
static char currentVin[18] = {};
static char errorCode[48] = {};
static std::atomic<uint16_t> bleConnection{BLE_HS_CONN_HANDLE_NONE};
static std::atomic<bool> bleSubscribed{false};
static uint16_t bleTxHandle;
static uint8_t bleMessageId;
// P2 status worst case was below 3,643 bytes before the three fresh-profile
// fields. Their names, one bounded ID, two decimal values and punctuation add
// less than 200 bytes. Keep every established key in the same response.
static constexpr size_t StatusJsonCapacity = 4096;
static constexpr size_t P1DepthStatusJsonCapacity = 3072;
static constexpr size_t BleStatusJsonCapacity = 1792;
// Last completed dual-metric summary is recoverable if a USB burst loses its
// final line. RAM only: no checkpoint, FRAM, or NVS mutation.
static char lastP1DualMetricSummary[StatusJsonCapacity] = {};
static_assert(StatusJsonCapacity >= 3900,
              "P2 status telemetry needs all keys, metadata and liveHex");
static char lastJson[StatusJsonCapacity] =
        "{\"proto\":1,\"op\":\"status\",\"state\":\"booting\"}";
// NimBLE's host task has a 4 KiB stack. Keep the enlarged GATT read copy in
// static storage; the host serializes characteristic access callbacks.
static char gattSnapshot[StatusJsonCapacity];
static Record *current;
static rmt_channel_handle_t rgbChannel;
static rmt_encoder_handle_t rgbEncoder;
static bool rgbReady;
static uint8_t rgbPixel[3]; // WS2812 wire order: G, R, B
static uint8_t rgbPrevious[3] = {255, 255, 255};

static bool p3Enabled() {
    return platform == Platform::P3 && platformPersisted;
}

static bool p3Armed() {
    return p3Enabled() && armed;
}

class FramStore final : public cem::ByteStore {
public:
    bool begin() {
        i2c_config_t config = {};
        config.mode = I2C_MODE_MASTER;
        config.sda_io_num = static_cast<gpio_num_t>(CEM_FRAM_SDA_GPIO);
        config.scl_io_num = static_cast<gpio_num_t>(CEM_FRAM_SCL_GPIO);
        config.sda_pullup_en = GPIO_PULLUP_ENABLE;
        config.scl_pullup_en = GPIO_PULLUP_ENABLE;
        config.master.clk_speed = CEM_I2C_HZ;
        return i2c_param_config(I2C_NUM_0, &config) == ESP_OK &&
               i2c_driver_install(I2C_NUM_0, config.mode, 0, 0, 0) == ESP_OK;
    }
    bool read(uint16_t address, uint8_t *data, size_t length) override {
        if (!data || uint32_t(address) + length > 32768u) return false;
        while (length) {
            const size_t chunk = length > 64 ? 64 : length;
            uint8_t addr[2] = {static_cast<uint8_t>(address >> 8),
                               static_cast<uint8_t>(address)};
            if (i2c_master_write_read_device(I2C_NUM_0, CEM_FRAM_I2C_ADDRESS,
                    addr, sizeof(addr), data, chunk, pdMS_TO_TICKS(100)) != ESP_OK)
                return false;
            address += static_cast<uint16_t>(chunk);
            data += chunk;
            length -= chunk;
        }
        return true;
    }
    bool write(uint16_t address, const uint8_t *data, size_t length) override {
        if (!data || uint32_t(address) + length > 32768u) return false;
        while (length) {
            size_t chunk = length > 28 ? 28 : length;
            uint8_t packet[30] = {static_cast<uint8_t>(address >> 8),
                                  static_cast<uint8_t>(address)};
            memcpy(packet + 2, data, chunk);
            if (i2c_master_write_to_device(I2C_NUM_0, CEM_FRAM_I2C_ADDRESS,
                    packet, chunk + 2, pdMS_TO_TICKS(100)) != ESP_OK) return false;
            address += static_cast<uint16_t>(chunk);
            data += chunk;
            length -= chunk;
        }
        return true;
    }
};
static FramStore fram;
static cem::Journal journal(fram);
static p3_retest::WindowStore retestWindow(fram);
static cem::Journal retestJournal(retestWindow);
static p3_retest::Marker retestMarker(fram);
static cem::Journal *activeJournal = &journal;
static bool retestStorageReady;
static bool retestActive;
static e2::Store e2Store(fram);
// Exact tested P3 E2 profile. Store only a SHA-256 digest in distributable
// firmware; this redacts the owner's VIN without widening loader support.
static constexpr uint8_t E2TestedVinSha256[32] = {
    0xe8, 0x77, 0x88, 0x56, 0x1b, 0x5c, 0xc4, 0x47,
    0x80, 0x76, 0x7f, 0x7d, 0xfc, 0xe2, 0x8e, 0x40,
    0x0c, 0x56, 0x29, 0xd0, 0x31, 0xbc, 0xd7, 0x26,
    0x5a, 0xe0, 0x8c, 0x25, 0xde, 0x12, 0x0b, 0x51};
static bool e2TestedVin(const char *vin) {
    if (!vin || !cem::validVin(vin)) return false;
    uint8_t digest[32] = {};
    return mbedtls_sha256(reinterpret_cast<const uint8_t *>(vin), 17,
                          digest, 0) == 0 &&
           memcmp(digest, E2TestedVinSha256, sizeof(digest)) == 0;
}
enum class E2State : uint8_t { Idle, Running, Complete, Stopped, Error };
static std::atomic<E2State> e2State{E2State::Idle};
static std::atomic<bool> e2StopRequested{false};
static std::atomic<int> e2Segment{0};
static std::atomic<bool> e2Cached{false};
static char e2Vin[18] = {};
static char e2Error[32] = {};
static char e2Sha[65] = {};
static uint8_t e2Image[e2::ImageBytes] = {};
static char e2Pin[11] = {};
static portMUX_TYPE e2Mux = portMUX_INITIALIZER_UNLOCKED;

struct Credential {
    uint32_t magic;
    char vin[18];
    char pin[11];
    uint8_t kind; // 'p' pending, 'a' accepted
    uint32_t crc;
};

static uint64_t vinHash(const char *vin) {
    uint64_t hash = 1469598103934665603ULL;
    for (int i = 0; i < 17; ++i) {
        hash ^= static_cast<uint8_t>(vin[i]);
        hash *= 1099511628211ULL;
    }
    return hash;
}

static void credentialKey(char key[16], char kind, const char *vin) {
    snprintf(key, 16, "%c%014llX", kind,
             static_cast<unsigned long long>(vinHash(vin) & 0x00FFFFFFFFFFFFFFULL));
}

static constexpr uint32_t P3ElapsedMagic = 0x334C4550u; // PEL3
#pragma pack(push, 1)
struct P3ElapsedBlob {
    uint32_t magic;
    char vin[18];
    uint8_t retest;
    uint8_t state;
    uint32_t next;
    uint64_t totalUs;
    uint32_t crc;
};
#pragma pack(pop)

static void loadP3Elapsed(const char *vin, const Record *record) {
    p3ElapsedBaseUs = 0;
    p3ElapsedStartedUs = 0;
    p3ElapsedLastSavedUs = 0;
    p3ElapsedKnown = false;
    p3ElapsedRetest = retestActive;
    p3ElapsedVin[0] = 0;
    if (!cem::validVin(vin)) return;
    memcpy(p3ElapsedVin, vin, sizeof(p3ElapsedVin));
    if (!record) { p3ElapsedKnown = true; return; }
    if (!nvsReady) return;
    char key[16];
    credentialKey(key, retestActive ? 'u' : 't', vin);
    P3ElapsedBlob saved{};
    size_t length = sizeof(saved);
    const esp_err_t loaded = nvs_get_blob(pinsNvs, key, &saved, &length);
    if (loaded == ESP_ERR_NVS_NOT_FOUND) {
        p3ElapsedKnown = record->next == 0 &&
                record->state == State::Ready;
        return;
    }
    if (loaded != ESP_OK || length != sizeof(saved) ||
        saved.magic != P3ElapsedMagic ||
        memcmp(saved.vin, vin, sizeof(saved.vin)) != 0 ||
        saved.retest != (retestActive ? 1u : 0u) ||
        (record->next == 0 && record->state != State::Found &&
         saved.state == static_cast<uint8_t>(State::Found)) ||
        saved.next > record->next ||
        saved.crc != cem::crc32(reinterpret_cast<const uint8_t *>(&saved),
                                offsetof(P3ElapsedBlob, crc))) return;
    p3ElapsedBaseUs = saved.totalUs;
    // A searching journal after reboot means an unexpected power cut may
    // have lost up to one periodic NVS interval of active wall time.
    const bool terminal = record->state == State::Stopped ||
            record->state == State::Found ||
            record->state == State::Exhausted;
    p3ElapsedKnown = saved.next == record->next &&
            (terminal || (record->state == State::Ready &&
                          saved.totalUs == 0));
}

static uint64_t p3TotalElapsedUs() {
    if (running && !p3ElapsedStartedUs && cem::validVin(currentVin)) {
        if (strcmp(p3ElapsedVin, currentVin) != 0 ||
            p3ElapsedRetest != retestActive)
            loadP3Elapsed(currentVin, current);
        p3ElapsedStartedUs = esp_timer_get_time();
        p3ElapsedLastSavedUs = p3ElapsedStartedUs;
        p3RollingRate.reset();
        p3RateSessionActive = false;
    }
    if (!p3ElapsedStartedUs) return p3ElapsedBaseUs;
    const int64_t now = esp_timer_get_time();
    const uint64_t delta = now > p3ElapsedStartedUs ?
            static_cast<uint64_t>(now - p3ElapsedStartedUs) : 0;
    return UINT64_MAX - p3ElapsedBaseUs < delta ?
            UINT64_MAX : p3ElapsedBaseUs + delta;
}

static bool persistP3Elapsed() {
    if (!nvsReady || !current || !cem::validVin(currentVin) ||
        strcmp(p3ElapsedVin, currentVin) != 0 ||
        p3ElapsedRetest != retestActive) return false;
    char key[16];
    credentialKey(key, retestActive ? 'u' : 't', currentVin);
    P3ElapsedBlob saved{};
    saved.magic = P3ElapsedMagic;
    memcpy(saved.vin, currentVin, sizeof(saved.vin));
    saved.retest = retestActive ? 1 : 0;
    saved.state = static_cast<uint8_t>(current->state);
    saved.next = activeJournal->durableNext(*current);
    saved.totalUs = p3TotalElapsedUs();
    saved.crc = cem::crc32(reinterpret_cast<const uint8_t *>(&saved),
                           offsetof(P3ElapsedBlob, crc));
    if (nvs_set_blob(pinsNvs, key, &saved, sizeof(saved)) != ESP_OK ||
        nvs_commit(pinsNvs) != ESP_OK) return false;
    P3ElapsedBlob check{};
    size_t length = sizeof(check);
    if (nvs_get_blob(pinsNvs, key, &check, &length) != ESP_OK ||
        length != sizeof(check) ||
        memcmp(&check, &saved, sizeof(saved)) != 0) return false;
    p3ElapsedLastSavedUs = esp_timer_get_time();
    return true;
}

static bool resetP3Elapsed() {
    if (!cem::validVin(currentVin) || !current) return false;
    memcpy(p3ElapsedVin, currentVin, sizeof(p3ElapsedVin));
    p3ElapsedRetest = retestActive;
    p3ElapsedBaseUs = 0;
    p3ElapsedStartedUs = 0;
    p3ElapsedKnown = true;
    return persistP3Elapsed();
}

static void finishP3Elapsed() {
    if (!p3ElapsedStartedUs) { p3RateSessionActive = false; return; }
    const uint64_t total = p3TotalElapsedUs();
    if (!persistP3Elapsed()) p3ElapsedKnown = false;
    p3ElapsedBaseUs = total;
    p3ElapsedStartedUs = 0;
    p3RateSessionActive = false;
}

static void maybePersistP3Elapsed() {
    if (!running || !p3ElapsedStartedUs ||
        esp_timer_get_time() - p3ElapsedLastSavedUs <
                P3ElapsedPersistIntervalUs) return;
    if (!persistP3Elapsed()) p3ElapsedKnown = false;
}

static bool loadCredential(const char *vin, char kind, char pin[11]) {
    if (!nvsReady || !cem::validVin(vin)) return false;
    char key[16];
    credentialKey(key, kind, vin);
    Credential stored = {};
    size_t size = sizeof(stored);
    if (nvs_get_blob(pinsNvs, key, &stored, &size) != ESP_OK ||
        size != sizeof(stored) || stored.magic != CredentialMagic ||
        stored.kind != static_cast<uint8_t>(kind) ||
        memcmp(stored.vin, vin, 18) != 0 ||
        stored.pin[10] != 0 ||
        stored.crc != cem::crc32(reinterpret_cast<uint8_t *>(&stored),
                                 offsetof(Credential, crc))) return false;
    uint8_t candidate[5];
    if (!cem::decimalPinBytes(stored.pin, candidate)) return false;
    memcpy(pin, stored.pin, 11);
    return true;
}

static bool storeCredential(const char *vin, char kind, const char *pin) {
    if (!nvsReady || !cem::validVin(vin)) return false;
    uint8_t candidate[5];
    if (!cem::decimalPinBytes(pin, candidate)) return false;
    char key[16], existing[11];
    credentialKey(key, kind, vin);
    Credential previous = {};
    size_t oldSize = sizeof(previous);
    esp_err_t oldResult = nvs_get_blob(pinsNvs, key, &previous, &oldSize);
    if (oldResult == ESP_OK) {
        if (oldSize != sizeof(previous) || previous.magic != CredentialMagic ||
            memcmp(previous.vin, vin, 18) != 0) return false;
    } else if (oldResult != ESP_ERR_NVS_NOT_FOUND) {
        return false; // malformed or unreadable old entry: fail closed
    }
    Credential value = {};
    value.magic = CredentialMagic;
    memcpy(value.vin, vin, 18);
    memcpy(value.pin, pin, 11);
    value.kind = static_cast<uint8_t>(kind);
    value.crc = cem::crc32(reinterpret_cast<uint8_t *>(&value),
                           offsetof(Credential, crc));
    if (nvs_set_blob(pinsNvs, key, &value, sizeof(value)) != ESP_OK ||
        nvs_commit(pinsNvs) != ESP_OK) return false;
    return loadCredential(vin, kind, existing) && strcmp(existing, pin) == 0;
}

static bool setArmed(bool value) {
    if (!nvsReady || nvs_set_u8(cfgNvs, "armed", value ? 1 : 0) != ESP_OK ||
        nvs_commit(cfgNvs) != ESP_OK) return false;
    uint8_t check = 0;
    if (nvs_get_u8(cfgNvs, "armed", &check) != ESP_OK || check != (value ? 1 : 0))
        return false;
    armed = value;
    return true;
}

static bool validP2AutoModule(const char *module) {
    return p2_auto_binding::valid_module(module);
}

static bool validP2AutoProfile(const char *profile) {
    return p2_auto_binding::valid_token(profile, sizeof(p2AutoProfileId));
}

static bool setP2AutoResume(bool value, const char *module = nullptr,
                            uint32_t part = 0, uint32_t session_id = 0,
                            const char *profile_id = nullptr,
                            uint32_t profile_fingerprint = 0) {
    if (!nvsReady || (value && (!validP2AutoModule(module) || !part ||
                               !session_id || !validP2AutoProfile(profile_id) ||
                               !profile_fingerprint)))
        return false;
    if (value && nvs_set_str(cfgNvs, "p2_auto_id", module) != ESP_OK)
        return false;
    if (value && nvs_set_u32(cfgNvs, "p2_auto_part", part) != ESP_OK)
        return false;
    if (value && nvs_set_u32(cfgNvs, "p2_auto_sess", session_id) != ESP_OK)
        return false;
    if (value && nvs_set_str(cfgNvs, "p2_auto_prof", profile_id) != ESP_OK)
        return false;
    if (value && nvs_set_u32(cfgNvs, "p2_auto_fp",
                             profile_fingerprint) != ESP_OK)
        return false;
    if (nvs_set_u8(cfgNvs, "p2_auto", value ? 1 : 0) != ESP_OK ||
        nvs_commit(cfgNvs) != ESP_OK) return false;
    uint8_t check = 0xFF;
    if (nvs_get_u8(cfgNvs, "p2_auto", &check) != ESP_OK ||
        check != (value ? 1 : 0)) return false;
    if (value) {
        char stored[18] = {};
        size_t length = sizeof(stored);
        if (nvs_get_str(cfgNvs, "p2_auto_id", stored, &length) != ESP_OK ||
            !p2_auto_binding::matches_nvs_string(module, stored, length))
            return false;
        uint32_t stored_part = 0;
        if (nvs_get_u32(cfgNvs, "p2_auto_part", &stored_part) != ESP_OK ||
            stored_part != part) return false;
        uint32_t stored_session = 0, stored_fingerprint = 0;
        char stored_profile[17] = {};
        size_t profile_length = sizeof(stored_profile);
        if (nvs_get_u32(cfgNvs, "p2_auto_sess", &stored_session) != ESP_OK ||
            stored_session != session_id ||
            nvs_get_u32(cfgNvs, "p2_auto_fp", &stored_fingerprint) != ESP_OK ||
            stored_fingerprint != profile_fingerprint ||
            nvs_get_str(cfgNvs, "p2_auto_prof", stored_profile,
                        &profile_length) != ESP_OK ||
            !p2_auto_binding::matches_nvs_string(profile_id, stored_profile,
                                                 profile_length)) return false;
        memset(p2AutoModule, 0, sizeof(p2AutoModule));
        memcpy(p2AutoModule, module,
               p2_auto_binding::token_length(module, sizeof(p2AutoModule)));
        p2AutoPart = part;
        p2AutoSessionId = session_id;
        p2AutoProfileFingerprint = profile_fingerprint;
        memcpy(p2AutoProfileId, stored_profile, sizeof(p2AutoProfileId));
    } else {
        p2AutoModule[0] = 0;
        p2AutoPart = 0;
        p2AutoSessionId = 0;
        p2AutoProfileFingerprint = 0;
        p2AutoProfileId[0] = 0;
    }
    p2AutoResumeArmed = value;
    return true;
}

static bool setSearchMode(cem::SearchMode value) {
    if (!nvsReady ||
        nvs_set_u8(cfgNvs, "mode", cem::storedMode(value)) != ESP_OK ||
        nvs_commit(cfgNvs) != ESP_OK) return false;
    uint8_t check = 0xFF;
    if (nvs_get_u8(cfgNvs, "mode", &check) != ESP_OK ||
        check != cem::storedMode(value)) return false;
    searchMode = value;
    return true;
}

static bool setP3PacingRequest(cem::P3PacingRequest value) {
    if (!nvsReady ||
        nvs_set_u8(cfgNvs, "p3_pacing", static_cast<uint8_t>(value)) != ESP_OK ||
        nvs_commit(cfgNvs) != ESP_OK) return false;
    uint8_t check = 0xFF;
    if (nvs_get_u8(cfgNvs, "p3_pacing", &check) != ESP_OK ||
        check != static_cast<uint8_t>(value)) return false;
    p3PacingRequested = value;
    return true;
}

// Preserve the old "mode" command and its stored active tier. Both keys are
// committed together so a failed write cannot leave an Auto request paired
// with an uncalibrated manual mode.
static bool setP3ManualMode(cem::SearchMode value) {
    if (!nvsReady ||
        nvs_set_u8(cfgNvs, "mode", cem::storedMode(value)) != ESP_OK ||
        nvs_set_u8(cfgNvs, "p3_pacing", static_cast<uint8_t>(
                cem::P3PacingRequest::Manual)) != ESP_OK ||
        nvs_commit(cfgNvs) != ESP_OK) return false;
    uint8_t modeCheck = 0xFF, requestCheck = 0xFF;
    if (nvs_get_u8(cfgNvs, "mode", &modeCheck) != ESP_OK ||
        nvs_get_u8(cfgNvs, "p3_pacing", &requestCheck) != ESP_OK ||
        modeCheck != cem::storedMode(value) ||
        requestCheck != static_cast<uint8_t>(cem::P3PacingRequest::Manual))
        return false;
    searchMode = value;
    p3PacingRequested = cem::P3PacingRequest::Manual;
    p3AutoPacing.reset();
    return true;
}

static bool persistPlatform(Platform value) {
    if (!nvsReady ||
        nvs_set_u8(cfgNvs, "platform", static_cast<uint8_t>(value)) != ESP_OK ||
        nvs_commit(cfgNvs) != ESP_OK) return false;
    uint8_t check = 0;
    if (nvs_get_u8(cfgNvs, "platform", &check) != ESP_OK ||
        check != static_cast<uint8_t>(value)) return false;
    platform = value;
    platformPersisted = true;
    lastP1DualMetricSummary[0] = 0;
    return true;
}

static bool persistConnectionMode(p2_bench::ConnectionMode value) {
    if (!nvsReady ||
        nvs_set_u8(cfgNvs, "conn_mode", static_cast<uint8_t>(value)) != ESP_OK ||
        nvs_commit(cfgNvs) != ESP_OK) return false;
    uint8_t check = 0xFF;
    if (nvs_get_u8(cfgNvs, "conn_mode", &check) != ESP_OK ||
        check != static_cast<uint8_t>(value)) return false;
    connectionMode = value;
    p2_bench::set_connection_mode(value);
    lastP1DualMetricSummary[0] = 0;
    return true;
}

static bool buttonHeld() {
    return gpio_get_level(static_cast<gpio_num_t>(CEM_BUTTON_GPIO)) == 0;
}

static bool unlocked() {
    if (buttonHeld()) unlockUntilUs = esp_timer_get_time() +
            int64_t(CEM_PIN_REVEAL_WINDOW_MS) * 1000;
    return esp_timer_get_time() < unlockUntilUs;
}

static p1_bench::StopResult closeP1Transfer() {
    // The shared checked Stop owns the only FF C8 for a firmware memory
    // transfer. Reader::exit_mode() would send before this check and leave a
    // post-exit frame without CAN ACK on modules that exit immediately.
    p1MemoryCancel.store(true);
    if (p1Transfer) {
        p1Transfer->~Transfer();
        p1Transfer = nullptr;
    }
    p1TransferLastActivityUs = 0;
    const p1_bench::StopResult stopped = p1_bench::stop_checked();
    p1MemoryCancel.store(false);
    return stopped;
}

static p1_bench::StopResult clearP1Session() {
    const p1_bench::StopResult stopped = closeP1Transfer();
    p1DirectDepthSessionId = 0;
    p1ObservedMcuPart = 0;
    p1ObservedMcuId = 0;
    p1SessionPin.fill(0);
    p1SessionIdentityFingerprint[0] = 0;
    p1SessionCurrentPositive = false;
    p1SessionPart = 0;
    p1SessionId = 0;
    std::memset(p1SessionProfileId, 0, sizeof(p1SessionProfileId));
    std::memset(p1SessionModule, 0, sizeof(p1SessionModule));
    p1SessionPinVerified = false;
    return stopped;
}

static const char *p1StopError(const p1_bench::StopResult &stopped,
                               bool exit_required) {
    const p2_bench::Status bus = p2_bench::snapshot();
    if (stopped.release_fault() || bus.can_ready || bus.rmt_ready ||
        bus.programming_mode)
        return "p1_transport_release_failed";
    if ((exit_required && !stopped.exit_attempted) ||
        stopped.exit_tx_fault())
        return "p1_exit_tx_failed";
    return "";
}

static void clearPendingP1Shuffle() {
    p1PendingShuffleManual = false;
    p1PendingShufflePart = 0;
    p1PendingShuffle = p1_shuffle::Identity;
}

static bool saveP1VerifiedPin(uint32_t part, const char module[18],
                              const p1_wire::Pin &pin,
                              uint32_t session_id,
                              const char *profile_id) {
    if (!nvsReady || !part || !module || !session_id || !profile_id ||
        !p1_wire::valid_pin(pin))
        return false;
    p1_vault::Record record{};
    record.part = part;
    record.session_id = session_id;
    std::memcpy(record.module_label, module, sizeof(record.module_label));
    std::snprintf(record.profile_id, sizeof(record.profile_id), "%s",
                  profile_id);
    record.pin = pin;
    const int64_t now_us = esp_timer_get_time();
    record.saved_uptime_us = now_us > 0 ?
            static_cast<uint64_t>(now_us) : 0;
    const std::time_t unix_time = std::time(nullptr);
    record.saved_unix_sec = unix_time >= 1577836800 ?
            static_cast<uint64_t>(unix_time) : 0;
    return p1_vault::save(pinsNvs, record);
}

static bool loadP1VerifiedPinBound(uint32_t part, const char module[18],
                                   uint32_t session_id,
                                   const char *profile_id,
                                   p1_wire::Pin *out_pin) {
    if (!nvsReady || !out_pin || !profile_id) return false;
    char profile[17]{};
    const int copied = snprintf(profile, sizeof(profile), "%s", profile_id);
    if (copied <= 0 || copied >= static_cast<int>(sizeof(profile)))
        return false;
    p1_vault::Record recovered{};
    if (!p1_vault::load_bound(pinsNvs, part, module, session_id,
                              profile, &recovered)) return false;
    *out_pin = recovered.pin;
    return true;
}

static void defaultP1Module(uint32_t, char label[18]) {
    // The bootloader part is shared by many physical CEMs. An omitted label
    // must create a fresh physical-module token, never a deterministic alias
    // that could overwrite another same-part unit's verified PIN history.
    uint64_t token = (static_cast<uint64_t>(esp_random()) << 32) |
                     esp_random();
    token &= 0x00ffffffffffffffull;
    if (!token) token = 1;
    std::snprintf(label, 18, "P1-%014llX",
                  static_cast<unsigned long long>(token));
}

static bool cacheP1FoundPin() {
    char pin_text[13]{}, module[18]{};
    uint32_t part = 0;
    p1_wire::Pin pin{};
    if (!p1_alt_app::reveal(pin_text, &part, module) ||
        !p1PinFromText(pin_text, &pin) || part == 0) return false;
    if (!p1SessionPinVerified || p1SessionPart != part ||
        std::strcmp(p1SessionModule, module) != 0) {
        // A verified RAM PIN remains usable even if optional NVS persistence
        // is unavailable. The live memory loader will authorize it again.
        const p1_alt_app::Status source = p1_alt_app::snapshot();
        if (source.session_id && source.part == part &&
            std::strcmp(source.module, module) == 0)
            (void)saveP1VerifiedPin(part, module, pin,
                                    source.session_id, p1_s3::ProfileId);
        p1SessionPin = pin;
        p1SessionPart = part;
        p1SessionId = source.session_id;
        std::snprintf(p1SessionProfileId,
                      sizeof(p1SessionProfileId), "%s",
                      p1_s3::ProfileId);
        std::memcpy(p1SessionModule, module, sizeof(p1SessionModule));
        if (cem_fingerprint::token_valid(module))
            std::memcpy(p1SessionIdentityFingerprint, module,
                        sizeof(p1SessionIdentityFingerprint));
        else p1SessionIdentityFingerprint[0] = 0;
        p1SessionPinVerified = true;
        p1SessionCurrentPositive =
            source.current_authorization_verified;
    }
    return true;
}

static const char *p1MemoryCodeName(p1_memory::Code code) {
    using p1_memory::Code;
    switch (code) {
        case Code::Ok: return "";
        case Code::InvalidState: return "p1_memory_invalid_state";
        case Code::InvalidPin: return "p1_pin_rejected";
        case Code::Cancelled: return "p1_memory_cancelled";
        case Code::Transport: return "p1_memory_can_fault";
        case Code::Timeout: return "p1_memory_timeout";
        case Code::Protocol: return "p1_memory_protocol";
        case Code::PartChanged: return "p1_live_part_changed";
        case Code::UnsupportedMcu: return "p1_mcu_not_0011";
        case Code::UnsupportedEepromMap: return "p1_eeprom_map_unknown";
        case Code::Integrity: return "p1_memory_checksum_failed";
        case Code::SinkFailed: return "p1_memory_sink_failed";
    }
    return "p1_memory_unknown";
}

static void setError(const char *error) {
    snprintf(errorCode, sizeof(errorCode), "%s", error ? error : "");
}

static bool saveRecord(const Record &desired) {
    Record copy = desired;
    if (!activeJournal->commit(copy)) {
        running = false;
        replayRequested = false;
        sessionReady = false;
        const bool reloaded = activeJournal->load();
        if (retestActive) retestStorageReady = reloaded;
        else storageReady = reloaded;
        current = cem::validVin(currentVin) ?
                activeJournal->find(currentVin) : nullptr;
        finishP3Elapsed();
        setError(retestActive ? "retest_commit_failed" : "fram_commit_failed");
        return false;
    }
    current = activeJournal->find(copy.vin);
    return current != nullptr;
}

static bool initCan() {
    if (canReady) return true;
    twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(
            static_cast<gpio_num_t>(CEM_TWAI_TX_GPIO),
            static_cast<gpio_num_t>(CEM_TWAI_RX_GPIO), TWAI_MODE_NORMAL);
    g.tx_queue_len = 5;
    g.rx_queue_len = 1024;
    g.alerts_enabled = TWAI_ALERT_BUS_OFF | TWAI_ALERT_TX_FAILED |
                       TWAI_ALERT_BUS_RECOVERED | TWAI_ALERT_RX_QUEUE_FULL;
    twai_timing_config_t t = TWAI_TIMING_CONFIG_500KBITS();
    twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    if (twai_driver_install(&g, &t, &f) != ESP_OK) return false;
    if (twai_start() != ESP_OK) { twai_driver_uninstall(); return false; }
    canReady = true;
    return true;
}

static bool stopCan() {
    clearP3Prefetch();
    if (!canReady) return true;
    (void)twai_stop();
    const bool released = twai_driver_uninstall() == ESP_OK;
    canReady = !released;
    sessionReady = false;
    return released;
}

static void drainCan();

static bool busOff() {
    twai_status_info_t status = {};
    return !canReady || twai_get_status_info(&status) != ESP_OK ||
           status.state != TWAI_STATE_RUNNING;
}

static bool recoverCan() {
    if (!canReady) return false;
    twai_status_info_t status = {};
    if (twai_get_status_info(&status) != ESP_OK) return false;
    if (status.state == TWAI_STATE_RUNNING) return true;
    if (status.state == TWAI_STATE_BUS_OFF &&
        twai_initiate_recovery() != ESP_OK) return false;
    const int64_t deadline = esp_timer_get_time() + 3LL * 1000 * 1000;
    while (esp_timer_get_time() < deadline) {
        if (twai_get_status_info(&status) != ESP_OK) return false;
        if (status.state == TWAI_STATE_STOPPED) {
            if (twai_start() != ESP_OK) return false;
            sessionReady = false;
            drainCan();
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return false;
}

static bool sendCan(uint32_t id, const uint8_t data[8]) {
    if (!p3Enabled() || busOff()) return false;
    twai_message_t msg = {};
    msg.identifier = id;
    msg.data_length_code = 8;
    msg.ss = 1; // single shot: never silently retransmit a security key
    memcpy(msg.data, data, 8);
    return twai_transmit(&msg, pdMS_TO_TICKS(100)) == ESP_OK;
}

static bool exitP3Obd2Session() {
    if (connectionMode != p2_bench::ConnectionMode::Obd2 || !p3Enabled() ||
        !canReady) return true;
    const uint8_t request[8] = {2, 0x10, 0x01, 0, 0, 0, 0, 0};
    const bool sent = sendCan(CanFunctional, request);
    if (sent) vTaskDelay(pdMS_TO_TICKS(1200));
    sessionReady = false;
    return sent;
}

static bool receiveCan(uint8_t data[8], uint32_t timeoutMs) {
    const int64_t deadline = esp_timer_get_time() + int64_t(timeoutMs) * 1000;
    while (esp_timer_get_time() < deadline && !busOff()) {
        twai_message_t msg = {};
        if (twai_receive(&msg, pdMS_TO_TICKS(20)) != ESP_OK) continue;
        if (msg.extd) p3SawExtendedDuringVin = true;
        if (!msg.extd && !msg.rtr && msg.identifier == CanResponse &&
            msg.data_length_code == 8) {
            memcpy(data, msg.data, 8);
            return true;
        }
    }
    return false;
}

static void drainCan() {
    twai_message_t ignored = {};
    while (twai_receive(&ignored, 0) == ESP_OK) {}
}

static bool readVin(char vin[18]) {
    if (busOff()) { setError("can_bus_off"); return false; }
    p3SawExtendedDuringVin = false;
    // Before any functional P3 session traffic, passively recognize a P2
    // extended bus. A valid P3 VIN response still takes precedence.
    const int64_t passive_until = esp_timer_get_time() + 150000;
    twai_message_t passive{};
    while (esp_timer_get_time() < passive_until) {
        if (twai_receive(&passive, pdMS_TO_TICKS(10)) == ESP_OK &&
            passive.extd) p3SawExtendedDuringVin = true;
    }
    const uint8_t request[8] = {3, 0x22, 0xF1, 0x90, 0, 0, 0, 0};
    if (!sendCan(CanRequest, request)) { setError("vin_tx_failed"); return false; }
    cem::VinIsoTp assembly;
    int64_t deadline = esp_timer_get_time() + 2500 * 1000LL;
    while (esp_timer_get_time() < deadline) {
        uint8_t data[8];
        if (!receiveCan(data, 100)) continue;
        if (data[0] == 3 && data[1] == 0x7F && data[2] == 0x22) {
            setError("vin_rejected"); return false;
        }
        const cem::VinStep step = assembly.feed(data);
        if (step == cem::VinStep::Error) { setError("invalid_vin_reply"); return false; }
        if (step == cem::VinStep::More && data[0] == 0x10) {
            const uint8_t flow[8] = {0x30, 0, 0, 0, 0, 0, 0, 0};
            if (!sendCan(CanRequest, flow)) { setError("vin_flow_failed"); return false; }
            deadline = esp_timer_get_time() + 2500 * 1000LL;
        }
        if (step == cem::VinStep::Done) {
            memcpy(vin, assembly.vin(), 18);
            setError("");
            return true;
        }
    }
    if (p3SawExtendedDuringVin) {
        if (armed && !setArmed(false)) armed = false;
        setError("p2_module_detected_on_p3");
    } else setError("vin_timeout");
    return false;
}

enum class SecurityReply { Positive, Rejected, Negative, Timeout, BusOff };
struct Reply {
    SecurityReply kind;
    uint8_t data[8];
    uint8_t nrc;
};

static void clearP3Prefetch() {
    p3PrefetchValid = false;
    p3PrefetchIndex = cem::NoIndex;
    memset(p3PrefetchSeed, 0, sizeof(p3PrefetchSeed));
    p3PrefetchVin[0] = '\0';
}

static void recordP3Perf(int64_t startedUs, uint64_t seedTxUs,
                         uint64_t seedRxUs, uint64_t framUs,
                         uint64_t keyTxUs, uint64_t keyRxUs,
                         const twai_status_info_t &before,
                         const twai_status_info_t &after) {
    if (!p3RateSessionActive) {
        p3RollingRate.reset();
        p3RateAttempts = 0;
        p3RateSessionActive = true;
    }
    p3RollingRate.observe(esp_timer_get_time(), ++p3RateAttempts);
    P3PerfWindow &w = p3PerfCurrent;
    if (w.count == 0) w.firstStartedUs = startedUs;
    ++w.count;
    w.seedTxUs += seedTxUs;
    w.seedRxUs += seedRxUs;
    w.framUs += framUs;
    w.keyTxUs += keyTxUs;
    w.keyRxUs += keyRxUs;
    w.totalUs += static_cast<uint64_t>(esp_timer_get_time() - startedUs);
    w.txFailed += after.tx_failed_count - before.tx_failed_count;
    w.rxMissed += after.rx_missed_count - before.rx_missed_count;
    w.rxOverrun += after.rx_overrun_count - before.rx_overrun_count;
    if (w.count == 1000) {
        p3PerfLast = w;
        const int64_t elapsedUs = esp_timer_get_time() - w.firstStartedUs;
        p3PerfLastRate = elapsedUs > 0 ?
                static_cast<uint32_t>(1000000000ULL / elapsedUs) : 0;
        ++p3PerfWindowNumber;
        w = P3PerfWindow{};
    }
}

static Reply waitSecurity(uint8_t subfunction) {
    Reply result = {SecurityReply::Timeout, {}, 0};
    const int64_t deadline = esp_timer_get_time() + 500 * 1000LL;
    while (esp_timer_get_time() < deadline) {
        if (busOff()) { result.kind = SecurityReply::BusOff; return result; }
        uint8_t data[8];
        if (!receiveCan(data, 50)) continue;
        if (data[0] == 3 && data[1] == 0x7F && data[2] == 0x27) {
            result.kind = (data[3] == 0x35) ? SecurityReply::Rejected :
                                                   SecurityReply::Negative;
            result.nrc = data[3];
            memcpy(result.data, data, 8);
            return result;
        }
        if ((subfunction == 1 && data[0] == 5 && data[1] == 0x67 && data[2] == 1) ||
            (subfunction == 2 && data[0] == 2 && data[1] == 0x67 && data[2] == 2)) {
            result.kind = SecurityReply::Positive;
            memcpy(result.data, data, 8);
            return result;
        }
    }
    return result;
}

static bool enterSession() {
    if (sessionReady) return true;
    clearP3Prefetch();
    char observed[18] = {};
    if (!cem::validVin(currentVin) || !readVin(observed) ||
        strcmp(observed, currentVin) != 0) {
        if (errorCode[0] == 0) setError("vin_mismatch");
        return false;
    }
    const uint8_t request[8] = {2, 0x10, 0x82, 0, 0, 0, 0, 0};
    if (!sendCan(CanFunctional, request)) return false;
    vTaskDelay(pdMS_TO_TICKS(200));
    sessionReady = true;
    return true;
}

static Reply requestSeed(uint8_t seed[3]) {
    clearP3Prefetch();
    if (!enterSession()) return {SecurityReply::BusOff, {}, 0};
    drainCan();
    const uint8_t request[8] = {2, 0x27, 1, 0, 0, 0, 0, 0};
    if (!sendCan(CanRequest, request)) return {SecurityReply::BusOff, {}, 0};
    Reply reply = waitSecurity(1);
    if (reply.kind == SecurityReply::Positive) memcpy(seed, reply.data + 3, 3);
    return reply;
}

static Reply sendKey(const uint8_t key[3]) {
    drainCan();
    const uint8_t request[8] = {5, 0x27, 2, key[0], key[1], key[2], 0, 0};
    if (!sendCan(CanRequest, request)) return {SecurityReply::BusOff, {}, 0};
    return waitSecurity(2);
}

static Reply requestSeedForSearch(uint8_t seed[3], uint64_t &txUs,
                                  uint64_t &rxUs) {
    clearP3Prefetch();
    drainCan();
    const uint8_t request[8] = {2, 0x27, 1, 0, 0, 0, 0, 0};
    int64_t stepUs = esp_timer_get_time();
    const bool sent = sendCan(CanRequest, request);
    txUs += static_cast<uint64_t>(esp_timer_get_time() - stepUs);
    if (!sent) return {SecurityReply::BusOff, {}, 0};
    stepUs = esp_timer_get_time();
    Reply reply = waitSecurity(1);
    rxUs += static_cast<uint64_t>(esp_timer_get_time() - stepUs);
    if (reply.kind == SecurityReply::Positive) memcpy(seed, reply.data + 3, 3);
    return reply;
}

struct P3PairedReply {
    Reply key = {SecurityReply::Timeout, {}, 0};
    Reply nextSeed = {SecurityReply::Timeout, {}, 0};
    bool keyQueued = false;
    bool seedQueued = false;
};

// The CEM permits only one key per seed (a second key returns NRC 24).
// Queue this candidate's key and the NEXT candidate's seed request, never
// multiple keys for one seed. Both replies must be checked before advancing.
static P3PairedReply sendKeyAndNextSeed(const uint8_t key[3], bool hasNext,
                                       uint64_t &keyTxUs, uint64_t &keyRxUs,
                                       uint64_t &seedTxUs, uint64_t &seedRxUs) {
    P3PairedReply pair;
    const uint8_t keyRequest[8] = {5, 0x27, 2, key[0], key[1], key[2], 0, 0};
    int64_t stepUs = esp_timer_get_time();
    pair.keyQueued = sendCan(CanRequest, keyRequest);
    keyTxUs += static_cast<uint64_t>(esp_timer_get_time() - stepUs);
    if (!pair.keyQueued) return pair;
    if (hasNext) {
        const uint8_t seedRequest[8] = {2, 0x27, 1, 0, 0, 0, 0, 0};
        stepUs = esp_timer_get_time();
        pair.seedQueued = sendCan(CanRequest, seedRequest);
        seedTxUs += static_cast<uint64_t>(esp_timer_get_time() - stepUs);
    }
    stepUs = esp_timer_get_time();
    pair.key = waitSecurity(2);
    keyRxUs += static_cast<uint64_t>(esp_timer_get_time() - stepUs);
    if (pair.seedQueued) {
        stepUs = esp_timer_get_time();
        pair.nextSeed = waitSecurity(1);
        seedRxUs += static_cast<uint64_t>(esp_timer_get_time() - stepUs);
    }
    return pair;
}

static void stopWithState(State state, const char *why) {
    clearP3Prefetch();
    running = false;
    replayRequested = false;
    sessionReady = false;
    setError(why);
    if (!current || !storageReady) {
        finishP3Elapsed();
        if ((state == State::Found || state == State::Stopped) &&
            !exitP3Obd2Session()) setError("p3_default_session_exit_failed");
        return;
    }
    Record desired = *current;
    if (state == State::Stopped && desired.inFlight != cem::NoIndex)
        state = desired.replayUsed ? State::Error : State::Uncertain;
    desired.state = state;
    if (state == State::Uncertain && why &&
        strcmp(why, "key_reply_uncertain") == 0)
        desired.error = cem::AutoReplayEligibleError;
    else if (state != State::Uncertain)
        desired.error = 0;
    if (state == State::Stopped || state == State::Searching ||
        state == State::Found || state == State::Exhausted) desired.inFlight = cem::NoIndex;
    if (saveRecord(desired) && state == State::Uncertain && armed &&
        why && strcmp(why, "key_reply_uncertain") == 0) {
        // CEM-only power loss may leave the ESP running. Probe the live VIN
        // again before the one allowed replay; never replay from cached VIN.
        probeRequested = true;
        nextVinProbeUs = esp_timer_get_time() + VinRetryUs;
    }
    finishP3Elapsed();
    if ((state == State::Found || state == State::Stopped) &&
        !exitP3Obd2Session()) setError("p3_default_session_exit_failed");
}

static void p3AutoBusFault() {
    if (p3PacingRequested != cem::P3PacingRequest::Auto) return;
    searchMode = p3AutoPacing.busFault(searchMode);
    p3RollingRate.reset();
}

static bool p3AutoExactRejection() {
    if (p3PacingRequested != cem::P3PacingRequest::Auto) return true;
    const cem::SearchMode next = p3AutoPacing.exactRejection(searchMode);
    if (next == searchMode) return true;
    // Fast may have one exact rejected candidate only in RAM; Turbo may have
    // up to a window. Commit the current Searching record before changing the
    // policy so a power cut cannot expose a skipped or ambiguous candidate.
    if (!current || current->state != State::Searching ||
        !saveRecord(*current)) return false;
    searchMode = next;
    p3RollingRate.reset();
    return true;
}

static bool twaiCountersStable(const twai_status_info_t &before,
                               const twai_status_info_t &after) {
    return before.state == TWAI_STATE_RUNNING &&
           after.state == TWAI_STATE_RUNNING &&
           after.tx_failed_count == before.tx_failed_count &&
           after.rx_missed_count == before.rx_missed_count &&
           after.rx_overrun_count == before.rx_overrun_count &&
           after.bus_error_count == before.bus_error_count &&
           after.arb_lost_count == before.arb_lost_count;
}

static const char *p1SearchPreflight(uint32_t expected_part,
                                     bool *accepted_control) {
    // Run only AFTER the normal bench identify or OBD2 cold-boot catch.
    // A silent sleeping OBD2 bus before that catch is expected.
    if (accepted_control) *accepted_control = false;
    twai_status_info_t before{}, after{};
    if (!expected_part || twai_get_status_info(&before) != ESP_OK ||
        before.state != TWAI_STATE_RUNNING)
        return "p1_preflight_can_unready";
    const p1_wire::Pin control{{0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
    for (unsigned sample = 0; sample < 4; ++sample) {
        const p1_bench::Probe probe = p1_bench::authorization_trial(
                control, true, 50, false);
        if (probe.error != p1_bench::ProbeError::None ||
            !probe.reply_valid || probe.unexpected_frames ||
            !probe.timing_valid || !probe.frame_association_valid ||
            probe.rmt_resolution_hz != 80000000 ||
            probe.ack_end_to_sof_ticks <= 1280)
            return "p1_preflight_reply_or_capture_failed";
        if (probe.authorized) {
            if (accepted_control) *accepted_control = true;
            break;
        }
        esp_rom_delay_us(5000);
    }
    if (!accepted_control || !*accepted_control) {
        const p1_bench::IdentifyResult live = p1_bench::revalidate_identity();
        if (live.code != p1_bench::IdentifyCode::Ok ||
            live.part != expected_part)
            return "p1_preflight_live_part_changed";
    }
    if (twai_get_status_info(&after) != ESP_OK ||
        !twaiCountersStable(before, after))
        return "p1_preflight_can_fault";
    return "";
}

static bool validateConnectedVin() {
    if (!cem::validVin(currentVin)) { setError("no_current_vin"); return false; }
    char observed[18] = {};
    sessionReady = false;
    twai_status_info_t before{}, after{};
    if (twai_get_status_info(&before) != ESP_OK ||
        before.state != TWAI_STATE_RUNNING) {
        setError("p3_preflight_can_unready"); return false;
    }
    if (!readVin(observed)) return false;
    if (twai_get_status_info(&after) != ESP_OK ||
        !twaiCountersStable(before, after)) {
        setError("p3_preflight_can_fault"); return false;
    }
    if (strcmp(observed, currentVin) != 0) {
        setError("vin_mismatch");
        finishP3Elapsed();
        running = false;
        return false;
    }
    return true;
}

static bool hasAcceptedPin(const char *vin);

static bool ensureRecord() {
    if (!storageReady || !cem::validVin(currentVin)) return false;
    current = activeJournal->find(currentVin);
    if (current) return true;
    // A retest is prepared only by an explicit command. A boot probe never
    // creates a replacement scratch record from an old marker.
    if (retestActive) { setError("retest_record_missing"); return false; }
    Record created;
    if (!activeJournal->create(currentVin, created)) {
        setError("vin_record_full");
        return false;
    }
    current = activeJournal->find(currentVin);
    return current != nullptr;
}

static void confirmPending() {
    confirmRequested = false;
    running = false;
    struct FinishElapsedOnReturn {
        ~FinishElapsedOnReturn() { finishP3Elapsed(); }
    } finishElapsed;
    (void)finishElapsed;
    if (!current || current->state != State::PendingConfirm) return;
    if (retestActive) {
        // The positive candidate index is kept in the scratch record's last
        // field. Prove that SAME candidate again using a fresh seed. The
        // previously accepted NVS credential is never rewritten.
        uint8_t seed[3] = {}, rawPin[5] = {}, key[3] = {};
        if (!hasAcceptedPin(currentVin) ||
            current->last == cem::NoIndex ||
            !cem::rawPinFromIndex(current->last, rawPin)) {
            setError("retest_candidate_missing");
            return;
        }
        if (!validateConnectedVin()) return;
        const Reply seedReply = requestSeed(seed);
        if (seedReply.kind != SecurityReply::Positive ||
            (seed[0] == 0 && seed[1] == 0 && seed[2] == 0)) {
            setError("retest_confirm_seed_failed");
            return;
        }
        cem::p3Hash(seed, rawPin, key);
        const Reply reply = sendKey(key);
        sessionReady = false;
        if (reply.kind != SecurityReply::Positive) {
            setError(reply.kind == SecurityReply::Rejected ?
                    "retest_candidate_rejected" : "retest_confirm_uncertain");
            return;
        }
        Record found = *current;
        found.state = State::Found;
        found.inFlight = cem::NoIndex;
        found.replayUsed = false;
        found.error = 0;
        if (saveRecord(found)) {
            finishP3Elapsed();
            setError("");
            if (!exitP3Obd2Session())
                setError("p3_default_session_exit_failed");
        }
        return;
    }
    char pinText[11] = {};
    if (!loadCredential(currentVin, 'p', pinText)) {
        setError("pending_pin_missing");
        return;
    }
    // A fresh VIN read and a new security session precede the decimal check.
    if (!validateConnectedVin()) return;
    uint8_t seed[3] = {}, bcd[5] = {}, key[3] = {};
    Reply seedReply = requestSeed(seed);
    if (seedReply.kind != SecurityReply::Positive ||
        (seed[0] == 0 && seed[1] == 0 && seed[2] == 0) ||
        !cem::decimalPinBytes(pinText, bcd)) {
        setError("confirm_seed_failed");
        return;
    }
    cem::p3Hash(seed, bcd, key);
    Reply reply = sendKey(key); // PendingConfirm is already durable.
    if (reply.kind != SecurityReply::Positive) {
        setError(reply.kind == SecurityReply::Rejected ? "confirm_rejected" :
                 reply.kind == SecurityReply::Negative ? "confirm_nrc" :
                 "confirm_uncertain");
        return;
    }
    if (!storeCredential(currentVin, 'a', pinText)) {
        setError("pin_save_failed");
        return;
    }
    Record desired = *current;
    desired.state = State::Found;
    desired.inFlight = cem::NoIndex;
    desired.next = 0; // Accepted raw index is no longer needed for recovery.
    desired.last = cem::NoIndex;
    desired.replayUsed = false;
    if (saveRecord(desired)) {
        finishP3Elapsed();
        char keyName[16];
        credentialKey(keyName, 'p', currentVin);
        nvs_erase_key(pinsNvs, keyName);
        nvs_commit(pinsNvs);
        setError("");
        if (!exitP3Obd2Session())
            setError("p3_default_session_exit_failed");
    }
}

static void searchStep() {
    if (!running || !current || !storageReady || !canReady) return;
    p3TotalElapsedUs();
    if (current->state != State::Searching &&
        !(replayRequested && current->state == State::Uncertain)) {
        finishP3Elapsed();
        running = false;
        return;
    }
    const bool wasReplay = replayRequested;
    const uint32_t candidate = replayRequested ? current->inFlight : current->next;
    const int64_t attemptStartedUs = esp_timer_get_time();
    uint64_t seedTxUs = 0, seedRxUs = 0, framUs = 0;
    uint64_t keyTxUs = 0, keyRxUs = 0;
    twai_status_info_t canBefore = {}, canAfter = {};
    if (twai_get_status_info(&canBefore) != ESP_OK) {
        p3AutoBusFault();
        stopWithState(State::Error, "can_status_failed");
        return;
    }
    if (candidate >= CEM_CANDIDATE_LIMIT) {
        if (!replayRequested) stopWithState(State::Exhausted, "");
        else stopWithState(State::Error, "invalid_replay_index");
        return;
    }
    if (!enterSession()) {
        p3AutoBusFault();
        finishP3Elapsed();
        running = false;
        sessionReady = false;
        probeRequested = true;
        nextVinProbeUs = esp_timer_get_time() + VinRetryUs;
        if (strcmp(errorCode, "p2_module_detected_on_p3") != 0)
            setError("session_tx_failed");
        return;
    }
    if (++attempts % 10 == 1) {
        const uint8_t present[8] = {0x3E, 0x80, 0, 0, 0, 0, 0, 0};
        if (!sendCan(CanFunctional, present)) {
            p3AutoBusFault();
            finishP3Elapsed();
            running = false;
            probeRequested = true;
            nextVinProbeUs = esp_timer_get_time() + VinRetryUs;
            setError("tester_present_failed");
            return;
        }
    }
    uint8_t seed[3] = {}, rawPin[5] = {}, key[3] = {};
    Reply seedReply = {SecurityReply::Timeout, {}, 0};
    if (p3PrefetchValid && p3PrefetchIndex == candidate &&
        strcmp(p3PrefetchVin, currentVin) == 0 && sessionReady) {
        memcpy(seed, p3PrefetchSeed, sizeof(seed));
        seedReply.kind = SecurityReply::Positive;
        clearP3Prefetch();
    } else {
        clearP3Prefetch();
        seedReply = requestSeedForSearch(seed, seedTxUs, seedRxUs);
    }
    if (seedReply.kind != SecurityReply::Positive) {
        if (seedReply.kind == SecurityReply::Negative && seedReply.nrc == 0x7F) {
            // CEM may have rebooted and left the P3 session before this seed.
            finishP3Elapsed();
            running = false;
            sessionReady = false;
            probeRequested = true;
            nextVinProbeUs = esp_timer_get_time() + VinRetryUs;
            setError("session_reentering");
        } else if (seedReply.kind == SecurityReply::Negative ||
            seedReply.kind == SecurityReply::Rejected)
            stopWithState(State::Error, "seed_nrc");
        else {
            p3AutoBusFault();
            finishP3Elapsed();
            running = false;
            sessionReady = false;
            probeRequested = true;
            nextVinProbeUs = esp_timer_get_time() + VinRetryUs;
            setError("seed_timeout");
        }
        return;
    }
    if (seed[0] == 0 && seed[1] == 0 && seed[2] == 0) {
        stopWithState(State::Error, "zero_seed");
        return;
    }
    if (!cem::rawPinFromIndex(candidate, rawPin)) {
        stopWithState(State::Error, "candidate_out_of_range");
        return;
    }
    cem::p3Hash(seed, rawPin, key);
    Record inFlight = *current;
    inFlight.state = State::InFlight;
    inFlight.inFlight = candidate;
    if (replayRequested) inFlight.replayUsed = true;
    const bool turboWindowAttempt = searchMode == cem::SearchMode::Turbo &&
                                    !replayRequested;
    int64_t stepUs = esp_timer_get_time();
    if (turboWindowAttempt) {
        // The last CRC-validated Searching record remains the replay floor.
        // Keep this exact in-flight candidate in RAM for ambiguous replies.
        *current = inFlight;
    } else {
        // Safe/Fast and a one-time ambiguous replay keep their original
        // pre-key durable readback semantics.
        if (!saveRecord(inFlight)) return;
    }
    framUs += static_cast<uint64_t>(esp_timer_get_time() - stepUs);
    if (replayRequested) ++replayCountBoot;
    const bool hasNext = candidate + 1 < CEM_CANDIDATE_LIMIT;
    P3PairedReply pair = sendKeyAndNextSeed(key, hasNext, keyTxUs,
                                            keyRxUs, seedTxUs, seedRxUs);
    Reply reply = pair.key;
    if (twai_get_status_info(&canAfter) != ESP_OK) {
        p3AutoBusFault();
        stopWithState(State::Uncertain, "can_status_after_failed");
        return;
    }
    const bool canClean = canAfter.tx_failed_count == canBefore.tx_failed_count &&
            canAfter.rx_missed_count == canBefore.rx_missed_count &&
            canAfter.rx_overrun_count == canBefore.rx_overrun_count &&
            canAfter.bus_error_count == canBefore.bus_error_count &&
            canAfter.state == TWAI_STATE_RUNNING;
    if (!canClean) {
        p3AutoBusFault();
        stopWithState(State::Uncertain, "can_frame_error");
        return;
    }
    if (reply.kind == SecurityReply::Rejected && reply.nrc == 0x35) {
        if (hasNext && (!pair.seedQueued ||
                        pair.nextSeed.kind != SecurityReply::Positive ||
                        (pair.nextSeed.data[3] == 0 &&
                         pair.nextSeed.data[4] == 0 &&
                         pair.nextSeed.data[5] == 0))) {
            p3AutoBusFault();
            stopWithState(State::Uncertain, "next_seed_missing");
            return;
        }
        Record rejected = *current;
        if (!cem::advanceAfterRejection(rejected, candidate)) {
            stopWithState(State::Error, "rejection_state_invalid");
            return;
        }
        if (turboWindowAttempt) {
            *current = rejected;
            const uint32_t durable = activeJournal->durableNext(*current);
            if (durable > rejected.next ||
                rejected.next - durable > cem::P3TurboWindow) {
                stopWithState(State::Error, "turbo_window_invalid");
                return;
            }
            // Advance the CRC-validated floor only after all candidates in
            // this window returned exact NRC 35, with a readback commit.
            if (cem::turboBoundary(durable, rejected.next) ||
                rejected.next == CEM_CANDIDATE_LIMIT) {
                stepUs = esp_timer_get_time();
                if (!saveRecord(rejected)) return;
                framUs += static_cast<uint64_t>(esp_timer_get_time() - stepUs);
            }
        } else if (cem::mustCommitRejection(searchMode, replayRequested,
                                            current->replayUsed)) {
            // A confirmed replay rejection must be durable immediately;
            // otherwise another cut could leave replayUsed=true in FRAM and
            // incorrectly stop a candidate that was already rejected.
            if (!saveRecord(rejected)) return;
        } else {
            // The preceding InFlight record is still durable in FRAM. A
            // reboot can repeat this confirmed rejection once; the next
            // pre-key commit durably advances before any new key is sent.
            *current = rejected;
        }
        replayRequested = false;
        if (hasNext) {
            memcpy(p3PrefetchSeed, pair.nextSeed.data + 3,
                   sizeof(p3PrefetchSeed));
            p3PrefetchIndex = candidate + 1;
            memcpy(p3PrefetchVin, currentVin, sizeof(p3PrefetchVin));
            p3PrefetchValid = true;
        }
        recordP3Perf(attemptStartedUs, seedTxUs, seedRxUs, framUs,
                     keyTxUs, keyRxUs, canBefore, canAfter);
        if (!wasReplay && !p3AutoExactRejection()) return;
        setError("");
        return;
    }
    if (reply.kind == SecurityReply::Positive) {
        if (retestActive) {
            // A raw candidate can have several decimal aliases. Compare the
            // key generated by the previously verified PIN under this exact
            // seed before attributing a positive candidate to the same CEM.
            char savedPin[11] = {};
            uint8_t savedBcd[5] = {}, savedKey[3] = {};
            const bool matches = loadCredential(currentVin, 'a', savedPin) &&
                    cem::decimalPinBytes(savedPin, savedBcd);
            if (matches) cem::p3Hash(seed, savedBcd, savedKey);
            memset(savedPin, 0, sizeof(savedPin));
            if (!matches || memcmp(savedKey, key, sizeof(key)) != 0) {
                stopWithState(State::Error, "retest_key_mismatch");
                return;
            }
        } else {
            char alias[11] = {};
            if (!cem::firstBcdAlias(seed, key, alias) ||
                !storeCredential(currentVin, 'p', alias)) {
                // The CEM already answered positively. A local credential
                // failure must not auto replay.
                stopWithState(State::Error, "alias_save_failed");
                return;
            }
        }
        Record pending = *current;
        pending.state = State::PendingConfirm;
        pending.next = 0;
        pending.last = retestActive ? candidate : cem::NoIndex;
        pending.inFlight = cem::NoIndex;
        pending.replayUsed = false;
        pending.error = 0;
        if (saveRecord(pending)) {
            replayRequested = false;
            confirmRequested = true;
            confirmPending();
        }
        return;
    }
    if (reply.kind == SecurityReply::Negative ||
        (reply.kind == SecurityReply::Rejected && reply.nrc != 0x35)) {
        stopWithState(State::Error, "security_nrc");
        return;
    }
    p3AutoBusFault();
    stopWithState(current->replayUsed ? State::Error : State::Uncertain,
                  current->replayUsed ? "replay_uncertain" : "key_reply_uncertain");
}

static bool hasAcceptedPin(const char *vin);

static void identifyCurrent() {
    if (!p3Armed() || !canReady || !storageReady || running || !probeRequested ||
        esp_timer_get_time() < nextVinProbeUs) return;
    nextVinProbeUs = esp_timer_get_time() + VinRetryUs;
    if (!recoverCan()) { setError("can_recovery_failed"); return; }
    char observed[18] = {};
    if (!readVin(observed)) {
        nextVinProbeUs = esp_timer_get_time() + VinRetryUs;
        return;
    }
    probeRequested = false;
    if (strcmp(currentVin, observed) != 0) {
        memcpy(currentVin, observed, 18);
        sessionReady = false;
        if (p3PacingRequested == cem::P3PacingRequest::Auto) {
            // A new physical VIN must earn its own clean Safe/Fast cohorts.
            searchMode = cem::SearchMode::Safe;
            p3AutoPacing.reset();
            p3RollingRate.reset();
        }
    }
    if (retestActive) {
        if (!retestStorageReady || !retestMarker.active() ||
            strcmp(retestMarker.vin(), currentVin) != 0 ||
            !hasAcceptedPin(currentVin)) {
            current = nullptr;
            running = false;
            setError("retest_vin_or_storage_mismatch");
            return;
        }
        activeJournal = &retestJournal;
        current = retestJournal.find(currentVin);
        if (!current) {
            running = false;
            setError("retest_record_missing");
            return;
        }
    } else {
        activeJournal = &journal;
        current = journal.find(currentVin);
    }
    if (strcmp(p3ElapsedVin, currentVin) != 0 ||
        p3ElapsedRetest != retestActive)
        loadP3Elapsed(currentVin, current);
    // An accepted credential may outlive an older InFlight journal after a
    // cut or app flash. Do not create, replay, or rewrite a search record.
    if (!retestActive && hasAcceptedPin(currentVin) &&
        (!current || current->state != State::Found)) {
        clearP3Prefetch();
        running = false;
        replayRequested = false;
        setError("saved_pin_checkpoint_review");
        return;
    }
    if (!current) {
        if (!armed) return; // no security traffic to a new VIN before one-time arming
        if (!ensureRecord()) return;
        Record start = *current;
        start.state = State::Searching;
        if (!saveRecord(start)) return;
        if (!resetP3Elapsed()) {
            setError("p3_elapsed_save_failed");
            return;
        }
        running = true;
        return;
    }
    const cem::RecoveryAction recovery =
            cem::recoveryAction(*current, armed, observed);
    if (recovery == cem::RecoveryAction::MarkError) {
        Record failed = *current;
        failed.state = State::Error;
        if (saveRecord(failed)) setError("replay_uncertain");
        return;
    }
    if (recovery == cem::RecoveryAction::MarkUncertainAndReplay) {
        Record ambiguous = *current;
        ambiguous.state = State::Uncertain;
        ambiguous.error = cem::AutoReplayEligibleError;
        if (!saveRecord(ambiguous)) return;
    }
    if (recovery == cem::RecoveryAction::MarkUncertainAndReplay ||
        recovery == cem::RecoveryAction::Replay) {
        // searchStep commits replayUsed before the 27 02 key TX. Force a fresh
        // diagnostic session and seed after this live VIN verification.
        sessionReady = false;
        replayRequested = true;
        running = true;
        setError("");
        return;
    }
    if (current->state == State::Found && !hasAcceptedPin(current->vin)) {
        setError("pin_record_missing");
        return;
    }
    if (retestActive && current->state == State::PendingConfirm) {
        confirmRequested = true;
        return;
    }
    if (armed && current->state == State::Searching &&
        current->inFlight == cem::NoIndex) {
        running = true; // safe last rejection: unattended reboot resume
        setError("");
    }
}

static bool hasAcceptedPin(const char *vin) {
    char pin[11] = {};
    return cem::validVin(vin) && loadCredential(vin, 'a', pin);
}

static void sha256(const uint8_t *data, size_t length, uint8_t digest[32]) {
    mbedtls_sha256(data, length, digest, 0);
}

static void hexDigest(const uint8_t digest[32], char out[65]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 15];
    }
    out[64] = 0;
}

static uint16_t e2Crc16(const uint8_t *data, size_t length) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < length; ++i) {
        crc ^= uint16_t(data[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? uint16_t((crc << 1) ^ 0x1021) : uint16_t(crc << 1);
    }
    return crc;
}

static bool e2LoadersValid() {
    for (int i = 0; i < e2::Segments; ++i) {
        const auto &loader = e2::Loaders[i];
        uint8_t digest[32];
        char hex[65];
        sha256(loader.bytes, loader.length, digest);
        hexDigest(digest, hex);
        if (strcmp(hex, loader.sha) || e2Crc16(loader.bytes, loader.length) != loader.crc ||
            loader.length != (i == 0 || i == 4 ? 700u : 641u)) return false;
    }
    return true;
}

static void setE2State(E2State state, const char *error = "") {
    portENTER_CRITICAL(&e2Mux);
    snprintf(e2Error, sizeof(e2Error), "%s", error);
    e2State.store(state);
    portEXIT_CRITICAL(&e2Mux);
}

static const char *e2StateName(E2State state) {
    switch (state) {
        case E2State::Idle: return "idle";
        case E2State::Running: return "running";
        case E2State::Complete: return "complete";
        case E2State::Stopped: return "stopped";
        case E2State::Error: return "error";
    }
    return "error";
}

static void e2Status(char out[256], const char *op) {
    char vin[18], error[32], digest[65];
    E2State state;
    portENTER_CRITICAL(&e2Mux);
    memcpy(vin, e2Vin, sizeof(vin));
    memcpy(error, e2Error, sizeof(error));
    memcpy(digest, e2Sha, sizeof(digest));
    state = e2State.load();
    portEXIT_CRITICAL(&e2Mux);
    snprintf(out, 256,
            "{\"proto\":1,\"op\":\"%s\",\"state\":\"%s\",\"vin\":\"%s\","
            "\"segment\":%d,\"size\":8192,\"chunks\":256,\"cached\":%s,"
            "\"sha256\":\"%s\",\"error\":\"%s\"}",
            op, e2StateName(state), vin, e2Segment.load(),
            e2Cached.load() ? "true" : "false",
            state == E2State::Complete ? digest : "", error);
}

static void e2BootLoad() {
    if (!e2Store.load()) { setE2State(E2State::Error, "e2_checkpoint_corrupt"); return; }
    if (!e2Store.valid()) return;
    portENTER_CRITICAL(&e2Mux);
    snprintf(e2Vin, sizeof(e2Vin), "%s", e2Store.vin());
    portEXIT_CRITICAL(&e2Mux);
    e2Segment.store(e2Store.next());
    e2Cached.store(true);
    if (e2Store.next() != e2::Segments) { setE2State(E2State::Stopped); return; }
    if (!e2Store.image(e2Image) || e2Image[0] || e2Image[1] ||
        e2Image[2] != 0x0C || e2Image[3] != 0x01) {
        setE2State(E2State::Error, "e2_image_corrupt"); return;
    }
    uint8_t digest[32];
    char hex[65];
    sha256(e2Image, sizeof(e2Image), digest);
    hexDigest(digest, hex);
    portENTER_CRITICAL(&e2Mux);
    memcpy(e2Sha, hex, sizeof(hex));
    portEXIT_CRITICAL(&e2Mux);
    setE2State(E2State::Complete);
}

static bool e2CountersHealthy(const twai_status_info_t &baseline) {
    twai_status_info_t now = {};
    return twai_get_status_info(&now) == ESP_OK &&
           twaiCountersStable(baseline, now);
}

// Return 1 for a valid CEM reply, 0 for timeout, -1 for malformed or bus failure.
static int e2Poll(uint8_t out[8], int timeoutMs, const twai_status_info_t &baseline) {
    const int64_t deadline = esp_timer_get_time() + int64_t(timeoutMs) * 1000;
    while (esp_timer_get_time() < deadline) {
        if (!e2CountersHealthy(baseline)) return -1;
        twai_message_t frame = {};
        if (twai_receive(&frame, pdMS_TO_TICKS(1)) != ESP_OK) continue;
        if (frame.extd || frame.rtr || frame.identifier != CanResponse) continue;
        if (frame.data_length_code != 8) return -1;
        memcpy(out, frame.data, 8);
        return 1;
    }
    return 0;
}

static bool e2Negative(const uint8_t d[8], uint8_t service) {
    return (d[0] & 0xF0) == 0 && d[1] == 0x7F && d[2] == service;
}

static bool e2WaitFlow(uint8_t service, const twai_status_info_t &baseline) {
    const int64_t deadline = esp_timer_get_time() + 500000;
    while (esp_timer_get_time() < deadline) {
        uint8_t d[8];
        int result = e2Poll(d, 10, baseline);
        if (result < 0) return false;
        if (result == 0) continue;
        if (d[0] == 0x30 && d[1] == 0 && d[2] <= 0x7F) {
            if (d[2]) vTaskDelay(pdMS_TO_TICKS(d[2]));
            return true;
        }
        if (e2Negative(d, service)) return false;
    }
    return false;
}

static bool e2WaitService(uint8_t service, uint8_t reply[8], int timeoutMs,
                          const twai_status_info_t &baseline) {
    const int64_t deadline = esp_timer_get_time() + int64_t(timeoutMs) * 1000;
    while (esp_timer_get_time() < deadline) {
        uint8_t d[8];
        int result = e2Poll(d, 10, baseline);
        if (result < 0) return false;
        if (result == 0) continue;
        if (e2Negative(d, service)) {
            if (d[3] == 0x78) continue;
            return false;
        }
        if ((d[0] & 0xF0) == 0 && d[1] == uint8_t(service + 0x40)) {
            memcpy(reply, d, 8);
            return true;
        }
    }
    return false;
}

static bool e2Authenticate(const char pin[11]) {
    sessionReady = false; // 0x10 82 must be fresh for every RAM download.
    uint8_t seed[3] = {}, code[5] = {}, key[3] = {};
    if (requestSeed(seed).kind != SecurityReply::Positive ||
        (!seed[0] && !seed[1] && !seed[2]) ||
        !cem::decimalPinBytes(pin, code)) return false;
    cem::p3Hash(seed, code, key);
    return sendKey(key).kind == SecurityReply::Positive; // exact 02 67 02 only
}

static bool e2UploadAndRead(int segment, const e2::Loader &loader,
                            e2::Collector &collector) {
    drainCan();
    twai_status_info_t baseline = {};
    if (twai_get_status_info(&baseline) != ESP_OK) return false;
    const uint8_t first[8] = {0x10, 0x0B, 0x34, 0, 0x44, 0, 0, 4};
    if (!sendCan(CanRequest, first) || !e2WaitFlow(0x34, baseline)) return false;
    const uint8_t last[8] = {0x21, 0x30, 0, 0,
            uint8_t(loader.length >> 8), uint8_t(loader.length), 0, 0};
    if (!sendCan(CanRequest, last)) return false;
    uint8_t ack[8] = {};
    if (!e2WaitService(0x34, ack, 2000, baseline) || ack[0] != 4 ||
        ack[1] != 0x74 || ack[2] != 0x20 ||
        (uint16_t(ack[3]) << 8 | ack[4]) < 6) return false;
    for (size_t offset = 0, sequence = 1; offset < loader.length; offset += 4, ++sequence) {
        const size_t count = loader.length - offset < 4 ? loader.length - offset : 4;
        uint8_t block[8] = {uint8_t(2 + count), 0x36, uint8_t(sequence), 0, 0, 0, 0, 0};
        memcpy(block + 3, loader.bytes + offset, count);
        if (!sendCan(CanRequest, block) || !e2WaitService(0x36, ack, 2000, baseline) ||
            ack[0] != 2 || ack[1] != 0x76 || ack[2] != sequence) return false;
    }
    if (e2Crc16(loader.bytes, loader.length) != loader.crc) return false;
    const uint8_t exit[8] = {1, 0x37, 0, 0, 0, 0, 0, 0};
    if (!sendCan(CanRequest, exit) || !e2WaitService(0x37, ack, 10000, baseline) ||
        ack[0] != 3 || ack[1] != 0x77 || ack[2] != loader.crc >> 8 ||
        ack[3] != (loader.crc & 255)) return false;
    const uint8_t routineFirst[8] = {0x10, 8, 0x31, 1, 3, 1, 0, 0};
    if (!sendCan(CanRequest, routineFirst) || !e2WaitFlow(0x31, baseline)) return false;
    const uint8_t routineLast[8] = {0x21, 4, 0x30, 0, 0, 0, 0, 0};
    if (!sendCan(CanRequest, routineLast)) return false;
    const int64_t start = esp_timer_get_time();
    int64_t lastFrame = start;
    while (!collector.complete()) {
        const int64_t now = esp_timer_get_time();
        if (now - start > 15000000 ||
            (collector.count() == 0 && now - start > 5000000) ||
            (collector.count() > 0 && now - lastFrame > 3000000)) return false;
        uint8_t d[8];
        int result = e2Poll(d, 10, baseline);
        if (result < 0) return false;
        if (result == 0) continue;
        if (d[0] == 0xE2) {
            if (!collector.feed(CanResponse, 8, d)) return false;
            lastFrame = esp_timer_get_time();
        } else if (e2Negative(d, 0x31) && d[3] != 0x78) return false;
    }
    // Reject any extra E2 data after the exact paired frame count.
    const int64_t quiet = esp_timer_get_time() + 100000;
    while (esp_timer_get_time() < quiet) {
        uint8_t d[8];
        int result = e2Poll(d, 10, baseline);
        if (result < 0 || (result > 0 && d[0] == 0xE2)) return false;
    }
    return collector.valid() && collector.count() == collector.expected() &&
           e2CountersHealthy(baseline);
}

static void e2Worker(void *) {
    char pin[11];
    memcpy(pin, e2Pin, sizeof(pin));
    memset(e2Pin, 0, sizeof(e2Pin));
    if (!e2LoadersValid()) { setE2State(E2State::Error, "loader_integrity"); goto done; }
    for (int segment = e2Store.next(); segment < e2::Segments; ++segment) {
        if (e2StopRequested.load()) { setE2State(E2State::Stopped); goto done; }
        char before[18] = {}, after[18] = {};
        if (!readVin(before) || !e2TestedVin(before)) {
            setE2State(E2State::Error, "e2_before_vin"); goto done;
        }
        if (!e2Authenticate(pin)) { setE2State(E2State::Error, "e2_auth_failed"); goto done; }
        e2::Collector collector(segment);
        if (!e2UploadAndRead(segment, e2::Loaders[segment], collector)) {
            setE2State(E2State::Error, "e2_frames_or_crc"); goto done;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (!readVin(after) || !e2TestedVin(after)) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            if (!readVin(after) || !e2TestedVin(after)) {
                setE2State(E2State::Error, "e2_after_vin"); goto done;
            }
        }
        if (!e2Store.append(segment, collector.bytes(), collector.length())) {
            setE2State(E2State::Error, "e2_fram_commit"); goto done;
        }
        e2Segment.store(segment + 1);
    }
    if (!e2Store.image(e2Image) || e2Image[0] || e2Image[1] ||
        e2Image[2] != 0x0C || e2Image[3] != 0x01) {
        setE2State(E2State::Error, "e2_image_header"); goto done;
    }
    {
        uint8_t digest[32];
        char hex[65];
        sha256(e2Image, sizeof(e2Image), digest);
        hexDigest(digest, hex);
        portENTER_CRITICAL(&e2Mux);
        memcpy(e2Sha, hex, sizeof(hex));
        portEXIT_CRITICAL(&e2Mux);
    }
    e2Cached.store(false);
    setE2State(E2State::Complete);
done:
    memset(pin, 0, sizeof(pin));
    sessionReady = false;
    vTaskDelete(nullptr);
}

static const char *p2RankPacingName(const p2_app::Status &search) {
    if (search.rank_rmt_idle_ns <= p2_pacing::TurboRmtIdleNs ||
        (!search.pacing_calibrated && search.turbo_profile))
        return "turbo";
    if (search.rank_rmt_idle_ns <= p2_pacing::FastRmtIdleNs)
        return "fast";
    return "safe";
}

static const char *p2BrutePacingName(const p2_app::Status &search) {
    return search.brute_spacing_us <= p2_pacing::TurboCanOnlySpacingUs ? "turbo" :
           search.brute_spacing_us <= p2_pacing::FastCanOnlySpacingUs ? "fast" :
           "safe";
}

static const char *p2PacingName(const p2_app::Status &search) {
    if (search.phase == p2_pacing::BrutePhase)
        return p2BrutePacingName(search);
    if (search.phase < p2_pacing::BrutePhase)
        return p2RankPacingName(search);
    return "safe";
}

static uint32_t p2ActiveSpacingUs(const p2_app::Status &search) {
    if (search.phase == p2_pacing::BrutePhase) return search.brute_spacing_us;
    if (search.phase < p2_pacing::BrutePhase)
        return (!search.pacing_calibrated && search.turbo_profile) ?
                p2_pacing::TurboSpacingUs : search.rank_spacing_us;
    return p2_pacing::SafeSpacingUs;
}

static uint32_t p2ActiveRmtIdleNs(const p2_app::Status &search) {
    if (search.phase == p2_pacing::BrutePhase) return search.brute_rmt_idle_ns;
    if (search.phase < p2_pacing::BrutePhase)
        return (!search.pacing_calibrated && search.turbo_profile) ?
                p2_pacing::TurboRmtIdleNs : search.rank_rmt_idle_ns;
    return p2_pacing::SafeRmtIdleNs;
}

// Append optional identity evidence without disturbing legacy JSON fields.
// The raw 50 96 value is an observed fingerprint, not a verified serial.
static void appendIdentityObservation(char *out, size_t capacity,
                                      const char *op,
                                      const p2_bench::Status &bench) {
    const size_t length = strlen(out);
    if (!length || length >= capacity || out[length - 1] != '}') {
        snprintf(out, capacity,
                 "{\"proto\":1,\"op\":\"%s\",\"state\":\"error\","
                 "\"error\":\"identity_status_overflow\"}", op);
        return;
    }
    const bool candidate = bench.identified && bench.serial_candidate[0];
    const bool repeated = bench.identified &&
            bench.identity_repeat_confirmed &&
            cem_fingerprint::token_valid(bench.identity_fingerprint);
    const auto emit = [&](char *target, size_t bytes) {
        return snprintf(target, bytes,
            ",\"hardwareSerial\":\"\",\"serialCandidate\":\"%s\","
            "\"serialSource\":\"%s\",\"identityFingerprint\":\"%s\","
            "\"identityRepeatConfirmed\":%s,\"identitySource\":\"%s\","
             "\"identityConfidence\":\"%s\","
             "\"identifyExitTxFault\":%s,"
             "\"identifyTransportReleaseFault\":%s}",
            candidate ? bench.serial_candidate : "",
            candidate ? "unverified_50_96" : "none",
            repeated ? bench.identity_fingerprint : "",
            repeated ? "true" : "false",
            repeated ? "unverified_50_96" : "none",
             repeated ? "fingerprint" : "manual",
             bench.identify_exit_tx_fault ? "true" : "false",
             bench.identify_transport_release_fault ? "true" : "false");
    };
    const int needed = emit(nullptr, 0);
    if (needed < 0 || length - 1 + static_cast<size_t>(needed) >= capacity) {
        snprintf(out, capacity,
                 "{\"proto\":1,\"op\":\"%s\",\"state\":\"error\","
                 "\"error\":\"identity_status_overflow\"}", op);
        return;
    }
    emit(out + length - 1, capacity - length + 1);
}

static void buildP2Status(char out[StatusJsonCapacity], const char *op,
                          bool include_live_hex = false) {
    const p2_app::Status search = p2_app::snapshot();
    const p2_bench::Status bench = p2_bench::snapshot();
    const char *p2Error = errorCode[0] ? errorCode : search.error;
    const bool fingerprintCheckpoint = search.checkpoint &&
            cem_fingerprint::token_namespace(search.module);
    const bool fingerprintMatchesLive = fingerprintCheckpoint &&
            bench.identified && bench.identity_repeat_confirmed &&
            bench.part == search.part &&
            strcmp(bench.identity_fingerprint, search.module) == 0;
    const char *identityBindingState = !search.checkpoint ? "none" :
            cem_generated_module::p2(search.module) ?
            "automatic_session_label" :
            !fingerprintCheckpoint ? "manual_unverified" :
            !bench.identified ? "fingerprint_unobserved" :
            fingerprintMatchesLive ? "fingerprint_match" :
            "fingerprint_mismatch_or_unavailable";
    const bool staleCheckpointForLivePart = !search.running &&
            search.checkpoint &&
            ((bench.identified && bench.part != search.part) ||
             (fingerprintCheckpoint && bench.identified &&
              !fingerprintMatchesLive));
    const bool hasPinForLivePart = search.has_pin &&
            !staleCheckpointForLivePart;
    const char *pinOrigin = !hasPinForLivePart ? "none" :
            search.current_session_verified ? "session_result" :
            "saved_checkpoint";
    const char *activeModule = staleCheckpointForLivePart ? "" : search.module;
    const char *state = search.running ?
            (search.stopping ? "stopping" : "searching") :
            hasPinForLivePart ? "found" :
            staleCheckpointForLivePart ? "ready" :
            p2Error[0] || strcmp(search.result, "verification_failed") == 0 ||
            strcmp(search.result, "checkpoint_error") == 0 ? "error" :
            search.checkpoint && search.phase == 4 ? "complete" :
            search.checkpoint && search.phase < 4 ? "resume_required" :
            bench.identified ? "ready" : "waiting_cem";
    const uint32_t part = search.running ||
            (search.checkpoint && !bench.identified) ?
            search.part : bench.part;
    const char *cemType = search.cem_type[0] && part == search.part &&
            (search.running || search.checkpoint) ?
            search.cem_type : bench.identified && bench.part ?
            p2::p2_cem_type_name(bench.part) : search.cem_type;
    if (part != 0 && !cemType[0]) cemType = p2::p2_cem_type_name(part);
    const char *moduleType = part != 0 ? cemType : "CEM-P2";
    const bool activeShuffleConfirmed =
            (search.running || search.checkpoint) &&
            !staleCheckpointForLivePart && search.part != 0 &&
            search.part == part;
    const uint8_t *activeShuffle = activeShuffleConfirmed ? search.shuffle :
            p2::kP2HShuffle.data();
    const uint8_t *savedShuffle = search.checkpoint ?
            search.checkpoint_shuffle : p2::kP2HShuffle.data();
    p2::RankProfile savedRankProfile{};
    p2::Shuffle savedShuffleValue = p2::kP2HShuffle;
    if (search.checkpoint)
        memcpy(savedShuffleValue.data(), search.checkpoint_shuffle,
               savedShuffleValue.size());
    const p2::ConnectionMode currentMode =
            strcmp(connectionModeName(), "obd2") == 0 ?
            p2::ConnectionMode::Obd2 : p2::ConnectionMode::Bench;
    const uint32_t freshProfileFingerprint = p2::checkpoint_fingerprint(
            p2::rank_profile_config(p2::RankProfile::Standard),
            p2::kP2HShuffle, p2::PacingProfile::Safe10ms, currentMode);
    const bool checkpointResumable = search.checkpoint &&
            search.phase < 4 && !staleCheckpointForLivePart &&
            !cem_generated_module::p2(search.module) &&
            (!fingerprintCheckpoint || fingerprintMatchesLive) &&
            strcmp(search.checkpoint_conn_mode, connectionModeName()) == 0 &&
            p2::rank_profile_from_id(search.profile_id, &savedRankProfile) &&
            search.profile_fingerprint == p2::checkpoint_fingerprint(
                    p2::rank_profile_config(savedRankProfile),
                    savedShuffleValue,
                    search.turbo_profile ?
                    p2::PacingProfile::Turbo0us500usIdle :
                    p2::PacingProfile::Safe10ms,
                    currentMode);
    const bool autoResumeRequiresConfirmation = checkpointResumable &&
            !search.running && !hasPinForLivePart && !p2AutoResumeArmed;
    // With no checkpoint for the live module, status advertises the same
    // current standard capability as Identify. A monitor can then display a
    // confirmed profile before Start while an old checkpoint stays distinct.
    const bool offerDefaultProfile = !search.running &&
            (!search.checkpoint || staleCheckpointForLivePart);
    const char *statusProfileId = offerDefaultProfile ?
            p2::kP2ProfileId : search.profile_id;
    p2::RankProfile statusProfile{};
    const unsigned statusSchema =
            p2::rank_profile_from_id(statusProfileId, &statusProfile) &&
            p2::rank_profile_legacy(statusProfile) ?
            p2::kP2LegacyFingerprintSchemaVersion : p2::kP2ProfileSchema;
    const char *statusRankProfile = offerDefaultProfile ?
            "standard" : search.rank_profile;
    const uint32_t statusFingerprint = offerDefaultProfile ?
            freshProfileFingerprint : search.profile_fingerprint;
    const char *searchState = search.running ? "running" :
            hasPinForLivePart ? "verified" :
            P2_SEARCH_EXPERIMENTAL ? "idle" : "blocked";
    const int written = snprintf(out, StatusJsonCapacity,
            "{\"proto\":1,\"op\":\"%s\",\"platform\":\"p2\",\"connMode\":\"%s\","
            "\"platformSelected\":true,\"module\":\"%s\",\"cemType\":\"%s\","
            "\"cemTypeSource\":\"%s\",\"vin\":\"\","
            "\"state\":\"%s\",\"storageReady\":%s,"
            "\"part\":%lu,\"identified\":%s,\"canReady\":%s,"
            "\"rmtReady\":%s,\"programmingMode\":%s,"
            "\"search\":\"%s\",\"searchCoverage\":\"selected-prefix-beam\","
            "\"checkpoint\":%s,\"autoResume\":%s,"
            "\"autoResumeRequiresConfirmation\":%s,\"hasPin\":%s,"
            "\"p2Pacing\":\"%s\",\"brutePacing\":\"%s\",\"rankPacing\":\"%s\","
            "\"pacingRequested\":\"%s\",\"pacingControl\":\"%s\","
            "\"p2SpacingUs\":%lu,\"rmtIdleNs\":%lu,"
            "\"pacingCalibrated\":%s,\"pacingFallbacks\":%lu,"
            "\"moduleLabel\":\"%s\","
            "\"phase\":%u,\"position\":%u,\"round\":%u,"
            "\"lockedMask\":%u,\"activeMask\":%u,\"rankConf\":%u,"
            "\"attempts\":%llu,\"savedAttempts\":%llu,"
            "\"bruteIndex\":%llu,\"bruteTotal\":%llu,"
            "\"rate\":%lu,\"elapsedSec\":%lu,"
            "\"rankRemainingSamples\":%llu,\"rankTotalSamples\":%llu,\"rankRate\":%lu,"
            "\"bruteRate\":%lu,\"expectedBruteRate\":%lu,"
            "\"totalElapsedSec\":%llu,\"elapsedKnown\":%s,"
            "\"result\":\"%s\",\"error\":\"%s\"}",
            op, connectionModeName(), moduleType, cemType,
            search.cem_type_source[0] && search.part == part ?
                search.cem_type_source : part ? "auto" : "unknown",
            state,
            storageReady ? "true" : "false",
            static_cast<unsigned long>(part),
            search.running || bench.identified ? "true" : "false",
            search.running || bench.can_ready ? "true" : "false",
            search.running || bench.rmt_ready ? "true" : "false",
            search.running || bench.programming_mode ? "true" : "false",
            searchState,
            search.checkpoint ? "true" : "false",
            p2AutoResumeArmed && !fingerprintCheckpoint ? "true" : "false",
            autoResumeRequiresConfirmation ? "true" : "false",
             hasPinForLivePart ? "true" : "false",
            p2PacingName(search),
            p2BrutePacingName(search),
            p2RankPacingName(search),
            search.pacing_requested,
            strcmp(search.pacing_requested, "auto") == 0 ? "auto" : "manual",
            static_cast<unsigned long>(p2ActiveSpacingUs(search)),
            static_cast<unsigned long>(p2ActiveRmtIdleNs(search)),
            search.pacing_calibrated ? "true" : "false",
             static_cast<unsigned long>(search.pacing_fallbacks), activeModule,
            search.phase, search.position, search.round,
            static_cast<unsigned>(search.locked_mask),
            static_cast<unsigned>(search.active_mask),
            static_cast<unsigned>(search.rank_conf_pct),
            static_cast<unsigned long long>(search.attempts),
            static_cast<unsigned long long>(search.saved_attempts),
            static_cast<unsigned long long>(search.brute_index),
            static_cast<unsigned long long>(search.brute_total),
            static_cast<unsigned long>(search.rate_per_sec),
            static_cast<unsigned long>(search.elapsed_sec),
            static_cast<unsigned long long>(search.rank_remaining_samples),
            static_cast<unsigned long long>(search.rank_total_samples),
            static_cast<unsigned long>(search.rank_rate_per_sec),
            static_cast<unsigned long>(search.brute_rate_per_sec),
            static_cast<unsigned long>(search.expected_brute_rate_per_sec),
            static_cast<unsigned long long>(search.total_elapsed_sec),
            search.elapsed_known ? "true" : "false",
            search.result, p2Error);
    if (written < 0 || written >= static_cast<int>(StatusJsonCapacity)) {
        snprintf(out, StatusJsonCapacity,
                "{\"proto\":1,\"op\":\"%s\",\"platform\":\"p2\",\"connMode\":\"%s\","
                "\"platformSelected\":true,\"module\":\"%s\",\"cemType\":\"%s\",\"vin\":\"\","
                "\"state\":\"%s\",\"storageReady\":%s,"
                "\"part\":%lu,\"identified\":%s,\"canReady\":%s,"
                "\"rmtReady\":%s,\"programmingMode\":%s,"
                "\"search\":\"%s\",\"searchCoverage\":\"selected-prefix-beam\","
                "\"checkpoint\":%s,\"autoResume\":%s,"
                "\"autoResumeRequiresConfirmation\":%s,"
                "\"hasPin\":%s,\"p2Pacing\":\"%s\",\"brutePacing\":\"%s\",\"rankPacing\":\"%s\","
                "\"pacingRequested\":\"%s\",\"pacingControl\":\"%s\","
                "\"p2SpacingUs\":%lu,\"rmtIdleNs\":%lu,"
                "\"pacingCalibrated\":%s,\"pacingFallbacks\":%lu,"
                "\"moduleLabel\":\"%s\",\"phase\":%u,"
                "\"position\":%u,\"round\":%u,"
                "\"lockedMask\":%u,\"activeMask\":%u,\"rankConf\":%u,"
                "\"attempts\":%llu,"
                "\"savedAttempts\":%llu,"
                "\"bruteIndex\":%llu,\"bruteTotal\":%llu,"
                "\"rate\":%lu,\"elapsedSec\":%lu,"
                "\"rankRemainingSamples\":%llu,\"rankTotalSamples\":%llu,\"rankRate\":%lu,"
                "\"bruteRate\":%lu,\"expectedBruteRate\":%lu,"
                "\"totalElapsedSec\":%llu,\"elapsedKnown\":%s,"
                "\"result\":\"%s\",\"error\":\"%s\"}",
                op, connectionModeName(), moduleType, cemType, state,
                storageReady ? "true" : "false",
                static_cast<unsigned long>(part),
                search.running || bench.identified ? "true" : "false",
                search.running || bench.can_ready ? "true" : "false",
                search.running || bench.rmt_ready ? "true" : "false",
                search.running || bench.programming_mode ? "true" : "false",
                searchState,
                search.checkpoint ? "true" : "false",
                p2AutoResumeArmed && !fingerprintCheckpoint ? "true" : "false",
                autoResumeRequiresConfirmation ? "true" : "false",
                hasPinForLivePart ? "true" : "false",
                p2PacingName(search),
                p2BrutePacingName(search),
                p2RankPacingName(search),
                search.pacing_requested,
                strcmp(search.pacing_requested, "auto") == 0 ? "auto" : "manual",
                static_cast<unsigned long>(p2ActiveSpacingUs(search)),
                static_cast<unsigned long>(p2ActiveRmtIdleNs(search)),
                search.pacing_calibrated ? "true" : "false",
                static_cast<unsigned long>(search.pacing_fallbacks), activeModule,
                search.phase, search.position, search.round,
                static_cast<unsigned>(search.locked_mask),
                static_cast<unsigned>(search.active_mask),
                static_cast<unsigned>(search.rank_conf_pct),
                static_cast<unsigned long long>(search.attempts),
                static_cast<unsigned long long>(search.saved_attempts),
                static_cast<unsigned long long>(search.brute_index),
                static_cast<unsigned long long>(search.brute_total),
                static_cast<unsigned long>(search.rate_per_sec),
                static_cast<unsigned long>(search.elapsed_sec),
                static_cast<unsigned long long>(search.rank_remaining_samples),
                static_cast<unsigned long long>(search.rank_total_samples),
                static_cast<unsigned long>(search.rank_rate_per_sec),
                static_cast<unsigned long>(search.brute_rate_per_sec),
                static_cast<unsigned long>(search.expected_brute_rate_per_sec),
                static_cast<unsigned long long>(search.total_elapsed_sec),
                search.elapsed_known ? "true" : "false",
                search.result, p2Error);
    }
    // Keep the established schema and append the confirmed session identity.
    // A legacy checkpoint has empty profile fields and is visibly distinct.
    const size_t metadata_length = strlen(out);
    if (metadata_length > 0 && out[metadata_length - 1] == '}') {
        const size_t capacity = StatusJsonCapacity - metadata_length + 1;
        const int extra = snprintf(out + metadata_length - 1, capacity,
                ",\"moduleId\":\"%s\",\"sessionId\":%lu,"
                "\"profileId\":\"%s\",\"profileFingerprint\":%lu,"
                "\"profileSchema\":%u,\"checkpointResumable\":%s,"
                "\"identityBindingState\":\"%s\","
                "\"liveIdentityConfirmed\":%s,\"pinOrigin\":\"%s\","
                "\"pinCurrentAuthorizationVerified\":%s,"
                "\"freshProfileId\":\"%s\",\"freshProfileSchema\":%u,"
                "\"freshProfileFingerprint\":%lu,"
                "\"rankProfile\":\"%s\",\"rankDepth\":%u,"
                "\"beamCount\":%u,\"fallbackReason\":\"%s\","
                "\"checkpointConnMode\":\"%s\","
                "\"checkpointPart\":%lu,\"checkpointModule\":\"%s\","
                "\"checkpointSessionId\":%lu,"
                "\"p2Shuffle\":[%u,%u,%u,%u,%u,%u],"
                "\"shuffleSource\":\"%s\","
                "\"checkpointShuffle\":[%u,%u,%u,%u,%u,%u],"
                "\"checkpointShuffleSource\":\"%s\","
                "\"releaseVerified\":%s,\"releaseFault\":%s,"
                "\"exitTxFault\":%s,\"transportReleaseChecked\":%s,"
                "\"transportReleased\":%s}",
                activeModule,
                static_cast<unsigned long>(staleCheckpointForLivePart ? 0 :
                    search.session_id),
                statusProfileId,
                static_cast<unsigned long>(statusFingerprint),
                statusSchema,
                checkpointResumable ? "true" : "false",
                identityBindingState,
                fingerprintMatchesLive ? "true" : "false",
                pinOrigin,
                hasPinForLivePart && search.current_session_verified ?
                    "true" : "false",
                p2::kP2ProfileId,
                static_cast<unsigned>(p2::kP2ProfileSchema),
                static_cast<unsigned long>(freshProfileFingerprint),
                statusRankProfile,
                static_cast<unsigned>(staleCheckpointForLivePart ?
                    0 : search.rank_depth),
                static_cast<unsigned>(staleCheckpointForLivePart ?
                    0 : search.beam_count),
                staleCheckpointForLivePart ? "" : search.fallback_reason,
                search.checkpoint ? search.checkpoint_conn_mode : "",
                static_cast<unsigned long>(search.checkpoint ?
                    search.part : 0),
                search.checkpoint ? search.module : "",
                static_cast<unsigned long>(search.checkpoint ?
                    search.session_id : 0),
                static_cast<unsigned>(activeShuffle[0]),
                static_cast<unsigned>(activeShuffle[1]),
                static_cast<unsigned>(activeShuffle[2]),
                static_cast<unsigned>(activeShuffle[3]),
                static_cast<unsigned>(activeShuffle[4]),
                static_cast<unsigned>(activeShuffle[5]),
                activeShuffleConfirmed && search.manual_shuffle ?
                    "manual" : "default",
                static_cast<unsigned>(savedShuffle[0]),
                static_cast<unsigned>(savedShuffle[1]),
                static_cast<unsigned>(savedShuffle[2]),
                static_cast<unsigned>(savedShuffle[3]),
                static_cast<unsigned>(savedShuffle[4]),
                static_cast<unsigned>(savedShuffle[5]),
                search.checkpoint && search.checkpoint_manual_shuffle ?
                    "manual" : "default",
                search.release_verified && !staleCheckpointForLivePart ?
                    "true" : "false",
                search.release_fault ? "true" : "false",
                search.exit_tx_fault ? "true" : "false",
                search.transport_release_checked ? "true" : "false",
                search.transport_released ? "true" : "false");
        if (extra < 0 || static_cast<size_t>(extra) >= capacity) {
            snprintf(out, StatusJsonCapacity,
                    "{\"proto\":1,\"op\":\"p2status\","
                    "\"error\":\"p2_status_overflow\"}");
        }
    }
    if (include_live_hex) {
        char hex[13] = {};
        static constexpr char digits[] = "0123456789ABCDEF";
        const uint8_t visible = search.locked_mask | search.active_mask;
        for (unsigned i = 0; i < 6; ++i) {
            const uint8_t b = visible & (1u << i) ? search.display_pin[i] : 0;
            hex[2 * i] = digits[b >> 4];
            hex[2 * i + 1] = digits[b & 15];
        }
        const size_t length = strlen(out);
        if (length > 0 && out[length - 1] == '}' &&
            length + sizeof("\"liveHex\":\"0123456789AB\"") < StatusJsonCapacity) {
            snprintf(out + length - 1, StatusJsonCapacity - length + 1,
                     ",\"liveHex\":\"%s\"}", hex);
        }
    }
    appendIdentityObservation(out, StatusJsonCapacity, op, bench);
}

static void buildP1AltStatus(char out[StatusJsonCapacity], const char *op,
                             bool include_live_hex = false) {
    p1_status_json::AltStatusContext ctx{};
    ctx.direct_depth_session_id = p1DirectDepthSessionId;
    ctx.session_pin_verified = p1SessionPinVerified;
    ctx.session_part = p1SessionPart;
    ctx.session_identity_fingerprint = p1SessionIdentityFingerprint;
    ctx.session_current_positive = p1SessionCurrentPositive;
    ctx.session_module = p1SessionModule;
    ctx.session_pin = p1SessionPin;
    ctx.observed_mcu_part = p1ObservedMcuPart;
    ctx.observed_mcu_id = p1ObservedMcuId;
    ctx.pending_shuffle_manual = p1PendingShuffleManual;
    ctx.pending_shuffle_part = p1PendingShufflePart;
    ctx.pending_shuffle = p1PendingShuffle;
    ctx.is_unlocked = unlocked();
    ctx.dump_kind = p1Transfer ? (p1Transfer->kind() == p1_transfer::Kind::Flash ? "flash" : "eeprom") : "";
    ctx.dump_offset = p1Transfer ? p1Transfer->offset() : 0;
    ctx.dump_total = p1Transfer ? p1Transfer->total() : 0;
    ctx.error_code = errorCode;
    ctx.conn_mode_name = connectionModeName();
    ctx.append_identity = &appendIdentityObservation;
    p1_status_json::build_alt_status(out, op, include_live_hex, ctx);
}

static void appendP1DepthDiscovery(char out[StatusJsonCapacity]) {
    const bool others_idle = p1_app::worker_idle() && p1_alt_app::worker_idle() &&
        p2_app::worker_idle() && !running &&
        !p1_rank_validation::running() && !p1_adapt::running() &&
        !p1_prefix_sweep::running() && !p1_pace_pilot::running() &&
        !p1_all100_rank::running();
    p1_status_json::append_depth_discovery(out, p1DirectDepthSessionId, others_idle);
}

static void buildStatus(char out[StatusJsonCapacity], const char *op,
                        bool include_live_hex = false) {
    if (platform == Platform::P2 && platformPersisted) {
        buildP2Status(out, op, include_live_hex);
        return;
    }
    if (platform == Platform::P1 && platformPersisted) {
        buildP1AltStatus(out, op, include_live_hex);
        return;
    }
    if (!running) p3RateSessionActive = false;
    const bool missingFoundPin = current && current->state == State::Found &&
            !hasAcceptedPin(current->vin);
    const Record *mainRecord = cem::validVin(currentVin) ?
            journal.find(currentVin) : nullptr;
    const Record *testRecord = retestStorageReady && cem::validVin(currentVin) ?
            retestJournal.find(currentVin) : nullptr;
    // This reports the firmware's existing E2 profile gate to clients. The
    // e2start command still performs a fresh VIN read before any transfer.
    const bool e2Supported = p3Armed() && storageReady && canReady &&
            mainRecord && mainRecord->state == State::Found &&
            e2TestedVin(currentVin) &&
            hasAcceptedPin(currentVin);
    char pendingPin[11] = {};
    const bool missingPendingPin = !retestActive && current &&
            current->state == State::PendingConfirm &&
            !loadCredential(current->vin, 'p', pendingPin);
    const State state = !storageReady || missingFoundPin || missingPendingPin ? State::Error :
                        current ? current->state :
                        cem::validVin(currentVin) ? State::Ready : State::WaitingVin;
    const int64_t last = current && current->last != cem::NoIndex ?
            static_cast<int64_t>(current->last) : -1;
    const int64_t inFlight = current && current->inFlight != cem::NoIndex ?
            static_cast<int64_t>(current->inFlight) : -1;
    const uint64_t totalElapsedSec = p3TotalElapsedUs() / 1000000u;
    const uint64_t sessionElapsedSec = p3ElapsedStartedUs &&
            esp_timer_get_time() > p3ElapsedStartedUs ?
            static_cast<uint64_t>(esp_timer_get_time() -
                                  p3ElapsedStartedUs) / 1000000u : 0;
    const int written = snprintf(out, StatusJsonCapacity,
            "{\"proto\":1,\"op\":\"%s\",\"vin\":\"%s\",\"state\":\"%s\","
            "\"next\":%lu,\"last\":%lld,\"inFlight\":%lld,\"hasPin\":%s,"
            "\"pinMasked\":\"**********\",\"armed\":%s,\"e2Supported\":%s,"
            "\"p3VerifySavedCapable\":true,"
            "\"storageReady\":%s,\"platform\":\"%s\",\"connMode\":\"%s\","
            "\"platformSelected\":%s,\"mode\":\"%s\","
            "\"modeRequested\":\"%s\",\"p3PacingRequested\":\"%s\","
            "\"turboCapable\":%s,"
            "\"p3RetestCapable\":%s,\"retestActive\":%s,"
            "\"retestNext\":%lu,\"retestDurableNext\":%lu,"
            "\"mainNext\":%lu,"
            "\"checkpointWindow\":%u,\"durableNext\":%lu,"
            "\"replayCount\":%lu,\"replayMax\":%u,\"i2cHz\":%u,"
            "\"p3Rate\":%lu,\"totalSpace\":%lu,"
            "\"elapsedSec\":%llu,\"totalElapsedSec\":%llu,"
            "\"elapsedKnown\":%s,"
            "\"batchFrames\":2,\"p3PerfWindow\":%lu,"
            "\"p3TxFailed\":%lu,\"p3RxMissed\":%lu,\"p3RxOverrun\":%lu,"
            "\"error\":\"%s\"}",
            op, cem::validVin(currentVin) ? currentVin : "",
            cem::stateName(state), static_cast<unsigned long>(current ? current->next : 0),
            static_cast<long long>(last), static_cast<long long>(inFlight),
            hasAcceptedPin(currentVin) ? "true" : "false",
            p3Armed() ? "true" : "false", e2Supported ? "true" : "false",
            storageReady ? "true" : "false",
            platformName(platform), connectionModeName(),
            platformPersisted ? "true" : "false",
            cem::modeName(searchMode), cem::modeName(searchMode),
            cem::p3PacingName(p3PacingRequested),
            platform == Platform::P3 ? "true" : "false",
            platform == Platform::P3 && retestStorageReady &&
                retestMarker.ready() ? "true" : "false",
            retestActive ? "true" : "false",
            static_cast<unsigned long>(testRecord ? testRecord->next : 0u),
            static_cast<unsigned long>(testRecord ?
                retestJournal.durableNext(*testRecord) : 0u),
            static_cast<unsigned long>(mainRecord ? mainRecord->next : 0u),
            static_cast<unsigned>(platform == Platform::P3 ?
                cem::checkpointWindow(searchMode) : 1u),
            static_cast<unsigned long>(current && storageReady ?
                activeJournal->durableNext(*current) : 0u),
            static_cast<unsigned long>(replayCountBoot),
            static_cast<unsigned>(platform == Platform::P3 ?
                cem::checkpointWindow(searchMode) : 1u),
            CEM_I2C_HZ,
            static_cast<unsigned long>(running ?
                p3RollingRate.rate(esp_timer_get_time()) : 0u),
            static_cast<unsigned long>(CEM_CANDIDATE_LIMIT),
            static_cast<unsigned long long>(sessionElapsedSec),
            static_cast<unsigned long long>(totalElapsedSec),
            p3ElapsedKnown ? "true" : "false",
            static_cast<unsigned long>(p3PerfWindowNumber),
            static_cast<unsigned long>(p3PerfLast.txFailed),
            static_cast<unsigned long>(p3PerfLast.rxMissed),
            static_cast<unsigned long>(p3PerfLast.rxOverrun),
            !storageReady ? "fram_unready" :
            missingFoundPin ? "pin_record_missing" :
            missingPendingPin ? "pending_pin_missing" :
            !platformPersisted && armed ? "migration_rearm_required" :
            platform == Platform::P2 ? "p2_not_implemented" : errorCode);
    if (written < 0 || written >= static_cast<int>(StatusJsonCapacity))
        snprintf(out, StatusJsonCapacity,
                "{\"proto\":1,\"op\":\"%s\",\"state\":\"error\","
                "\"platform\":\"%s\",\"connMode\":\"%s\",\"platformSelected\":%s,"
                "\"e2Supported\":%s,"
                "\"mode\":\"%s\",\"modeRequested\":\"%s\","
                "\"p3PacingRequested\":\"%s\","
                "\"turboCapable\":%s,\"checkpointWindow\":%u,"
                "\"i2cHz\":%u,\"error\":\"status_overflow\"}",
                op, platformName(platform), connectionModeName(),
                platformPersisted ? "true" : "false",
                e2Supported ? "true" : "false",
                cem::modeName(searchMode), cem::modeName(searchMode),
                cem::p3PacingName(p3PacingRequested),
                platform == Platform::P3 ? "true" : "false",
                static_cast<unsigned>(platform == Platform::P3 ?
                    cem::checkpointWindow(searchMode) : 1u), CEM_I2C_HZ);
}

static void buildP3Perf(char out[512]) {
    const uint32_t n = p3PerfLast.count;
    snprintf(out, 512,
            "{\"proto\":1,\"op\":\"p3perf\",\"platform\":\"p3\","
            "\"window\":%lu,\"samples\":%lu,\"pendingSamples\":%lu,"
            "\"attemptsPerSecond\":%lu,\"batchFrames\":2,"
            "\"seedTxUs\":%llu,\"seedRxUs\":%llu,"
            "\"framUs\":%llu,\"keyTxUs\":%llu,"
            "\"keyRxUs\":%llu,\"attemptUs\":%llu,"
            "\"txFailed\":%lu,\"rxMissed\":%lu,\"rxOverrun\":%lu}",
            static_cast<unsigned long>(p3PerfWindowNumber),
            static_cast<unsigned long>(n),
            static_cast<unsigned long>(p3PerfCurrent.count),
            static_cast<unsigned long>(p3PerfLastRate),
            static_cast<unsigned long long>(n ? p3PerfLast.seedTxUs / n : 0),
            static_cast<unsigned long long>(n ? p3PerfLast.seedRxUs / n : 0),
            static_cast<unsigned long long>(n ? p3PerfLast.framUs / n : 0),
            static_cast<unsigned long long>(n ? p3PerfLast.keyTxUs / n : 0),
            static_cast<unsigned long long>(n ? p3PerfLast.keyRxUs / n : 0),
            static_cast<unsigned long long>(n ? p3PerfLast.totalUs / n : 0),
            static_cast<unsigned long>(p3PerfLast.txFailed),
            static_cast<unsigned long>(p3PerfLast.rxMissed),
            static_cast<unsigned long>(p3PerfLast.rxOverrun));
}

static void buildList(char out[256], int index) {
    const size_t total = storageReady ? journal.count() : 0;
    const Record *r = index >= 0 ? journal.at(static_cast<size_t>(index)) : nullptr;
    if (!r) {
        snprintf(out, 256,
                "{\"proto\":1,\"op\":\"list\",\"platform\":\"p3\",\"i\":%d,\"total\":%u,"
                "\"error\":\"no_record\"}", index, static_cast<unsigned>(total));
        return;
    }
    const int64_t last = r->last == cem::NoIndex ? -1 : static_cast<int64_t>(r->last);
    const int64_t inFlight = r->inFlight == cem::NoIndex ? -1 : static_cast<int64_t>(r->inFlight);
    char pendingPin[11] = {};
    const bool missingPin = (r->state == State::Found &&
            !hasAcceptedPin(r->vin)) ||
            (r->state == State::PendingConfirm &&
             !loadCredential(r->vin, 'p', pendingPin));
    snprintf(out, 256,
            "{\"proto\":1,\"op\":\"list\",\"platform\":\"p3\",\"i\":%d,\"total\":%u,"
            "\"vin\":\"%s\",\"state\":\"%s\",\"next\":%lu,"
            "\"last\":%lld,\"inFlight\":%lld,\"hasPin\":%s,"
            "\"pinMasked\":\"**********\"}",
            index, static_cast<unsigned>(total), r->vin,
            missingPin ? "error" : cem::stateName(r->state),
            static_cast<unsigned long>(r->next), static_cast<long long>(last),
            static_cast<long long>(inFlight), hasAcceptedPin(r->vin) ? "true" : "false");
}

static bool formatStorage() {
    const uint8_t blank[28] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    storageReady = false;
    running = false;
    current = nullptr;
    p3ElapsedVin[0] = 0;
    p3ElapsedBaseUs = 0;
    p3ElapsedStartedUs = 0;
    p3ElapsedKnown = false;
    for (uint16_t address = 0; address < cem::Journal::UsedBytes;
         address += sizeof(blank)) {
        size_t length = cem::Journal::UsedBytes - address;
        if (length > sizeof(blank)) length = sizeof(blank);
        if (!fram.write(address, blank, length)) {
            setError("fram_format_failed");
            return false;
        }
    }
    uint8_t erased[128];
    memset(erased, 0xFF, sizeof(erased));
    if (!fram.write(e2::Store::MetaA, erased, sizeof(erased)) ||
        !fram.write(e2::Store::MetaB, erased, sizeof(erased)) ||
        !e2Store.load()) {
        setError("e2_format_failed"); return false;
    }
    portENTER_CRITICAL(&e2Mux);
    memset(e2Vin, 0, sizeof(e2Vin));
    memset(e2Sha, 0, sizeof(e2Sha));
    memset(e2Error, 0, sizeof(e2Error));
    portEXIT_CRITICAL(&e2Mux);
    e2Segment.store(0);
    e2Cached.store(false);
    e2State.store(E2State::Idle);
    if (nvs_erase_all(pinsNvs) != ESP_OK || nvs_commit(pinsNvs) != ESP_OK ||
        !setArmed(false)) {
        setError("pin_erase_failed");
        return false;
    }
    storageReady = journal.load();
    if (!storageReady) { setError("fram_verify_failed"); return false; }
    setError("");
    return true;
}

static bool sendBleChunks(uint16_t connection, const char *json);
static void publicSnapshot(const char *json);
static bool secureBle(uint16_t connection);

static bool writeUsbAll(const char *data, size_t length) {
    size_t sent = 0;
    int stalls = 0;
    // The native USB TX ring is 1024 bytes. A complete JSON line can be
    // longer than that; asking the driver to enqueue it in one call may
    // return zero and silently discard the whole response.
    while (sent < length && stalls < 8) {
        const size_t remaining = length - sent;
        const size_t chunk = remaining < 256 ? remaining : 256;
        const int n = usb_serial_jtag_write_bytes(data + sent, chunk,
                                                  pdMS_TO_TICKS(100));
        if (n > 0) {
            sent += static_cast<size_t>(n);
            stalls = 0;
        } else ++stalls;
    }
    return sent == length;
}

static bool writeFtdiAll(const char *data, size_t length) {
    return uart_write_bytes(UART_NUM_0, data, length) == static_cast<int>(length);
}

static const char *withGuardrailMetadata(const char *json,
                                        char out[StatusJsonCapacity],
                                        size_t output_capacity = StatusJsonCapacity) {
    p1_status_json::GuardrailContext ctx{};
    ctx.platform = platform;
    ctx.p1_pending_shuffle_manual = p1PendingShuffleManual;
    ctx.p1_pending_shuffle_part = p1PendingShufflePart;
    ctx.p1_pending_shuffle = p1PendingShuffle;
    ctx.p1_session_pin_verified = p1SessionPinVerified;
    ctx.p1_session_part = p1SessionPart;
    ctx.p1_observed_mcu_part = p1ObservedMcuPart;
    ctx.current_vin = currentVin;
    ctx.p3_pacing_requested = p3PacingRequested;
    ctx.search_mode = searchMode;
    ctx.conn_mode_name = connectionModeName();
    ctx.p2_active_pacing_name = p2PacingName(p2_app::snapshot());
    ctx.elf_sha256_prefix = esp_app_get_elf_sha256_str();
    return p1_status_json::with_guardrail_metadata(json, out, output_capacity, ctx);
}

static void respond(const Command &command, const char *json, bool sensitive = false) {
    static char enriched[StatusJsonCapacity];
    json = withGuardrailMetadata(json, enriched,
        command.origin == Origin::Usb ? StatusJsonCapacity :
                                        BleStatusJsonCapacity);
    // Native-USB live PIN bytes must never enter the unauthenticated GATT
    // snapshot, even if a caller forgets to mark the response sensitive.
    if (!sensitive && !strstr(json, "\"liveHex\"")) publicSnapshot(json);
    if (command.origin == Origin::Usb) {
        if (writeUsbAll(json, strlen(json))) writeUsbAll("\n", 1);
    } else if (command.origin == Origin::Ftdi) {
        if (writeFtdiAll(json, strlen(json))) writeFtdiAll("\n", 1);
    } else if (bleSubscribed.load() &&
               bleConnection.load() == command.connection &&
               (!sensitive || secureBle(command.connection))) {
        if (!sendBleChunks(command.connection, json)) setError("ble_send_failed");
    }
}

static void respondError(const Command &command, const char *op,
                         const char *error) {
    char response[512];
    snprintf(response, sizeof(response),
            "{\"proto\":1,\"op\":\"%s\",\"error\":\"%s\"}", op, error);
    respond(command, response);
}

static const Command *activeCatchCommand = nullptr;

static void emitP2CatchProgress(const char *state, uint32_t remaining_ms,
                                uint32_t part) {
    char line[192];
    const int n = snprintf(line, sizeof(line),
            "{\"proto\":1,\"op\":\"p2catch\",\"state\":\"%s\","
            "\"remainingMs\":%lu,\"windowMs\":30000,\"part\":%lu}\n",
            state, static_cast<unsigned long>(remaining_ms),
            static_cast<unsigned long>(part));
    if (n <= 0 || n >= static_cast<int>(sizeof(line))) return;
    // Auto-resume has no command to reply to, but a connected USB monitor
    // still receives the same progress events during its catch window.
    usb_serial_jtag_write_bytes(line, static_cast<size_t>(n), 0);
    if (activeCatchCommand && activeCatchCommand->origin == Origin::Ftdi)
        writeFtdiAll(line, static_cast<size_t>(n));
}

struct P2CatchProgressScope {
    explicit P2CatchProgressScope(const Command &command) {
        if (command.origin == Origin::Usb || command.origin == Origin::Ftdi) {
            activeCatchCommand = &command;
            p2_bench::set_catch_progress_callback(emitP2CatchProgress);
        }
    }
    ~P2CatchProgressScope() {
        p2_bench::set_catch_progress_callback(nullptr);
        activeCatchCommand = nullptr;
    }
};

static void emitP1CatchProgress(const char *state, uint32_t remaining_ms,
                                uint32_t part) {
    char line[192];
    const int n = snprintf(line, sizeof(line),
            "{\"proto\":1,\"op\":\"p1catch\",\"state\":\"%s\","
            "\"remainingMs\":%lu,\"windowMs\":30000,\"part\":%lu}\n",
            state, static_cast<unsigned long>(remaining_ms),
            static_cast<unsigned long>(part));
    if (n <= 0 || n >= static_cast<int>(sizeof(line))) return;
    writeUsbAll(line, static_cast<size_t>(n));
    if (activeCatchCommand && activeCatchCommand->origin == Origin::Ftdi)
        writeFtdiAll(line, static_cast<size_t>(n));
}

struct P1CatchProgressScope {
    explicit P1CatchProgressScope(const Command &command) {
        if (command.origin == Origin::Usb || command.origin == Origin::Ftdi) {
            activeCatchCommand = &command;
            p1_bench::set_catch_progress_callback(emitP1CatchProgress);
        }
    }
    ~P1CatchProgressScope() {
        p1_bench::set_catch_progress_callback(nullptr);
        activeCatchCommand = nullptr;
    }
};

static void respondP3Retest(const Command &command) {
    if (command.origin != Origin::Usb) {
        respondError(command, "p3retest", "usb_required"); return;
    }
    if (!parseSameVinConfirmation(command.json)) {
        respondError(command, "p3retest", "same_vin_confirmation_required");
        return;
    }
    if (!p3Armed() || !storageReady ||
        !retestMarker.ready() || !canReady || running ||
        e2State.load() == E2State::Running || p2_app::snapshot().running) {
        respondError(command, "p3retest", "not_ready"); return;
    }
    char observed[18] = {};
    if (!readVin(observed) || !cem::validVin(observed)) {
        respondError(command, "p3retest", "vin_unreadable"); return;
    }
    if (!journal.find(observed) || !hasAcceptedPin(observed)) {
        respondError(command, "p3retest", "no_saved_pin_for_vin");
        return;
    }
    if (retestMarker.active() && strcmp(retestMarker.vin(), observed) != 0) {
        respondError(command, "p3retest", "active_retest_vin_mismatch");
        return;
    }
    if (!retestStorageReady && !retestMarker.active()) {
        // Only after a fresh VIN and accepted credential check may an
        // explicit same-CEM request repair a torn first scratch allocation.
        retestStorageReady = retestJournal.load();
        if (!retestStorageReady &&
            retestWindow.repairTornFirstAllocation())
            retestStorageReady = retestJournal.load();
    }
    if (!retestStorageReady) {
        respondError(command, "p3retest", "scratch_storage_unready");
        return;
    }
    Record *test = retestJournal.find(observed);
    if (!test) {
        Record created;
        if (!retestJournal.create(observed, created)) {
            respondError(command, "p3retest", "scratch_record_unavailable");
            return;
        }
        test = retestJournal.find(observed);
    }
    if (!test) {
        respondError(command, "p3retest", "scratch_record_missing");
        return;
    }
    Record reset = *test;
    reset.state = State::Searching;
    reset.next = 0;
    reset.last = cem::NoIndex;
    reset.inFlight = cem::NoIndex;
    reset.replayUsed = false;
    reset.error = 0;
    if (!retestJournal.commit(reset)) {
        retestStorageReady = retestJournal.load();
        const bool inhibited = !retestMarker.active() || setArmed(false);
        if (!inhibited) { armed = false; probeRequested = false; }
        respondError(command, "p3retest", inhibited ?
                "scratch_commit_failed" : "scratch_commit_and_disarm_failed");
        return;
    }
    // Commit the VIN-bound active marker only after the scratch checkpoint
    // is valid. A power cut before this point leaves the main search idle.
    if (!retestMarker.set(observed, true)) {
        // A readback can fail after CRC was committed. Resolve the durable
        // marker before deciding whether the test was activated.
        if (!retestMarker.load() || !retestMarker.active() ||
            strcmp(retestMarker.vin(), observed) != 0) {
            // If FRAM is unreadable after a possibly committed marker, a
            // durable NVS disarm inhibits surprise auto-resume on reboot.
            const bool inhibited = setArmed(false);
            if (!inhibited) { armed = false; probeRequested = false; }
            respondError(command, "p3retest", inhibited ?
                    "scratch_marker_failed" :
                    "scratch_marker_and_disarm_failed");
            return;
        }
    }
    retestActive = true;
    activeJournal = &retestJournal;
    memcpy(currentVin, observed, sizeof(currentVin));
    current = retestJournal.find(observed);
    running = false;
    if (current && !resetP3Elapsed()) {
        respondError(command, "p3retest", "p3_elapsed_save_failed"); return;
    }
    running = current != nullptr;
    replayRequested = false;
    confirmRequested = false;
    sessionReady = false;
    probeRequested = false;
    clearP3Prefetch();
    setError(running ? "" : "scratch_record_missing");
    char response[StatusJsonCapacity];
    buildStatus(response, "p3retest");
    respond(command, response);
}

static void respondP3Restore(const Command &command) {
    if (command.origin != Origin::Usb) {
        respondError(command, "p3restore", "usb_required"); return;
    }
    if (!retestActive || !retestMarker.active() ||
        !retestMarker.ready() || !storageReady || !retestStorageReady) {
        respondError(command, "p3restore", "no_active_retest");
        return;
    }
    // Persist a non-running scratch state before deactivating the marker.
    // If power cuts during marker deactivation, the prior Active marker
    // then points at a stopped/error record and cannot resume a search.
    running = false;
    sessionReady = false;
    confirmRequested = false;
    clearP3Prefetch();
    if (!current) {
        respondError(command, "p3restore", "scratch_record_missing");
        return;
    }
    if (current->state == State::Searching ||
        current->state == State::InFlight ||
        current->state == State::Uncertain ||
        current->state == State::PendingConfirm) {
        Record stopped = *current;
        stopped.state = current->state == State::Searching ?
                State::Stopped : State::Error;
        stopped.error = 0;
        if (stopped.state == State::Stopped)
            stopped.inFlight = cem::NoIndex;
        if (!saveRecord(stopped)) {
            finishP3Elapsed();
            const bool inhibited = setArmed(false);
            if (!inhibited) { armed = false; probeRequested = false; }
            respondError(command, "p3restore", inhibited ?
                    "scratch_stop_failed" :
                    "scratch_stop_and_disarm_failed");
            return;
        }
    }
    finishP3Elapsed();
    if (!retestMarker.set(retestMarker.vin(), false)) {
        if (!retestMarker.load() || retestMarker.active()) {
            const bool inhibited = setArmed(false);
            if (!inhibited) { armed = false; probeRequested = false; }
            respondError(command, "p3restore", inhibited ?
                    "scratch_marker_failed" :
                    "scratch_marker_and_disarm_failed");
            return;
        }
    }
    retestActive = false;
    activeJournal = &journal;
    current = cem::validVin(currentVin) ? journal.find(currentVin) : nullptr;
    loadP3Elapsed(currentVin, current);
    replayRequested = false;
    confirmRequested = false;
    sessionReady = false;
    probeRequested = false;
    clearP3Prefetch();
    setError(current && hasAcceptedPin(currentVin) &&
            current->state != State::Found ?
            "saved_pin_checkpoint_review" : "");
    char response[StatusJsonCapacity];
    buildStatus(response, "p3restore");
    respond(command, response);
}

// Explicit, bounded verification of an already accepted NVS credential.
// It never changes the P3 FRAM journal, NVS credential, or search state.
static void respondP3VerifySaved(const Command &command) {
    if (command.origin != Origin::Usb) {
        respondError(command, "p3verify_saved", "usb_required"); return;
    }
    if (!p3Armed() || !storageReady || !canReady || running || retestActive ||
        e2State.load() == E2State::Running || !current ||
        !cem::validVin(currentVin)) {
        respondError(command, "p3verify_saved", "not_ready"); return;
    }
    char savedPin[11] = {};
    if (!loadCredential(currentVin, 'a', savedPin)) {
        respondError(command, "p3verify_saved", "no_saved_credential"); return;
    }
    char observed[18] = {};
    if (!readVin(observed) || strcmp(observed, currentVin) != 0) {
        respondError(command, "p3verify_saved", "vin_mismatch_or_unreadable");
        return;
    }
    uint8_t pin[5] = {}, seed[3] = {}, key[3] = {};
    if (!cem::decimalPinBytes(savedPin, pin)) {
        respondError(command, "p3verify_saved", "credential_invalid"); return;
    }
    sessionReady = false;
    Reply seedReply = requestSeed(seed);
    if (seedReply.kind != SecurityReply::Positive) {
        respondError(command, "p3verify_saved", "seed_failed"); return;
    }
    if (seed[0] == 0 && seed[1] == 0 && seed[2] == 0) {
        respondError(command, "p3verify_saved", "already_unlocked"); return;
    }
    cem::p3Hash(seed, pin, key);
    const Reply keyReply = sendKey(key);
    sessionReady = false;
    clearP3Prefetch();
    char response[160];
    const char *result = keyReply.kind == SecurityReply::Positive ? "positive" :
            keyReply.kind == SecurityReply::Rejected ? "rejected" :
            keyReply.kind == SecurityReply::Negative ? "negative" :
            keyReply.kind == SecurityReply::BusOff ? "bus_off" : "timeout";
    snprintf(response, sizeof(response),
            "{\"proto\":1,\"op\":\"p3verify_saved\","
            "\"result\":\"%s\",\"nrc\":%u}", result,
            static_cast<unsigned>(keyReply.nrc));
    respond(command, response);
}

// Bench-only replay of 0..999, which were previously rejected on this CEM.
// This command is USB-only, bounded, and never commits a search record or
// writes NVS. It stops on any response other than the exact expected pair.
static void respondP3Bench(const Command &command) {
    if (command.origin != Origin::Usb) {
        respondError(command, "p3bench", "usb_required"); return;
    }
    if (!p3Armed() || !storageReady || !canReady || running || retestActive ||
        e2State.load() == E2State::Running || !current ||
        journal.count() != 1 || !hasAcceptedPin(currentVin) ||
        !cem::validVin(currentVin)) {
        respondError(command, "p3bench", "not_ready"); return;
    }
    char observed[18] = {};
    if (!readVin(observed) || strcmp(observed, currentVin) != 0) {
        respondError(command, "p3bench", "vin_mismatch_or_unreadable");
        return;
    }
    sessionReady = false;
    uint8_t seed[3] = {};
    Reply first = requestSeed(seed);
    if (first.kind != SecurityReply::Positive ||
        (seed[0] == 0 && seed[1] == 0 && seed[2] == 0)) {
        respondError(command, "p3bench", "fresh_seed_unavailable"); return;
    }
    twai_status_info_t before = {}, after = {};
    if (twai_get_status_info(&before) != ESP_OK) {
        respondError(command, "p3bench", "can_status_failed"); return;
    }
    uint32_t tested = 0, nextSeeds = 0;
    uint64_t seedTxUs = 0, seedRxUs = 0, keyTxUs = 0, keyRxUs = 0;
    const char *result = "complete";
    const int64_t loopStartedUs = esp_timer_get_time();
    for (uint32_t i = 0; i < 1000; ++i) {
        uint8_t pin[5] = {}, key[3] = {};
        if (!cem::rawPinFromIndex(i, pin)) { result = "index_error"; break; }
        cem::p3Hash(seed, pin, key);
        const bool hasNext = i < 999;
        const P3PairedReply pair = sendKeyAndNextSeed(key, hasNext,
                keyTxUs, keyRxUs, seedTxUs, seedRxUs);
        twai_status_info_t now = {};
        if (twai_get_status_info(&now) != ESP_OK) {
            result = "can_status_failed"; break;
        }
        if (now.tx_failed_count != before.tx_failed_count ||
            now.rx_missed_count != before.rx_missed_count ||
            now.rx_overrun_count != before.rx_overrun_count) {
            result = "can_frame_error"; break;
        }
        if (pair.key.kind == SecurityReply::Positive) {
            result = "positive_unexpected"; break;
        }
        if (pair.key.kind != SecurityReply::Rejected ||
            pair.key.nrc != 0x35) { result = "key_reply_error"; break; }
        if (hasNext) {
            if (!pair.seedQueued ||
                pair.nextSeed.kind != SecurityReply::Positive ||
                (pair.nextSeed.data[3] == 0 && pair.nextSeed.data[4] == 0 &&
                 pair.nextSeed.data[5] == 0)) {
                result = "next_seed_error"; break;
            }
            memcpy(seed, pair.nextSeed.data + 3, sizeof(seed));
            ++nextSeeds;
        }
        ++tested;
    }
    const int64_t loopElapsedUs = esp_timer_get_time() - loopStartedUs;
    const bool canStatusOk = twai_get_status_info(&after) == ESP_OK;
    if (!canStatusOk) result = "can_status_failed";
    const uint32_t txFailed = canStatusOk ?
            after.tx_failed_count - before.tx_failed_count : 0;
    const uint32_t rxMissed = canStatusOk ?
            after.rx_missed_count - before.rx_missed_count : 0;
    const uint32_t rxOverrun = canStatusOk ?
            after.rx_overrun_count - before.rx_overrun_count : 0;
    if (txFailed || rxMissed || rxOverrun) result = "can_frame_error";
    sessionReady = false;
    clearP3Prefetch();
    char response[384];
    snprintf(response, sizeof(response),
            "{\"proto\":1,\"op\":\"p3bench\",\"result\":\"%s\","
            "\"tested\":%lu,\"nextSeeds\":%lu,\"batchFrames\":2,"
            "\"attemptsPerSecond\":%lu,\"keyTxUs\":%llu,"
            "\"keyRxUs\":%llu,\"seedTxUs\":%llu,\"seedRxUs\":%llu,"
            "\"txFailed\":%lu,\"rxMissed\":%lu,\"rxOverrun\":%lu}",
            result, static_cast<unsigned long>(tested),
            static_cast<unsigned long>(nextSeeds),
            static_cast<unsigned long>(loopElapsedUs > 0 ?
                    static_cast<uint64_t>(tested) * 1000000ULL /
                    static_cast<uint64_t>(loopElapsedUs) : 0),
            static_cast<unsigned long long>(tested ? keyTxUs / tested : 0),
            static_cast<unsigned long long>(tested ? keyRxUs / tested : 0),
            static_cast<unsigned long long>(tested ? seedTxUs / tested : 0),
            static_cast<unsigned long long>(tested ? seedRxUs / tested : 0),
            static_cast<unsigned long>(txFailed),
            static_cast<unsigned long>(rxMissed),
            static_cast<unsigned long>(rxOverrun));
    respond(command, response);
}

// Keep the enlarged fault snapshot and JSON buffer off handleCommand's stack.
// That handler runs inside app_main, which also calls p2_app::start().
static void __attribute__((noinline)) respondP2Fault(const Command &command) {
    const p2_app::Status s = p2_app::snapshot();
    const p2_app::Fault &f = s.fault;
    char response[512];
    const int written = snprintf(response, sizeof(response),
            "{\"proto\":1,\"op\":\"p2fault\",\"platform\":\"p2\","
            "\"recorded\":%s,\"error\":\"%s\",\"trialError\":\"%s\","
            "\"captureFault\":\"%s\",\"firstCaptureFault\":\"%s\","
            "\"captureRetries\":%u,\"replyStatus\":%u,"
            "\"firstReplyStatus\":%u,\"symbols\":%u,"
            "\"txOk\":%s,\"paired\":%s,\"rmtDone\":%s,"
            "\"captured\":%s,\"gapValid\":%s,"
            "\"twaiOk\":%s,\"twaiState\":%lu,"
            "\"busErrors\":%lu,\"txErrors\":%lu,\"rxErrors\":%lu,"
            "\"rxMissed\":%lu,\"arbLost\":%lu}",
            f.recorded ? "true" : "false", s.error, f.trial_error,
            f.capture_fault, f.first_capture_fault,
            static_cast<unsigned>(f.capture_retries),
            static_cast<unsigned>(f.reply_status),
            static_cast<unsigned>(f.first_reply_status),
            static_cast<unsigned>(f.symbols),
            f.tx_ok ? "true" : "false", f.paired ? "true" : "false",
            f.rmt_done ? "true" : "false",
            f.captured ? "true" : "false", f.gap_valid ? "true" : "false",
            f.twai_ok ? "true" : "false",
            static_cast<unsigned long>(f.twai_state),
            static_cast<unsigned long>(f.bus_errors),
            static_cast<unsigned long>(f.tx_errors),
            static_cast<unsigned long>(f.rx_errors),
            static_cast<unsigned long>(f.rx_missed),
            static_cast<unsigned long>(f.arb_lost));
    if (written < 0 || written >= static_cast<int>(sizeof(response))) {
        respondError(command, "p2fault", "fault_status_overflow"); return;
    }
    respond(command, response);
}

static bool p1ArchiveWorkersIdle() {
    return p1_app::worker_idle() && p1_alt_app::worker_idle() &&
           p2_app::worker_idle() && !running && !p1Transfer &&
           e2State.load() != E2State::Running &&
           !p1_rank_validation::running() && !p1_adapt::running() &&
           !p1_prefix_sweep::running() && !p1_pace_pilot::running() &&
           !p1_all100_rank::running() && !p1_depth_app::running();
}

// Native-USB-only diagnostic capture. It never transmits, writes no CEM data
// to FRAM, and owns TWAI for a bounded interval after the P2 worker stops.
static void p2CanLog(const Command &command, uint32_t durationMs,
                     uint32_t maxFrames, uint32_t skipId) {
    if (!setP2AutoResume(false)) {
        p2_app::request_stop();
        respondError(command, "p2canlog", "p2_auto_disarm_failed");
        return;
    }
    if (p2_app::snapshot().running) {
        // A normal worker stop may send its own CEM reset frames. Finish and
        // commit that stop before entering this strictly passive command.
        p2_app::request_stop();
        respondError(command, "p2canlog", "p2_search_stopping");
        return;
    }
    if (p2_bench::snapshot().can_ready || canReady) {
        respondError(command, "p2canlog", "p2_transport_busy");
        return;
    }
    twai_general_config_t general = TWAI_GENERAL_CONFIG_DEFAULT(
            GPIO_NUM_4, GPIO_NUM_5, TWAI_MODE_LISTEN_ONLY);
    general.rx_queue_len = 128;
    twai_timing_config_t timing = TWAI_TIMING_CONFIG_500KBITS();
    twai_filter_config_t filter = TWAI_FILTER_CONFIG_ACCEPT_ALL();
    if (twai_driver_install(&general, &timing, &filter) != ESP_OK) {
        respondError(command, "p2canlog", "twai_install_failed");
        return;
    }
    if (twai_start() != ESP_OK) {
        twai_driver_uninstall();
        respondError(command, "p2canlog", "twai_start_failed");
        return;
    }
    char line[256];
    char skipIdJson[16];
    if (skipId == 0xFFFFFFFFu) snprintf(skipIdJson, sizeof(skipIdJson), "null");
    else snprintf(skipIdJson, sizeof(skipIdJson), "%lu",
                  static_cast<unsigned long>(skipId));
    snprintf(line, sizeof(line),
             "{\"proto\":1,\"op\":\"p2canlog\",\"event\":\"start\","
             "\"ms\":%lu,\"max\":%lu,\"skipId\":%s}\n",
             static_cast<unsigned long>(durationMs),
             static_cast<unsigned long>(maxFrames), skipIdJson);
    uint32_t frames = 0;
    uint32_t skipped = 0;
    uint32_t streamDropped = writeUsbAll(line, strlen(line)) ? 0 : 1;
    const int64_t deadline = esp_timer_get_time() +
            static_cast<int64_t>(durationMs) * 1000;
    while (frames < maxFrames && esp_timer_get_time() < deadline) {
        twai_message_t frame{};
        if (twai_receive(&frame, pdMS_TO_TICKS(20)) != ESP_OK) continue;
        // Drop the known background extended ID before any USB formatting.
        // This keeps the TWAI RX queue draining while the host records only
        // traffic useful for the current protocol capture.
        if (frame.extd && frame.identifier == skipId) {
            ++skipped;
            continue;
        }
        const int64_t stampUs = esp_timer_get_time();
        char data[17] = {};
        const uint8_t bytes = frame.rtr ? 0 :
                (frame.data_length_code <= 8 ? frame.data_length_code : 8);
        static constexpr char Hex[] = "0123456789ABCDEF";
        for (uint8_t i = 0; i < bytes; ++i) {
            data[2 * i] = Hex[frame.data[i] >> 4];
            data[2 * i + 1] = Hex[frame.data[i] & 0x0F];
        }
        snprintf(line, sizeof(line),
                 "{\"proto\":1,\"op\":\"p2canlog\",\"event\":\"frame\","
                 "\"seq\":%lu,\"us\":%lld,\"id\":%lu,\"ext\":%s,\"rtr\":%s,"
                 "\"dlc\":%u,\"data\":\"%s\"}\n",
                 static_cast<unsigned long>(frames),
                 static_cast<long long>(stampUs),
                 static_cast<unsigned long>(frame.identifier),
                 frame.extd ? "true" : "false",
                 frame.rtr ? "true" : "false",
                 frame.data_length_code, data);
        if (!writeUsbAll(line, strlen(line)))
            ++streamDropped;
        ++frames;
    }
    twai_status_info_t status{};
    const bool statusOk = twai_get_status_info(&status) == ESP_OK;
    const bool stopOk = twai_stop() == ESP_OK;
    const bool uninstallOk = twai_driver_uninstall() == ESP_OK;
    snprintf(line, sizeof(line),
             "{\"proto\":1,\"op\":\"p2canlog\",\"event\":\"done\","
             "\"frames\":%lu,\"skipped\":%lu,\"rxMissed\":%lu,"
             "\"rxOverrun\":%lu,\"streamDropped\":%lu,"
             "\"ended\":\"%s\",\"error\":\"%s\"}\n",
             static_cast<unsigned long>(frames),
             static_cast<unsigned long>(skipped),
             static_cast<unsigned long>(statusOk ? status.rx_missed_count : 0),
             static_cast<unsigned long>(statusOk ? status.rx_overrun_count : 0),
             static_cast<unsigned long>(streamDropped),
             frames == maxFrames ? "max" : "duration",
             statusOk && stopOk && uninstallOk ? "" : "twai_release_failed");
    writeUsbAll(line, strlen(line));
}

static bool commandNeedsButton(const char *op) {
    return strcmp(op, "status") != 0 && strcmp(op, "list") != 0 &&
           strcmp(op, "p1status") != 0 &&
           strcmp(op, "e2status") != 0 && strcmp(op, "p2status") != 0 &&
           strcmp(op, "p2fault") != 0 && strcmp(op, "p2diag") != 0 &&
           strcmp(op, "p3perf") != 0;
}

static bool stopP2WorkerForReset() {
    if (!p2_app::worker_idle()) p2_app::request_stop();
    // Leaving P2 programming mode can itself take about five seconds.
    const int64_t deadline_us = esp_timer_get_time() + 12000000;
    while (!p2_app::worker_idle() && esp_timer_get_time() < deadline_us)
        vTaskDelay(pdMS_TO_TICKS(20));
    return p2_app::worker_idle();
}

template <typename Cancel, typename Running, typename WorkerReleased>
static void __attribute__((noinline)) respondP1StartAckFailure(
                                    const Command &command, const char *op,
                                    uint32_t session_id,
                                    const char *overflow_error,
                                    Cancel cancel, Running running,
                                    WorkerReleased worker_released) {
    const auto aborted = p1_start_ack::abort(session_id, cancel, running,
        [] { vTaskDelay(pdMS_TO_TICKS(20)); }, [&] {
            // The worker calls stop_checked before clearing its active flag.
            // If its first cleanup left TWAI/RMT active, retry only after the
            // worker has stopped so the two teardown paths cannot race.
            const auto before = p2_bench::snapshot();
            if (before.can_ready || before.rmt_ready || before.programming_mode)
                (void)p1_bench::stop_checked();
            const auto after = p2_bench::snapshot();
            return !after.can_ready && !after.rmt_ready &&
                   !after.programming_mode && worker_released();
        });
    const char *error = aborted == p1_start_ack::AbortResult::Released ?
        overflow_error :
        aborted == p1_start_ack::AbortResult::CancelFailed ?
        "p1_start_abort_cancel_failed" :
        aborted == p1_start_ack::AbortResult::Timeout ?
        "p1_start_abort_timeout" : "p1_transport_release_failed";
    char response[256];
    const int written = snprintf(response, sizeof(response),
        "{\"proto\":1,\"op\":\"%s\",\"platform\":\"p1\","
        "\"startAckFailed\":true,\"sessionId\":%lu,"
        "\"workerRunning\":%s,\"transportReleased\":%s,"
        "\"error\":\"%s\"}", op,
        static_cast<unsigned long>(session_id),
        running() ? "true" : "false",
        aborted == p1_start_ack::AbortResult::Released ? "true" : "false",
        error);
    if (written < 0 || written >= static_cast<int>(sizeof(response)))
        respondError(command, op, error);
    else respond(command, response, true);
}

// Recover an active diagnostic session after a lost USB start reply. This is
// read-only and intentionally bypasses the normal response metadata append.
static void __attribute__((noinline)) respondP1Active() {
    const char *kind = "none";
    uint32_t session_id = 0;
    if (p1_depth_app::running()) {
        kind = "depth";
        session_id = p1_depth_app::snapshot().session_id;
    } else if (p1_adapt::running()) {
        kind = "adaptive";
        session_id = p1_adapt::snapshot().session_id;
    } else if (p1_all100_rank::running()) {
        kind = "all100";
        session_id = p1_all100_rank::snapshot().session_id;
    } else if (p1_pace_pilot::running()) {
        kind = "pacing";
        session_id = p1_pace_pilot::snapshot().session_id;
    } else if (p1_prefix_sweep::running()) {
        kind = "prefix";
        session_id = p1_prefix_sweep::snapshot().session_id;
    } else if (p1_rank_validation::running()) kind = "reference";
    char response[160];
    const int written = snprintf(response, sizeof(response),
        "{\"proto\":1,\"op\":\"p1active\",\"platform\":\"p1\","
        "\"diagnosticActive\":%s,\"kind\":\"%s\","
        "\"sessionId\":%lu}", strcmp(kind, "none") ? "true" : "false",
        kind, static_cast<unsigned long>(session_id));
    if (written > 0 && written < static_cast<int>(sizeof(response)) &&
        writeUsbAll(response, static_cast<size_t>(written)))
        (void)writeUsbAll("\n", 1);
}

#if CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE
static const char *rawIdentityProbeError(
        p2_bench::RawIdentityProbeError error) {
    using Error = p2_bench::RawIdentityProbeError;
    switch (error) {
        case Error::None: return "";
        case Error::WrongMode: return "bench_mode_required";
        case Error::IdentifyFailed: return "identify_failed";
        case Error::CanTransmitFailed: return "identity_probe_tx_failed";
        case Error::NoReply: return "no_50_96_reply";
        case Error::UnexpectedFrame: return "identity_probe_stray_frame";
        case Error::LivePartMismatch: return "identity_probe_part_changed";
        case Error::TransportReleaseFailed: return "identity_probe_release_failed";
    }
    return "identity_probe_unknown_error";
}

static void rawFrameHex(const p2::Frame &frame, char out[17]) {
    out[0] = 0;
    const unsigned length = std::min<unsigned>(frame.length, 8);
    for (unsigned i = 0; i < length; ++i)
        std::snprintf(out + i * 2, 17 - i * 2, "%02X",
                      static_cast<unsigned>(frame.data[i]));
}

static void respondRawIdentityProbe(const Command &command, const char *op) {
    const bool p1_op = std::strcmp(op, "p1idprobe") == 0;
    const bool selected = platformPersisted &&
        platform == (p1_op ? Platform::P1 : Platform::P2);
    p2_bench::ConnectionMode requested = p2_bench::ConnectionMode::Obd2;
    const bool explicit_bench = parseConnectionModeValue(command.json,
        requested) && requested == p2_bench::ConnectionMode::Bench;
    const p2_bench::Status bus = p2_bench::snapshot();
    const cem_identity_probe::Gate gate{
        command.origin == Origin::Usb, selected,
        explicit_bench && connectionMode == p2_bench::ConnectionMode::Bench &&
            p2_bench::connection_mode() == p2_bench::ConnectionMode::Bench,
        p1ArchiveWorkersIdle(), !p2AutoResumeArmed,
        !canReady && !bus.identified && !bus.can_ready && !bus.rmt_ready &&
            !bus.programming_mode,
        !p1_op || !p1SessionPinVerified};
    if (!cem_identity_probe::permitted(gate)) {
        const char *reason = !gate.native_usb ? "native_usb_required" :
            !gate.platform_selected ? "wrong_platform" :
            !gate.bench_mode ? "explicit_bench_mode_required" :
            !gate.workers_idle ? "stop_first" :
            !gate.auto_resume_disarmed ? "disarm_auto_first" :
            !gate.transport_released ? "stop_exit_first" :
            "clear_p1_pin_session_first";
        respondError(command, op, reason);
        return;
    }
    const p2_bench::RawIdentityProbeResult result =
        p2_bench::probe_unverified_5090();
    char reply_hex[17]{}, unexpected_hex[17]{};
    if (result.raw_reply_seen) rawFrameHex(result.raw_reply, reply_hex);
    if (result.unexpected_frames)
        rawFrameHex(result.first_unexpected, unexpected_hex);
    const cem_serial_probe::Assessment serial = cem_serial_probe::assess(
        result.raw_reply_seen, result.raw_reply, result.unexpected_frames,
        result.first_unexpected);
    const bool serial_evidence_clean = serial.format_valid() &&
        result.error == p2_bench::RawIdentityProbeError::None &&
        result.part_rechecked && result.release.exited_and_released();
    char response[960];
    const int written = std::snprintf(response, sizeof(response),
        "{\"proto\":1,\"op\":\"%s\",\"platform\":\"%s\","
        "\"connMode\":\"bench\",\"part\":%lu,"
        "\"probeReplyType\":\"unverified_50_96\","
        "\"candidateUnique\":false,\"requestQueued\":%s,"
        "\"partRechecked\":%s,"
        "\"rawSeen\":%s,\"rawId\":%lu,\"rawExtended\":%s,"
        "\"rawDlc\":%u,\"rawData\":\"%s\","
        "\"serialCandidate\":\"%s\",\"serialTokenCandidate\":\"%s\","
        "\"serialCandidateFormatValid\":%s,"
        "\"serialProbeState\":\"%s\","
        "\"serialSource\":\"unverified_50_96\","
        "\"serialEvidenceClean\":%s,"
        "\"unexpectedFrames\":%u,\"firstUnexpectedId\":%lu,"
        "\"firstUnexpectedExtended\":%s,\"firstUnexpectedDlc\":%u,"
        "\"firstUnexpectedData\":\"%s\","
        "\"identifyCode\":%u,\"exitQueued\":%s,"
        "\"exitBusHealthy\":%s,\"canReleased\":%s,"
        "\"rmtReleased\":%s,\"programmingModeCleared\":%s,"
        "\"releaseVerified\":%s,\"error\":\"%s\"}",
        op, p1_op ? "p1" : "p2",
        static_cast<unsigned long>(result.identify.part),
        result.request_queued ? "true" : "false",
        result.part_rechecked ? "true" : "false",
        result.raw_reply_seen ? "true" : "false",
        static_cast<unsigned long>(result.raw_reply_seen ?
            result.raw_reply.id : 0),
        result.raw_reply_seen && result.raw_reply.extended ?
            "true" : "false",
        static_cast<unsigned>(result.raw_reply_seen ?
            result.raw_reply.length : 0),
        reply_hex, serial.digits, serial.token,
        serial.format_valid() ? "true" : "false",
        cem_serial_probe::state_name(serial.state),
        serial_evidence_clean ? "true" : "false",
        static_cast<unsigned>(result.unexpected_frames),
        static_cast<unsigned long>(result.unexpected_frames ?
            result.first_unexpected.id : 0),
        result.unexpected_frames && result.first_unexpected.extended ?
            "true" : "false",
        static_cast<unsigned>(result.unexpected_frames ?
            result.first_unexpected.length : 0), unexpected_hex,
        static_cast<unsigned>(result.identify.code),
        result.release.exit_frames_queued ? "true" : "false",
        result.release.exit_bus_healthy ? "true" : "false",
        result.release.can_released ? "true" : "false",
        result.release.rmt_released ? "true" : "false",
        result.release.programming_mode_cleared ? "true" : "false",
        result.release.exited_and_released() ? "true" : "false",
        rawIdentityProbeError(result.error));
    if (written < 0 || written >= static_cast<int>(sizeof(response))) {
        respondError(command, op, "identity_probe_response_overflow");
        return;
    }
    respond(command, response, true);
}
#endif

static void handleCommand(const Command &command) {
    if (command.input_overflow) {
        respondError(command, "invalid", "command_too_long");
        return;
    }
    char op[CommandOpCapacity] = {};
    int index = -1;
    if (!parseCommand(command.json, op, &index)) {
        respondError(command, "invalid", "bad_command");
        return;
    }
#if CEM_IDENTITY_PROBE_EXPERIMENTAL_ENABLE
    if (strcmp(op, "p1idprobe") == 0 ||
        strcmp(op, "p2idprobe") == 0) {
        respondRawIdentityProbe(command, op);
        return;
    }
#endif
    if (strcmp(op, "p1active") == 0) {
        if (command.origin != Origin::Usb) {
            respondError(command, op, "native_usb_required"); return;
        }
        if (platform != Platform::P1 || !platformPersisted) {
            respondError(command, op, "wrong_platform"); return;
        }
        respondP1Active();
        return;
    }
    // The reference rank worker owns the P1 CAN transport until it exits.
    // Allow only passive polls and Stop while it is measuring; in particular
    // a platform switch must never race the diagnostic's FF C8 cleanup.
    if (p1_rank_validation::running() &&
        strcmp(op, "status") != 0 &&
        strcmp(op, "p1status") != 0 &&
        strcmp(op, "p1altstatus") != 0 &&
        strcmp(op, "p1refstatus") != 0 &&
        strcmp(op, "p1refpage") != 0 &&
        strcmp(op, "p1pairstatus") != 0 &&
        strcmp(op, "p1pairpage") != 0 &&
        strcmp(op, "p1prstatus") != 0 &&
        strcmp(op, "p1prpage") != 0 &&
        strcmp(op, "p1stop") != 0) {
        respondError(command, op, "p1_reference_diagnostic_busy");
        return;
    }
    // The adaptive rank worker owns the P1 CAN transport for its whole
    // bounded session. Only passive polls and session-bound Stop may race it.
    if (p1_adapt::running() &&
        strcmp(op, "status") != 0 &&
        strcmp(op, "p1status") != 0 &&
        strcmp(op, "p1adaptstatus") != 0 &&
        strcmp(op, "p1adaptpage") != 0 &&
        strcmp(op, "p1adaptstop") != 0 &&
        strcmp(op, "p1stop") != 0) {
        respondError(command, op, "p1_adaptive_diagnostic_busy");
        return;
    }
    if (p1_prefix_sweep::running() &&
        strcmp(op, "status") != 0 &&
        strcmp(op, "p1status") != 0 &&
        strcmp(op, "p1prefixstatus") != 0 &&
        strcmp(op, "p1prefixstop") != 0 &&
        strcmp(op, "p1stop") != 0) {
        respondError(command, op, "p1_prefix_sweep_busy");
        return;
    }
    if (p1_pace_pilot::running() &&
        strcmp(op, "status") != 0 &&
        strcmp(op, "p1status") != 0 &&
        strcmp(op, "p1pacestat") != 0 &&
        strcmp(op, "p1pacepage") != 0 &&
        strcmp(op, "p1pacestop") != 0 &&
        strcmp(op, "p1stop") != 0) {
        respondError(command, op, "p1_pace_pilot_busy");
        return;
    }
    if (p1_all100_rank::running() &&
        strcmp(op, "status") != 0 &&
        strcmp(op, "p1status") != 0 &&
        strcmp(op, "p1all100stat") != 0 &&
        strcmp(op, "p1all100page") != 0 &&
        strcmp(op, "p1all100stop") != 0 &&
        strcmp(op, "p1stop") != 0) {
        respondError(command, op, "p1_all100_rank_busy");
        return;
    }
    if (p1_depth_app::running() &&
        strcmp(op, "status") != 0 &&
        strcmp(op, "p1status") != 0 &&
        strcmp(op, "p1altstatus") != 0 &&
        strcmp(op, "p1depthstatus") != 0 &&
        strcmp(op, "p1depthrankpage") != 0 &&
        strcmp(op, "p1depthstop") != 0 &&
        strcmp(op, "p1stop") != 0 &&
        strcmp(op, "p1reveal") != 0) {
        respondError(command, op, "p1_depth_search_busy");
        return;
    }
    // Control operations may pause the search or change the CEM session.
    // A prefetched seed must never survive such a transition.
    if (strcmp(op, "status") != 0 && strcmp(op, "p3perf") != 0 &&
        strcmp(op, "p3pacing") != 0 &&
        strcmp(op, "list") != 0) clearP3Prefetch();
    if (command.origin == Origin::Ble && commandNeedsButton(op) && !unlocked()) {
        respondError(command, op, "button_required");
        return;
    }
    if (command.origin == Origin::Ble && commandNeedsButton(op) &&
        !secureBle(command.connection)) {
        ble_gap_security_initiate(command.connection);
        respondError(command, op, "pair_required");
        return;
    }
    if (strcmp(op, "status") == 0) {
        char response[StatusJsonCapacity];
        buildStatus(response, op, command.origin == Origin::Usb);
        if (command.origin == Origin::Usb && platform == Platform::P1 &&
            platformPersisted) appendP1DepthDiscovery(response);
        respond(command, response);
        return;
    }
    if (strcmp(op, "connmode") == 0) {
        if (command.origin != Origin::Usb) {
            respondError(command, op, "native_usb_required"); return;
        }
        p2_bench::ConnectionMode requested = p2_bench::ConnectionMode::Bench;
        if (!parseConnectionModeValue(command.json, requested)) {
            respondError(command, op, "invalid_conn_mode"); return;
        }
        if (running || !p2_app::worker_idle() ||
            !p1_app::worker_idle() || !p1_alt_app::worker_idle() || p1Transfer ||
            e2State.load() == E2State::Running) {
            respondError(command, op, "busy"); return;
        }
        if (requested != connectionMode) {
            if (p2AutoResumeArmed && !setP2AutoResume(false)) {
                respondError(command, op, "p2_auto_disarm_failed"); return;
            }
            const bool exit_required =
                    p2_bench::snapshot().programming_mode;
            const p2_bench::StopResult stopped =
                    p2_bench::stop_checked(false);
            if (stopped.release_fault() || stopped.exit_tx_fault() ||
                (exit_required && !stopped.exit_attempted)) {
                respondError(command, op,
                             "bootloader_transport_release_failed");
                return;
            }
            stopCan();
            if (!persistConnectionMode(requested)) {
                respondError(command, op, "conn_mode_save_failed"); return;
            }
            clearPendingP1Shuffle();
            p2_app::clear_speed_state();
            current = nullptr;
            memset(currentVin, 0, sizeof(currentVin));
            sessionReady = false;
            probeRequested = platform == Platform::P3;
            nextVinProbeUs = 0;
            if (platform == Platform::P3 && platformPersisted &&
                !initCan()) setError("can_init_failed");
            else setError("");
        }
        char response[StatusJsonCapacity];
        buildStatus(response, op);
        respond(command, response);
        return;
    }
    if (strcmp(op, "p3pacing") == 0) {
        if (platform != Platform::P3 || !platformPersisted) {
            respondError(command, op, "wrong_platform"); return;
        }
        if (e2State.load() == E2State::Running) {
            respondError(command, op, "e2_busy"); return;
        }
        cem::P3PacingRequest requested = cem::P3PacingRequest::Auto;
        if (!parseP3PacingValue(command.json, requested)) {
            respondError(command, op, "invalid_p3_pacing"); return;
        }
        // A Fast rejection or partial Turbo window can be ahead of FRAM.
        // Commit the exact Searching boundary before a live tier change.
        if (current && current->state == State::Searching &&
            (!storageReady || !saveRecord(*current))) {
            respondError(command, op, "checkpoint_failed"); return;
        }
        if (!setP3PacingRequest(requested)) {
            respondError(command, op, "p3_pacing_save_failed"); return;
        }
        p3AutoPacing.reset();
        searchMode = cem::SearchMode::Safe;
        p3RollingRate.reset();
        char response[StatusJsonCapacity];
        buildStatus(response, op);
        respond(command, response);
        return;
    }
    if (strcmp(op, "p3perf") == 0) {
        if (platform != Platform::P3 || !platformPersisted) {
            respondError(command, op, "wrong_platform"); return;
        }
        char response[512];
        buildP3Perf(response);
        respond(command, response);
        return;
    }
    if (strcmp(op, "p3cleardtc") == 0) {
        if (command.origin != Origin::Usb) {
            respondError(command, op, "native_usb_required"); return;
        }
        if (!p3Enabled() ||
            connectionMode != p2_bench::ConnectionMode::Obd2) {
            respondError(command, op, "p3_obd2_required"); return;
        }
        if (running || e2State.load() == E2State::Running) {
            respondError(command, op, "busy"); return;
        }
        if (!canReady && !initCan()) {
            respondError(command, op, "can_init_failed"); return;
        }
        char observed[18] = {};
        if (!readVin(observed) || !cem::validVin(observed) ||
            (cem::validVin(currentVin) && strcmp(currentVin, observed) != 0)) {
            respondError(command, op, "vin_unverified"); return;
        }
        if (!exitP3Obd2Session()) {
            respondError(command, op, "default_session_tx_failed"); return;
        }
        twai_status_info_t before{}, after{};
        if (twai_get_status_info(&before) != ESP_OK) {
            respondError(command, op, "can_status_failed"); return;
        }
        // Functional 0x14 FFFFFF clears all diagnostic trouble codes in
        // responding ECUs. This is deliberately an explicit USB operation.
        const uint8_t clear_all[8] = {4, 0x14, 0xFF, 0xFF, 0xFF, 0, 0, 0};
        if (!sendCan(CanFunctional, clear_all)) {
            respondError(command, op, "clear_all_dtc_tx_failed"); return;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
        if (twai_get_status_info(&after) != ESP_OK ||
            after.state != TWAI_STATE_RUNNING ||
            after.tx_failed_count != before.tx_failed_count ||
            after.bus_error_count != before.bus_error_count) {
            respondError(command, op, "clear_all_dtc_tx_unconfirmed"); return;
        }
        char response[160];
        snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p3cleardtc\",\"platform\":\"p3\","
                "\"connMode\":\"obd2\",\"clearsAllDtcs\":true,"
                "\"queued\":true,\"vin\":\"%s\",\"error\":\"\"}", observed);
        respond(command, response);
        return;
    }
    if (strcmp(op, "p3verify_saved") == 0) {
        if (platform != Platform::P3 || !platformPersisted) {
            respondError(command, op, "wrong_platform"); return;
        }
        respondP3VerifySaved(command);
        return;
    }
    if (strcmp(op, "p3bench") == 0) {
        if (platform != Platform::P3 || !platformPersisted) {
            respondError(command, op, "wrong_platform"); return;
        }
        respondP3Bench(command);
        return;
    }
    if (strcmp(op, "p3retest") == 0) {
        if (platform != Platform::P3 || !platformPersisted) {
            respondError(command, op, "wrong_platform"); return;
        }
        respondP3Retest(command);
        return;
    }
    if (strcmp(op, "p3restore") == 0) {
        if (platform != Platform::P3 || !platformPersisted) {
            respondError(command, op, "wrong_platform"); return;
        }
        respondP3Restore(command);
        return;
    }
    if (strncmp(op, "p1", 2) == 0) {
        if (platform != Platform::P1 || !platformPersisted) {
            respondError(command, op, "wrong_platform"); return;
        }
        if (strcmp(op, "p1altstatus") == 0) {
            char response[StatusJsonCapacity];
            buildP1AltStatus(response, op);
            if (command.origin == Origin::Usb)
                appendP1DepthDiscovery(response);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1status") == 0) {
            char response[StatusJsonCapacity];
            buildP1AltStatus(response, op, command.origin == Origin::Usb);
            if (command.origin == Origin::Usb)
                appendP1DepthDiscovery(response);
            respond(command, response);
            return;
        }
        if (command.origin != Origin::Usb) {
            respondError(command, op, "native_usb_required"); return;
        }
        if (strcmp(op, "p1deptharchivepage") == 0) {
            if (!p1ArchiveWorkersIdle() ||
                (p2AutoResumeArmed && !setP2AutoResume(false))) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            uint32_t page = 0;
            if (!parseBoundedUint(command.json, "page", 0, 13,
                                  14, page) || page == 14) {
                respondError(command, op, "invalid_archive_page"); return;
            }
            p1_depth_app::ArchivePage data{};
            const auto code = p1_depth_app::archive_page(
                    static_cast<uint16_t>(page), data);
            if (code != p1_depth_app::ArchiveCode::Ok) {
                respondError(command, op,
                             p1_depth_app::archive_code_name(code)); return;
            }
            if (data.contains_verified_pin && !unlocked()) {
                respondError(command, op, "button_required"); return;
            }
            char response[720];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1deptharchivepage\","
                    "\"platform\":\"p1\",\"part\":%lu,"
                    "\"moduleId\":\"%s\",\"sessionId\":%lu,"
                    "\"profileId\":\"%s\",\"profileFingerprint\":%lu,"
                    "\"checkpointConnMode\":\"%s\","
                    "\"shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"generation\":%lu,\"totalBytes\":%u,"
                    "\"recordCrc\":%lu,\"resumable\":%s,"
                    "\"page\":%lu,\"offset\":%u,\"pageBytes\":%u,"
                    "\"hex\":\"%s\"}",
                    static_cast<unsigned long>(data.part), data.module_id,
                    static_cast<unsigned long>(data.session_id), data.profile_id,
                    static_cast<unsigned long>(data.fingerprint),
                    data.conn_mode,
                    static_cast<unsigned>(data.shuffle[0]),
                    static_cast<unsigned>(data.shuffle[1]),
                    static_cast<unsigned>(data.shuffle[2]),
                    static_cast<unsigned>(data.shuffle[3]),
                    static_cast<unsigned>(data.shuffle[4]),
                    static_cast<unsigned>(data.shuffle[5]),
                    static_cast<unsigned long>(data.generation),
                    static_cast<unsigned>(data.total_bytes),
                    static_cast<unsigned long>(data.record_crc),
                    data.resumable ? "true" : "false",
                    static_cast<unsigned long>(page),
                    static_cast<unsigned>(data.offset),
                    static_cast<unsigned>(data.page_bytes), data.hex);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_archive_response_overflow");
            else respond(command, response);
            return;
        }
        if (strcmp(op, "p1deptharchiveack") == 0) {
            if (!p1ArchiveWorkersIdle() ||
                (p2AutoResumeArmed && !setP2AutoResume(false))) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            uint32_t generation = 0, crc = 0;
            if (!parseP1Unsigned(command.json, "generation", &generation) ||
                !generation || !parseP1Unsigned(command.json,
                    "recordCrc", &crc) || !crc) {
                respondError(command, op, "invalid_archive_ack"); return;
            }
            const auto code = p1_depth_app::archive_ack(generation, crc);
            if (code != p1_depth_app::ArchiveCode::Ok) {
                respondError(command, op,
                             p1_depth_app::archive_code_name(code)); return;
            }
            char response[175];
            std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1deptharchiveack\","
                    "\"platform\":\"p1\",\"acknowledged\":true,"
                    "\"generation\":%lu,\"recordCrc\":%lu}",
                    static_cast<unsigned long>(generation),
                    static_cast<unsigned long>(crc));
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1deptharchivebegin") == 0) {
            if (!p1ArchiveWorkersIdle() || !setP2AutoResume(false)) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            uint32_t part = 0, session = 0, fingerprint = 0, crc = 0;
            uint32_t total = 0;
            char module[18] = {}, profile[17] = {};
            p1_shuffle::Shuffle shuffle{};
            bool manual_shuffle = false;
            if (!parseP1Unsigned(command.json, "part", &part) || !part ||
                !parseP1Unsigned(command.json, "sessionId", &session) ||
                !session || !parseP1Unsigned(command.json,
                    "profileFingerprint", &fingerprint) || !fingerprint ||
                !parseBoundedUint(command.json, "totalBytes",
                    p1_depth_journal::HeaderBytes,
                    p1_depth_journal::ArchiveMaxBytes, 0, total) || !total ||
                !parseP1Unsigned(command.json, "recordCrc", &crc) || !crc ||
                !parseP1AdaptiveModuleId(command.json, module) ||
                !module[0] || !parseArchiveProfile(command.json, profile) ||
                !parseP1Shuffle(command.json, shuffle, manual_shuffle) ||
                !manual_shuffle) {
                respondError(command, op, "invalid_archive_begin"); return;
            }
            const auto code = p1_depth_app::archive_begin(part, module,
                    session, profile, fingerprint, shuffle,
                    static_cast<uint16_t>(total), crc,
                    parseP2SameCemConfirmation(command.json),
                    parseArchiveDiscard(command.json));
            if (code != p1_depth_app::ArchiveCode::Ok) {
                respondError(command, op,
                             p1_depth_app::archive_code_name(code)); return;
            }
            respond(command,
                    "{\"proto\":1,\"op\":\"p1deptharchivebegin\","
                    "\"platform\":\"p1\",\"ready\":true}");
            return;
        }
        if (strcmp(op, "p1deptharchivechunk") == 0) {
            if (!p1ArchiveWorkersIdle() || p2AutoResumeArmed) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            uint32_t offset = 0;
            char hex[257] = {};
            if (!parseP1Unsigned(command.json, "offset", &offset) ||
                offset > p1_depth_journal::ArchiveMaxBytes ||
                !parseArchiveHex(command.json, hex)) {
                respondError(command, op, "invalid_archive_chunk"); return;
            }
            const auto code = p1_depth_app::archive_chunk(
                    static_cast<uint16_t>(offset), hex);
            if (code != p1_depth_app::ArchiveCode::Ok) {
                respondError(command, op,
                             p1_depth_app::archive_code_name(code)); return;
            }
            char response[140];
            std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1deptharchivechunk\","
                    "\"platform\":\"p1\",\"nextOffset\":%lu}",
                    static_cast<unsigned long>(offset + std::strlen(hex) / 2));
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1deptharchivecommit") == 0) {
            if (!p1ArchiveWorkersIdle() || p2AutoResumeArmed) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            p1_depth_journal::Record saved{};
            const auto code = p1_depth_app::archive_commit(&saved);
            // Import may have changed FRAM even if its final readback fails.
            // The idle status cache must never report the previous archive.
            p1_status_json::invalidate_depth_discovery_cache();
            if (code != p1_depth_app::ArchiveCode::Ok) {
                respondError(command, op,
                             p1_depth_app::archive_code_name(code)); return;
            }
            char response[420];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1deptharchivecommit\","
                    "\"platform\":\"p1\",\"checkpoint\":true,"
                    "\"part\":%lu,\"moduleId\":\"%s\","
                    "\"sessionId\":%lu,\"profileId\":\"%s\","
                    "\"profileFingerprint\":%lu,"
                    "\"checkpointConnMode\":\"%s\","
                    "\"shuffle\":[%u,%u,%u,%u,%u,%u]}",
                    static_cast<unsigned long>(saved.part), saved.module_id,
                    static_cast<unsigned long>(saved.session_id),
                    saved.profile_id,
                    static_cast<unsigned long>(saved.profile_fingerprint),
                    p1_depth_profile::mode_name(
                        p1_depth_profile::checkpoint_mode(saved)),
                    saved.shuffle[0], saved.shuffle[1], saved.shuffle[2],
                    saved.shuffle[3], saved.shuffle[4], saved.shuffle[5]);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_archive_response_overflow");
            else respond(command, response);
            return;
        }
        if (strcmp(op, "p1deptharchivecancel") == 0) {
            if (!p1ArchiveWorkersIdle()) {
                respondError(command, op, "stop_first"); return;
            }
            p1_depth_app::archive_cancel();
            respond(command,
                    "{\"proto\":1,\"op\":\"p1deptharchivecancel\","
                    "\"platform\":\"p1\",\"cancelled\":true}");
            return;
        }
        if (strcmp(op, "p1depthreset") == 0) {
            if (!p1ArchiveWorkersIdle()) {
                respondError(command, op, "stop_first"); return;
            }
            uint32_t part = 0, session = 0, fingerprint = 0;
            char module[18]{}, profile[17]{};
            if (!parseP1Unsigned(command.json, "part", &part) || !part ||
                !parseP1Unsigned(command.json, "sessionId", &session) ||
                !session || !parseP1Unsigned(command.json,
                    "profileFingerprint", &fingerprint) || !fingerprint ||
                !parseP1DepthModuleIdentity(command.json, module, true) ||
                !parseArchiveProfile(command.json, profile)) {
                respondError(command, op, "invalid_p1_depth_reset"); return;
            }
            const auto code = p1_depth_app::reset_checkpoint(part, module,
                    session, profile, fingerprint);
            // A failed write may still have invalidated the on-FRAM header.
            p1_status_json::invalidate_depth_discovery_cache();
            if (code != p1_depth_reset::Code::Ok) {
                respondError(command, op, p1_depth_reset::name(code)); return;
            }
            p1DirectDepthSessionId = 0;
            respond(command,
                    "{\"proto\":1,\"op\":\"p1depthreset\","
                    "\"platform\":\"p1\",\"checkpoint\":false,"
                    "\"reset\":true}");
            return;
        }
        if (strcmp(op, "p1depthbranchstart") == 0 ||
            strcmp(op, "p1depthbranchresume") == 0) {
            const bool resume = strcmp(op, "p1depthbranchresume") == 0;
            if (!p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
                !p2_app::worker_idle() || running || p1Transfer ||
                e2State.load() == E2State::Running ||
                p1_rank_validation::running() || p1_adapt::running() ||
                p1_prefix_sweep::running() || p1_pace_pilot::running() ||
                p1_all100_rank::running() || p1_depth_app::running()) {
                respondError(command, op, "p1_busy"); return;
            }
            if (!resume && !p1_depth_app::archive_replacement_allowed(
                    parseArchiveDiscard(command.json))) {
                respondError(command, op,
                             "p1_checkpoint_archive_required"); return;
            }
            p1_depth_app::BranchConfig branch{};
            auto &selected = branch.search;
            if (!parseP2ExpectedPart(command.json,
                                     selected.expected_part) ||
                !selected.expected_part ||
                !parseP1AdaptiveModuleId(command.json,
                                         selected.module_id) ||
                !selected.module_id[0] ||
                !parseP1Shuffle(command.json, selected.shuffle,
                                selected.manual_shuffle) ||
                !selected.manual_shuffle ||
                !parseP1Unsigned(command.json, "originRankSessionId",
                                 &branch.origin_session_id) ||
                !branch.origin_session_id ||
                !parseP1DepthOriginProfile(command.json,
                                           branch.origin_profile_id) ||
                !parseP1Unsigned(command.json,
                    "originProfileFingerprint",
                    &branch.origin_profile_fingerprint) ||
                !branch.origin_profile_fingerprint) {
                respondError(command, op,
                             "invalid_p1_branch_identity"); return;
            }
            // Both branch operations consume rank evidence from a saved
            // physical CEM session, including the first branch start.
            if (p1_depth_resume::check(true,
                    parseP2SameCemConfirmation(command.json),
                    selected.expected_part) !=
                    p1_depth_resume::Decision::Allow) {
                respondError(command, op,
                             "p1_branch_resume_confirmation_required");
                return;
            }
            if (cem_generated_module::p1(selected.module_id)) {
                respondError(command, op,
                             "physical_module_label_required_for_resume");
                return;
            }
            uint8_t depth_option = 0, pacing_option = 0;
            if (!parseP1DepthOption(command.json, "prefixDepth",
                                    "auto", "2", "3", depth_option) ||
                !depth_option ||
                !parseP1DepthOption4(command.json, "pacingMode",
                                     "auto", "fast", "safe", "turbo",
                                     pacing_option)) {
                respondError(command, op,
                             "invalid_p1_branch_profile"); return;
            }
            branch.depth = depth_option == 1 ? 2 : 3;
            selected.requested_depth = branch.depth;
            selected.rank_pacing = pacing_option == 1 ?
                p1_depth_app::RankPacing::Fast : pacing_option == 2 ?
                p1_depth_app::RankPacing::Safe : pacing_option == 3 ?
                p1_depth_app::RankPacing::Turbo :
                p1_depth_app::RankPacing::Auto;
            selected.obd2 = connectionMode ==
                p2_bench::ConnectionMode::Obd2;
            if (!parseP1DepthBranchPrefix(command.json, branch.depth,
                                          branch.prefix)) {
                respondError(command, op,
                             "invalid_p1_branch_prefix"); return;
            }
            if (strstr(command.json, "\"maxSuffixRequests\"") &&
                (!parseP1Unsigned(command.json, "maxSuffixRequests",
                                      &selected.max_suffix_requests) ||
                 !selected.max_suffix_requests ||
                 selected.max_suffix_requests >
                    p1_depth_app::MaxSuffixSlice)) {
                respondError(command, op,
                             "invalid_suffix_slice"); return;
            }
            uint32_t session_id = 0, fingerprint = 0;
            if (resume &&
                (!parseP1Unsigned(command.json, "sessionId",
                                      &session_id) || !session_id ||
                 !parseP1Unsigned(command.json,
                     "profileFingerprint", &fingerprint) ||
                 !fingerprint)) {
                respondError(command, op,
                             "invalid_p1_branch_resume"); return;
            }
            if (p2AutoResumeArmed && !setP2AutoResume(false)) {
                respondError(command, op, "p2_auto_disarm_failed"); return;
            }
            const bool exit_required =
                    p2_bench::snapshot().programming_mode;
            const char *cleanup = p1StopError(
                    clearP1Session(), exit_required);
            if (cleanup[0]) {
                respondError(command, op, cleanup); return;
            }
            p1_status_json::invalidate_depth_discovery_cache();
            const bool started = resume ?
                p1_depth_app::resume_branch(branch, session_id,
                                            fingerprint) :
                p1_depth_app::start_branch(branch, &session_id);
            if (!started || !session_id) {
                respondError(command, op, resume ?
                    "p1_branch_resume_mismatch" :
                    "p1_branch_origin_mismatch"); return;
            }
            char response[560];
            const int written = snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"%s\",\"platform\":\"p1\","
                "\"started\":true,\"branchMode\":true,"
                "\"sessionId\":%lu,\"moduleId\":\"%s\","
                "\"part\":0,\"expectedPart\":%lu,"
                "\"identityPending\":true,"
                "\"profileId\":\"%s\","
                "\"profileFingerprint\":%lu,"
                "\"originRankSessionId\":%lu,"
                "\"originProfileId\":\"%s\","
                "\"originProfileFingerprint\":%lu,"
                "\"prefixDepthActive\":%u,"
                "\"branchPrefix\":[%u,%u,%u],"
                "\"error\":\"\"}",
                op, static_cast<unsigned long>(session_id),
                selected.module_id,
                static_cast<unsigned long>(selected.expected_part),
                p1_depth_app::BranchProfileId,
                static_cast<unsigned long>(resume ? fingerprint : 0),
                static_cast<unsigned long>(branch.origin_session_id),
                branch.origin_profile_id,
                static_cast<unsigned long>(
                    branch.origin_profile_fingerprint),
                branch.depth,
                p1_depth::ordinal(branch.prefix[0]),
                p1_depth::ordinal(branch.prefix[1]),
                p1_depth::ordinal(branch.prefix[2]));
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondP1StartAckFailure(command, op, session_id,
                    "p1_branch_start_overflow",
                    p1_depth_app::request_cancel, p1_depth_app::running,
                    [] {
                        const auto s = p1_depth_app::snapshot();
                        return s.can_released && !s.release_fault &&
                               !s.exit_tx_fault;
                    });
            else respond(command, response, true);
            return;
        }
        const bool direct_search_op =
            p1_usb_search_route::legacy_direct_op(op);
        p1_usb_search_route::Engine direct_search_engine =
            p1_usb_search_route::Engine::Shuffled3;
        if (direct_search_op && !p1_usb_search_route::select(command.json,
                p1_usb_search_route::resume_op(op),
                direct_search_engine)) {
            respondError(command, op, "invalid_search_profile"); return;
        }
        if (strcmp(op, "p1depthstart") == 0 ||
            strcmp(op, "p1depthresume") == 0 ||
            (direct_search_op && direct_search_engine ==
                p1_usb_search_route::Engine::Depth)) {
            const bool resume = p1_usb_search_route::resume_op(op);
            const bool discard_unarchived = parseArchiveDiscard(command.json);
            if (!p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
                !p2_app::worker_idle() || running || p1Transfer ||
                e2State.load() == E2State::Running ||
                p1_rank_validation::running() || p1_adapt::running() ||
                p1_prefix_sweep::running() || p1_pace_pilot::running() ||
                p1_all100_rank::running() || p1_depth_app::running()) {
                respondError(command, op, "p1_busy"); return;
            }
            if (!resume && !p1_depth_app::archive_replacement_allowed(
                    discard_unarchived)) {
                respondError(command, op,
                             "p1_checkpoint_archive_required"); return;
            }
            p1_depth_app::Config config{};
            config.discard_unarchived = discard_unarchived;
            if (!parseP2ExpectedPart(command.json, config.expected_part) ||
                !parseP1DepthModuleIdentity(command.json, config.module_id,
                                            direct_search_op) ||
                !parseP1Shuffle(command.json, config.shuffle,
                                config.manual_shuffle)) {
                respondError(command, op, "invalid_p1_depth_identity"); return;
            }
            const auto resume_decision = p1_depth_resume::check(resume,
                parseP2SameCemConfirmation(command.json),
                config.expected_part);
            if (resume_decision != p1_depth_resume::Decision::Allow) {
                respondError(command, op,
                    resume_decision ==
                        p1_depth_resume::Decision::ConfirmationRequired ?
                        "p1_depth_resume_confirmation_required" :
                        "p1_depth_resume_live_part_required");
                return;
            }
            if (resume && cem_generated_module::p1(config.module_id)) {
                respondError(command, op,
                             "physical_module_label_required_for_resume");
                return;
            }
            uint8_t depth_option = 0, pacing_option = 0;
            if (!parseP1DepthOption(command.json, "prefixDepth",
                                    "auto", "2", "3", depth_option) ||
                !parseP1DepthOption4(command.json, "pacingMode",
                                     "auto", "fast", "safe", "turbo",
                                     pacing_option)) {
                respondError(command, op, "invalid_p1_depth_profile"); return;
            }
            config.requested_depth = depth_option == 0 ? 0 :
                                     depth_option == 1 ? 2 : 3;
            config.rank_pacing = pacing_option == 1 ?
                p1_depth_app::RankPacing::Fast : pacing_option == 2 ?
                p1_depth_app::RankPacing::Safe : pacing_option == 3 ?
                p1_depth_app::RankPacing::Turbo :
                p1_depth_app::RankPacing::Auto;
            config.obd2 = connectionMode == p2_bench::ConnectionMode::Obd2;
            const bool bounded_suffix =
                strstr(command.json, "\"maxSuffixRequests\"") != nullptr;
            config.auto_continue = !bounded_suffix;
            if (bounded_suffix) {
                if (!parseP1Unsigned(command.json, "maxSuffixRequests",
                                     &config.max_suffix_requests) ||
                    !config.max_suffix_requests ||
                    config.max_suffix_requests > p1_depth_app::MaxSuffixSlice) {
                    respondError(command, op, "invalid_suffix_slice"); return;
                }
            }
            p1_depth_journal::Record saved{};
            uint32_t saved_generation = 0;
            uint32_t session_id = 0, fingerprint = 0;
            if (resume) {
                if (!parseP1Unsigned(command.json, "sessionId",
                                     &session_id) || !session_id ||
                    !parseP1Unsigned(command.json, "profileFingerprint",
                                     &fingerprint) || !fingerprint ||
                    !p1_depth_app::checkpoint_info(&saved,
                                                    &saved_generation) ||
                    saved.session_id != session_id ||
                    saved.profile_fingerprint != fingerprint ||
                    strcmp(saved.module_id, config.module_id) != 0 ||
                    (config.expected_part &&
                     saved.part != config.expected_part)) {
                    respondError(command, op,
                                 "p1_depth_checkpoint_mismatch"); return;
                }
            }
            if (p2AutoResumeArmed && !setP2AutoResume(false)) {
                respondError(command, op, "p2_auto_disarm_failed"); return;
            }
            const bool exit_required =
                    p2_bench::snapshot().programming_mode;
            const char *cleanup = p1StopError(
                    clearP1Session(), exit_required);
            if (cleanup[0]) {
                respondError(command, op, cleanup); return;
            }
            p1_status_json::invalidate_depth_discovery_cache();
            const bool started = resume ?
                p1_depth_app::resume(config, session_id, fingerprint) :
                p1_depth_app::start(config, &session_id);
            if (!started || !session_id) {
                respondError(command, op, resume ?
                    "p1_depth_resume_failed" : "p1_depth_start_failed");
                return;
            }
            p1DirectDepthSessionId = session_id;
            const uint8_t acknowledged_depth = resume ?
                p1_depth_journal::depth_value(saved.requested_depth) :
                config.requested_depth;
            const auto acknowledged_pacing = resume ?
                static_cast<p1_depth_app::RankPacing>(
                    p1_depth_journal::pacing_value(saved.requested_depth)) :
                config.rank_pacing;
            char response[512];
            const int written = snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"%s\",\"platform\":\"p1\","
                "\"searchProfile\":\"depth\",\"statusOp\":\"p1depthstatus\","
                "\"started\":true,\"sessionId\":%lu,"
                "\"moduleId\":\"%s\",\"moduleLabel\":\"%s\","
                "\"connMode\":\"%s\",\"part\":0,"
                "\"expectedPart\":%lu,"
                "\"checkpointPart\":%lu,\"identityPending\":true,"
                "\"profileId\":\"%s\",\"profileFingerprint\":%lu,"
                "\"prefixDepthRequested\":\"%s\","
                "\"pacingRequested\":\"%s\",\"error\":\"\"}",
                op, static_cast<unsigned long>(session_id),
                config.module_id, config.module_id, connectionModeName(),
                static_cast<unsigned long>(config.expected_part),
                static_cast<unsigned long>(resume ? saved.part : 0),
                p1_depth_app::ProfileId,
                static_cast<unsigned long>(resume ? fingerprint : 0),
                p1_depth_usb::depth(acknowledged_depth),
                p1_depth_usb::pacing(acknowledged_pacing));
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondP1StartAckFailure(command, op, session_id,
                    "p1_depth_start_overflow",
                    p1_depth_app::request_cancel, p1_depth_app::running,
                    [] {
                        const auto s = p1_depth_app::snapshot();
                        return s.can_released && !s.release_fault &&
                               !s.exit_tx_fault;
                    });
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1depthstatus") == 0) {
            const p1_depth_app::Status status = p1_depth_app::snapshot();
            uint32_t session_id = 0;
            if (strstr(command.json, "\"sessionId\"") &&
                (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                 session_id != status.session_id)) {
                respondError(command, op, "p1_depth_session_changed");
                return;
            }
            const p2_bench::Status bench = p2_bench::snapshot();
            const bool live_depth_identity = bench.identified &&
                status.part != 0 && bench.part == status.part &&
                (!status.found_hydrated ||
                 (cem_fingerprint::token_namespace(status.module_id) &&
                  bench.identity_repeat_confirmed &&
                  strcmp(bench.identity_fingerprint,
                         status.module_id) == 0));
            static char response[P1DepthStatusJsonCapacity];
            if (!p1_depth_usb::status_json(response, sizeof(response), op,
                status, live_depth_identity, bench.can_ready, bench.rmt_ready,
                bench.programming_mode))
                respondError(command, op, "p1_depth_status_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1depthrankpage") == 0) {
            uint32_t session_id = 0, position = 0, page = 0;
            uint32_t rank_run_generation = 0, rank_run_seed = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !parseP1Unsigned(command.json, "position", &position) ||
                !parseP1Unsigned(command.json, "page", &page) ||
                position > 2 || page >= 20) {
                respondError(command, op, "invalid_rank_page"); return;
            }
            const bool expected_run =
                    strstr(command.json, "\"rankRunGeneration\"") ||
                    strstr(command.json, "\"rankRunSeed\"");
            if (expected_run &&
                (!parseP1Unsigned(command.json, "rankRunGeneration",
                                  &rank_run_generation) ||
                 !rank_run_generation ||
                 !parseP1Unsigned(command.json, "rankRunSeed",
                                  &rank_run_seed) || !rank_run_seed)) {
                respondError(command, op, "invalid_rank_page_run"); return;
            }
            const p1_depth_app::Status status = p1_depth_app::snapshot();
            if (!session_id || status.session_id != session_id) {
                respondError(command, op, "p1_depth_session_changed");
                return;
            }
            std::array<p1_depth::CandidateEvidence, 5> rows{};
            static char response[StatusJsonCapacity];
            const auto page_code = p1_depth_app::rank_page(session_id,
                    static_cast<uint8_t>(position),
                    static_cast<uint8_t>(page), rank_run_generation,
                    rank_run_seed, &rows);
            if (page_code == p1_depth_app::RankPageCode::Available) {
                if (!p1_depth_usb::rank_page_json(response, sizeof(response),
                        status, position, page, rows)) {
                    respondError(command, op, "p1_depth_page_overflow");
                    return;
                }
            } else {
                const int written = snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1depthrankpage\","
                    "\"platform\":\"p1\",\"sessionId\":%lu,"
                    "\"moduleId\":\"%s\",\"position\":%lu,"
                    "\"page\":%lu,\"available\":false,"
                    "\"contextChanged\":%s,\"rows\":[],"
                    "\"error\":\"\"}",
                    static_cast<unsigned long>(session_id), status.module_id,
                    static_cast<unsigned long>(position),
                    static_cast<unsigned long>(page),
                    page_code == p1_depth_app::RankPageCode::ContextChanged ?
                        "true" : "false");
                if (written < 0 ||
                    written >= static_cast<int>(sizeof(response))) {
                    respondError(command, op, "p1_depth_page_overflow");
                    return;
                }
            }
            respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1depthstop") == 0) {
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id) {
                respondError(command, op, "invalid_session_id"); return;
            }
            const p1_depth_app::Status status = p1_depth_app::snapshot();
            if (status.session_id != session_id ||
                (p1_depth_app::running() &&
                 !p1_depth_app::request_cancel(session_id))) {
                respondError(command, op, "p1_depth_session_changed");
                return;
            }
            char response[192];
            snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1depthstop\","
                "\"platform\":\"p1\",\"sessionId\":%lu,"
                "\"stopping\":true,\"error\":\"\"}",
                static_cast<unsigned long>(session_id));
            respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1depthreveal") == 0) {
            if (!unlocked()) {
                respondError(command, op, "button_required"); return;
            }
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id) {
                respondError(command, op, "invalid_session_id"); return;
            }
            p1_wire::Pin wire{};
            if (!p1_depth_app::reveal_verified(session_id, &wire)) {
                respondError(command, op, "p1_depth_pin_unverified");
                return;
            }
            const p1_depth_app::Status status = p1_depth_app::snapshot();
            char response[448];
            const int written = snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1depthreveal\","
                "\"platform\":\"p1\",\"sessionId\":%lu,"
                "\"moduleId\":\"%s\",\"part\":%lu,"
                "\"profileId\":\"%s\",\"profileFingerprint\":%lu,"
                "\"verified\":true,\"confirmationCount\":2,"
                "\"pinEncoding\":\"wire\","
                "\"wirePin\":\"%02X%02X%02X%02X%02X%02X\","
                "\"logicalPin\":\"%02X%02X%02X%02X%02X%02X\","
                "\"error\":\"\"}",
                static_cast<unsigned long>(session_id), status.module_id,
                static_cast<unsigned long>(status.part), status.profile_id,
                static_cast<unsigned long>(status.profile_fingerprint),
                wire[0], wire[1], wire[2], wire[3], wire[4], wire[5],
                status.logical_pin[0], status.logical_pin[1],
                status.logical_pin[2], status.logical_pin[3],
                status.logical_pin[4], status.logical_pin[5]);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_depth_reveal_overflow");
            else respond(command, response, true);
            return;
        }
        {
            const p1_validation_json::Callbacks val_cb{
                const_cast<Command *>(&command),
                [](void *c, const char *j, bool s) {
                    respond(*static_cast<const Command *>(c), j, s);
                },
                [](void *c, const char *o, const char *e) {
                    respondError(*static_cast<const Command *>(c), o, e);
                },
            };
            const bool val_idle = p1_app::worker_idle() &&
                p1_alt_app::worker_idle() && p2_app::worker_idle() &&
                !running && !p1Transfer;
            if (p1_validation_json::try_handle_command(
                    op, command.json, val_idle, val_cb)) return;
        }
        if (strcmp(op, "p1adaptstart") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            if (!p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
                !p2_app::worker_idle() || running || p1Transfer ||
                p1_rank_validation::running() || p1_adapt::running()) {
                respondError(command, op, "p1_busy"); return;
            }
            p1_adapt::Config config{};
            if (!parseP2ExpectedPart(command.json, config.expected_part)) {
                respondError(command, op, "invalid_expected_part"); return;
            }
            if (!parseP1AdaptiveModuleId(command.json, config.module_id)) {
                respondError(command, op, "invalid_module_id"); return;
            }
            if (!parseP1Shuffle(command.json, config.shuffle,
                                config.manual_shuffle)) {
                respondError(command, op, "invalid_p1_shuffle"); return;
            }
            uint32_t session_id = 0;
            if (!p1_adapt::start(config, &session_id) || !session_id) {
                respondError(command, op, "p1_adaptive_start_failed"); return;
            }
            char response[320];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1adaptstart\","
                    "\"platform\":\"p1\",\"started\":true,"
                    "\"state\":\"running\",\"phase\":\"identify\","
                    "\"sessionId\":%lu,\"moduleId\":\"%s\","
                    "\"part\":0,\"maxTrials\":%lu,"
                    "\"maxRuntimeSec\":%lu,\"checkpointWrites\":0,"
                    "\"searchAuthorized\":false,\"error\":\"\"}",
                    static_cast<unsigned long>(session_id), config.module_id,
                    static_cast<unsigned long>(p1_adapt::MaxTrials),
                    static_cast<unsigned long>(p1_adapt::MaxRuntimeSeconds));
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondP1StartAckFailure(command, op, session_id,
                    "p1_adaptive_start_overflow",
                    p1_adapt::request_cancel, p1_adapt::running,
                    [] {
                        const auto s = p1_adapt::snapshot();
                        return strcmp(s.error,
                            "p1_adapt_transport_release_failed") != 0;
                    });
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1adaptstatus") == 0) {
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id) {
                respondError(command, op, "invalid_session_id"); return;
            }
            const p1_adapt::Summary status = p1_adapt::snapshot();
            if (status.session_id != session_id) {
                respondError(command, op, "p1_adaptive_session_changed");
                return;
            }
            char response[StatusJsonCapacity];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1adaptstatus\","
                    "\"platform\":\"p1\",\"state\":\"%s\","
                    "\"phase\":\"%s\",\"sessionId\":%lu,"
                    "\"moduleId\":\"%s\",\"part\":%lu,"
                    "\"shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"shuffleConfirmed\":%s,\"connMode\":\"%s\","
                    "\"pacingActive\":\"safe\",\"spacingUs\":5000,"
                    "\"stage\":%u,\"pass\":%u,\"candidate\":%u,"
                    "\"completedStages\":%u,\"attempted\":%lu,"
                    "\"valid\":%lu,\"pairsCompleted\":%lu,"
                    "\"captureFaults\":%lu,\"canFaults\":%lu,"
                    "\"unexpectedFrames\":%lu,"
                    "\"nonstandardReplies\":%lu,"
                    "\"positiveObserved\":%s,\"aFirstPairs\":%lu,"
                    "\"bFirstPairs\":%lu,"
                    "\"orderBiasMeanUs\":%.4f,\"orderBiasSdUs\":%.4f,"
                    "\"elapsedSec\":%lu,\"maxTrials\":%lu,"
                    "\"maxRuntimeSec\":%lu,"
                    "\"controlMeanUs\":%.4f,\"controlSdUs\":%.4f,"
                    "\"pairedSdMedianUs\":%.4f,\"leader\":[%u,%u],"
                    "\"rankStable\":%s,\"holdoutCandidate\":%u,"
                    "\"holdoutRival\":%u,\"holdoutPairs\":%u,"
                    "\"holdoutPositiveBlocks\":%u,"
                    "\"holdoutNegativeBlocks\":%u,"
                    "\"holdoutBlockSdUs\":%.4f,"
                    "\"holdoutMeanUs\":%.4f,\"holdoutSdUs\":%.4f,"
                    "\"holdoutCiLowUs\":%.4f,"
                    "\"holdoutCiHighUs\":%.4f,"
                    "\"checkpointWrites\":0,\"searchAuthorized\":false,"
                    "\"reason\":\"%s\",\"error\":\"%s\"}",
                    p1_adapt::state_name(status.state),
                    p1_adapt::phase_name(status.phase),
                    static_cast<unsigned long>(status.session_id),
                    status.module_id, static_cast<unsigned long>(status.part),
                    status.shuffle[0], status.shuffle[1], status.shuffle[2],
                    status.shuffle[3], status.shuffle[4], status.shuffle[5],
                    status.part ? "true" : "false", connectionModeName(),
                    status.stage, status.pass, status.candidate,
                    status.completed_stages,
                    static_cast<unsigned long>(status.attempted),
                    static_cast<unsigned long>(status.valid),
                    static_cast<unsigned long>(status.pairs_completed),
                    static_cast<unsigned long>(status.capture_faults),
                    static_cast<unsigned long>(status.can_faults),
                    static_cast<unsigned long>(status.unexpected_frames),
                    static_cast<unsigned long>(status.nonstandard_replies),
                    status.positive_observed ? "true" : "false",
                    static_cast<unsigned long>(status.a_first_pairs),
                    static_cast<unsigned long>(status.b_first_pairs),
                    status.order_bias_mean_us, status.order_bias_sd_us,
                    static_cast<unsigned long>(status.elapsed_sec),
                    static_cast<unsigned long>(p1_adapt::MaxTrials),
                    static_cast<unsigned long>(p1_adapt::MaxRuntimeSeconds),
                    status.control_mean_us, status.control_sd_us,
                    status.paired_sd_median_us,
                    status.leader[0], status.leader[1],
                    status.rank_stable ? "true" : "false",
                    status.holdout_candidate, status.holdout_rival,
                    status.holdout_pairs, status.holdout_positive_blocks,
                    status.holdout_negative_blocks,
                    status.holdout_block_sd_us,
                    status.holdout_mean_us, status.holdout_sd_us,
                    status.holdout_ci_low_us, status.holdout_ci_high_us,
                    status.reason, status.error);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_adaptive_status_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1adaptpage") == 0) {
            uint32_t session_id = 0, stage = 0, pass = 0, offset = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id ||
                !parseP1Unsigned(command.json, "stage", &stage) ||
                stage >= 3 ||
                !parseP1Unsigned(command.json, "pass", &pass) ||
                pass >= 2 ||
                !parseP1Unsigned(command.json, "offset", &offset) ||
                offset > 80 || offset % 20u != 0u) {
                respondError(command, op, "invalid_adaptive_page"); return;
            }
            p1_adapt::Page page{};
            if (!p1_adapt::page(session_id, static_cast<uint8_t>(stage),
                                static_cast<uint8_t>(pass),
                                static_cast<uint8_t>(offset), page)) {
                respondError(command, op, "adaptive_page_not_ready");
                return;
            }
            static char response[StatusJsonCapacity];
            size_t used = 0;
            const auto append = [&](const char *fmt, auto... args) {
                if (used >= sizeof(response)) return false;
                const int count = std::snprintf(response + used,
                        sizeof(response) - used, fmt, args...);
                if (count < 0 || static_cast<size_t>(count) >=
                                 sizeof(response) - used) return false;
                used += static_cast<size_t>(count);
                return true;
            };
            bool ok = append(
                    "{\"proto\":1,\"op\":\"p1adaptpage\","
                    "\"platform\":\"p1\",\"sessionId\":%lu,"
                    "\"moduleId\":\"%s\",\"part\":%lu,"
                    "\"shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"stage\":%u,\"pass\":%u,\"offset\":%u,"
                    "\"activeCandidates\":%u,"
                    "\"blockMeanUs\":%.4f,\"blockSdUs\":%.4f,"
                    "\"rows\":[",
                    static_cast<unsigned long>(page.session_id),
                    page.module_id, static_cast<unsigned long>(page.part),
                    page.shuffle[0], page.shuffle[1], page.shuffle[2],
                    page.shuffle[3], page.shuffle[4], page.shuffle[5],
                    page.stage, page.pass, page.offset,
                    page.active_candidates, page.block_mean_us,
                    page.block_sd_us);
            for (unsigned i = 0; i < page.count && ok; ++i) {
                const auto &row = page.rows[i];
                ok = append("%s[%u,%u,%.4f,%.4f,%u,%u,%s]",
                        i ? "," : "", row.rank, row.byte, row.mean_us,
                        row.sd_us, row.duos, row.pairs,
                        row.retained ? "true" : "false");
            }
            if (ok) ok = append("],\"next\":%d,\"error\":\"\"}",
                                offset + page.count < 100u ?
                                static_cast<int>(offset + page.count) : -1);
            if (!ok) respondError(command, op, "p1_adaptive_page_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1adaptstop") == 0) {
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id) {
                respondError(command, op, "invalid_session_id"); return;
            }
            const p1_adapt::Summary before = p1_adapt::snapshot();
            if (before.session_id != session_id) {
                respondError(command, op, "p1_adaptive_session_changed");
                return;
            }
            if (p1_adapt::running()) {
                if (!p1_adapt::request_cancel(session_id)) {
                    respondError(command, op, "p1_adaptive_stop_failed");
                    return;
                }
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_adapt::running() && esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_adapt::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            }
            const p1_adapt::Summary stopped = p1_adapt::snapshot();
            const p2_bench::Status bus = p2_bench::snapshot();
            if (bus.can_ready || bus.rmt_ready || bus.programming_mode) {
                respondError(command, op, "p1_transport_release_failed");
                return;
            }
            if (stopped.state == p1_adapt::State::Error || stopped.error[0]) {
                respondError(command, op, stopped.error[0] ?
                             stopped.error : "p1_worker_cleanup_failed");
                return;
            }
            char response[240];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1adaptstop\","
                    "\"platform\":\"p1\",\"sessionId\":%lu,"
                    "\"state\":\"%s\",\"canReady\":false,"
                    "\"checkpointWrites\":0,"
                    "\"searchAuthorized\":false,\"error\":\"\"}",
                    static_cast<unsigned long>(session_id),
                    p1_adapt::state_name(stopped.state));
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_adaptive_stop_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1all100start") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            if (connectionMode != p2_bench::ConnectionMode::Bench) {
                respondError(command, op, "p1_all100_bench_required"); return;
            }
            if (!p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
                !p2_app::worker_idle() || running || p1Transfer ||
                p1_rank_validation::running() || p1_adapt::running() ||
                p1_prefix_sweep::running() || p1_pace_pilot::running() ||
                p1_all100_rank::running()) {
                respondError(command, op, "p1_busy"); return;
            }
            p1_all100_rank::Config config{};
            uint32_t position = 0, spacing = 5000;
            if ((strstr(command.json, "\"expectedPart\"") &&
                 !parseP2ExpectedPart(command.json,
                                      config.expected_part)) ||
                !parseP1Unsigned(command.json, "position", &position) ||
                position > 2 ||
                (strstr(command.json, "\"spacingUs\"") &&
                 !parseP1Unsigned(command.json, "spacingUs", &spacing)) ||
                (spacing != 5000 && spacing != 1000) ||
                !parseP1AdaptiveModuleId(command.json, config.module_id) ||
                !parseP1ReferencePrefix(command.json,
                                        static_cast<uint8_t>(position),
                                        config.prefix) ||
                !parseP1Shuffle(command.json, config.shuffle,
                                config.manual_shuffle)) {
                respondError(command, op, "all100_settings_invalid"); return;
            }
            config.position = static_cast<uint8_t>(position);
            config.spacing_us = spacing;
            p1_bench::set_connection_mode(connectionMode);
            uint32_t session_id = 0;
            if (!p1_all100_rank::start(config, &session_id) || !session_id) {
                respondError(command, op, "p1_all100_start_failed"); return;
            }
            char prefix_text[5]{};
            for (unsigned i = 0; i < config.position; ++i)
                std::snprintf(prefix_text + 2u * i, 3, "%02X",
                              config.prefix[i]);
            char response[512];
            // 409 JSON bytes at the largest session ID, 17-character module
            // label (echoed twice), and four-digit prior prefix.
            static_assert(sizeof(response) > 409,
                          "P1 all-100 start acknowledgement must fit");
            const int written = std::snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1all100start\","
                "\"platform\":\"p1\",\"state\":\"running\","
                "\"started\":true,\"sessionId\":%lu,"
                "\"profileId\":\"%s\",\"moduleId\":\"%s\","
                "\"module\":\"%s\","
                "\"workerAffinity\":\"%s\","
                "\"part\":0,\"position\":%u,\"prefix\":\"%s\","
                "\"spacingUs\":%lu,\"connMode\":\"bench\","
                "\"maxAuthorizationRequests\":%lu,"
                "\"maxRuntimeSec\":%lu,\"checkpointWrites\":0,"
                "\"searchAuthorized\":false,\"error\":\"\"}",
                static_cast<unsigned long>(session_id),
                p1_all100_rank::ProfileId, config.module_id,
                config.module_id,
                p1_all100_rank::WorkerAffinityCpu1 ? "cpu1" : "unrestricted",
                config.position, prefix_text,
                static_cast<unsigned long>(config.spacing_us),
                static_cast<unsigned long>(p1_all100_rank::MaxTrials),
                static_cast<unsigned long>(p1_all100_rank::MaxRuntimeSeconds));
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondP1StartAckFailure(command, op, session_id,
                    "p1_all100_start_overflow",
                    p1_all100_rank::request_cancel, p1_all100_rank::running,
                    [] { return p1_all100_rank::snapshot().can_released; });
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1all100stat") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id) {
                respondError(command, op, "invalid_session_id"); return;
            }
            const p1_all100_rank::Status s = p1_all100_rank::snapshot();
            if (s.session_id != session_id) {
                respondError(command, op, "p1_all100_session_changed");
                return;
            }
            char prefix_text[5]{};
            for (unsigned i = 0; i < s.position; ++i)
                std::snprintf(prefix_text + 2u * i, 3, "%02X",
                              s.prefix[i]);
            char response[StatusJsonCapacity];
            const int written = std::snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1all100stat\","
                "\"platform\":\"p1\",\"state\":\"%s\","
                "\"sessionId\":%lu,\"profileId\":\"%s\","
                "\"workerAffinity\":\"%s\","
                "\"profileFingerprint\":%lu,\"moduleId\":\"%s\","
                "\"module\":\"%s\","
                "\"part\":%lu,\"shuffle\":[%u,%u,%u,%u,%u,%u],"
                "\"shuffleSource\":\"%s\",\"shuffleConfirmed\":%s,"
                "\"connMode\":\"bench\",\"position\":%u,"
                "\"prefix\":\"%s\",\"spacingUs\":%lu,"
                "\"activePass\":%u,\"activeBlock\":%u,"
                "\"activeCandidate\":%u,\"completedCells\":%u,"
                "\"attempted\":%lu,\"valid\":%lu,"
                "\"captureFaults\":%lu,\"canFaults\":%lu,"
                "\"unexpectedFrames\":%lu,\"nonstandardReplies\":%lu,"
                "\"positiveReplies\":%lu,\"passLeaders\":[%u,%u],"
                "\"pooledLeader\":%u,\"leadersAgree\":%s,"
                "\"pooledMarginUs\":%.5f,"
                "\"combinedTop3Accepted\":%s,"
                "\"pooledTop3\":[%u,%u,%u],"
                "\"passTop3\":[[%u,%u,%u],[%u,%u,%u]],"
                "\"pooledLeaderPassRanks\":[%u,%u],"
                "\"nearTieCount\":%u,"
                "\"top3OverlapCount\":%u,"
                "\"passNearTieCount\":[%u,%u],"
                "\"canReleased\":%s,"
                "\"elapsedSec\":%lu,\"maxAuthorizationRequests\":%lu,"
                "\"maxRuntimeSec\":%lu,\"checkpointWrites\":0,"
                "\"searchAuthorized\":false,"
                "\"reason\":\"%s\",\"error\":\"%s\"}",
                p1_all100_rank::state_name(s.state),
                static_cast<unsigned long>(s.session_id), s.profile_id,
                p1_all100_rank::WorkerAffinityCpu1 ? "cpu1" : "unrestricted",
                static_cast<unsigned long>(s.profile_fingerprint), s.module_id,
                s.module_id,
                static_cast<unsigned long>(s.part),
                s.shuffle[0], s.shuffle[1], s.shuffle[2],
                s.shuffle[3], s.shuffle[4], s.shuffle[5],
                s.shuffle_source, s.part ? "true" : "false",
                s.position, prefix_text,
                static_cast<unsigned long>(s.spacing_us),
                s.active_pass, s.active_block, s.active_candidate,
                s.completed_cells,
                static_cast<unsigned long>(s.attempted),
                static_cast<unsigned long>(s.valid),
                static_cast<unsigned long>(s.capture_faults),
                static_cast<unsigned long>(s.can_faults),
                static_cast<unsigned long>(s.unexpected_frames),
                static_cast<unsigned long>(s.nonstandard_replies),
                static_cast<unsigned long>(s.positive_replies),
                s.pass_leader[0], s.pass_leader[1], s.pooled_leader,
                s.leaders_agree ? "true" : "false", s.pooled_margin_us,
                s.combined_top3_accepted ? "true" : "false",
                s.pooled_top3[0], s.pooled_top3[1], s.pooled_top3[2],
                s.pass_top3[0][0], s.pass_top3[0][1],
                s.pass_top3[0][2], s.pass_top3[1][0],
                s.pass_top3[1][1], s.pass_top3[1][2],
                s.pooled_leader_pass_rank[0],
                s.pooled_leader_pass_rank[1], s.near_tie_count,
                s.top3_overlap_count,
                s.pass_near_tie_count[0], s.pass_near_tie_count[1],
                s.can_released ? "true" : "false",
                static_cast<unsigned long>(s.elapsed_sec),
                static_cast<unsigned long>(p1_all100_rank::MaxTrials),
                static_cast<unsigned long>(p1_all100_rank::MaxRuntimeSeconds),
                s.reason, s.error);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_all100_status_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1all100page") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            uint32_t session_id = 0, index = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !parseP1Unsigned(command.json, "index", &index) ||
                index >= p1_all100_rank::Candidates /
                             p1_all100_rank::PageSize) {
                respondError(command, op, "invalid_all100_page"); return;
            }
            std::array<p1_all100_rank::Row,
                       p1_all100_rank::PageSize> rows{};
            if (!p1_all100_rank::page(session_id, index, &rows)) {
                respondError(command, op, "p1_all100_session_changed");
                return;
            }
            const p1_all100_rank::Status s = p1_all100_rank::snapshot();
            char response[StatusJsonCapacity];
            int used = std::snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1all100page\","
                "\"platform\":\"p1\",\"sessionId\":%lu,"
                "\"profileId\":\"%s\",\"profileFingerprint\":%lu,"
                "\"module\":\"%s\",\"part\":%lu,"
                "\"index\":%lu,\"rows\":[",
                static_cast<unsigned long>(session_id), s.profile_id,
                static_cast<unsigned long>(s.profile_fingerprint),
                s.module_id,
                static_cast<unsigned long>(s.part),
                static_cast<unsigned long>(index));
            if (used < 0 || used >= static_cast<int>(sizeof(response))) {
                respondError(command, op, "p1_all100_page_overflow");
                return;
            }
            for (unsigned i = 0; i < rows.size(); ++i) {
                const auto &r = rows[i];
                const int added = std::snprintf(
                    response + used, sizeof(response) - used,
                    "%s{\"candidate\":%u,\"blocks\":[%u,%u],"
                    "\"passMeanUs\":[%.5f,%.5f],"
                    "\"passMedianUs\":[%.5f,%.5f],"
                    "\"pooledMeanUs\":%.5f}",
                    i ? "," : "", r.candidate,
                    r.blocks[0], r.blocks[1],
                    r.trimmed_mean_us[0], r.trimmed_mean_us[1],
                    r.median_us[0], r.median_us[1],
                    r.pooled_mean_us);
                if (added < 0 || added >=
                    static_cast<int>(sizeof(response) - used)) {
                    respondError(command, op, "p1_all100_page_overflow");
                    return;
                }
                used += added;
            }
            const int added = std::snprintf(
                response + used, sizeof(response) - used,
                "],\"error\":\"\"}");
            if (added < 0 || added >=
                static_cast<int>(sizeof(response) - used))
                respondError(command, op, "p1_all100_page_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1all100stop") == 0) {
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id ||
                p1_all100_rank::snapshot().session_id != session_id) {
                respondError(command, op, "p1_all100_session_changed");
                return;
            }
            if (p1_all100_rank::running()) {
                p1_all100_rank::request_cancel(session_id);
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_all100_rank::running() &&
                       esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_all100_rank::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            }
            const p1_all100_rank::Status stopped =
                p1_all100_rank::snapshot();
            const p2_bench::Status bus = p2_bench::snapshot();
            if (!stopped.can_released || bus.can_ready || bus.rmt_ready ||
                bus.programming_mode) {
                respondError(command, op, "p1_transport_release_failed");
                return;
            }
            if (stopped.state == p1_all100_rank::State::Error ||
                stopped.error[0]) {
                respondError(command, op, stopped.error[0] ?
                             stopped.error : "p1_worker_cleanup_failed");
                return;
            }
            char response[300];
            const int written = std::snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1all100stop\","
                "\"platform\":\"p1\",\"sessionId\":%lu,"
                "\"profileId\":\"%s\",\"profileFingerprint\":%lu,"
                "\"module\":\"%s\",\"part\":%lu,"
                "\"state\":\"%s\",\"canReady\":false,"
                "\"checkpointWrites\":0,\"error\":\"%s\"}",
                static_cast<unsigned long>(session_id),
                stopped.profile_id,
                static_cast<unsigned long>(stopped.profile_fingerprint),
                stopped.module_id,
                static_cast<unsigned long>(stopped.part),
                p1_all100_rank::state_name(stopped.state), stopped.error);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_all100_stop_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1pacego") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            if (connectionMode != p2_bench::ConnectionMode::Bench) {
                respondError(command, op, "p1_pace_bench_required"); return;
            }
            if (!p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
                !p2_app::worker_idle() || running || p1Transfer ||
                p1_rank_validation::running() || p1_adapt::running() ||
                p1_prefix_sweep::running() || p1_pace_pilot::running() ||
                p1_all100_rank::running()) {
                respondError(command, op, "p1_busy"); return;
            }
            p1_pace_pilot::Config config{};
            uint32_t a = 0, b = 0, position = 0;
            if ((strstr(command.json, "\"expectedPart\"") &&
                 !parseP2ExpectedPart(command.json,
                                      config.expected_part)) ||
                !parseP1Unsigned(command.json, "position", &position) ||
                position > 2 ||
                !parseP1Unsigned(command.json, "a", &a) || a > 99 ||
                !parseP1Unsigned(command.json, "b", &b) || b > 99 || a == b) {
                respondError(command, op, "part_or_candidate_invalid");
                return;
            }
            if (!parseP1AdaptiveModuleId(command.json, config.module_id) ||
                !parseP1ReferencePrefix(command.json,
                                        static_cast<uint8_t>(position),
                                        config.prefix) ||
                !parseP1Shuffle(command.json, config.shuffle,
                                config.manual_shuffle)) {
                respondError(command, op, "module_or_shuffle_invalid");
                return;
            }
            config.position = static_cast<uint8_t>(position);
            config.a = static_cast<uint8_t>(a);
            config.b = static_cast<uint8_t>(b);
            p1_bench::set_connection_mode(connectionMode);
            uint32_t session_id = 0;
            if (!p1_pace_pilot::start(config, &session_id) || !session_id) {
                respondError(command, op, "p1_pace_start_failed"); return;
            }
            char prefix_text[5]{};
            for (unsigned i = 0; i < config.position; ++i)
                std::snprintf(prefix_text + 2u * i, 3, "%02X",
                              config.prefix[i]);
            char response[380];
            const int written = std::snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1pacego\","
                "\"platform\":\"p1\",\"state\":\"running\","
                "\"started\":true,\"sessionId\":%lu,"
                "\"moduleId\":\"%s\",\"part\":0,"
                "\"position\":%u,\"prefix\":\"%s\","
                "\"a\":%u,\"b\":%u,\"connMode\":\"bench\","
                "\"maxAuthorizationRequests\":%lu,"
                "\"maxRuntimeSec\":%lu,"
                "\"checkpointWrites\":0,\"error\":\"\"}",
                static_cast<unsigned long>(session_id), config.module_id,
                config.position, prefix_text, config.a, config.b,
                static_cast<unsigned long>(p1_pace_pilot::MaxTrials),
                static_cast<unsigned long>(p1_pace_pilot::MaxRuntimeSeconds));
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondP1StartAckFailure(command, op, session_id,
                    "p1_pace_start_overflow",
                    p1_pace_pilot::request_cancel, p1_pace_pilot::running,
                    [] { return p1_pace_pilot::snapshot().can_released; });
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1pacestat") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id) {
                respondError(command, op, "invalid_session_id"); return;
            }
            const p1_pace_pilot::Status status =
                p1_pace_pilot::snapshot();
            if (status.session_id != session_id) {
                respondError(command, op, "p1_pace_session_changed");
                return;
            }
            char response[StatusJsonCapacity];
            char prefix_text[5]{};
            for (unsigned i = 0; i < status.position; ++i)
                std::snprintf(prefix_text + 2u * i, 3, "%02X",
                              status.prefix[i]);
            const p1_pace_pilot::TierStatus &s = status.safe;
            const p1_pace_pilot::TierStatus &f = status.fast;
            const int written = std::snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1pacestat\","
                "\"platform\":\"p1\",\"state\":\"%s\","
                "\"sessionId\":%lu,\"moduleId\":\"%s\","
                "\"part\":%lu,\"shuffle\":[%u,%u,%u,%u,%u,%u],"
                "\"shuffleConfirmed\":%s,\"shuffleSource\":\"%s\","
                "\"connMode\":\"bench\","
                "\"position\":%u,\"prefix\":\"%s\","
                "\"a\":%u,\"b\":%u,"
                "\"activeTier\":\"%s\",\"completedBlocks\":%u,"
                "\"ciValid\":%s,\"elapsedSec\":%lu,"
                "\"canReleased\":%s,"
                "\"maxAuthorizationRequests\":%lu,"
                "\"maxRuntimeSec\":%lu,"
                "\"checkpointWrites\":0,"
                "\"safe\":{\"attempted\":%lu,\"valid\":%lu,"
                "\"captureFaults\":%lu,\"canFaults\":%lu,"
                "\"unexpectedFrames\":%lu,\"nonstandardReplies\":%lu,"
                "\"positiveReplies\":%lu,\"completedBlocks\":%u,"
                "\"meanUs\":%.5f,\"medianUs\":%.5f,"
                "\"blockSdUs\":%.5f,"
                "\"ciLowUs\":%.5f,\"ciHighUs\":%.5f,"
                "\"orderBiasUs\":%.5f},"
                "\"fast\":{\"attempted\":%lu,\"valid\":%lu,"
                "\"captureFaults\":%lu,\"canFaults\":%lu,"
                "\"unexpectedFrames\":%lu,\"nonstandardReplies\":%lu,"
                "\"positiveReplies\":%lu,\"completedBlocks\":%u,"
                "\"meanUs\":%.5f,\"medianUs\":%.5f,"
                "\"blockSdUs\":%.5f,"
                "\"ciLowUs\":%.5f,\"ciHighUs\":%.5f,"
                "\"orderBiasUs\":%.5f},"
                "\"fastMinusSafeMeanUs\":%.5f,"
                "\"fastMinusSafeBlockSdUs\":%.5f,"
                "\"fastMinusSafeCiLowUs\":%.5f,"
                "\"fastMinusSafeCiHighUs\":%.5f,"
                "\"reason\":\"%s\",\"error\":\"%s\"}",
                p1_pace_pilot::state_name(status.state),
                static_cast<unsigned long>(status.session_id),
                status.module_id, static_cast<unsigned long>(status.part),
                status.shuffle[0], status.shuffle[1], status.shuffle[2],
                status.shuffle[3], status.shuffle[4], status.shuffle[5],
                status.part ? "true" : "false", status.shuffle_source,
                status.position, prefix_text, status.a, status.b,
                p1_pace_pilot::tier_name(status.active_tier),
                status.completed_blocks,
                status.completed_blocks == p1_pace_pilot::Blocks ?
                    "true" : "false",
                static_cast<unsigned long>(status.elapsed_sec),
                status.can_released ? "true" : "false",
                static_cast<unsigned long>(p1_pace_pilot::MaxTrials),
                static_cast<unsigned long>(p1_pace_pilot::MaxRuntimeSeconds),
                static_cast<unsigned long>(s.attempted),
                static_cast<unsigned long>(s.valid),
                static_cast<unsigned long>(s.capture_faults),
                static_cast<unsigned long>(s.can_faults),
                static_cast<unsigned long>(s.unexpected_frames),
                static_cast<unsigned long>(s.nonstandard_replies),
                static_cast<unsigned long>(s.positive_replies),
                s.completed_blocks, s.signal_mean_us,
                s.median_mean_us,
                s.signal_block_sd_us, s.signal_ci_low_us,
                s.signal_ci_high_us, s.order_bias_mean_us,
                static_cast<unsigned long>(f.attempted),
                static_cast<unsigned long>(f.valid),
                static_cast<unsigned long>(f.capture_faults),
                static_cast<unsigned long>(f.can_faults),
                static_cast<unsigned long>(f.unexpected_frames),
                static_cast<unsigned long>(f.nonstandard_replies),
                static_cast<unsigned long>(f.positive_replies),
                f.completed_blocks, f.signal_mean_us,
                f.median_mean_us,
                f.signal_block_sd_us, f.signal_ci_low_us,
                f.signal_ci_high_us, f.order_bias_mean_us,
                status.fast_minus_safe_mean_us,
                status.fast_minus_safe_block_sd_us,
                status.fast_minus_safe_ci_low_us,
                status.fast_minus_safe_ci_high_us,
                status.reason, status.error);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_pace_status_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1pacepage") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            uint32_t session_id = 0, index = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !parseP1Unsigned(command.json, "index", &index) ||
                index >= p1_pace_pilot::Blocks) {
                respondError(command, op, "invalid_pace_page"); return;
            }
            p1_pace_pilot::Block block{};
            if (!p1_pace_pilot::block(session_id, index, &block)) {
                respondError(command, op, "p1_pace_block_not_ready");
                return;
            }
            char response[430];
            const int written = std::snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1pacepage\","
                "\"platform\":\"p1\",\"sessionId\":%lu,"
                "\"index\":%u,\"part\":%lu,"
                "\"safeMeanUs\":%.5f,\"fastMeanUs\":%.5f,"
                "\"safeMedianUs\":%.5f,\"fastMedianUs\":%.5f,"
                "\"safeOrderBiasUs\":%.5f,"
                "\"fastOrderBiasUs\":%.5f,\"error\":\"\"}",
                static_cast<unsigned long>(session_id),
                static_cast<unsigned>(index),
                static_cast<unsigned long>(
                    p1_pace_pilot::snapshot().part),
                block.safe_signal_us, block.fast_signal_us,
                block.safe_median_us, block.fast_median_us,
                block.safe_order_bias_us, block.fast_order_bias_us);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_pace_page_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1pacestop") == 0) {
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id ||
                p1_pace_pilot::snapshot().session_id != session_id) {
                respondError(command, op, "p1_pace_session_changed");
                return;
            }
            if (p1_pace_pilot::running()) {
                p1_pace_pilot::request_cancel(session_id);
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_pace_pilot::running() &&
                       esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_pace_pilot::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            }
            const p1_pace_pilot::Status stopped =
                p1_pace_pilot::snapshot();
            const p2_bench::Status bus = p2_bench::snapshot();
            if (!stopped.can_released || bus.can_ready || bus.rmt_ready ||
                bus.programming_mode) {
                respondError(command, op, "p1_transport_release_failed");
                return;
            }
            if (stopped.state == p1_pace_pilot::State::Error ||
                stopped.error[0]) {
                respondError(command, op, stopped.error[0] ?
                             stopped.error : "p1_worker_cleanup_failed");
                return;
            }
            char response[240];
            const int written = std::snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1pacestop\","
                "\"platform\":\"p1\",\"sessionId\":%lu,"
                "\"state\":\"%s\",\"canReady\":false,"
                "\"checkpointWrites\":0,\"error\":\"%s\"}",
                static_cast<unsigned long>(session_id),
                p1_pace_pilot::state_name(stopped.state), stopped.error);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_pace_stop_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1prefixstart") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            if (connectionMode != p2_bench::ConnectionMode::Bench) {
                respondError(command, op, "p1_prefix_bench_required"); return;
            }
            if (!p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
                !p2_app::worker_idle() || running || p1Transfer ||
                p1_rank_validation::running() || p1_adapt::running() ||
                p1_prefix_sweep::running()) {
                respondError(command, op, "p1_busy"); return;
            }
            p1_prefix_sweep::Config config{};
            if (!parseP2ExpectedPart(command.json, config.expected_part) ||
                !config.expected_part) {
                respondError(command, op, "nonzero_expected_part_required");
                return;
            }
            if (!parseP1AdaptiveModuleId(command.json, config.module_id) ||
                !config.module_id[0]) {
                respondError(command, op, "module_id_required"); return;
            }
            if (!parseP1ThreeBytePrefix(command.json,
                                        config.logical_prefix)) {
                respondError(command, op, "prefix_6_bcd_digits_required");
                return;
            }
            if (!parseP1Shuffle(command.json, config.shuffle,
                                config.manual_shuffle)) {
                respondError(command, op, "invalid_p1_shuffle"); return;
            }
            p1_bench::set_connection_mode(connectionMode);
            uint32_t session_id = 0;
            if (!p1_prefix_sweep::start(config, &session_id) || !session_id) {
                respondError(command, op, "p1_prefix_start_failed"); return;
            }
            char response[370];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1prefixstart\","
                    "\"platform\":\"p1\",\"started\":true,"
                    "\"state\":\"running\",\"sessionId\":%lu,"
                    "\"moduleId\":\"%s\",\"part\":0,"
                    "\"maxCandidates\":%lu,"
                    "\"maxAuthorizationRequests\":%lu,"
                    "\"maxRuntimeSec\":%lu,\"checkpointWrites\":0,"
                    "\"searchProfile\":\"knownPrefix3+3\","
                    "\"knownPrefixOnly\":true,\"error\":\"\"}",
                    static_cast<unsigned long>(session_id), config.module_id,
                    static_cast<unsigned long>(p1_prefix_sweep::MaxCandidates),
                    static_cast<unsigned long>(
                        p1_prefix_sweep::MaxAuthorizationRequests),
                    static_cast<unsigned long>(
                        p1_prefix_sweep::MaxRuntimeSeconds));
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondP1StartAckFailure(command, op, session_id,
                    "p1_prefix_start_overflow",
                    p1_prefix_sweep::request_cancel, p1_prefix_sweep::running,
                    [] {
                        const auto s = p1_prefix_sweep::snapshot();
                        return s.can_released && s.rmt_released &&
                               !s.exit_tx_fault;
                    });
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1prefixstatus") == 0) {
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id) {
                respondError(command, op, "invalid_session_id"); return;
            }
            const p1_prefix_sweep::Status status =
                p1_prefix_sweep::snapshot();
            if (status.session_id != session_id) {
                respondError(command, op, "p1_prefix_session_changed");
                return;
            }
            char response[StatusJsonCapacity];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1prefixstatus\","
                    "\"platform\":\"p1\","
                    "\"searchProfile\":\"knownPrefix3+3\","
                    "\"knownPrefixOnly\":true,"
                    "\"state\":\"%s\",\"sessionId\":%lu,"
                    "\"moduleId\":\"%s\",\"part\":%lu,"
                    "\"prefix\":\"%02X%02X%02X\","
                    "\"shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"shuffleConfirmed\":%s,\"shuffleSource\":\"%s\","
                    "\"connMode\":\"bench\","
                    "\"pacingRequested\":\"auto\","
                    "\"pacingActive\":\"%s\",\"spacingUs\":%lu,"
                    "\"fastCalibrated\":%s,\"pacingFallbacks\":%lu,"
                    "\"nextIndex\":%lu,\"candidatesTested\":%lu,"
                    "\"attempted\":%lu,\"valid\":%lu,"
                    "\"canFaults\":%lu,\"unexpectedFrames\":%lu,"
                    "\"nonstandardReplies\":%lu,"
                    "\"elapsedSec\":%lu,\"maxCandidates\":%lu,"
                    "\"maxAuthorizationRequests\":%lu,"
                    "\"maxRuntimeSec\":%lu,"
                    "\"positiveObserved\":%s,\"pinVerified\":%s,"
                    "\"canReleased\":%s,\"rmtReleased\":%s,"
                    "\"exitTxFault\":%s,"
                    "\"checkpointWrites\":0,"
                    "\"reason\":\"%s\",\"error\":\"%s\"}",
                    p1_prefix_sweep::state_name(status.state),
                    static_cast<unsigned long>(status.session_id),
                    status.module_id, static_cast<unsigned long>(status.part),
                    status.logical_prefix[0], status.logical_prefix[1],
                    status.logical_prefix[2],
                    status.shuffle[0], status.shuffle[1], status.shuffle[2],
                    status.shuffle[3], status.shuffle[4], status.shuffle[5],
                    status.part ? "true" : "false",
                    status.shuffle_source,
                    status.spacing_us == p1_prefix_sweep::FastSpacingUs ?
                        "fast" : "safe",
                    static_cast<unsigned long>(status.spacing_us),
                    status.fast_calibrated ? "true" : "false",
                    static_cast<unsigned long>(status.pacing_fallbacks),
                    static_cast<unsigned long>(status.next_index),
                    static_cast<unsigned long>(status.candidates_tested),
                    static_cast<unsigned long>(status.attempted),
                    static_cast<unsigned long>(status.valid),
                    static_cast<unsigned long>(status.can_faults),
                    static_cast<unsigned long>(status.unexpected_frames),
                    static_cast<unsigned long>(status.nonstandard_replies),
                    static_cast<unsigned long>(status.elapsed_sec),
                    static_cast<unsigned long>(p1_prefix_sweep::MaxCandidates),
                    static_cast<unsigned long>(
                        p1_prefix_sweep::MaxAuthorizationRequests),
                    static_cast<unsigned long>(
                        p1_prefix_sweep::MaxRuntimeSeconds),
                    status.positive_observed ? "true" : "false",
                    status.pin_verified ? "true" : "false",
                    status.can_released ? "true" : "false",
                    status.rmt_released ? "true" : "false",
                    status.exit_tx_fault ? "true" : "false",
                    status.reason, status.error);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_prefix_status_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1prefixstop") == 0) {
            uint32_t session_id = 0;
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !session_id) {
                respondError(command, op, "invalid_session_id"); return;
            }
            const p1_prefix_sweep::Status before =
                p1_prefix_sweep::snapshot();
            if (before.session_id != session_id) {
                respondError(command, op, "p1_prefix_session_changed");
                return;
            }
            if (p1_prefix_sweep::running()) {
                if (!p1_prefix_sweep::request_cancel(session_id)) {
                    respondError(command, op, "p1_prefix_stop_failed");
                    return;
                }
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_prefix_sweep::running() &&
                       esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_prefix_sweep::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            }
            const p1_prefix_sweep::Status stopped =
                p1_prefix_sweep::snapshot();
            const p2_bench::Status bus = p2_bench::snapshot();
            if (!stopped.can_released || !stopped.rmt_released ||
                stopped.exit_tx_fault || bus.can_ready || bus.rmt_ready ||
                bus.programming_mode) {
                respondError(command, op, "p1_transport_release_failed"); return;
            }
            char response[260];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1prefixstop\","
                    "\"platform\":\"p1\",\"sessionId\":%lu,"
                    "\"state\":\"%s\",\"canReady\":false,"
                    "\"checkpointWrites\":0,\"error\":\"%s\"}",
                    static_cast<unsigned long>(session_id),
                    p1_prefix_sweep::state_name(stopped.state),
                    stopped.error);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_prefix_stop_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1prefixreveal") == 0) {
            if (command.origin != Origin::Usb || !unlocked()) {
                respondError(command, op, "button_required"); return;
            }
            uint32_t session_id = 0;
            p1_wire::Pin pin{};
            if (!parseP1Unsigned(command.json, "sessionId", &session_id) ||
                !p1_prefix_sweep::reveal_verified(session_id, &pin)) {
                respondError(command, op, "no_verified_p1_pin"); return;
            }
            const p1_prefix_sweep::Status status =
                p1_prefix_sweep::snapshot();
            char pin_text[13]{};
            static constexpr char digits[] = "0123456789";
            for (unsigned i = 0; i < 6; ++i) {
                pin_text[2 * i] = digits[pin[i] >> 4];
                pin_text[2 * i + 1] = digits[pin[i] & 15];
            }
            char response[220];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1prefixreveal\","
                    "\"platform\":\"p1\",\"sessionId\":%lu,"
                    "\"part\":%lu,\"moduleId\":\"%s\","
                    "\"pin\":\"%s\",\"verified\":true}",
                    static_cast<unsigned long>(session_id),
                    static_cast<unsigned long>(status.part),
                    status.module_id, pin_text);
            std::memset(pin_text, 0, sizeof(pin_text));
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p1_prefix_reveal_overflow");
            else respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1b0diag") == 0 ||
            strcmp(op, "p1dmresult") == 0 ||
            strcmp(op, "p1pulseaudit") == 0 ||
            strcmp(op, "p1dualmetric") == 0 ||
            strcmp(op, "p1framdiag") == 0) {
            respondError(command, op, "p1_diagnostic_retired"); return;
        }
        if (strcmp(op, "p1identify") == 0) {
            if (!p1_alt_app::worker_idle() || p1Transfer) {
                respondError(command, op, "p1_busy"); return;
            }
            // A fresh Identify is identity evidence, not a positive PIN
            // authorization. Keep saved results but remove the live claim.
            p1SessionCurrentPositive = false;
            p1_alt_app::clear_current_authorization();
            p1_depth_app::clear_current_authorization();
            p1ObservedMcuPart = 0;
            p1ObservedMcuId = 0;
            p1_bench::IdentifyResult result;
            {
                P1CatchProgressScope progress(command);
                result = p1_bench::identify();
            }
            if (p1SessionPinVerified &&
                (result.code != p1_bench::IdentifyCode::Ok ||
                 !cem_found_result::ram_pin_matches_current(true,
                     p1SessionPart, result.part,
                     p1SessionIdentityFingerprint,
                     result.identity_repeat_confirmed,
                     result.identity_fingerprint))) {
                // A same-part physical swap must never inherit a RAM PIN.
                p1SessionPin.fill(0);
                p1SessionPart = 0;
                p1SessionId = 0;
                p1SessionProfileId[0] = 0;
                p1SessionModule[0] = 0;
                p1SessionIdentityFingerprint[0] = 0;
                p1SessionPinVerified = false;
                p1SessionCurrentPositive = false;
            }
            const char *identifyError = "";
            switch (result.code) {
                case p1_bench::IdentifyCode::Ok:
                case p1_bench::IdentifyCode::AlreadyIdentified: break;
                case p1_bench::IdentifyCode::CanInitFailed:
                    identifyError = "can_init_failed"; break;
                case p1_bench::IdentifyCode::TransportReleaseFailed:
                    identifyError = "p1_transport_release_failed"; break;
                case p1_bench::IdentifyCode::CanTransmitFailed:
                    identifyError = "can_tx_failed"; break;
                case p1_bench::IdentifyCode::NoValidReply:
                    identifyError = "no_valid_reply"; break;
                case p1_bench::IdentifyCode::LivePartMismatch:
                    identifyError = "p1_live_part_mismatch"; break;
                case p1_bench::IdentifyCode::LiveFingerprintUnavailable:
                    identifyError = "identity_fingerprint_unavailable"; break;
                case p1_bench::IdentifyCode::LiveFingerprintMismatch:
                    identifyError = "identity_fingerprint_mismatch"; break;
                case p1_bench::IdentifyCode::P3ModuleDetected:
                    identifyError = "p3_module_detected_on_p1"; break;
                case p1_bench::IdentifyCode::Obd2BusNotQuiet:
                    identifyError = "obd2_bus_woke_close_doors_and_resume"; break;
                case p1_bench::IdentifyCode::CatchCancelled:
                    identifyError = "p1_catch_cancelled"; break;
            }
            setError(identifyError);
            if (result.part && p1PendingShuffleManual &&
                p1PendingShufflePart != result.part)
                clearPendingP1Shuffle();
            char response[StatusJsonCapacity];
            buildP1AltStatus(response, op);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1shuffle") == 0) {
            if (!p1_alt_app::worker_idle() || p1Transfer) {
                respondError(command, op, "p1_busy"); return;
            }
            p1ObservedMcuPart = 0;
            p1ObservedMcuId = 0;
            p1_shuffle::Shuffle requested{};
            bool manual = false;
            if (!parseP1Shuffle(command.json, requested, manual)) {
                respondError(command, op, "invalid_p1_shuffle"); return;
            }
            const char *mode = strstr(command.json, "\"mode\"");
            bool automatic = false;
            if (mode) {
                mode = strchr(mode + sizeof("\"mode\"") - 1, ':');
                if (!mode) {
                    respondError(command, op, "invalid_shuffle_mode"); return;
                }
                ++mode;
                while (*mode == ' ' || *mode == '\t') ++mode;
                automatic = strncmp(mode, "\"auto\"", 6) == 0;
                if (!automatic) {
                    respondError(command, op, "invalid_shuffle_mode"); return;
                }
            }
            if (automatic == manual) {
                respondError(command, op, "choose_auto_or_p1_shuffle"); return;
            }
            uint32_t expected_part = 0;
            if (!parseP2ExpectedPart(command.json, expected_part)) {
                respondError(command, op, "invalid_expected_part"); return;
            }
            p1_bench::IdentifyResult identity;
            {
                P1CatchProgressScope progress(command);
                identity = p1_bench::identify();
            }
            if (identity.code != p1_bench::IdentifyCode::Ok ||
                identity.part == 0) {
                respondError(command, op,
                    identity.code ==
                            p1_bench::IdentifyCode::TransportReleaseFailed ?
                        "p1_transport_release_failed" :
                        "p1_live_identify_failed");
                return;
            }
            if (expected_part && identity.part != expected_part) {
                const char *cleanup = p1StopError(
                    p1_bench::stop_checked(), true);
                respondError(command, op, cleanup[0] ? cleanup :
                             "p1_live_part_changed");
                return;
            }
            if (automatic) clearPendingP1Shuffle();
            else {
                p1PendingShuffle = requested;
                p1PendingShufflePart = identity.part;
                p1PendingShuffleManual = true;
            }
            setError("");
            char response[StatusJsonCapacity];
            buildP1AltStatus(response, op);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1pacing") == 0) {
            p2_app::PacingMode parsed = p2_app::PacingMode::Auto;
            if (!parseP2PacingMode(command.json, parsed)) {
                respondError(command, op, "invalid_pacing"); return;
            }
            const p1_pacing::Mode mode = parsed == p2_app::PacingMode::Turbo ?
                    p1_pacing::Mode::Turbo :
                    parsed == p2_app::PacingMode::Fast ? p1_pacing::Mode::Fast :
                    parsed == p2_app::PacingMode::Safe ? p1_pacing::Mode::Safe :
                    p1_pacing::Mode::Auto;
            if (!p1_alt_app::select_pacing(mode)) {
                respondError(command, op, "invalid_pacing"); return;
            }
            char response[StatusJsonCapacity];
            buildP1AltStatus(response, op, true);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1start") == 0 ||
            strcmp(op, "p1start0") == 0 ||
            strcmp(op, "p1resume") == 0) {
            const bool resume = strcmp(op, "p1resume") == 0;
            const bool replace = strcmp(op, "p1start0") == 0;
            if (!p1_alt_app::worker_idle() || !p2_app::worker_idle() || running ||
                p1Transfer || p1_depth_app::running() ||
                p1_depth_app::archive_import_pending()) {
                respondError(command, op, "busy"); return;
            }
            // Explicit shuffled3 and omitted-profile legacy resumes retain
            // their existing P1-S3 journal and wire protocol unchanged.
            char production_module[18]{};
            if (!parseP1ModuleLabel(command.json, production_module)) {
                respondError(command, op, "p1_module_label_1_to_17_required");
                return;
            }
            if (!resume &&
                (cem_fingerprint::token_namespace(production_module) ||
                 cem_physical_binding::serial_namespace(production_module))) {
                respondError(command, op, "reserved_module_identity");
                return;
            }
            uint32_t production_expected_part = 0;
            if (!parseP2ExpectedPart(command.json, production_expected_part)) {
                respondError(command, op, "invalid_expected_part"); return;
            }
            const bool confirm_same_cem =
                    parseP2SameCemConfirmation(command.json);
            if (resume && (!confirm_same_cem || !production_expected_part)) {
                respondError(command, op,
                             "p1_resume_live_part_and_confirmation_required");
                return;
            }
            if (resume &&
                cem_generated_module::p1(production_module)) {
                respondError(command, op,
                             "physical_module_label_required_for_resume");
                return;
            }
            uint32_t production_session_id = 0;
            if (resume &&
                (!parseP1Unsigned(command.json, "sessionId",
                                  &production_session_id) ||
                 !production_session_id)) {
                respondError(command, op,
                             "p1_resume_session_id_required");
                return;
            }
            p1_shuffle::Shuffle production_shuffle{};
            bool has_shuffle_override = false;
            if (!parseP1Shuffle(command.json, production_shuffle,
                                has_shuffle_override)) {
                respondError(command, op, "invalid_p1_shuffle"); return;
            }
            const bool prior_programming =
                    p2_bench::snapshot().programming_mode;
            const char *prior_cleanup = p1StopError(
                    clearP1Session(), prior_programming);
            if (prior_cleanup[0]) {
                respondError(command, op, prior_cleanup); return;
            }
            p1_bench::set_connection_mode(connectionMode);
            p1_alt_app::StartCode production_started;
            {
                P1CatchProgressScope progress(command);
                const p1_bench::IdentifyResult identity = p1_bench::identify();
                if (identity.code != p1_bench::IdentifyCode::Ok ||
                    !identity.part ||
                    (production_expected_part &&
                     identity.part != production_expected_part)) {
                    const char *cleanup = p1StopError(
                        p1_bench::stop_checked(),
                        identity.code == p1_bench::IdentifyCode::Ok);
                    respondError(command, op, cleanup[0] ? cleanup :
                        identity.code ==
                                p1_bench::IdentifyCode::TransportReleaseFailed ?
                            "p1_transport_release_failed" :
                            "p1_live_identify_failed");
                    return;
                }
                if (!has_shuffle_override && p1PendingShuffleManual &&
                    identity.part == p1PendingShufflePart) {
                    production_shuffle = p1PendingShuffle;
                    has_shuffle_override = true;
                }
                bool control_accepted = false;
                const char *preflight = p1SearchPreflight(
                        identity.part, &control_accepted);
                if (preflight[0]) {
                    const char *cleanup = p1StopError(
                        p1_bench::stop_checked(), true);
                    respondError(command, op,
                                 cleanup[0] ? cleanup : preflight);
                    return;
                }
                if (control_accepted) {
                    // A control PIN is a real PIN only after a second clean
                    // positive on the same freshly rechecked module.
                    const p1_bench::IdentifyResult confirmed_identity =
                            p1_bench::revalidate_identity();
                    const bool same_identity =
                        confirmed_identity.code == p1_bench::IdentifyCode::Ok &&
                        confirmed_identity.part == identity.part &&
                        (!identity.identity_fingerprint[0] ||
                         (confirmed_identity.identity_repeat_confirmed &&
                          strcmp(confirmed_identity.identity_fingerprint,
                                 identity.identity_fingerprint) == 0));
                    if (!same_identity) {
                        const char *cleanup = p1StopError(
                            p1_bench::stop_checked(), true);
                        respondError(command, op, cleanup[0] ? cleanup :
                            "p1_control_identity_changed");
                        return;
                    }
                    const p1_wire::Pin control{};
                    const p1_bench::Probe second =
                        p1_bench::authorization_trial(control, false,
                                                       1000, false);
                    if (second.error != p1_bench::ProbeError::None ||
                        !second.reply_valid || !second.paired_reply ||
                        !second.authorized || second.unexpected_frames ||
                        second.nonstandard_reply_count) {
                        const char *cleanup = p1StopError(
                            p1_bench::stop_checked(), true);
                        respondError(command, op, cleanup[0] ? cleanup :
                            "p1_control_second_positive_failed");
                        return;
                    }
                    const char *cleanup = p1StopError(
                        p1_bench::stop_checked(), true);
                    if (cleanup[0]) {
                        respondError(command, op, cleanup); return;
                    }
                    char bound_module[18]{};
                    snprintf(bound_module, sizeof(bound_module), "%s",
                        confirmed_identity.identity_repeat_confirmed &&
                        confirmed_identity.identity_fingerprint[0] ?
                        confirmed_identity.identity_fingerprint :
                        production_module);
                    const uint32_t control_session = esp_random() | 1u;
                    if (!saveP1VerifiedPin(identity.part, bound_module,
                                           control, control_session,
                                           P1KnownPinProfileId)) {
                        respondError(command, op,
                                     "p1_control_pin_persist_failed");
                        return;
                    }
                    // Never discard the previous recovery checkpoint until
                    // the verified PIN is durable in NVS.
                    if (replace && !p1_alt_app::reset_checkpoint(
                            parseP2ForceFlag(command.json))) {
                        respondError(command, op,
                                     "p1_s3_checkpoint_reset_failed");
                        return;
                    }
                    p1SessionPin.fill(0);
                    p1SessionPart = identity.part;
                    p1SessionId = control_session;
                    std::snprintf(p1SessionProfileId,
                                  sizeof(p1SessionProfileId), "%s",
                                  P1KnownPinProfileId);
                    std::memcpy(p1SessionModule, bound_module,
                                sizeof(p1SessionModule));
                    snprintf(p1SessionIdentityFingerprint,
                             sizeof(p1SessionIdentityFingerprint), "%s",
                             confirmed_identity.identity_fingerprint);
                    p1SessionPinVerified = true;
                    p1SessionCurrentPositive = true;
                    setError("");
                    char found_response[StatusJsonCapacity];
                    buildP1AltStatus(found_response, op, true);
                    respond(command, found_response);
                    return;
                }
                production_started = p1_alt_app::start(
                    production_module, resume, replace, confirm_same_cem,
                    identity.part, parseP2ForceFlag(command.json),
                    has_shuffle_override ? &production_shuffle : nullptr,
                    production_session_id, saveP1VerifiedPin);
            }
            if (production_started != p1_alt_app::StartCode::Started) {
                respondError(command, op,
                             p1_alt_app::start_code_name(production_started));
                return;
            }
            setError("");
            char production_response[StatusJsonCapacity];
            buildP1AltStatus(production_response, op, true);
            respond(command, production_response);
            return;
        }
        if (strcmp(op, "p1altreset") == 0) {
            if (!p1_alt_app::worker_idle() || p1_depth_app::running() ||
                p1_depth_app::archive_import_pending()) {
                respondError(command, op, "p1_busy"); return;
            }
            if (!p1_alt_app::can_reset_checkpoint()) {
                respondError(command, op,
                             "p1_foreign_checkpoint_archive_required");
                return;
            }
            if (!p1_alt_app::reset_checkpoint(
                    parseP2ForceFlag(command.json))) {
                respondError(command, op,
                             "p1_alt_checkpoint_reset_failed"); return;
            }
            char response[StatusJsonCapacity];
            buildP1AltStatus(response, op);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1altreveal") == 0) {
            if (!unlocked()) {
                respondError(command, op, "button_required"); return;
            }
            char pin[13]{}, module[18]{};
            uint32_t part = 0;
            if (!p1_alt_app::reveal(pin, &part, module)) {
                respondError(command, op, "no_verified_p1_pin"); return;
            }
            const p1_alt_app::Status verified_status =
                    p1_alt_app::snapshot();
            char response[300];
            std::snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"p1altreveal\","
                "\"platform\":\"p1\",\"searchProfile\":\"shuffled3\","
                "\"part\":%lu,\"moduleLabel\":\"%s\","
                "\"sessionId\":%lu,\"profileId\":\"%s\","
                "\"profileFingerprint\":%lu,"
                "\"pin\":\"%s\"}",
                static_cast<unsigned long>(part), module,
                static_cast<unsigned long>(verified_status.session_id),
                p1_s3::ProfileId,
                static_cast<unsigned long>(p1_s3::ProfileFingerprint), pin);
            respond(command, response, true);
            std::memset(pin, 0, sizeof(pin));
            return;
        }
        if (strcmp(op, "p1reset") == 0) {
            if (!p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
                p1_depth_app::running() ||
                p1_depth_app::archive_import_pending()) {
                respondError(command, op, "p1_busy"); return;
            }
            if (!p1_alt_app::can_reset_checkpoint()) {
                respondError(command, op,
                             "p1_foreign_checkpoint_archive_required");
                return;
            }
            const bool exit_required =
                    p2_bench::snapshot().programming_mode;
            const char *cleanup = p1StopError(
                    clearP1Session(), exit_required);
            if (cleanup[0]) {
                respondError(command, op, cleanup); return;
            }
            clearPendingP1Shuffle();
            if (!p1_app::reset_checkpoint(parseP2ForceFlag(command.json))) {
                respondError(command, op, "p1_checkpoint_reset_failed"); return;
            }
            if (!p1_alt_app::reset_checkpoint(
                    parseP2ForceFlag(command.json))) {
                respondError(command, op, "p1_s3_checkpoint_reset_failed");
                return;
            }
            setError("");
            char response[StatusJsonCapacity];
            buildP1AltStatus(response, op);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1reveal") == 0) {
            if (!unlocked()) {
                respondError(command, op, "button_required"); return;
            }
            const p1_depth_app::Status depth = p1_depth_app::snapshot();
            if (p1DirectDepthSessionId &&
                depth.session_id == p1DirectDepthSessionId) {
                uint32_t requested_session = 0;
                if (strstr(command.json, "\"sessionId\"") &&
                    (!parseP1Unsigned(command.json, "sessionId",
                                      &requested_session) ||
                     requested_session != depth.session_id)) {
                    respondError(command, op,
                                 "p1_depth_session_changed"); return;
                }
                p1_wire::Pin wire{};
                if (!p1_depth_app::reveal_verified(depth.session_id, &wire)) {
                    respondError(command, op,
                                 "p1_depth_pin_unverified"); return;
                }
                char response[448];
                const int written = snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1reveal\",\"platform\":\"p1\","
                    "\"searchProfile\":\"depth\",\"part\":%lu,"
                    "\"moduleLabel\":\"%s\",\"moduleId\":\"%s\","
                    "\"sessionId\":%lu,\"profileId\":\"%s\","
                    "\"profileFingerprint\":%lu,\"verified\":true,"
                    "\"confirmationCount\":2,\"pinEncoding\":\"wire\","
                    "\"pin\":\"%02X%02X%02X%02X%02X%02X\","
                    "\"wirePin\":\"%02X%02X%02X%02X%02X%02X\","
                    "\"error\":\"\"}",
                    static_cast<unsigned long>(depth.part), depth.module_id,
                    depth.module_id,
                    static_cast<unsigned long>(depth.session_id),
                    depth.profile_id,
                    static_cast<unsigned long>(depth.profile_fingerprint),
                    wire[0], wire[1], wire[2], wire[3], wire[4], wire[5],
                    wire[0], wire[1], wire[2], wire[3], wire[4], wire[5]);
                wire.fill(0);
                if (written < 0 || written >=
                    static_cast<int>(sizeof(response)))
                    respondError(command, op, "p1_depth_reveal_overflow");
                else respond(command, response, true);
                return;
            }
            if (!p1DirectDepthSessionId &&
                depth.state == p1_depth_app::State::Found &&
                depth.pin_verified && !p1SessionPinVerified &&
                !p1_alt_app::snapshot().has_pin) {
                // A reboot loses the volatile direct-command route marker.
                // The durable Found record still requires an explicit,
                // session-bound BOOT-gated depth reveal.
                char response[192];
                const int written = snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1reveal\","
                    "\"platform\":\"p1\",\"sessionId\":%lu,"
                    "\"error\":\"use_p1depthreveal\"}",
                    static_cast<unsigned long>(depth.session_id));
                if (written < 0 || written >=
                    static_cast<int>(sizeof(response)))
                    respondError(command, op, "p1_reveal_overflow");
                else respond(command, response, true);
                return;
            }
            char pin[13]{}, module[18]{};
            uint32_t part = 0;
            if (p1SessionPinVerified) {
                const p2_bench::Status live = p2_bench::snapshot();
                if (!cem_found_result::ram_pin_matches_current(
                        live.identified, p1SessionPart, live.part,
                        p1SessionIdentityFingerprint,
                        live.identity_repeat_confirmed,
                        live.identity_fingerprint)) {
                    respondError(command, op,
                                 "p1_saved_pin_not_bound_to_live");
                    return;
                }
                static constexpr char digits[] = "0123456789";
                for (unsigned i = 0; i < 6; ++i) {
                    pin[2 * i] = digits[p1SessionPin[i] >> 4];
                    pin[2 * i + 1] = digits[p1SessionPin[i] & 15];
                }
                part = p1SessionPart;
                std::memcpy(module, p1SessionModule, sizeof(module));
            } else if (!p1_alt_app::reveal(pin, &part, module)) {
                respondError(command, op, "no_verified_p1_pin"); return;
            }
            const p1_alt_app::Status verified_status =
                    p1_alt_app::snapshot();
            const uint32_t reveal_session = p1SessionPinVerified ?
                    p1SessionId : verified_status.session_id;
            const char *reveal_profile = p1SessionPinVerified ?
                    p1SessionProfileId : p1_s3::ProfileId;
            const uint32_t reveal_fingerprint = p1SessionPinVerified ?
                    p1ProfileFingerprint(p1SessionProfileId) :
                    p1_s3::ProfileFingerprint;
            const p2_bench::Status reveal_live = p2_bench::snapshot();
            const bool reveal_live_match = reveal_live.identified &&
                (p1SessionPinVerified ?
                 cem_found_result::ram_pin_matches_current(true,
                     p1SessionPart, reveal_live.part,
                     p1SessionIdentityFingerprint,
                     reveal_live.identity_repeat_confirmed,
                     reveal_live.identity_fingerprint) :
                 (reveal_live.identity_repeat_confirmed &&
                  reveal_live.part == part &&
                  cem_fingerprint::token_namespace(module) &&
                  strcmp(reveal_live.identity_fingerprint, module) == 0));
            char response[384];
            std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1reveal\",\"platform\":\"p1\","
                    "\"part\":%lu,\"moduleLabel\":\"%s\","
                    "\"sessionId\":%lu,\"profileId\":\"%s\","
                    "\"profileFingerprint\":%lu,\"pin\":\"%s\","
                    "\"pinOrigin\":\"session_result\","
                    "\"liveIdentityConfirmed\":%s}",
                    static_cast<unsigned long>(part), module,
                    static_cast<unsigned long>(reveal_session),
                    reveal_profile,
                    static_cast<unsigned long>(reveal_fingerprint), pin,
                    reveal_live_match ? "true" : "false");
            respond(command, response, true);
            std::memset(pin, 0, sizeof(pin));
            return;
        }
        if (strcmp(op, "p1verifytrial") == 0) {
            if (!p1_alt_app::worker_idle() || p1Transfer) {
                respondError(command, op, "p1_busy"); return;
            }
            p1_wire::Pin pin{};
            if (!parseP1Pin(command.json, &pin) || !p1_wire::valid_pin(pin)) {
                respondError(command, op, "pin_12_bcd_digits_required"); return;
            }
            uint32_t expected_part = 0;
            if (!parseP2ExpectedPart(command.json, expected_part)) {
                respondError(command, op, "invalid_expected_part"); return;
            }
            p1_bench::IdentifyResult identity;
            {
                P1CatchProgressScope progress(command);
                identity = p1_bench::identify();
            }
            if (identity.code != p1_bench::IdentifyCode::Ok ||
                identity.part == 0) {
                respondError(command, op,
                    identity.code ==
                            p1_bench::IdentifyCode::TransportReleaseFailed ?
                        "p1_transport_release_failed" :
                        "p1_live_identify_failed");
                return;
            }
            if (expected_part && identity.part != expected_part) {
                const char *stop_error = p1StopError(
                    p1_bench::stop_checked(), true);
                if (stop_error[0]) {
                    respondError(command, op, stop_error); return;
                }
                respondError(command, op, "p1_live_part_changed"); return;
            }
            // Exactly one authorization request. No vault, NVS, FRAM, or
            // search-state mutation; exit programming mode before replying.
            const p1_bench::Probe probe =
                    p1_bench::authorization_trial(pin, false, 1000, false);
            const char *stop_error = p1StopError(
                p1_bench::stop_checked(), true);
            const p1_wire::Frame &raw = probe.paired_reply ?
                    probe.raw_can_reply : probe.first_nonstandard_reply;
            const bool raw_seen = probe.paired_reply ||
                                  probe.nonstandard_reply_seen;
            char raw_hex[17]{};
            if (raw_seen) {
                const unsigned length = raw.length < 8 ? raw.length : 8;
                for (unsigned i = 0; i < length; ++i)
                    std::snprintf(raw_hex + i * 2,
                                  sizeof(raw_hex) - i * 2, "%02X", raw.data[i]);
            }
            const char *error = stop_error[0] ? stop_error :
                probe.error == p1_bench::ProbeError::None ? "" :
                probe.error == p1_bench::ProbeError::UnexpectedReply ?
                    "p1_unexpected_reply" :
                probe.error == p1_bench::ProbeError::MissingReply ?
                    "p1_missing_reply" : "p1_trial_failed";
            char response[410];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1verifytrial\",\"platform\":\"p1\","
                    "\"part\":%lu,\"pairedReply\":%s,\"parsed\":%s,"
                    "\"authorized\":%s,\"releaseVerified\":%s,"
                    "\"rawId\":%lu,\"rawExtended\":%s,"
                    "\"rawDlc\":%u,\"rawData\":\"%s\","
                    "\"nonstandardReplyCount\":%u,\"unexpectedFrames\":%u,"
                    "\"error\":\"%s\"}",
                    static_cast<unsigned long>(identity.part),
                    probe.paired_reply ? "true" : "false",
                    probe.reply_valid ? "true" : "false",
                    probe.authorized && !stop_error[0] ? "true" : "false",
                    stop_error[0] ? "false" : "true",
                    static_cast<unsigned long>(raw_seen ? raw.id : 0),
                    raw_seen && raw.extended ? "true" : "false",
                    raw_seen ? raw.length : 0, raw_hex,
                    probe.nonstandard_reply_count, probe.unexpected_frames,
                    error);
            if (written < 0 || written >= static_cast<int>(sizeof(response))) {
                respondError(command, op, "p1_verify_reply_overflow");
                return;
            }
            respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1rankprobe") == 0) {
            if (!p1_alt_app::worker_idle() || p1Transfer) {
                respondError(command, op, "p1_busy"); return;
            }
            uint32_t candidate_a = 0, candidate_b = 0, expected_part = 0;
            if (!parseP1Unsigned(command.json, "candidateA", &candidate_a) ||
                !parseP1Unsigned(command.json, "candidateB", &candidate_b) ||
                candidate_a >= 100 || candidate_b >= 100 ||
                candidate_a == candidate_b) {
                respondError(command, op, "two_distinct_b0_candidates_0_to_99_required");
                return;
            }
            if (!parseP2ExpectedPart(command.json, expected_part)) {
                respondError(command, op, "invalid_expected_part"); return;
            }
            p1_bench::IdentifyResult identity;
            {
                P1CatchProgressScope progress(command);
                identity = p1_bench::identify();
            }
            if (identity.code != p1_bench::IdentifyCode::Ok ||
                identity.part == 0) {
                respondError(command, op,
                    identity.code ==
                            p1_bench::IdentifyCode::TransportReleaseFailed ?
                        "p1_transport_release_failed" :
                        "p1_live_identify_failed");
                return;
            }
            if (expected_part && identity.part != expected_part) {
                const char *cleanup = p1StopError(
                    p1_bench::stop_checked(), true);
                respondError(command, op, cleanup[0] ? cleanup :
                             "p1_live_part_changed");
                return;
            }
            p1_shuffle::Shuffle override_shuffle{};
            bool override_present = false;
            if (!parseP1Shuffle(command.json, override_shuffle,
                                override_present)) {
                const char *cleanup = p1StopError(
                    p1_bench::stop_checked(), true);
                respondError(command, op, cleanup[0] ? cleanup :
                             "invalid_p1_shuffle");
                return;
            }
            const p1_shuffle::Selection selection = p1_shuffle::select(
                    identity.part,
                    override_present ? &override_shuffle : nullptr);
            uint16_t ticks_a[64]{}, ticks_b[64]{};
            uint32_t seed = esp_random() | 1u;
            uint32_t random_state = seed;
            const auto next_random = [&random_state]() {
                random_state ^= random_state << 13;
                random_state ^= random_state >> 17;
                random_state ^= random_state << 5;
                return random_state;
            };
            unsigned completed = 0, attempted = 0, paired = 0;
            unsigned captured = 0, capture_faults = 0, can_faults = 0;
            unsigned unexpected = 0;
            bool positive = false;
            const char *fault = "";
            const int64_t began_us = esp_timer_get_time();
            for (unsigned block = 0; block < 64 && !fault[0]; ++block) {
                if (esp_timer_get_time() - began_us > 30000000) {
                    fault = "probe_deadline"; break;
                }
                p1_alt::Pin logical_a{}, logical_b{};
                uint32_t filler_rng = next_random() | 1u;
                if (!p1_matched_filler::find_shared_bcd_tail(
                        0, nullptr, p1_alt::bcd(candidate_a),
                        p1_alt::bcd(candidate_b), filler_rng,
                        selection.shuffle, logical_a, logical_b, false)) {
                    fault = "matched_filler_unavailable";
                    break;
                }
                const bool a_first = (next_random() & 1u) != 0;
                for (unsigned order = 0; order < 2; ++order) {
                    const bool is_a = (order == 0) == a_first;
                    const p1_wire::Pin wire = p1_alt::toWire(
                            is_a ? logical_a : logical_b, selection.shuffle);
                    esp_rom_delay_us(5000);
                    const p1_bench::Probe probe =
                            p1_bench::authorization_trial(wire, true, 50, false);
                    ++attempted;
                    if (probe.paired_reply) ++paired;
                    unexpected += probe.unexpected_frames;
                    if (probe.authorized) positive = true;
                    const bool timing_ok = probe.timing_valid &&
                            probe.frame_association_valid &&
                            probe.rmt_resolution_hz == 80000000 &&
                            probe.ack_end_to_sof_ticks > 1280;
                    if (timing_ok) ++captured;
                    else ++capture_faults;
                    if (probe.error != p1_bench::ProbeError::None ||
                        !probe.reply_valid || probe.unexpected_frames ||
                        !timing_ok) {
                        if (probe.error != p1_bench::ProbeError::CaptureFault &&
                            probe.error != p1_bench::ProbeError::None)
                            ++can_faults;
                        fault = positive ? "positive_reply_observed" :
                                "trial_or_capture_fault";
                        break;
                    }
                    if (is_a) ticks_a[block] = probe.ack_end_to_sof_ticks;
                    else ticks_b[block] = probe.ack_end_to_sof_ticks;
                    if (positive) {
                        fault = "positive_reply_observed";
                        break;
                    }
                }
                if (!fault[0]) ++completed;
            }
            const char *cleanup = p1StopError(
                p1_bench::stop_checked(), true);
            if (cleanup[0]) fault = cleanup;
            const auto trimmed_delta = [&](unsigned first, unsigned last) {
                std::array<int32_t, 64> delta{};
                const unsigned count = last - first;
                if (!count) return 0.0;
                for (unsigned i = 0; i < count; ++i)
                    delta[i] = static_cast<int32_t>(ticks_a[first + i]) -
                               static_cast<int32_t>(ticks_b[first + i]);
                std::sort(delta.begin(), delta.begin() + count);
                const unsigned trim = count / 10u;
                int64_t sum = 0;
                for (unsigned i = trim; i < count - trim; ++i)
                    sum += delta[i];
                return static_cast<double>(sum) / (count - trim * 2u);
            };
            const double delta_all = trimmed_delta(0, completed);
            const double delta_first = trimmed_delta(0, std::min(32u, completed));
            const double delta_second = completed > 32 ?
                    trimmed_delta(32, completed) : 0.0;
            static char response[2048];
            int count = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1rankprobe\",\"platform\":\"p1\","
                    "\"part\":%lu,\"wireByteIndex\":%u,\"candidateA\":%lu,"
                    "\"candidateB\":%lu,\"seed\":%lu,\"blocks\":%u,"
                    "\"attempted\":%u,\"paired\":%u,\"captured\":%u,"
                    "\"captureFaults\":%u,\"canFaults\":%u,"
                    "\"unexpectedFrames\":%u,\"positiveObserved\":%s,"
                    "\"trimmedDeltaTicks\":%.2f,\"first32DeltaTicks\":%.2f,"
                    "\"last32DeltaTicks\":%.2f,\"ticksA\":[",
                    static_cast<unsigned long>(identity.part), selection.shuffle[0],
                    static_cast<unsigned long>(candidate_a),
                    static_cast<unsigned long>(candidate_b),
                    static_cast<unsigned long>(seed), completed, attempted,
                    paired, captured, capture_faults, can_faults, unexpected,
                    positive ? "true" : "false", delta_all, delta_first,
                    delta_second);
            size_t used = count > 0 && static_cast<size_t>(count) < sizeof(response) ?
                    static_cast<size_t>(count) : sizeof(response);
            for (unsigned i = 0; i < completed && used < sizeof(response); ++i) {
                count = std::snprintf(response + used, sizeof(response) - used,
                                      "%s%u", i ? "," : "", ticks_a[i]);
                used += count > 0 ? static_cast<size_t>(count) : 0;
            }
            if (used < sizeof(response))
                used += std::snprintf(response + used, sizeof(response) - used,
                                      "],\"ticksB\":[");
            for (unsigned i = 0; i < completed && used < sizeof(response); ++i) {
                count = std::snprintf(response + used, sizeof(response) - used,
                                      "%s%u", i ? "," : "", ticks_b[i]);
                used += count > 0 ? static_cast<size_t>(count) : 0;
            }
            if (used < sizeof(response))
                std::snprintf(response + used, sizeof(response) - used,
                              "],\"error\":\"%s\"}", fault);
            if (used >= sizeof(response)) {
                respondError(command, op, "probe_response_overflow"); return;
            }
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1unlock") == 0) {
            if (!p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
                p1Transfer) {
                respondError(command, op, "p1_busy"); return;
            }
            p1_wire::Pin pin{};
            if (!parseP1Pin(command.json, &pin) || !p1_wire::valid_pin(pin)) {
                respondError(command, op, "pin_12_bcd_digits_required"); return;
            }
            uint32_t expected_part = 0;
            if (!parseP2ExpectedPart(command.json, expected_part)) {
                respondError(command, op, "invalid_expected_part"); return;
            }
            p1_bench::IdentifyResult identity;
            {
                P1CatchProgressScope progress(command);
                identity = p1_bench::identify();
            }
            if (identity.code != p1_bench::IdentifyCode::Ok ||
                identity.part == 0) {
                respondError(command, op,
                    identity.code ==
                            p1_bench::IdentifyCode::TransportReleaseFailed ?
                        "p1_transport_release_failed" :
                        "p1_live_identify_failed");
                return;
            }
            const auto release_session = []() {
                return p1StopError(p1_bench::stop_checked(), true);
            };
            if (expected_part && identity.part != expected_part) {
                const char *cleanup = release_session();
                respondError(command, op, cleanup[0] ? cleanup :
                             "p1_live_part_changed");
                return;
            }
            P1PinInput pin_input{};
            if (!parseP1PinInput(command.json, identity.part, &pin_input) ||
                !pin_input.provided) {
                const char *cleanup = release_session();
                respondError(command, op, cleanup[0] ? cleanup :
                             "invalid_pin_order_or_shuffle");
                return;
            }
            pin = pin_input.wire;
            char module[18]{};
            const bool module_supplied =
                    strstr(command.json, "\"module\"") != nullptr;
            if (module_supplied &&
                !parseP1ModuleLabel(command.json, module)) {
                const char *cleanup = release_session();
                respondError(command, op, cleanup[0] ? cleanup :
                             "invalid_p1_module_label");
                return;
            }
            if (!module_supplied) defaultP1Module(identity.part, module);
            const p1_bench::Probe probe =
                    p1_bench::authorization_trial(pin, false, 1000);
            if (probe.error != p1_bench::ProbeError::None ||
                !probe.reply_valid || !probe.authorized) {
                const char *cleanup = release_session();
                respondError(command, op, cleanup[0] ? cleanup :
                    probe.error == p1_bench::ProbeError::None ?
                        "p1_pin_rejected" : "p1_trial_failed");
                return;
            }
            const char *cleanup = release_session();
            if (cleanup[0]) {
                respondError(command, op, cleanup);
                return;
            }
            uint32_t pin_session_id = esp_random();
            if (!pin_session_id) pin_session_id = 1;
            const bool saved = saveP1VerifiedPin(identity.part, module, pin,
                                                 pin_session_id,
                                                 P1KnownPinProfileId);
            p1SessionPin = pin;
            p1SessionPart = identity.part;
            p1SessionId = pin_session_id;
            std::snprintf(p1SessionProfileId,
                          sizeof(p1SessionProfileId), "%s",
                          P1KnownPinProfileId);
            std::memcpy(p1SessionModule, module, sizeof(module));
            snprintf(p1SessionIdentityFingerprint,
                     sizeof(p1SessionIdentityFingerprint), "%s",
                     identity.identity_repeat_confirmed ?
                         identity.identity_fingerprint : "");
            p1SessionPinVerified = true;
            p1SessionCurrentPositive = true;
            const char *warning = !saved ? "vault_save_failed_ram_session_ready" :
                pin_input.logical_order && pin_input.manual_shuffle ?
                    "manual_shuffle_applied" :
                pin_input.logical_order && !pin_input.known_shuffle ?
                    "default_byte_order_unconfirmed" : "";
            char response[512];
            std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p1unlock\",\"platform\":\"p1\","
                    "\"part\":%lu,\"moduleLabel\":\"%s\","
                    "\"sessionId\":%lu,\"profileId\":\"%s\","
                    "\"profileFingerprint\":%lu,"
                    "\"verified\":true,\"hasPin\":true,\"saved\":%s,"
                    "\"pinOrder\":\"%s\",\"warning\":\"%s\",\"error\":\"\"}",
                    static_cast<unsigned long>(identity.part), module,
                    static_cast<unsigned long>(pin_session_id),
                    P1KnownPinProfileId,
                    static_cast<unsigned long>(p1ProfileFingerprint(
                        P1KnownPinProfileId)),
                    saved ? "true" : "false",
                    pin_input.logical_order ? "logical" : "wire", warning);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1readeeprom") == 0 ||
            strcmp(op, "p1readflash") == 0) {
            if (!p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
                p1Transfer) {
                respondError(command, op, "p1_busy"); return;
            }
            uint32_t expected_part = 0;
            if (!parseP2ExpectedPart(command.json, expected_part)) {
                respondError(command, op, "invalid_expected_part"); return;
            }
            p1ObservedMcuPart = 0;
            p1ObservedMcuId = 0;
            p1_bench::IdentifyResult identity;
            {
                P1CatchProgressScope progress(command);
                identity = p1_bench::identify();
            }
            if (identity.code != p1_bench::IdentifyCode::Ok ||
                identity.part == 0) {
                respondError(command, op,
                    identity.code ==
                            p1_bench::IdentifyCode::TransportReleaseFailed ?
                        "p1_transport_release_failed" :
                        "p1_live_identify_failed");
                return;
            }
            const auto fail_after_stop = [&](const char *reason) {
                const char *cleanup = p1StopError(
                    p1_bench::stop_checked(), true);
                respondError(command, op, cleanup[0] ? cleanup : reason);
            };
            if (expected_part && identity.part != expected_part) {
                fail_after_stop("p1_live_part_changed"); return;
            }
            P1PinInput pin_input{};
            if (!parseP1PinInput(command.json, identity.part, &pin_input)) {
                fail_after_stop("invalid_pin_order_or_shuffle"); return;
            }
            char requested_module[18]{}, generated_module[18]{};
            const bool module_supplied =
                    strstr(command.json, "\"module\"") != nullptr;
            if (module_supplied &&
                !parseP1ModuleLabel(command.json, requested_module)) {
                fail_after_stop("invalid_p1_module_label"); return;
            }
            if (!module_supplied)
                defaultP1Module(identity.part, generated_module);
            p1_wire::Pin selected_pin{};
            char selected_module[18]{};
            char credential_module[18]{};
            const char *pin_source = "";
            if (pin_input.provided) {
                selected_pin = pin_input.wire;
                pin_source = "provided";
            } else {
                if (!p1SessionPinVerified || p1SessionPart != identity.part)
                    cacheP1FoundPin();
                if (p1SessionPinVerified && p1SessionPart == identity.part) {
                    const p1_bench::Probe live_session =
                            p1_bench::authorization_trial(
                                    p1SessionPin, false, 1000, false);
                    if (live_session.error != p1_bench::ProbeError::None ||
                        !live_session.reply_valid) {
                        fail_after_stop("p1_session_pin_trial_failed");
                        return;
                    }
                    if (live_session.authorized) {
                        selected_pin = p1SessionPin;
                        std::memcpy(credential_module, p1SessionModule,
                                    sizeof(credential_module));
                        pin_source = "session";
                    } else {
                        // A same-part module may have been swapped since the
                        // RAM session was established. Try saved candidates.
                        p1SessionPin.fill(0);
                        p1SessionPart = 0;
                        p1SessionId = 0;
                        std::memset(p1SessionProfileId, 0,
                                    sizeof(p1SessionProfileId));
                        std::memset(p1SessionModule, 0,
                                    sizeof(p1SessionModule));
                        p1SessionPinVerified = false;
                    }
                }
                if (!pin_source[0]) {
                    const p1_depth_app::Status found =
                        p1_depth_app::snapshot();
                    p1_depth_journal::Record saved_found{};
                    uint32_t saved_generation = 0;
                    if (found.state == p1_depth_app::State::Found &&
                        found.pin_verified && found.can_released &&
                        !found.release_fault &&
                        p1_depth_app::checkpoint_info(&saved_found,
                                                       &saved_generation) &&
                        saved_found.phase == p1_depth_journal::Phase::Found &&
                        cem_found_result::depth_memory_handoff_matches(
                            {found.part, found.module_id, found.session_id,
                             found.profile_id, found.profile_fingerprint},
                            {saved_found.part, saved_found.module_id,
                             saved_found.session_id, saved_found.profile_id,
                             saved_found.profile_fingerprint},
                            identity.part, identity.identity_repeat_confirmed,
                            identity.identity_fingerprint)) {
                        p1_wire::Pin depth_pin{};
                        if (!p1_depth_app::reveal_verified(found.session_id,
                                                           &depth_pin)) {
                            fail_after_stop("p1_depth_pin_unverified");
                            return;
                        }
                        const p1_bench::Probe depth_probe =
                            p1_bench::authorization_trial(
                                depth_pin, false, 1000, false);
                        if (depth_probe.error != p1_bench::ProbeError::None ||
                            !depth_probe.reply_valid ||
                            depth_probe.unexpected_frames ||
                            !depth_probe.authorized) {
                            depth_pin.fill(0);
                            fail_after_stop("p1_depth_pin_live_check_failed");
                            return;
                        }
                        selected_pin = depth_pin;
                        depth_pin.fill(0);
                        std::memcpy(credential_module,
                                    saved_found.module_id,
                                    sizeof(credential_module));
                        pin_source = "depth_found";
                    }
                }
                if (!pin_source[0] && nvsReady) {
                    // Labels are metadata, never an authorization gate. Try
                    // CRC-valid PINs saved for this live part, proving each
                    // against the physical CEM before selecting it.
                    for (uint32_t ordinal = 0; ordinal < 64; ++ordinal) {
                        p1_vault::Record vault{};
                        if (!p1_vault::load_by_part(pinsNvs, identity.part,
                                                    ordinal, &vault)) break;
                        const p1_bench::Probe probe =
                                p1_bench::authorization_trial(
                                        vault.pin, false, 1000, false);
                        if (probe.error != p1_bench::ProbeError::None ||
                            !probe.reply_valid) {
                            fail_after_stop("p1_saved_pin_trial_failed");
                            return;
                        }
                        if (probe.authorized) {
                            selected_pin = vault.pin;
                            std::memcpy(credential_module,
                                        vault.module_label,
                                        sizeof(credential_module));
                            pin_source = "saved";
                            break;
                        }
                    }
                    p1_vault::Record additional{};
                    if (!pin_source[0] && p1_vault::load_by_part(
                            pinsNvs, identity.part, 64, &additional)) {
                        fail_after_stop("p1_saved_pin_candidates_exceeded");
                        return;
                    }
                }
            }
            if (!pin_source[0]) {
                fail_after_stop("p1_verified_pin_required"); return;
            }
            p1_memory_identity::Labels labels{};
            if (!p1_memory_identity::select(
                    module_supplied ? requested_module : nullptr,
                    generated_module, credential_module, &labels)) {
                fail_after_stop("invalid_p1_module_label"); return;
            }
            std::memcpy(selected_module, labels.current,
                        sizeof(selected_module));
            twai_status_info_t before_read{}, after_read{};
            if (twai_get_status_info(&before_read) != ESP_OK ||
                before_read.state != TWAI_STATE_RUNNING) {
                fail_after_stop("p1_preflight_can_unready"); return;
            }
            const p1_bench::Probe preflight =
                    p1_bench::authorization_trial(
                            selected_pin, false, 1000, false);
            if (twai_get_status_info(&after_read) != ESP_OK ||
                !twaiCountersStable(before_read, after_read) ||
                preflight.error != p1_bench::ProbeError::None ||
                !preflight.reply_valid || !preflight.authorized ||
                preflight.unexpected_frames) {
                fail_after_stop(preflight.reply_valid &&
                                !preflight.authorized ? "p1_pin_rejected" :
                                "p1_preflight_can_or_reply_fault");
                return;
            }
            const p1_wire::LoaderFamily initial_family =
                (p1ObservedMcuPart == identity.part &&
                 p1_wire::is_supported_mcu_part_id(p1ObservedMcuId)) ?
                    p1_wire::loader_family_for_mcu(p1ObservedMcuId) :
                    p1_wire::preferred_loader_family(identity.part);
            p1MemoryLink.reset_fault();
            p1MemoryCancel.store(false);
            uint32_t session_id = esp_random();
            if (session_id == 0) session_id = 1;
            p1Transfer = new (p1TransferStorage) p1_transfer::Transfer(
                    p1MemoryLink, identity.part, session_id, initial_family);
            const p1_transfer::Kind kind =
                strcmp(op, "p1readflash") == 0 ?
                    p1_transfer::Kind::Flash : p1_transfer::Kind::Eeprom;
            p1_memory::Code prepared =
                    p1Transfer->begin(selected_pin, kind);
            // If an unlisted CEM part announced a verified MCU from the
            // opposite silicon family (e.g., 9S12X under HC12S loader), exit
            // cleanly, re-enter programming mode, and retry once with the
            // matching silicon loader family.
            if (prepared == p1_memory::Code::UnsupportedMcu &&
                p1_wire::is_supported_mcu_part_id(p1Transfer->mcu_part_id()) &&
                p1_wire::loader_family_for_mcu(p1Transfer->mcu_part_id()) !=
                    initial_family) {
                const uint16_t retry_mcu = p1Transfer->mcu_part_id();
                const p1_wire::LoaderFamily retry_family =
                    p1_wire::loader_family_for_mcu(retry_mcu);
                const bool exit_req = p2_bench::snapshot().programming_mode;
                const p1_bench::StopResult clean_stop = clearP1Session();
                const char *stop_err = p1StopError(clean_stop, exit_req);
                if (stop_err[0]) {
                    respondError(command, op, stop_err);
                    return;
                }
                p1_bench::IdentifyResult retry_id{};
                {
                    P1CatchProgressScope progress(command);
                    retry_id = p1_bench::identify();
                }
                if (retry_id.code != p1_bench::IdentifyCode::Ok ||
                    retry_id.part != identity.part ||
                    (identity.identity_repeat_confirmed &&
                     (!retry_id.identity_repeat_confirmed ||
                      strcmp(retry_id.identity_fingerprint,
                             identity.identity_fingerprint) != 0))) {
                    fail_after_stop("p1_live_part_changed");
                    return;
                }
                const p1_bench::Probe retry_auth =
                    p1_bench::authorization_trial(
                        selected_pin, false, 1000, false);
                if (retry_auth.error != p1_bench::ProbeError::None ||
                    !retry_auth.reply_valid || !retry_auth.authorized ||
                    retry_auth.unexpected_frames) {
                    fail_after_stop("p1_preflight_can_or_reply_fault");
                    return;
                }
                p1MemoryLink.reset_fault();
                p1MemoryCancel.store(false);
                p1Transfer = new (p1TransferStorage) p1_transfer::Transfer(
                    p1MemoryLink, identity.part, session_id, retry_family);
                prepared = p1Transfer->begin(selected_pin, kind);
            }
            if (p1Transfer->mcu_part_id() != 0) {
                p1ObservedMcuPart = identity.part;
                p1ObservedMcuId = p1Transfer->mcu_part_id();
            }
            if (prepared != p1_memory::Code::Ok) {
                const uint16_t observed_id = p1Transfer->mcu_part_id();
                const bool exit_required =
                        p2_bench::snapshot().programming_mode;
                const p1_bench::StopResult stopped = clearP1Session();
                if (observed_id) {
                    p1ObservedMcuPart = identity.part;
                    p1ObservedMcuId = observed_id;
                }
                const char *cleanup = p1StopError(stopped, exit_required);
                respondError(command, op, cleanup[0] ? cleanup :
                             p1MemoryCodeName(prepared));
                return;
            }
            p1TransferLastActivityUs = esp_timer_get_time();
            p1SessionPin = selected_pin;
            p1SessionPart = identity.part;
            p1SessionId = session_id;
            std::snprintf(p1SessionProfileId,
                          sizeof(p1SessionProfileId), "%s",
                          P1MemoryProfileId);
            std::memcpy(p1SessionModule, selected_module,
                        sizeof(p1SessionModule));
            snprintf(p1SessionIdentityFingerprint,
                     sizeof(p1SessionIdentityFingerprint), "%s",
                     identity.identity_repeat_confirmed ?
                         identity.identity_fingerprint : "");
            p1SessionPinVerified = true;
            p1SessionCurrentPositive = true;
            const char *warning = labels.credential_differs ?
                    "credential_label_differs_current_label" :
                    pin_input.provided &&
                    pin_input.logical_order && pin_input.manual_shuffle ?
                    "manual_shuffle_applied" :
                    pin_input.provided && pin_input.logical_order &&
                    !pin_input.known_shuffle ?
                    "default_byte_order_unconfirmed" : "";
            char response[640];
            const int written = std::snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"%s\",\"platform\":\"p1\","
                    "\"sid\":%lu,\"kind\":\"%s\",\"part\":%lu,"
                    "\"moduleLabel\":\"%s\","
                    "\"moduleLabelSource\":\"%s\","
                    "\"credentialModuleLabel\":\"%s\","
                    "\"profileId\":\"%s\","
                    "\"profileFingerprint\":%lu,"
                    "\"mcuPartId\":\"0x%04x\",%s\"total\":%lu,"
                    "\"transportChunk\":512,\"readChunk\":128,"
                    "\"pinSource\":\"%s\",\"warning\":\"%s\","
                    "\"error\":\"\"}",
                    op, static_cast<unsigned long>(session_id),
                    kind == p1_transfer::Kind::Flash ? "flash" : "eeprom",
                    static_cast<unsigned long>(identity.part),
                    selected_module,
                    labels.supplied ? "supplied" : "generated",
                    labels.credential, P1MemoryProfileId,
                    static_cast<unsigned long>(p1ProfileFingerprint(
                        P1MemoryProfileId)),
                    static_cast<unsigned>(p1Transfer->mcu_part_id()),
                    p1Transfer->verify_in_session() ?
                        "\"verificationMode\":\"in_session_double\",\"logicalTotal\":4096," : "",
                    static_cast<unsigned long>(p1Transfer->total()),
                    pin_source, warning);
            if (written < 0 || written >= static_cast<int>(sizeof(response))) {
                const bool exit_required =
                        p2_bench::snapshot().programming_mode;
                const p1_bench::StopResult stopped = clearP1Session();
                const char *cleanup = p1StopError(stopped, exit_required);
                respondError(command, op, cleanup[0] ? cleanup :
                             "p1_memory_manifest_overflow");
                return;
            }
            respond(command, response);
            return;
        }
        if (strcmp(op, "p1next") == 0) {
            uint32_t session_id = 0, sequence = 0;
            if (!p1Transfer ||
                !parseP1Unsigned(command.json, "sid", &session_id) ||
                !parseP1Unsigned(command.json, "seq", &sequence) ||
                session_id != p1Transfer->session_id()) {
                respondError(command, op, "p1_session_or_sequence_invalid");
                return;
            }
            static p1_transfer::Block block{};
            p1_transfer::Completion completion{};
            const p1_transfer::Code code =
                    p1Transfer->next(sequence, &block, &completion);
            if (code == p1_transfer::Code::Ok ||
                code == p1_transfer::Code::Done)
                p1TransferLastActivityUs = esp_timer_get_time();
            if (code == p1_transfer::Code::InvalidSequence) {
                respondError(command, op, "p1_sequence_out_of_order"); return;
            }
            if (code != p1_transfer::Code::Ok &&
                code != p1_transfer::Code::Done) {
                const bool exit_required =
                        p2_bench::snapshot().programming_mode;
                const p1_bench::StopResult stopped = closeP1Transfer();
                const char *cleanup = p1StopError(stopped, exit_required);
                respondError(command, op, cleanup[0] ? cleanup :
                             "p1_memory_read_failed");
                return;
            }
            char response[1024];
            if (code == p1_transfer::Code::Done) {
                const char *kind = p1Transfer->kind() ==
                        p1_transfer::Kind::Flash ? "flash" : "eeprom";
                const bool encoded = p1_usb::done_json(response,
                        sizeof(response), completion.session_id, kind,
                        completion.part, completion.mcu_part_id,
                        completion.total, completion.sha256.data(),
                        completion.logical_total,
                        completion.verify_in_session);
                const bool exit_required =
                        p2_bench::snapshot().programming_mode;
                const p1_bench::StopResult stopped = closeP1Transfer();
                const char *cleanup = p1StopError(stopped, exit_required);
                if (cleanup[0]) { respondError(command, op, cleanup); return; }
                if (!encoded) {
                    respondError(command, op, "p1_exit_or_digest_failed");
                    return;
                }
            } else if (!p1_usb::block_json(response, sizeof(response),
                    block.session_id, block.sequence, block.offset,
                    block.bytes.data(), block.length, block.crc32)) {
                const bool exit_required =
                        p2_bench::snapshot().programming_mode;
                const p1_bench::StopResult stopped = closeP1Transfer();
                const char *cleanup = p1StopError(stopped, exit_required);
                respondError(command, op, cleanup[0] ? cleanup :
                             "p1_block_encode_failed");
                return;
            }
            respond(command, response, true);
            return;
        }
        if (strcmp(op, "p1stop") == 0) {
            const bool depth_running = p1_depth_app::running();
            const p1_depth_app::Status depth_before =
                p1_depth_app::snapshot();
            // A pending manual order was confirmed only for the previous
            // physical session. Stop must not offer it to a later same-part
            // CEM, whose pre-unlock reply has no unique serial number.
            clearPendingP1Shuffle();
            // Clear the volatile credential even if exit or checkpoint
            // cleanup later fails. The worker owns only its own PIN state.
            p1SessionPin.fill(0);
            p1SessionPart = 0;
            p1SessionId = 0;
            std::memset(p1SessionProfileId, 0,
                        sizeof(p1SessionProfileId));
            p1ObservedMcuPart = 0;
            p1ObservedMcuId = 0;
            std::memset(p1SessionModule, 0, sizeof(p1SessionModule));
            p1SessionPinVerified = false;
            const bool alt_running = !p1_alt_app::worker_idle();
            const bool reference_running = p1_rank_validation::running();
            const bool adaptive_running = p1_adapt::running();
            const bool prefix_running = p1_prefix_sweep::running();
            const bool pace_running = p1_pace_pilot::running();
            const bool all100_running = p1_all100_rank::running();
            bool exit_queued = true;
            const char *stop_fault = "";
            if (depth_running) {
                if (!p1_depth_app::request_cancel(
                        depth_before.session_id) && p1_depth_app::running()) {
                    respondError(command, op,
                                 "p1_depth_session_changed"); return;
                }
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_depth_app::running() &&
                       esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_depth_app::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
                const p1_depth_app::Status depth_after =
                    p1_depth_app::snapshot();
                if (!depth_after.can_released || depth_after.release_fault) {
                    respondError(command, op,
                                 "p1_can_release_failed"); return;
                }
                if (depth_after.exit_tx_fault) {
                    respondError(command, op,
                                 "p1_exit_tx_failed"); return;
                }
            } else if (all100_running) {
                const p1_all100_rank::Status rank =
                    p1_all100_rank::snapshot();
                p1_all100_rank::request_cancel(rank.session_id);
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_all100_rank::running() &&
                       esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_all100_rank::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            } else if (pace_running) {
                const p1_pace_pilot::Status pilot =
                    p1_pace_pilot::snapshot();
                p1_pace_pilot::request_cancel(pilot.session_id);
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_pace_pilot::running() &&
                       esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_pace_pilot::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            } else if (prefix_running) {
                const p1_prefix_sweep::Status sweep =
                    p1_prefix_sweep::snapshot();
                p1_prefix_sweep::request_cancel(sweep.session_id);
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_prefix_sweep::running() &&
                       esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_prefix_sweep::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            } else if (adaptive_running) {
                const p1_adapt::Summary adaptive = p1_adapt::snapshot();
                p1_adapt::request_cancel(adaptive.session_id);
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_adapt::running() && esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_adapt::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            } else if (reference_running) {
                p1_rank_validation::request_cancel();
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (p1_rank_validation::running() &&
                       esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (p1_rank_validation::running()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            } else if (alt_running) {
                p1_alt_app::request_stop();
                const int64_t deadline = esp_timer_get_time() + 12000000;
                while (!p1_alt_app::worker_idle() &&
                       esp_timer_get_time() < deadline)
                    vTaskDelay(pdMS_TO_TICKS(20));
                if (!p1_alt_app::worker_idle()) {
                    respondError(command, op, "p1_stop_timeout"); return;
                }
            } else if (p1Transfer) {
                const bool exit_required =
                        p2_bench::snapshot().programming_mode;
                stop_fault = p1StopError(closeP1Transfer(), exit_required);
            } else {
                const bool exit_required =
                        p2_bench::snapshot().programming_mode;
                stop_fault = p1StopError(
                    p1_bench::stop_checked(), exit_required);
            }
            const p2_bench::Status bus = p2_bench::snapshot();
            if (stop_fault[0] || bus.can_ready || bus.rmt_ready ||
                bus.programming_mode) {
                respondError(command, op, stop_fault[0] ? stop_fault :
                             "p1_transport_release_failed");
                return;
            }
            if (all100_running) {
                const p1_all100_rank::Status finished =
                    p1_all100_rank::snapshot();
                if (finished.state == p1_all100_rank::State::Error ||
                    finished.error[0] || !finished.can_released) {
                    respondError(command, op, finished.error[0] ?
                        finished.error : "p1_transport_release_failed");
                    return;
                }
            } else if (pace_running) {
                const p1_pace_pilot::Status finished =
                    p1_pace_pilot::snapshot();
                if (finished.state == p1_pace_pilot::State::Error ||
                    finished.error[0] || !finished.can_released) {
                    respondError(command, op, finished.error[0] ?
                        finished.error : "p1_transport_release_failed");
                    return;
                }
            } else if (prefix_running) {
                const p1_prefix_sweep::Status finished =
                    p1_prefix_sweep::snapshot();
                if (finished.exit_tx_fault) {
                    respondError(command, op, "p1_exit_tx_failed"); return;
                }
                if (finished.state == p1_prefix_sweep::State::Error ||
                    finished.error[0] || !finished.can_released ||
                    !finished.rmt_released) {
                    respondError(command, op, finished.error[0] ?
                        finished.error : "p1_transport_release_failed");
                    return;
                }
            } else if (adaptive_running) {
                const p1_adapt::Summary finished = p1_adapt::snapshot();
                if (finished.state == p1_adapt::State::Error ||
                    finished.error[0]) {
                    respondError(command, op, finished.error[0] ?
                        finished.error : "p1_worker_cleanup_failed");
                    return;
                }
            } else if (reference_running) {
                const p1_rank_validation::Summary finished =
                    p1_rank_validation::snapshot();
                if (finished.state == p1_rank_validation::State::Error ||
                    finished.error[0]) {
                    respondError(command, op, finished.error[0] ?
                        finished.error : "p1_worker_cleanup_failed");
                    return;
                }
            }
            if (!exit_queued) {
                respondError(command, op, "p1_exit_unconfirmed"); return;
            }
            const p1_alt_app::Status stopped = p1_alt_app::snapshot();
            if (alt_running && stopped.error[0]) {
                respondError(command, op, stopped.error); return;
            }
            if (alt_running && !stopped.checkpoint && !stopped.has_pin) {
                respondError(command, op, "p1_checkpoint_not_confirmed");
                return;
            }
            setError("");
            char response[StatusJsonCapacity];
            buildP1AltStatus(response, op);
            respond(command, response);
            return;
        }
        respondError(command, op, "p1_engine_not_integrated");
        return;
    }
    if (strncmp(op, "p2", 2) == 0) {
        if (platform != Platform::P2 || !platformPersisted) {
            respondError(command, op, "wrong_platform"); return;
        }
        if (strcmp(op, "p2status") == 0) {
            char response[StatusJsonCapacity];
            buildP2Status(response, op, command.origin == Origin::Usb);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2archivepage") == 0) {
            static_assert(CONFIG_ESP_MAIN_TASK_STACK_SIZE >= 32768,
                          "P2 archive validation needs a 32 KiB main task stack");
            if (command.origin != Origin::Usb || !p2_app::worker_idle() ||
                (p2AutoResumeArmed && !setP2AutoResume(false))) {
                respondError(command, op, "native_usb_and_disarm_required"); return;
            }
            uint32_t page = 0;
            if (!parseBoundedUint(command.json, "page", 0, 15,
                                  16, page) || page == 16) {
                respondError(command, op, "invalid_archive_page"); return;
            }
            // USB commands are serialized on the main task. Keep archive
            // scratch off its stack while the FRAM journal validates slots.
            static p2_app::ArchivePage data{};
            const p2_app::ArchiveCode code = p2_app::archive_page(
                    static_cast<uint16_t>(page), data);
            if (code != p2_app::ArchiveCode::Ok) {
                respondError(command, op, p2_app::archive_code_name(code)); return;
            }
            if (data.contains_verified_pin && !unlocked()) {
                respondError(command, op, "button_required"); return;
            }
            static char response[700];
            const int written = snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2archivepage\",\"platform\":\"p2\","
                    "\"part\":%lu,\"moduleId\":\"%s\",\"sessionId\":%lu,"
                    "\"profileId\":\"%s\",\"profileFingerprint\":%lu,"
                    "\"checkpointConnMode\":\"%s\","
                    "\"p2Shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"shuffleSource\":\"%s\","
                    "\"generation\":%llu,\"totalBytes\":%u,"
                    "\"recordCrc\":%lu,\"resumable\":%s,"
                    "\"page\":%lu,\"offset\":%u,"
                    "\"pageBytes\":%u,\"hex\":\"%s\"}",
                    static_cast<unsigned long>(data.part), data.module,
                    static_cast<unsigned long>(data.session_id),
                    data.profile_id,
                    static_cast<unsigned long>(data.fingerprint),
                    data.conn_mode,
                    data.shuffle[0], data.shuffle[1], data.shuffle[2],
                    data.shuffle[3], data.shuffle[4], data.shuffle[5],
                    data.manual_shuffle ? "manual" : "default",
                    static_cast<unsigned long long>(data.generation),
                    static_cast<unsigned>(data.total_bytes),
                    static_cast<unsigned long>(data.record_crc),
                    data.resumable ? "true" : "false",
                    static_cast<unsigned long>(page),
                    static_cast<unsigned>(data.offset),
                    static_cast<unsigned>(data.page_bytes), data.hex);
            if (written < 0 || written >= static_cast<int>(sizeof(response)))
                respondError(command, op, "p2_archive_response_overflow");
            else respond(command, response);
            return;
        }
        if (strcmp(op, "p2archiveack") == 0) {
            if (command.origin != Origin::Usb || !p2_app::worker_idle() ||
                (p2AutoResumeArmed && !setP2AutoResume(false))) {
                respondError(command, op, "native_usb_and_disarm_required"); return;
            }
            uint64_t generation = 0;
            uint32_t crc = 0;
            if (!parseArchiveGeneration(command.json, generation) ||
                !parseBoundedUint(command.json, "recordCrc", 1,
                                  UINT32_MAX, 0, crc) || !crc) {
                respondError(command, op, "invalid_archive_ack"); return;
            }
            const p2_app::ArchiveCode code = p2_app::archive_ack(generation, crc);
            if (code != p2_app::ArchiveCode::Ok) {
                respondError(command, op, p2_app::archive_code_name(code)); return;
            }
            char response[170];
            snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2archiveack\","
                    "\"platform\":\"p2\",\"acknowledged\":true,"
                    "\"generation\":%llu,\"recordCrc\":%lu}",
                    static_cast<unsigned long long>(generation),
                    static_cast<unsigned long>(crc));
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2archivebegin") == 0) {
            if (command.origin != Origin::Usb || !p2_app::worker_idle() ||
                !setP2AutoResume(false)) {
                respondError(command, op, "native_usb_and_disarm_required"); return;
            }
            uint32_t part = 0, session = 0, fingerprint = 0, total = 0, crc = 0;
            char module[18] = {}, profile[17] = {};
            if (!parseBoundedUint(command.json, "part", 1, UINT32_MAX,
                                  0, part) || !part ||
                !parseBoundedUint(command.json, "sessionId", 1, UINT32_MAX,
                                  0, session) || !session ||
                !parseBoundedUint(command.json, "profileFingerprint", 1,
                                  UINT32_MAX, 0, fingerprint) || !fingerprint ||
                !parseBoundedUint(command.json, "totalBytes", 20,
                                  p2::kP2JournalSlotBytes, 0, total) || !total ||
                !parseBoundedUint(command.json, "recordCrc", 1,
                                  UINT32_MAX, 0, crc) || !crc ||
                !parseP2ModuleLabel(command.json, module) ||
                !parseArchiveProfile(command.json, profile)) {
                respondError(command, op, "invalid_archive_begin"); return;
            }
            const p2_app::ArchiveCode code = p2_app::archive_begin(part,
                    module, session, profile, fingerprint,
                    static_cast<uint16_t>(total), crc,
                    parseP2SameCemConfirmation(command.json),
                    parseArchiveDiscard(command.json));
            if (code != p2_app::ArchiveCode::Ok) {
                respondError(command, op, p2_app::archive_code_name(code)); return;
            }
            respond(command,
                    "{\"proto\":1,\"op\":\"p2archivebegin\","
                    "\"platform\":\"p2\",\"ready\":true}");
            return;
        }
        if (strcmp(op, "p2archivechunk") == 0) {
            if (command.origin != Origin::Usb || !p2_app::worker_idle() ||
                p2AutoResumeArmed) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            uint32_t offset = 0;
            char hex[257] = {};
            if (!parseBoundedUint(command.json, "offset", 0,
                                  p2::kP2JournalSlotBytes, 2049, offset) ||
                offset == 2049 || !parseArchiveHex(command.json, hex)) {
                respondError(command, op, "invalid_archive_chunk"); return;
            }
            const p2_app::ArchiveCode code = p2_app::archive_chunk(
                    static_cast<uint16_t>(offset), hex);
            if (code != p2_app::ArchiveCode::Ok) {
                respondError(command, op, p2_app::archive_code_name(code)); return;
            }
            char response[130];
            snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2archivechunk\","
                    "\"platform\":\"p2\",\"nextOffset\":%lu}",
                    static_cast<unsigned long>(offset + strlen(hex) / 2));
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2archivecommit") == 0) {
            if (command.origin != Origin::Usb || !p2_app::worker_idle() ||
                p2AutoResumeArmed) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            const p2_app::ArchiveCode code = p2_app::archive_commit();
            if (code != p2_app::ArchiveCode::Ok) {
                respondError(command, op, p2_app::archive_code_name(code)); return;
            }
            char response[StatusJsonCapacity];
            buildP2Status(response, op);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2archivecancel") == 0) {
            if (command.origin != Origin::Usb || !p2_app::worker_idle()) {
                respondError(command, op, "stop_first"); return;
            }
            p2_app::archive_cancel();
            respond(command,
                    "{\"proto\":1,\"op\":\"p2archivecancel\","
                    "\"platform\":\"p2\",\"cancelled\":true}");
            return;
        }
        if (strcmp(op, "p2elapsedseed") == 0) {
            // One-time metadata migration for a stopped rank checkpoint.
            // The CEM need not be powered or connected.
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            if (running || e2State.load() == E2State::Running ||
                !p2_app::worker_idle() || p2AutoResumeArmed) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            uint32_t expected_part = 0, expected_attempts = 0;
            uint32_t elapsed_seconds = 0;
            char module[18] = {};
            if (!parseP2ExpectedPart(command.json, expected_part) ||
                expected_part == 0 ||
                !parseP2ModuleLabel(command.json, module) ||
                !parseBoundedUint(command.json, "savedAttempts",
                                  1, UINT32_MAX, 0, expected_attempts) ||
                expected_attempts == 0 ||
                !parseBoundedUint(command.json, "elapsedSec",
                                  1, 31536000, 0, elapsed_seconds) ||
                elapsed_seconds == 0) {
                respondError(command, op, "invalid_elapsed_seed_request"); return;
            }
            const p2_app::ElapsedSeedCode result =
                    p2_app::seed_legacy_elapsed(expected_part,
                            module, expected_attempts, elapsed_seconds);
            if (result != p2_app::ElapsedSeedCode::Seeded) {
                respondError(command, op,
                             p2_app::elapsed_seed_code_name(result)); return;
            }
            char response[192];
            snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2elapsedseed\",\"platform\":\"p2\","
                    "\"seeded\":true,\"moduleLabel\":\"%s\","
                    "\"savedAttempts\":%lu,\"totalElapsedSec\":%lu,"
                    "\"elapsedKnown\":true}",
                    module, static_cast<unsigned long>(expected_attempts),
                    static_cast<unsigned long>(elapsed_seconds));
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2diag") == 0) {
            const p2_app::WorkerTrace trace = p2_app::worker_trace();
            char response[384];
            snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2diag\",\"platform\":\"p2\","
                    "\"resetReason\":%u,\"mainStackConfigured\":%u,"
                    "\"mainStackHighWater\":%u,\"freeHeap\":%u,"
                    "\"minimumFreeHeap\":%u,\"largestFreeInternal\":%u,"
                    "\"bootCount\":%lu,\"lastNonUsbReset\":%lu,"
                    "\"workerStage\":%lu,\"workerExchanges\":%lu,"
                    "\"workerStackMin\":%lu}",
                    static_cast<unsigned>(esp_reset_reason()),
                    static_cast<unsigned>(CONFIG_ESP_MAIN_TASK_STACK_SIZE),
                    static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
                    static_cast<unsigned>(esp_get_free_heap_size()),
                    static_cast<unsigned>(esp_get_minimum_free_heap_size()),
                    static_cast<unsigned>(heap_caps_get_largest_free_block(
                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                    static_cast<unsigned long>(trace.boot_count),
                    static_cast<unsigned long>(trace.last_non_usb_reset),
                    static_cast<unsigned long>(trace.stage),
                    static_cast<unsigned long>(trace.exchanges),
                    static_cast<unsigned long>(trace.stack_min_bytes));
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2canlog") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            if (running || e2State.load() == E2State::Running) {
                respondError(command, op, "busy"); return;
            }
            uint32_t durationMs = 15000, maxFrames = 2048;
            uint32_t skipId = 0xFFFFFFFFu;
            if (!parseBoundedUint(command.json, "ms", 1000, 600000,
                                  15000, durationMs) ||
                !parseBoundedUint(command.json, "max", 1, 262144,
                                  2048, maxFrames) ||
                !parseBoundedUint(command.json, "skipId", 0, 0x1FFFFFFFu,
                                  0xFFFFFFFFu, skipId)) {
                respondError(command, op, "invalid_capture_bound"); return;
            }
            p2CanLog(command, durationMs, maxFrames, skipId);
            return;
        }
        if (strcmp(op, "p2fault") == 0) {
            respondP2Fault(command);
            return;
        }
        if (strcmp(op, "p2paceprobe") == 0) {
            // Diagnostic only: no search pacing, FRAM, or NVS state changes.
            // A search and its unattended resume must be stopped beforehand.
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            const p2_app::Status worker = p2_app::snapshot();
            if (running || e2State.load() == E2State::Running ||
                worker.running || !p2_app::worker_idle() ||
                p2AutoResumeArmed) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            uint32_t expected_part = 0;
            uint32_t spacing_us = 0;
            uint32_t rmt_idle_ns = 2000000;
            if (!parseP2ExpectedPart(command.json, expected_part) ||
                expected_part == 0) {
                respondError(command, op, "expected_part_required"); return;
            }
            if (!strstr(command.json, "\"spacingUs\"") ||
                !parseBoundedUint(command.json, "spacingUs", 0, 10000,
                                  10000, spacing_us) ||
                (spacing_us != 10000 && spacing_us != 9000 &&
                 spacing_us != 8000 && spacing_us != 7000 &&
                 spacing_us != 5000 && spacing_us != 1000 &&
                 spacing_us != 0)) {
                respondError(command, op, "invalid_spacing_us"); return;
            }
            if (!parseBoundedUint(command.json, "rmtIdleNs", 500000,
                                  2000000, 2000000, rmt_idle_ns) ||
                (rmt_idle_ns != 2000000 && rmt_idle_ns != 1000000 &&
                 rmt_idle_ns != 500000)) {
                respondError(command, op, "invalid_rmt_idle_ns"); return;
            }
            p2_bench::PaceProbePattern pattern =
                    p2_bench::PaceProbePattern::Fixed;
            if (!parseP2ProbePattern(command.json, pattern)) {
                respondError(command, op, "invalid_probe_pattern"); return;
            }
            const p2_bench::IdentifyResult identity = p2_bench::identify(false);
            p2_bench::PaceProbeSummary s{};
            const char *error = "";
            if (identity.code != p2_bench::IdentifyCode::Ok ||
                identity.part == 0) {
                error = identity.code ==
                        p2_bench::IdentifyCode::TransportReleaseFailed ?
                    "p2_transport_release_failed" : "identity_failed";
            } else if (identity.part != expected_part) {
                error = "p2_part_changed";
            } else {
                s = p2_bench::pace_probe(expected_part, spacing_us,
                                         rmt_idle_ns, pattern, false);
                if (s.preflight.code != p2_bench::IdentifyCode::Ok)
                    error = s.preflight.code ==
                            p2_bench::IdentifyCode::TransportReleaseFailed ?
                        "p2_transport_release_failed" : "identity_failed";
                else if (s.preflight.part != expected_part)
                    error = "p2_part_changed";
                else if (s.accepted)
                    error = "unexpected_trial_accept";
                else if (s.error == p2_bench::TrialError::ReplyTimeout)
                    error = "reply_timeout";
                else if (s.error == p2_bench::TrialError::CaptureUnavailable)
                    error = "capture_unavailable";
                else if (s.error == p2_bench::TrialError::CanUnavailable)
                    error = "can_or_bus_error";
                else if (s.error != p2_bench::TrialError::None)
                    error = "trial_error";
                else if (s.attempted != p2_bench::PaceProbeSummary::kTrials ||
                         s.paired != s.attempted ||
                         s.captured != s.attempted ||
                         s.valid != s.attempted)
                    error = "incomplete_probe";
            }
            const bool exit_required =
                    p2_bench::snapshot().programming_mode;
            const p2_bench::StopResult stopped =
                    p2_bench::stop_checked(false);
            if (stopped.release_fault() || stopped.exit_tx_fault() ||
                (exit_required && !stopped.exit_attempted))
                error = "p2_transport_release_failed";
            const uint32_t part = s.preflight.part ?
                s.preflight.part : identity.part;
            char response[StatusJsonCapacity];
            const int written = snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2paceprobe\",\"platform\":\"p2\","
                    "\"part\":%lu,\"pattern\":\"%s\","
                    "\"spacingUs\":%lu,\"rmtIdleNs\":%lu,"
                    "\"replyTimeoutMs\":%lu,\"replyTimeouts\":%u,"
                    "\"passed\":%s,\"rankTimingValidated\":false,"
                    "\"attempted\":%u,\"paired\":%u,\"captured\":%u,\"valid\":%u,"
                    "\"elapsedUs\":%llu,\"attemptsPerSecond\":%lu,"
                    "\"gapMinNs\":%lu,\"gapMedianNs\":%lu,\"gapMaxNs\":%lu,"
                    "\"symbolsMin\":%u,\"symbolsMedian\":%u,\"symbolsMax\":%u,"
                    "\"replyWaitMinUs\":%lu,\"replyWaitMedianUs\":%lu,"
                    "\"replyWaitMaxUs\":%lu,\"replyWaitUs\":%lu,"
                    "\"busErrors\":%lu,\"txErrors\":%lu,\"rxErrors\":%lu,"
                    "\"accepted\":%s,\"captureFault\":\"%s\","
                    "\"firstFault\":\"%s\",\"rmtDone\":%s,"
                    "\"symbols\":%u,\"captureRetries\":%u,"
                    "\"replyStatus\":%u,\"rmtWaitUs\":%lu,"
                    "\"rmtStartError\":%ld,\"rmtDoneMinusReplyUs\":%lld,"
                    "\"rmtReplyDeltaValid\":%s,\"error\":\"%s\"}",
                    static_cast<unsigned long>(part),
                    pattern == p2_bench::PaceProbePattern::Varied ?
                            "varied" : "fixed",
                    static_cast<unsigned long>(spacing_us),
                    static_cast<unsigned long>(rmt_idle_ns),
                    static_cast<unsigned long>(s.reply_timeout_ms),
                    s.reply_timeouts,
                    error[0] ? "false" : "true",
                    s.attempted, s.paired, s.captured, s.valid,
                    static_cast<unsigned long long>(s.elapsed_us),
                    static_cast<unsigned long>(s.attempts_per_second),
                    static_cast<unsigned long>(s.gap_min_ns),
                    static_cast<unsigned long>(s.gap_median_ns),
                    static_cast<unsigned long>(s.gap_max_ns),
                    static_cast<unsigned>(s.symbols_min),
                    static_cast<unsigned>(s.symbols_median),
                    static_cast<unsigned>(s.symbols_max),
                    static_cast<unsigned long>(s.reply_wait_min_us),
                    static_cast<unsigned long>(s.reply_wait_median_us),
                    static_cast<unsigned long>(s.reply_wait_max_us),
                    static_cast<unsigned long>(s.reply_wait_us),
                    static_cast<unsigned long>(s.bus_errors),
                    static_cast<unsigned long>(s.tx_errors),
                    static_cast<unsigned long>(s.rx_errors),
                    s.accepted ? "true" : "false",
                    p2ProbeCaptureFaultName(s.capture_fault),
                    p2ProbeCaptureFaultName(s.first_capture_fault),
                    s.rmt_done ? "true" : "false",
                    static_cast<unsigned>(s.symbols),
                    static_cast<unsigned>(s.capture_retries),
                    static_cast<unsigned>(s.reply_status),
                    static_cast<unsigned long>(s.rmt_wait_us),
                    static_cast<long>(s.rmt_start_error),
                    static_cast<long long>(s.rmt_done_minus_reply_us),
                    s.rmt_reply_delta_valid ? "true" : "false", error);
            if (written < 0 || written >= static_cast<int>(sizeof(response))) {
                respondError(command, op, "probe_response_overflow"); return;
            }
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2speedtest") == 0) {
            // Optional extended bench diagnostic. Automatic bounded
            // calibration at start/resume is the normal speed-selection path.
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            const p2_app::Status checkpoint = p2_app::snapshot();
            if (running || e2State.load() == E2State::Running ||
                checkpoint.running || !p2_app::worker_idle() ||
                p2AutoResumeArmed) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            p2_app::set_fast_diagnostic_passed(false);
            const p2_bench::IdentifyResult identity = p2_bench::identify(false);
            p2_bench::SpeedSummary s{};
            if (identity.code == p2_bench::IdentifyCode::Ok &&
                identity.part != 0)
                s = p2_bench::speed_diagnostic(false);
            const bool exit_required =
                    p2_bench::snapshot().programming_mode;
            const p2_bench::StopResult stopped =
                    p2_bench::stop_checked(false);
            const bool release_ok = !stopped.release_fault() &&
                !stopped.exit_tx_fault() &&
                (!exit_required || stopped.exit_attempted);
            const bool ready = s.passed && release_ok;
            p2_app::set_fast_diagnostic_passed(ready);
            char response[512];
            snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2speedtest\",\"platform\":\"p2\","
                    "\"ready\":%s,\"part\":%lu,"
                    "\"safe\":{\"attempted\":%u,\"paired\":%u,"
                    "\"captured\":%u,\"valid\":%u,\"busErrors\":%lu,"
                    "\"meanGapNs\":%lu},"
                    "\"fast\":{\"attempted\":%u,\"paired\":%u,"
                    "\"captured\":%u,\"valid\":%u,\"busErrors\":%lu,"
                    "\"meanGapNs\":%lu},\"error\":\"%s\"}",
                    ready ? "true" : "false",
                    static_cast<unsigned long>(identity.part),
                    s.safe.attempted, s.safe.paired, s.safe.captured,
                    s.safe.valid,
                    static_cast<unsigned long>(s.safe.bus_errors),
                    static_cast<unsigned long>(s.safe.mean_gap_ns),
                    s.fast.attempted, s.fast.paired, s.fast.captured,
                    s.fast.valid,
                    static_cast<unsigned long>(s.fast.bus_errors),
                    static_cast<unsigned long>(s.fast.mean_gap_ns),
                    !release_ok ? "p2_transport_release_failed" :
                    identity.code ==
                            p2_bench::IdentifyCode::TransportReleaseFailed ?
                        "p2_transport_release_failed" :
                    identity.code != p2_bench::IdentifyCode::Ok ?
                        "identity_failed" : s.trial_accepted ?
                        "unexpected_trial_accept" : s.error != p2_bench::TimingError::None ?
                        "trial_or_bus_error" : ready ? "" :
                        "incomplete_pacing_test");
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2pacing") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            p2_app::PacingMode requested = p2_app::PacingMode::Auto;
            if (!parseP2PacingMode(command.json, requested)) {
                respondError(command, op, "invalid_pacing"); return;
            }
            const p2_app::PacingCode changed =
                    p2_app::select_pacing_mode(requested);
            if (changed != p2_app::PacingCode::Set) {
                respondError(command, op, p2_app::pacing_code_name(changed));
                return;
            }
            char response[StatusJsonCapacity];
            buildP2Status(response, op, command.origin == Origin::Usb);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2speed") == 0) {
            if (command.origin != Origin::Usb) {
                respondError(command, op, "native_usb_required"); return;
            }
            if (running || e2State.load() == E2State::Running ||
                p2AutoResumeArmed || p2_app::snapshot().running) {
                respondError(command, op, "stop_and_disarm_first"); return;
            }
            cem::SearchMode requested = cem::SearchMode::Safe;
            if (!parseModeValue(command.json, requested)) {
                respondError(command, op, "invalid_pacing"); return;
            }
            if (requested == cem::SearchMode::Turbo) {
                respondError(command, op, "p2_turbo_unsupported"); return;
            }
            const p2_app::PacingCode result = p2_app::select_pacing(
                    requested == cem::SearchMode::Fast);
            if (result != p2_app::PacingCode::Set) {
                respondError(command, op, p2_app::pacing_code_name(result));
                return;
            }
            const p2_app::Status pace_status = p2_app::snapshot();
            const p2_bench::Status bench_status = p2_bench::snapshot();
            const bool stale_checkpoint = pace_status.checkpoint &&
                    bench_status.identified && bench_status.part != pace_status.part;
            const bool active_shuffle_confirmed = pace_status.checkpoint &&
                    !stale_checkpoint && pace_status.part != 0;
            const uint8_t *active_shuffle = active_shuffle_confirmed ?
                    pace_status.shuffle : p2::kP2HShuffle.data();
            const uint32_t active_part = bench_status.identified ?
                    bench_status.part : pace_status.checkpoint ?
                    pace_status.part : 0;
            char response[640];
            const int written = snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2speed\",\"platform\":\"p2\","
                    "\"part\":%lu,\"connMode\":\"%s\","
                    "\"p2Shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"shuffleSource\":\"%s\","
                    "\"p2Pacing\":\"%s\",\"requestedPacing\":\"%s\","
                    "\"diagnosticPassed\":%s,\"brutePacing\":\"%s\","
                    "\"rankPacing\":\"%s\",\"pacingRequested\":\"%s\","
                    "\"pacingControl\":\"%s\",\"p2SpacingUs\":%lu,"
                    "\"rmtIdleNs\":%lu,\"pacingCalibrated\":%s}",
                    static_cast<unsigned long>(active_part),
                    connectionModeName(),
                    static_cast<unsigned>(active_shuffle[0]),
                    static_cast<unsigned>(active_shuffle[1]),
                    static_cast<unsigned>(active_shuffle[2]),
                    static_cast<unsigned>(active_shuffle[3]),
                    static_cast<unsigned>(active_shuffle[4]),
                    static_cast<unsigned>(active_shuffle[5]),
                    active_shuffle_confirmed && pace_status.manual_shuffle ?
                        "manual" : "default",
                    p2PacingName(pace_status),
                    pace_status.pacing_requested,
                    p2_app::fast_diagnostic_passed() ? "true" : "false",
                    p2BrutePacingName(pace_status),
                    p2RankPacingName(pace_status),
                    pace_status.pacing_requested,
                    strcmp(pace_status.pacing_requested, "auto") == 0 ?
                        "auto" : "manual",
                    static_cast<unsigned long>(p2ActiveSpacingUs(pace_status)),
                    static_cast<unsigned long>(p2ActiveRmtIdleNs(pace_status)),
                    pace_status.pacing_calibrated ? "true" : "false");
            if (written < 0 || written >= static_cast<int>(sizeof(response))) {
                respondError(command, op, "p2_speed_response_overflow"); return;
            }
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2identify") == 0) {
            if (p2_app::snapshot().running) {
                respondError(command, op, "busy"); return;
            }
            p2_app::clear_current_authorization();
            p2_app::set_fast_diagnostic_passed(false);
            p2_bench::IdentifyResult result;
            {
                P2CatchProgressScope progress(command);
                result = p2_bench::identify(false);
            }
            const char *error = "";
            switch (result.code) {
                case p2_bench::IdentifyCode::Ok:
                case p2_bench::IdentifyCode::AlreadyIdentified: break;
                case p2_bench::IdentifyCode::CanInitFailed: error = "can_init_failed"; break;
                case p2_bench::IdentifyCode::TransportReleaseFailed:
                    error = "p2_transport_release_failed"; break;
                case p2_bench::IdentifyCode::CanTransmitFailed: error = "can_tx_failed"; break;
                case p2_bench::IdentifyCode::NoValidReply: error = "no_valid_reply"; break;
                case p2_bench::IdentifyCode::LivePartMismatch:
                    error = "p2_live_part_mismatch"; break;
                case p2_bench::IdentifyCode::LiveFingerprintUnavailable:
                    error = "identity_fingerprint_unavailable"; break;
                case p2_bench::IdentifyCode::LiveFingerprintMismatch:
                    error = "identity_fingerprint_mismatch"; break;
                case p2_bench::IdentifyCode::P3ModuleDetected:
                    error = "p3_module_detected_on_p2"; break;
                case p2_bench::IdentifyCode::Obd2BusNotQuiet:
                    error = "obd2_bus_woke_close_doors_and_resume"; break;
                case p2_bench::IdentifyCode::CatchCancelled:
                    error = "p2_catch_cancelled"; break;
            }
            if (result.code == p2_bench::IdentifyCode::P3ModuleDetected ||
                result.code == p2_bench::IdentifyCode::Obd2BusNotQuiet) {
                if (p2AutoResumeArmed && !setP2AutoResume(false))
                    p2AutoResumeArmed = false;
                setError(error);
            } else if (result.code == p2_bench::IdentifyCode::Ok ||
                       result.code == p2_bench::IdentifyCode::AlreadyIdentified)
                setError("");
            const p2_app::Status confirmed = p2_app::snapshot();
            const bool saved_for_live = confirmed.checkpoint &&
                    result.part != 0 && confirmed.part == result.part &&
                    (!cem_fingerprint::token_namespace(confirmed.module) ||
                     (result.identity_repeat_confirmed &&
                      strcmp(result.identity_fingerprint,
                             confirmed.module) == 0));
            const p2::ConnectionMode current_mode =
                    strcmp(connectionModeName(), "obd2") == 0 ?
                    p2::ConnectionMode::Obd2 : p2::ConnectionMode::Bench;
            p2::RankProfile saved_rank_profile{};
            const bool saved_profile_known = saved_for_live &&
                    p2::rank_profile_from_id(confirmed.profile_id,
                                             &saved_rank_profile);
            p2::Shuffle saved_shuffle = p2::kP2HShuffle;
            if (saved_for_live)
                memcpy(saved_shuffle.data(), confirmed.checkpoint_shuffle,
                       saved_shuffle.size());
            const bool checkpoint_resumable = saved_profile_known &&
                    confirmed.phase < 4 &&
                    !cem_generated_module::p2(confirmed.module) &&
                    strcmp(confirmed.checkpoint_conn_mode,
                           connectionModeName()) == 0 &&
                    confirmed.profile_fingerprint == p2::checkpoint_fingerprint(
                            p2::rank_profile_config(saved_rank_profile),
                            saved_shuffle,
                            confirmed.turbo_profile ?
                            p2::PacingProfile::Turbo0us500usIdle :
                            p2::PacingProfile::Safe10ms,
                            current_mode);
            // An S3/R3 checkpoint advertises its actual v7 policy. Fresh
            // sessions advertise v8; the host must never mistake an old
            // depth-three brute checkpoint for drift-checked rank evidence.
            const p2::RankProfile offered_profile = checkpoint_resumable ?
                    saved_rank_profile : p2::RankProfile::Standard;
            const p2::Shuffle &offered_shuffle = checkpoint_resumable ?
                    saved_shuffle : p2::kP2HShuffle;
            const uint32_t offered_fingerprint = checkpoint_resumable ?
                    confirmed.profile_fingerprint : p2::checkpoint_fingerprint(
                            p2::rank_profile_config(offered_profile),
                            offered_shuffle, p2::PacingProfile::Safe10ms,
                            current_mode);
            const uint32_t fresh_profile_fingerprint =
                    p2::checkpoint_fingerprint(
                        p2::rank_profile_config(p2::RankProfile::Standard),
                        p2::kP2HShuffle, p2::PacingProfile::Safe10ms,
                        current_mode);
            char response[1200];
            const int written = snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2identify\",\"platform\":\"p2\","
                    "\"part\":%lu,\"cemType\":\"%s\",\"connMode\":\"%s\","
                    "\"rankProfile\":\"%s\",\"profileId\":\"%s\","
                    "\"profileFingerprint\":%lu,\"profileSchema\":%u,"
                    "\"freshProfileId\":\"%s\",\"freshProfileSchema\":%u,"
                    "\"freshProfileFingerprint\":%lu,"
                    "\"checkpointResumable\":%s,\"checkpointConnMode\":\"%s\","
                    "\"p2Shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"shuffleSource\":\"%s\","
                    "\"p2Pacing\":\"%s\",\"brutePacing\":\"%s\","
                    "\"rankPacing\":\"%s\",\"pacingRequested\":\"%s\","
                    "\"pacingControl\":\"%s\",\"p2SpacingUs\":%lu,"
                    "\"rmtIdleNs\":%lu,\"pacingCalibrated\":%s,"
                    "\"identified\":%s,\"search\":\"%s\","
                    "\"error\":\"%s\"}",
                    static_cast<unsigned long>(result.part),
                    checkpoint_resumable ? confirmed.cem_type :
                    result.part != 0 ? p2::p2_cem_type_name(result.part) : "",
                    connectionModeName(),
                    p2::rank_profile_robust(offered_profile) ? "robust" : "standard",
                    p2::rank_profile_id(offered_profile),
                    static_cast<unsigned long>(offered_fingerprint),
                    static_cast<unsigned>(
                        p2::rank_profile_legacy(offered_profile) ?
                        p2::kP2LegacyFingerprintSchemaVersion :
                        p2::kP2ProfileSchema),
                    p2::kP2ProfileId,
                    static_cast<unsigned>(p2::kP2ProfileSchema),
                    static_cast<unsigned long>(fresh_profile_fingerprint),
                    checkpoint_resumable ? "true" : "false",
                    saved_for_live ? confirmed.checkpoint_conn_mode : "",
                    static_cast<unsigned>(offered_shuffle[0]),
                    static_cast<unsigned>(offered_shuffle[1]),
                    static_cast<unsigned>(offered_shuffle[2]),
                    static_cast<unsigned>(offered_shuffle[3]),
                    static_cast<unsigned>(offered_shuffle[4]),
                    static_cast<unsigned>(offered_shuffle[5]),
                    checkpoint_resumable && confirmed.checkpoint_manual_shuffle ?
                        "manual" : "default",
                    p2PacingName(confirmed),
                    p2BrutePacingName(confirmed),
                    p2RankPacingName(confirmed),
                    confirmed.pacing_requested,
                    strcmp(confirmed.pacing_requested, "auto") == 0 ?
                        "auto" : "manual",
                    static_cast<unsigned long>(p2ActiveSpacingUs(confirmed)),
                    static_cast<unsigned long>(p2ActiveRmtIdleNs(confirmed)),
                    confirmed.pacing_calibrated ? "true" : "false",
                    (result.code == p2_bench::IdentifyCode::Ok ||
                     result.code == p2_bench::IdentifyCode::AlreadyIdentified) ? "true" : "false",
                    P2_SEARCH_EXPERIMENTAL ? "idle" : "blocked",
                    error);
            if (written < 0 || written >= static_cast<int>(sizeof(response))) {
                respondError(command, op, "p2_identify_response_overflow"); return;
            }
            appendIdentityObservation(response, sizeof(response), op,
                                      p2_bench::snapshot());
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2timing") == 0) {
            if (p2_app::snapshot().running) {
                respondError(command, op, "busy"); return;
            }
            p2_app::set_fast_diagnostic_passed(false);
            const p2_bench::TimingSummary s = p2_bench::timing_diagnostic(false);
            const char *error = "";
            switch (s.error) {
                case p2_bench::TimingError::None:
                    if (s.valid != s.attempted || s.paired != s.attempted)
                        error = "timing_unvalidated";
                    break;
                case p2_bench::TimingError::IdentifyFirst:
                    error = "identify_first"; break;
                case p2_bench::TimingError::LiveIdentityLost:
                    error = "live_identity_lost"; break;
                case p2_bench::TimingError::CanUnavailable:
                    error = "can_unavailable"; break;
                case p2_bench::TimingError::CaptureUnavailable:
                    error = "capture_unavailable"; break;
            }
            char response[512];
            snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2timing\",\"platform\":\"p2\","
                    "\"identified\":%s,\"part\":%lu,\"attempted\":%u,\"paired\":%u,"
                    "\"captured\":%u,\"valid\":%u,\"minNs\":%lu,"
                    "\"medianNs\":%lu,\"maxNs\":%lu,\"txErrors\":%lu,"
                    "\"rxErrors\":%lu,\"busErrors\":%lu,\"trialAccepted\":%s,"
                    "\"search\":\"%s\",\"error\":\"%s\"}",
                    s.identified ? "true" : "false",
                    static_cast<unsigned long>(s.preflight.part), s.attempted, s.paired,
                    s.captured, s.valid, static_cast<unsigned long>(s.min_ns),
                    static_cast<unsigned long>(s.median_ns),
                    static_cast<unsigned long>(s.max_ns),
                    static_cast<unsigned long>(s.tx_errors),
                    static_cast<unsigned long>(s.rx_errors),
                    static_cast<unsigned long>(s.bus_errors),
                    s.trial_accepted ? "true" : "false",
                    P2_SEARCH_EXPERIMENTAL ? "idle" : "blocked", error);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2reset") == 0) {
            if (!setP2AutoResume(false)) {
                respondError(command, op, "p2_auto_disarm_failed"); return;
            }
            if (!stopP2WorkerForReset()) {
                respondError(command, op, "p2_stop_timeout"); return;
            }
            if (running || e2State.load() == E2State::Running) {
                respondError(command, op, "busy"); return;
            }
            p2_app::clear_speed_state();
            const p2_bench::StopResult reset_exit =
                    p2_bench::stop_checked(false);
            if (reset_exit.release_fault() || reset_exit.exit_tx_fault()) {
                respondError(command, op, "p2_transport_release_failed"); return;
            }
            const bool force = parseP2ForceFlag(command.json) ||
                               parseP2SameCemConfirmation(command.json);
            if (!p2_app::reset_checkpoint(force,
                    parseArchiveDiscard(command.json))) {
                respondError(command, op, "p2_checkpoint_archive_or_clear_failed"); return;
            }
            setError("");
            char response[StatusJsonCapacity];
            buildP2Status(response, op);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2start") == 0 || strcmp(op, "p2start0") == 0 ||
            strcmp(op, "p2resume") == 0) {
            if (running || e2State.load() == E2State::Running) {
                respondError(command, op, "busy"); return;
            }
            char module[18] = {};
            const bool has_label = parseP2ModuleLabel(command.json, module);
            const bool resume = strcmp(op, "p2resume") == 0;
            if (!has_label && (resume || strstr(command.json, "\"module\""))) {
                respondError(command, op, "module_label_17_required"); return;
            }
            const bool replace = strcmp(op, "p2start0") == 0;
            const bool sameCem = parseP2SameCemConfirmation(command.json);
            const bool force = replace && (parseP2ForceFlag(command.json) || sameCem);
            uint32_t expected_part = 0;
            if (!parseP2ExpectedPart(command.json, expected_part)) {
                respondError(command, op, "invalid_expected_part"); return;
            }
            p2_app::CemTypeSelection cem_type = p2_app::CemTypeSelection::Auto;
            if (!parseP2CemType(command.json, cem_type)) {
                respondError(command, op, "invalid_cem_type"); return;
            }
            p2::Shuffle requested_shuffle{};
            bool manual_shuffle = false;
            if (!parseP2Shuffle(command.json, requested_shuffle,
                                manual_shuffle)) {
                respondError(command, op, "invalid_p2_shuffle"); return;
            }
            p2_app::SearchPacingSelection search_pacing =
                    p2_app::SearchPacingSelection::Auto;
            if (!parseP2SearchPacing(command.json, search_pacing)) {
                respondError(command, op, "invalid_search_pacing"); return;
            }
            p2_app::RankProfileSelection rank_profile =
                    p2_app::RankProfileSelection::Auto;
            if (!parseP2RankProfile(command.json, rank_profile)) {
                respondError(command, op, "invalid_rank_profile"); return;
            }
            // Clear any legacy unattended arm before a worker can enter
            // programming mode or replace a checkpoint. If NVS fails, this
            // command leaves the current FRAM state and CAN session alone.
            if (!setP2AutoResume(false)) {
                respondError(command, op, "p2_auto_disarm_failed"); return;
            }
            if (replace) {
                // A module swap may be in progress. The disarm above has
                // already persisted before stopping the old worker.
                if (!stopP2WorkerForReset()) {
                    respondError(command, op, "p2_stop_timeout"); return;
                }
                p2_app::clear_speed_state();
                const p2_bench::StopResult replace_exit =
                        p2_bench::stop_checked(false);
                if (replace_exit.release_fault() ||
                    replace_exit.exit_tx_fault()) {
                    respondError(command, op, "p2_transport_release_failed");
                    return;
                }
            } else if (!resume) {
                p2_app::set_fast_diagnostic_passed(false);
            }
            p2_app::StartCode result;
            {
                P2CatchProgressScope progress(command);
                result = p2_app::start(has_label ? module : "", resume, replace,
                                       sameCem, force, expected_part, cem_type,
                                       search_pacing,
                                       parseArchiveDiscard(command.json),
                                       manual_shuffle ? &requested_shuffle : nullptr,
                                       rank_profile);
            }
            if (result != p2_app::StartCode::Started &&
                result != p2_app::StartCode::VerifiedDuringPreflight) {
                p2_app::set_fast_diagnostic_passed(false);
                if (result == p2_app::StartCode::P3ModuleDetected ||
                    result == p2_app::StartCode::Obd2BusNotQuiet) {
                    setError(p2_app::start_code_name(result));
                }
                respondError(command, op, p2_app::start_code_name(result)); return;
            }
            if (result == p2_app::StartCode::VerifiedDuringPreflight) {
                setError("");
                char response[StatusJsonCapacity];
                buildP2Status(response, op);
                respond(command, response);
                return;
            }
            setError("");
            char response[StatusJsonCapacity];
            buildP2Status(response, op);
            respond(command, response);
            return;
        }
        if (strcmp(op, "p2reveal") == 0) {
            if (!unlocked()) {
                respondError(command, op, "button_required"); return;
            }
            char pin[13] = {}, module[18] = {};
            p2_app::RevealIdentity identity{};
            if (!p2_app::reveal(pin, module, &identity)) {
                respondError(command, op, "no_verified_p2_pin"); return;
            }
            const bool bound = identity.part != 0 &&
                    identity.session_id != 0 &&
                    identity.profile_fingerprint != 0 &&
                    identity.profile_id[0] &&
                    strcmp(identity.module, module) == 0;
            char response[512];
            const int written = snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"p2reveal\",\"platform\":\"p2\","
                    "\"moduleLabel\":\"%s\",\"pin\":\"%s\","
                    "\"verified\":true,\"identityBound\":%s,"
                    "\"part\":%lu,\"sessionId\":%lu,"
                    "\"profileId\":\"%s\",\"profileFingerprint\":%lu,"
                    "\"p2Shuffle\":[%u,%u,%u,%u,%u,%u],"
                    "\"shuffleSource\":\"%s\","
                    "\"byteOrder\":\"%u,%u,%u,%u,%u,%u\","
                    "\"byteOrderSource\":\"checkpoint_record\","
                    "\"liveIdentity\":\"\",\"identitySource\":\"checkpoint_record\"}",
                    module, pin, bound ? "true" : "false",
                    static_cast<unsigned long>(bound ? identity.part : 0),
                    static_cast<unsigned long>(bound ? identity.session_id : 0),
                    bound ? identity.profile_id : "",
                    static_cast<unsigned long>(bound ?
                        identity.profile_fingerprint : 0),
                    static_cast<unsigned>(identity.shuffle[0]),
                    static_cast<unsigned>(identity.shuffle[1]),
                    static_cast<unsigned>(identity.shuffle[2]),
                    static_cast<unsigned>(identity.shuffle[3]),
                    static_cast<unsigned>(identity.shuffle[4]),
                    static_cast<unsigned>(identity.shuffle[5]),
                    identity.manual_shuffle ? "manual" : "default",
                    static_cast<unsigned>(identity.shuffle[0]),
                    static_cast<unsigned>(identity.shuffle[1]),
                    static_cast<unsigned>(identity.shuffle[2]),
                    static_cast<unsigned>(identity.shuffle[3]),
                    static_cast<unsigned>(identity.shuffle[4]),
                    static_cast<unsigned>(identity.shuffle[5]));
            if (written < 0 || written >= static_cast<int>(sizeof(response))) {
                memset(pin, 0, sizeof(pin));
                respondError(command, op, "p2_reveal_response_overflow");
                return;
            }
            respond(command, response, true);
            memset(pin, 0, sizeof(pin));
            return;
        }
        if (strcmp(op, "p2stop") == 0) {
            p2_app::set_fast_diagnostic_passed(false);
            // Persist the inhibit before asking the worker to stop. A reset
            // during a pending stop must not restart the search.
            if (!setP2AutoResume(false)) {
                p2_app::request_stop();
                respondError(command, op, "p2_auto_disarm_failed"); return;
            }
            if (!p2_app::worker_idle() && !stopP2WorkerForReset()) {
                respondError(command, op, "p2_stop_timeout"); return;
            }
            if (p2_app::worker_idle()) {
                const p2_bench::StopResult exit = p2_bench::stop_checked(false);
                if (exit.release_fault() || exit.exit_tx_fault()) {
                    respondError(command, op, "p2_transport_release_failed"); return;
                }
            }
            const p2_app::Status stopped = p2_app::snapshot();
            if (stopped.error[0]) {
                respondError(command, op, stopped.error); return;
            }
            if (stopped.attempts && !stopped.checkpoint && !stopped.has_pin) {
                respondError(command, op, "p2_checkpoint_not_confirmed"); return;
            }
            char response[StatusJsonCapacity];
            buildP2Status(response, op);
            respond(command, response);
            return;
        }
        respondError(command, op, "unknown_op");
        return;
    }
    if (strcmp(op, "platform") == 0) {
        if (retestActive) {
            respondError(command, op, "restore_retest_first"); return;
        }
        Platform requested = Platform::P3;
        if (!parsePlatformValue(command.json, requested)) {
            respondError(command, op, "invalid_platform"); return;
        }
        const bool switching_platform = requested != platform;
        if (running || p2_app::snapshot().running ||
            p1_depth_app::running() ||
            !p1_app::worker_idle() || !p1_alt_app::worker_idle() ||
            p1Transfer ||
            e2State.load() == E2State::Running) {
            respondError(command, op, "busy"); return;
        }
        if (armed) {
            respondError(command, op, "disarm_first"); return;
        }
        if (switching_platform && p2AutoResumeArmed &&
            !setP2AutoResume(false)) {
                respondError(command, op, "p2_auto_disarm_failed"); return;
        }
        if (platform == Platform::P2 || platform == Platform::P1) {
            if (platform == Platform::P2)
                p2_app::set_fast_diagnostic_passed(false);
            // P1's CAN adapter shares the verified bootloader transport;
            // release it before the next platform can claim TWAI/RMT.
            const bool exit_required =
                    p2_bench::snapshot().programming_mode;
            const char *cleanup = p1StopError(
                    clearP1Session(), exit_required);
            if (cleanup[0]) {
                respondError(command, op,
                             "bootloader_transport_release_failed");
                return;
            }
            clearPendingP1Shuffle();
            p1_app::clear_speed_state();
            const p2_bench::Status bus = p2_bench::snapshot();
            if (bus.can_ready || bus.rmt_ready || bus.programming_mode) {
                respondError(command, op,
                             "bootloader_transport_release_failed");
                return;
            }
        }
        if (!persistPlatform(requested)) {
            respondError(command, op, "platform_save_failed"); return;
        }
        if (switching_platform) {
            p1_depth_app::archive_cancel();
            p2_app::archive_cancel();
        }
        // Leave the P3 FRAM journal, E2 checkpoint and NVS credentials intact.
        running = false;
        replayRequested = false;
        confirmRequested = false;
        probeRequested = false;
        sessionReady = false;
        current = nullptr;
        memset(currentVin, 0, sizeof(currentVin));
        if (requested == Platform::P2 || requested == Platform::P1) {
            stopCan();
            p1_bench::set_connection_mode(connectionMode);
            setError("");
        }
        else if (!initCan()) setError("can_init_failed");
        else setError("");
        char response[StatusJsonCapacity];
        buildStatus(response, op);
        respond(command, response);
        return;
    }
    if (platform != Platform::P3 &&
        strcmp(op, "e2status") != 0 && strcmp(op, "list") != 0 &&
        strcmp(op, "pin") != 0 && strcmp(op, "reveal") != 0 &&
        strcmp(op, "disarm") != 0) {
        respondError(command, op, "wrong_platform"); return;
    }
    if (strcmp(op, "e2status") == 0) {
        char response[512];
        e2Status(response, op);
        respond(command, response);
        return;
    }
    if (strcmp(op, "e2chunk") == 0) {
        if (!p3Armed()) {
            respondError(command, op,
                    armed ? "migration_rearm_required" : "not_armed"); return;
        }
        if (e2State.load() != E2State::Complete || index < 0 || index >= e2::Chunks) {
            respondError(command, op, "e2_not_complete_or_index"); return;
        }
        const uint8_t *data = e2Image + index * e2::ChunkBytes;
        static const char hexDigits[] = "0123456789ABCDEF";
        char hex[65];
        for (int i = 0; i < e2::ChunkBytes; ++i) {
            hex[i * 2] = hexDigits[data[i] >> 4];
            hex[i * 2 + 1] = hexDigits[data[i] & 15];
        }
        hex[64] = 0;
        char response[512];
        snprintf(response, sizeof(response),
                "{\"proto\":1,\"op\":\"e2chunk\",\"i\":%d,\"offset\":%d,"
                "\"length\":32,\"hex\":\"%s\",\"crc32\":\"%08lX\"}",
                index, index * e2::ChunkBytes, hex,
                static_cast<unsigned long>(cem::crc32(data, e2::ChunkBytes)));
        if (command.origin == Origin::Ble)
            unlockUntilUs = esp_timer_get_time() + int64_t(CEM_PIN_REVEAL_WINDOW_MS) * 1000;
        respond(command, response, true);
        return;
    }
    if (strcmp(op, "e2stop") == 0) {
        if (e2State.load() == E2State::Running) e2StopRequested.store(true);
        char response[512];
        e2Status(response, op);
        respond(command, response);
        return;
    }
    if (strcmp(op, "e2start") == 0) {
        if (retestActive) {
            respondError(command, op, "restore_retest_first"); return;
        }
        if (!p3Armed()) {
            respondError(command, op,
                    armed ? "migration_rearm_required" : "not_armed"); return;
        }
        if (running || e2State.load() == E2State::Running) {
            respondError(command, op, "busy"); return;
        }
        if (!canReady && !initCan()) {
            respondError(command, op, "can_init_failed"); return;
        }
        if (!storageReady || !e2Store.load()) {
            respondError(command, op, "storage_or_can_unready"); return;
        }
        char observed[18] = {}, pin[11] = {};
        probeRequested = false;
        twai_status_info_t before_vin{}, after_vin{};
        if (twai_get_status_info(&before_vin) != ESP_OK ||
            before_vin.state != TWAI_STATE_RUNNING) {
            respondError(command, op, "p3_preflight_can_unready"); return;
        }
        if (!readVin(observed)) { respondError(command, op, "vin_unverified"); return; }
        if (twai_get_status_info(&after_vin) != ESP_OK ||
            !twaiCountersStable(before_vin, after_vin)) {
            respondError(command, op, "p3_preflight_can_fault"); return;
        }
        if (!e2TestedVin(observed)) {
            respondError(command, op, "unsupported_vin"); return;
        }
        current = journal.find(observed);
        if (!current || current->state != State::Found ||
            !loadCredential(observed, 'a', pin)) {
            respondError(command, op, "no_confirmed_pin"); return;
        }
        uint8_t pinHash[32];
        sha256(reinterpret_cast<const uint8_t *>(pin), 10, pinHash);
        if (!e2Store.bind(observed, pinHash)) {
            memset(pin, 0, sizeof(pin));
            respondError(command, op, "e2_checkpoint_write"); return;
        }
        portENTER_CRITICAL(&e2Mux);
        memcpy(e2Vin, observed, 18);
        e2Error[0] = 0;
        portEXIT_CRITICAL(&e2Mux);
        e2Segment.store(e2Store.next());
        if (e2Store.next() == e2::Segments) {
            memset(pin, 0, sizeof(pin));
            e2BootLoad();
        } else {
            memcpy(e2Pin, pin, 11);
            memset(pin, 0, sizeof(pin));
            e2StopRequested.store(false);
            e2State.store(E2State::Running);
            if (xTaskCreate(e2Worker, "cem_e2", 16384, nullptr, 8, nullptr) != pdPASS) {
                memset(e2Pin, 0, sizeof(e2Pin));
                setE2State(E2State::Error, "e2_task_create");
            }
        }
        char response[512];
        e2Status(response, op);
        respond(command, response);
        return;
    }
    if (strcmp(op, "list") == 0) {
        char response[512];
        buildList(response, index < 0 ? 0 : index);
        respond(command, response);
        return;
    }
    if (strcmp(op, "identify") == 0) {
        if (running || e2State.load() == E2State::Running) {
            respondError(command, op, "busy"); return;
        }
        if (!p3Armed()) {
            respondError(command, op,
                    armed ? "migration_rearm_required" : "not_armed"); return;
        }
        if (!canReady && !initCan()) {
            respondError(command, op, "can_init_failed"); return;
        }
        probeRequested = true;
        nextVinProbeUs = 0;
        identifyCurrent();
        char response[StatusJsonCapacity];
        buildStatus(response, op);
        respond(command, response);
        return;
    }
    if (strcmp(op, "pin") == 0 || strcmp(op, "reveal") == 0) {
        if (platform == Platform::P3 && command.origin == Origin::Ftdi) {
            respondError(command, op, "native_usb_or_paired_ble_required");
            return;
        }
        // P3 USB/OTG has a local cable and does not require BOOT. BLE still
        // passes both the BOOT and encrypted+bonded gates above; P2 retains
        // its original BOOT requirement on every transport.
        if (platform != Platform::P3 && !unlocked()) {
            respondError(command, op, "button_required");
            return;
        }
        const Record *r = strcmp(op, "pin") == 0 ?
                (index < 0 ? nullptr : journal.at(static_cast<size_t>(index))) : current;
        char pin[11] = {};
        if (!r || !hasAcceptedPin(r->vin) ||
            !loadCredential(r->vin, 'a', pin)) {
            respondError(command, op, "no_saved_pin");
            return;
        }
        char response[512];
        if (strcmp(op, "pin") == 0)
            snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"pin\",\"i\":%d,\"vin\":\"%s\","
                    "\"pin\":\"%s\"}", index, r->vin, pin);
        else
            snprintf(response, sizeof(response),
                    "{\"proto\":1,\"op\":\"reveal\",\"vin\":\"%s\","
                    "\"pin\":\"%s\"}", r->vin, pin);
        respond(command, response, true);
        memset(pin, 0, sizeof(pin));
        return;
    }
    if (strcmp(op, "format") == 0) {
        if (retestActive) {
            respondError(command, op, "restore_retest_first"); return;
        }
        if (command.origin == Origin::Ble) {
            respondError(command, op, "usb_required"); return;
        }
        if (!buttonHeld()) { respondError(command, op, "button_required"); return; }
        if (running || e2State.load() == E2State::Running || !nvsReady) {
            respondError(command, op, "busy_or_nvs_error"); return;
        }
        formatStorage();
    } else if (strcmp(op, "mode") == 0) {
        if (retestActive) {
            respondError(command, op, "restore_retest_first"); return;
        }
        if (running || e2State.load() == E2State::Running) {
            respondError(command, op, "busy"); return;
        }
        cem::SearchMode requested = cem::SearchMode::Safe;
        if (!parseModeValue(command.json, requested)) {
            respondError(command, op, "invalid_mode"); return;
        }
        if (requested == cem::SearchMode::Turbo && platform != Platform::P3) {
            respondError(command, op, "p3_only_mode"); return;
        }
        // A transiently paused Fast search may have an exact rejection in
        // RAM that is one candidate ahead of FRAM. Flush it before changing
        // modes so the new selection starts from a durable boundary.
        if (storageReady && current && current->state == State::Searching &&
            !saveRecord(*current)) {
            respondError(command, op, "checkpoint_failed"); return;
        }
        if (!(platform == Platform::P3 ?
              setP3ManualMode(requested) : setSearchMode(requested))) {
            respondError(command, op, "mode_save_failed"); return;
        }
        setError("");
    } else if (strcmp(op, "arm") == 0) {
        if (!storageReady) setError("arm_save_failed");
        else {
            // First dual-firmware arm acknowledges the P3 platform. If a
            // legacy image was armed, persist a disarm before writing the
            // platform key so a power cut cannot bypass the migration gate.
            bool ready = true;
            if (!platformPersisted && armed) ready = setArmed(false);
            if (ready && !platformPersisted)
                ready = persistPlatform(Platform::P3);
            if (ready && !canReady) ready = initCan();
            if (ready) ready = setArmed(true);
            if (!ready) setError("arm_save_failed");
            else { nextVinProbeUs = 0; probeRequested = true; setError(""); }
        }
    } else if (strcmp(op, "disarm") == 0) {
        if (platform == Platform::P2) {
            if (!setP2AutoResume(false)) {
                p2_app::request_stop();
                respondError(command, op, "p2_auto_disarm_failed"); return;
            }
            p2_app::request_stop();
            char response[StatusJsonCapacity];
            buildP2Status(response, op);
            respond(command, response);
            return;
        }
        if (platform == Platform::P1) {
            const bool alt_running = !p1_alt_app::worker_idle();
            if (alt_running) p1_alt_app::request_stop();
            else {
                const bool exit_required =
                        p2_bench::snapshot().programming_mode;
                const char *cleanup = p1StopError(
                    clearP1Session(), exit_required);
                if (cleanup[0]) {
                    respondError(command, op, cleanup); return;
                }
            }
            char response[StatusJsonCapacity];
            buildP1AltStatus(response, op);
            respond(command, response);
            return;
        }
        if (e2State.load() == E2State::Running) {
            respondError(command, op, "e2_busy_use_e2stop"); return;
        }
        if (!setArmed(false)) setError("disarm_save_failed");
        else if (running || (current && current->state == State::Searching))
            stopWithState(State::Stopped, "");
    } else if (strcmp(op, "stop") == 0 && !storageReady) {
        // If FRAM is temporarily unpowered, only NVS can persist an inhibit.
        finishP3Elapsed();
        running = false;
        sessionReady = false;
        replayRequested = false;
        probeRequested = false;
        if (setArmed(false)) setError("");
        else setError("stop_save_failed");
        if (!exitP3Obd2Session()) setError("p3_default_session_exit_failed");
    } else if (!storageReady) {
        respondError(command, op, "storage_unready"); return;
    } else if (strcmp(op, "stop") == 0) {
        if (current && current->state == State::Uncertain) {
            // Stopped cannot retain inFlight in the existing journal format.
            // Disarming durably inhibits unattended replay without losing it.
            finishP3Elapsed();
            running = false;
            sessionReady = false;
            replayRequested = false;
            probeRequested = false;
            if (setArmed(false)) {
                setError("");
            } else setError("stop_save_failed");
            if (!exitP3Obd2Session()) setError("p3_default_session_exit_failed");
        } else if (running || (current && current->state == State::Searching))
            stopWithState(State::Stopped, "");
    } else if (strcmp(op, "start") == 0 || strcmp(op, "resume") == 0 ||
               strcmp(op, "start0") == 0 || strcmp(op, "replay") == 0 ||
               strcmp(op, "retry") == 0) {
        if (!p3Armed()) {
            respondError(command, op,
                    armed ? "migration_rearm_required" : "not_armed"); return;
        }
        if (running || e2State.load() == E2State::Running) {
            respondError(command, op, "busy"); return;
        }
        if (!canReady && !initCan()) {
            respondError(command, op, "can_init_failed"); return;
        }
        if (strcmp(op, "start") == 0) {
            probeRequested = true;
            nextVinProbeUs = 0;
            identifyCurrent();
            if (running) {
                char response[StatusJsonCapacity];
                buildStatus(response, op);
                respond(command, response);
                return;
            }
        }
        if (!cem::validVin(currentVin) || !validateConnectedVin()) {
            respondError(command, op, "vin_not_verified"); return;
        }
        // An accepted credential with an older unfinished checkpoint must
        // never be restarted by a client issuing start/resume automatically.
        const Record *acceptedRecord = journal.find(currentVin);
        if (!retestActive && hasAcceptedPin(currentVin) &&
            (!acceptedRecord || acceptedRecord->state != State::Found)) {
            respondError(command, op, "saved_pin_checkpoint_review");
            return;
        }
        if (strcmp(op, "start0") == 0 || strcmp(op, "start") == 0)
            if (!ensureRecord()) { respondError(command, op, "record_create_failed"); return; }
        if (!current) { respondError(command, op, "no_saved_record"); return; }
        if (strcmp(op, "start0") == 0) {
            if (retestActive) {
                respondError(command, op, "use_p3retest_confirmation"); return;
            }
            Record reset = *current;
            reset.next = 0;
            reset.last = cem::NoIndex;
            reset.inFlight = cem::NoIndex;
            reset.replayUsed = false;
            reset.error = 0;
            reset.state = State::Searching;
            if (saveRecord(reset)) {
                if (p3PacingRequested == cem::P3PacingRequest::Auto) {
                    searchMode = cem::SearchMode::Safe;
                    p3AutoPacing.reset();
                    p3RollingRate.reset();
                }
                if (!resetP3Elapsed()) {
                    respondError(command, op, "p3_elapsed_save_failed"); return;
                }
                running = true;
                replayRequested = false;
                setError("");
            }
        } else if (strcmp(op, "retry") == 0) {
            if (current->state != State::PendingConfirm) {
                respondError(command, op, "not_pending"); return;
            }
            confirmPending();
        } else if (strcmp(op, "replay") == 0) {
            if (current->state != State::Uncertain ||
                current->inFlight == cem::NoIndex || current->replayUsed) {
                respondError(command, op, "replay_not_allowed"); return;
            }
            replayRequested = true;
            running = true;
            setError("");
        } else if (current->state == State::Stopped ||
                   (strcmp(op, "start") == 0 && !running &&
                    current->state == State::Searching &&
                    current->inFlight == cem::NoIndex) ||
                   (strcmp(op, "start") == 0 && current->state == State::Ready)) {
            Record resumed = *current;
            resumed.state = State::Searching;
            if (saveRecord(resumed)) { running = true; setError(""); }
        } else if (strcmp(op, "start") == 0 && current->state == State::Found) {
            setError(""); // Historical accepted equivalent remains available.
        } else {
            respondError(command, op, "choose_recovery_action"); return;
        }
    } else {
        respondError(command, op, "unknown_op"); return;
    }
    if (strcmp(op, "stop") == 0) {
        if (sessionReady && !exitP3Obd2Session())
            setError("p3_default_session_exit_failed");
        probeRequested = false;
        if (!stopCan()) setError("p3_can_release_failed");
        if (errorCode[0]) {
            respondError(command, op, errorCode);
            return;
        }
    }
    char response[StatusJsonCapacity];
    buildStatus(response, op);
    respond(command, response);
}

// BLE UUIDs are serialized least-significant byte first in NimBLE structures.
static const ble_uuid128_t serviceUuid = BLE_UUID128_INIT(
        0x01, 0x00, 0x00, 0x00, 0x00, 0xC2, 0xA0, 0xA6,
        0x6F, 0x4B, 0x1C, 0x3F, 0x00, 0xCC, 0xA0, 0x8F);
static const ble_uuid128_t rxUuid = BLE_UUID128_INIT(
        0x02, 0x00, 0x00, 0x00, 0x00, 0xC2, 0xA0, 0xA6,
        0x6F, 0x4B, 0x1C, 0x3F, 0x00, 0xCC, 0xA0, 0x8F);
static const ble_uuid128_t txUuid = BLE_UUID128_INIT(
        0x03, 0x00, 0x00, 0x00, 0x00, 0xC2, 0xA0, 0xA6,
        0x6F, 0x4B, 0x1C, 0x3F, 0x00, 0xCC, 0xA0, 0x8F);
static ble_gatt_chr_def gattChars[3] = {};
static ble_gatt_svc_def gattServices[2] = {};
static uint8_t bleAddressType;
static portMUX_TYPE jsonMux = portMUX_INITIALIZER_UNLOCKED;

static void publicSnapshot(const char *json) {
    portENTER_CRITICAL(&jsonMux);
    snprintf(lastJson, sizeof(lastJson), "%s", json);
    portEXIT_CRITICAL(&jsonMux);
}

static bool sendBleChunks(uint16_t connection, const char *json) {
    if (!json || !bleSubscribed.load() || bleConnection.load() != connection) return false;
    const size_t length = strlen(json);
    if (length == 0 || length >= StatusJsonCapacity) return false;
    const uint8_t count = static_cast<uint8_t>((length + 15) / 16);
    if (count == 0 || count > 112) return false;
    const uint8_t id = ++bleMessageId;
    for (uint8_t part = 0; part < count; ++part) {
        const size_t offset = size_t(part) * 16;
        size_t amount = length - offset;
        if (amount > 16) amount = 16;
        uint8_t packet[20] = {0xC3, id, part, count};
        memcpy(packet + 4, json + offset, amount);
        bool sent = false;
        for (int attempt = 0; attempt < 4 && !sent; ++attempt) {
            if (bleConnection.load() != connection || !bleSubscribed.load())
                return false;
            struct os_mbuf *mbuf = ble_hs_mbuf_from_flat(packet, amount + 4);
            if (!mbuf) return false;
            sent = ble_gatts_notify_custom(connection, bleTxHandle, mbuf) == 0;
            if (!sent) vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (!sent) return false;
        // Keep the default-MTU notification queue below its capacity.
        vTaskDelay(pdMS_TO_TICKS(12));
    }
    return true;
}

static bool secureBle(uint16_t connection) {
    ble_gap_conn_desc desc = {};
    return bleConnection.load() == connection &&
           ble_gap_conn_find(connection, &desc) == 0 &&
           desc.sec_state.encrypted && desc.sec_state.bonded;
}

static int gattAccess(uint16_t connection, uint16_t handle,
                      ble_gatt_access_ctxt *context, void *) {
    (void)handle;
    if (context->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        portENTER_CRITICAL(&jsonMux);
        memcpy(gattSnapshot, lastJson, sizeof(gattSnapshot));
        portEXIT_CRITICAL(&jsonMux);
        return os_mbuf_append(context->om, gattSnapshot,
                              strlen(gattSnapshot)) == 0 ? 0 :
                BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (context->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    const int length = OS_MBUF_PKTLEN(context->om);
    Command command = {};
    if (length < 2 || length >= static_cast<int>(sizeof(command.json)))
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    command.origin = Origin::Ble;
    command.connection = connection;
    if (os_mbuf_copydata(context->om, 0, length, command.json) != 0)
        return BLE_ATT_ERR_UNLIKELY;
    command.json[length] = 0;
    return xQueueSend(commandQueue, &command, 0) == pdTRUE ? 0 :
            BLE_ATT_ERR_INSUFFICIENT_RES;
}

static void advertiseBle();

static int gapEvent(ble_gap_event *event, void *) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                bleConnection.store(event->connect.conn_handle);
                bleSubscribed.store(false);
                ble_gap_security_initiate(event->connect.conn_handle);
            } else advertiseBle();
            return 0;
        case BLE_GAP_EVENT_DISCONNECT:
            bleConnection.store(BLE_HS_CONN_HANDLE_NONE);
            bleSubscribed.store(false);
            advertiseBle();
            return 0;
        case BLE_GAP_EVENT_SUBSCRIBE:
            if (event->subscribe.attr_handle == bleTxHandle &&
                event->subscribe.conn_handle == bleConnection.load())
                bleSubscribed.store(event->subscribe.cur_notify != 0);
            return 0;
        case BLE_GAP_EVENT_ADV_COMPLETE:
            advertiseBle();
            return 0;
        default:
            return 0;
    }
}

static void advertiseBle() {
    ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    const char name[] = "CEM-S3";
    fields.name = reinterpret_cast<const uint8_t *>(name);
    fields.name_len = strlen(name);
    fields.name_is_complete = 1;
    fields.uuids128 = &serviceUuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    if (ble_gap_adv_set_fields(&fields) != 0) return;
    ble_gap_adv_params params = {};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    ble_gap_adv_start(bleAddressType, nullptr, BLE_HS_FOREVER, &params,
                      gapEvent, nullptr);
}

static void onBleSync() {
    if (ble_hs_util_ensure_addr(0) != 0) return;
    if (ble_hs_id_infer_auto(0, &bleAddressType) != 0) return;
    advertiseBle();
}

static void bleHostTask(void *) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static bool initBle() {
    if (nimble_port_init() != ESP_OK) return false;
    ble_att_set_preferred_mtu(185);
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set("CEM-S3");
    gattChars[0].uuid = &rxUuid.u;
    gattChars[0].access_cb = gattAccess;
    gattChars[0].flags = BLE_GATT_CHR_F_WRITE;
    gattChars[1].uuid = &txUuid.u;
    gattChars[1].access_cb = gattAccess;
    gattChars[1].val_handle = &bleTxHandle;
    gattChars[1].flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY;
    gattServices[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    gattServices[0].uuid = &serviceUuid.u;
    gattServices[0].characteristics = gattChars;
    if (ble_gatts_count_cfg(gattServices) != 0 ||
        ble_gatts_add_svcs(gattServices) != 0) return false;
    ble_hs_cfg.sync_cb = onBleSync;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_mitm = 0; // headless Just Works; physical button gates controls
    ble_hs_cfg.sm_our_key_dist = 1;
    ble_hs_cfg.sm_their_key_dist = 1;
    ble_store_config_init();
    nimble_port_freertos_init(bleHostTask);
    return true;
}

static void usbTask(void *) {
    char line[CommandJsonCapacity] = {};
    size_t used = 0;
    bool input_overflow = false;
    while (true) {
        char byte = 0;
        if (usb_serial_jtag_read_bytes(&byte, 1, pdMS_TO_TICKS(100)) <= 0)
            continue;
        if (byte == '\r') continue;
        if (byte == '\n') {
            if (used || input_overflow) {
                Command command = {};
                command.origin = Origin::Usb;
                command.input_overflow = input_overflow;
                if (!input_overflow) {
                    memcpy(command.json, line, used);
                    command.json[used] = 0;
                }
                char incomingOp[CommandOpCapacity] = {};
                int incomingIndex = -1;
                if (!input_overflow &&
                    parseCommand(command.json, incomingOp, &incomingIndex) &&
                    (strcmp(incomingOp, "p2stop") == 0 ||
                     strcmp(incomingOp, "p1stop") == 0)) {
                    p2_bench::request_catch_cancel();
                    if (strcmp(incomingOp, "p1stop") == 0) {
                        p1_app::request_b0_diagnostic_cancel();
                        p1_rank_validation::request_cancel();
                        p1MemoryCancel.store(true);
                    }
                }
                xQueueSend(commandQueue, &command, pdMS_TO_TICKS(100));
            }
            used = 0;
            input_overflow = false;
            memset(line, 0, sizeof(line));
            continue;
        }
        if (!input_overflow) {
            if (used + 1 < sizeof(line)) line[used++] = byte;
            else input_overflow = true;
        }
    }
}

static void ftdiTask(void *) {
    char line[CommandJsonCapacity] = {};
    size_t used = 0;
    bool input_overflow = false;
    while (true) {
        uint8_t byte = 0;
        if (uart_read_bytes(UART_NUM_0, &byte, 1, pdMS_TO_TICKS(100)) <= 0)
            continue;
        if (byte == '\r') continue;
        if (byte == '\n') {
            if (used || input_overflow) {
                Command command = {};
                command.origin = Origin::Ftdi;
                command.input_overflow = input_overflow;
                if (!input_overflow) {
                    memcpy(command.json, line, used);
                    command.json[used] = 0;
                }
                char incomingOp[CommandOpCapacity] = {};
                int incomingIndex = -1;
                if (!input_overflow &&
                    parseCommand(command.json, incomingOp, &incomingIndex) &&
                    (strcmp(incomingOp, "p2stop") == 0 ||
                     strcmp(incomingOp, "p1stop") == 0)) {
                    p2_bench::request_catch_cancel();
                    if (strcmp(incomingOp, "p1stop") == 0) {
                        p1_app::request_b0_diagnostic_cancel();
                        p1_rank_validation::request_cancel();
                        p1MemoryCancel.store(true);
                    }
                }
                xQueueSend(commandQueue, &command, pdMS_TO_TICKS(100));
            }
            used = 0;
            input_overflow = false;
            memset(line, 0, sizeof(line));
            continue;
        }
        if (!input_overflow) {
            if (used + 1 < sizeof(line))
                line[used++] = static_cast<char>(byte);
            else input_overflow = true;
        }
    }
}

static bool initUsb() {
    usb_serial_jtag_driver_config_t config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    config.rx_buffer_size = 1024;
    config.tx_buffer_size = 1024;
    if (usb_serial_jtag_driver_install(&config) != ESP_OK) return false;
    return xTaskCreate(usbTask, "cem_usb", 4096, nullptr, 5, nullptr) == pdPASS;
}

static bool initFtdi() {
    uart_config_t config = {};
    config.baud_rate = 115200;
    config.data_bits = UART_DATA_8_BITS;
    config.parity = UART_PARITY_DISABLE;
    config.stop_bits = UART_STOP_BITS_1;
    config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    config.source_clk = UART_SCLK_DEFAULT;
    if (uart_driver_install(UART_NUM_0, 1024, 1024, 0, nullptr, 0) != ESP_OK ||
        uart_param_config(UART_NUM_0, &config) != ESP_OK ||
        uart_set_pin(UART_NUM_0, GPIO_NUM_43, GPIO_NUM_44,
                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) return false;
    return xTaskCreate(ftdiTask, "cem_ftdi", 4096, nullptr, 5, nullptr) == pdPASS;
}

static size_t rgbEncode(const void *data, size_t dataSize, size_t position,
                        size_t freeSymbols, rmt_symbol_word_t *symbols,
                        bool *done, void *) {
    if (dataSize != 3) { *done = true; return 0; }
    const auto *grb = static_cast<const uint8_t *>(data);
    size_t emitted = 0;
    while (emitted < freeSymbols && position + emitted < 25) {
        const size_t bitPosition = position + emitted;
        rmt_symbol_word_t symbol = {};
        if (bitPosition < 24) {
            const bool one = (grb[bitPosition / 8] & (0x80u >> (bitPosition % 8))) != 0;
            symbol.level0 = 1;
            symbol.duration0 = one ? 9 : 3; // 10 MHz: 0.9 / 0.3 microseconds
            symbol.level1 = 0;
            symbol.duration1 = one ? 3 : 9;
        } else {
            symbol.level0 = 0;
            symbol.duration0 = 500;
            symbol.level1 = 0;
            symbol.duration1 = 500; // 100 microsecond WS2812 latch interval
        }
        symbols[emitted++] = symbol;
    }
    *done = position + emitted == 25;
    return emitted;
}

static bool rgbShow(uint8_t green, uint8_t red, uint8_t blue) {
    if (!rgbReady) return false;
    if (rgbPrevious[0] == green && rgbPrevious[1] == red &&
        rgbPrevious[2] == blue) return true;
    rgbPixel[0] = green;
    rgbPixel[1] = red;
    rgbPixel[2] = blue;
    rmt_transmit_config_t config = {};
    if (rmt_transmit(rgbChannel, rgbEncoder, rgbPixel, sizeof(rgbPixel),
                     &config) != ESP_OK ||
        rmt_tx_wait_all_done(rgbChannel, 100) != ESP_OK) return false;
    memcpy(rgbPrevious, rgbPixel, sizeof(rgbPixel));
    return true;
}

static bool initRgb() {
    rmt_tx_channel_config_t channel = {};
    channel.gpio_num = static_cast<gpio_num_t>(CEM_RGB_GPIO);
    channel.clk_src = RMT_CLK_SRC_DEFAULT;
    channel.resolution_hz = 10000000;
    channel.mem_block_symbols = 64;
    channel.trans_queue_depth = 2;
    if (rmt_new_tx_channel(&channel, &rgbChannel) != ESP_OK) return false;
    rmt_simple_encoder_config_t encoder = {};
    encoder.callback = rgbEncode;
    encoder.min_chunk_size = 1;
    if (rmt_new_simple_encoder(&encoder, &rgbEncoder) != ESP_OK) {
        rmt_del_channel(rgbChannel);
        rgbChannel = nullptr;
        return false;
    }
    if (rmt_enable(rgbChannel) != ESP_OK) {
        rmt_del_encoder(rgbEncoder);
        rmt_del_channel(rgbChannel);
        rgbEncoder = nullptr;
        rgbChannel = nullptr;
        return false;
    }
    rgbReady = true;
    // Visible boot check lets the operator verify the selected board revision.
    if (!rgbShow(12, 12, 12)) return false;
    vTaskDelay(pdMS_TO_TICKS(150));
    return rgbShow(0, 0, 0);
}

static void ledUpdate() {
    uint8_t green = 0;
    uint8_t blue = 0;
    const bool p2 = platform == Platform::P2 && platformPersisted;
    const bool p1 = platform == Platform::P1 && platformPersisted;
    const p2_app::Status p2Search = p2 ? p2_app::snapshot() : p2_app::Status{};
    const p1_alt_app::Status p1Search = p1 ? p1_alt_app::snapshot() :
                                         p1_alt_app::Status{};
    const p1_depth_app::Status p1Depth = p1 ? p1_depth_app::snapshot() :
                                            p1_depth_app::Status{};
    const bool searching = p2 ? p2Search.running :
            p1 ? p1Search.running || p1_depth_app::running() : running;
    const bool found = p2 ? p2Search.has_pin :
            p1 ? p1Search.has_pin ||
                    (p1Depth.state == p1_depth_app::State::Found &&
                     p1Depth.pin_verified) :
            current && current->state == State::Found &&
            hasAcceptedPin(current->vin);
    if (searching) blue = (esp_timer_get_time() / 250000) % 2 == 0 ? 32 : 0;
    else if (found) green = (esp_timer_get_time() / 500000) % 2 == 0 ? 32 : 0;
    if (rgbReady && !rgbShow(green, 0, blue)) {
        rgbReady = false;
        setError("rgb_tx_failed");
    }
}

extern "C" void app_main(void) {
    p2_app::trace_boot();
    // Keep protocol-only USB CDC output free from application logging.
    esp_log_level_set("*", ESP_LOG_NONE);
    if (!initRgb()) setError("rgb_init_failed");
    p1_depth_app::set_led_tick(ledUpdate);
    gpio_config_t button = {};
    button.pin_bit_mask = 1ULL << CEM_BUTTON_GPIO;
    button.mode = GPIO_MODE_INPUT;
    button.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&button);

    commandQueue = xQueueCreate(12, sizeof(Command));
    if (!commandQueue) return;
    initUsb();
    if (!initFtdi()) setError("ftdi_init_failed");
    if (nvs_flash_init() == ESP_OK &&
        nvs_open("cem_cfg", NVS_READWRITE, &cfgNvs) == ESP_OK &&
        nvs_open("cem_pins", NVS_READWRITE, &pinsNvs) == ESP_OK) {
        nvsReady = true;
        uint8_t value = 0;
        if (nvs_get_u8(cfgNvs, "armed", &value) == ESP_OK) armed = value == 1;
        value = 0;
        if (nvs_get_u8(cfgNvs, "mode", &value) == ESP_OK)
            searchMode = cem::modeFromStored(value);
        value = 0;
        if (nvs_get_u8(cfgNvs, "conn_mode", &value) == ESP_OK) {
            if (value <= static_cast<uint8_t>(p2_bench::ConnectionMode::Obd2))
                connectionMode = static_cast<p2_bench::ConnectionMode>(value);
            else setError("invalid_conn_mode");
        }
        p2_bench::set_connection_mode(connectionMode);
        value = 0;
        if (nvs_get_u8(cfgNvs, "platform", &value) == ESP_OK) {
            if (value == static_cast<uint8_t>(Platform::P3) ||
                value == static_cast<uint8_t>(Platform::P2) ||
                value == static_cast<uint8_t>(Platform::P1)) {
                platform = static_cast<Platform>(value);
                platformPersisted = true;
            } else setError("invalid_platform");
        }
        value = 0;
        if (nvs_get_u8(cfgNvs, "p3_pacing", &value) == ESP_OK) {
            if (value <= static_cast<uint8_t>(cem::P3PacingRequest::Manual))
                p3PacingRequested = cem::p3PacingFromStored(value);
            else setError("invalid_p3_pacing");
        }
        // A fresh install defaults to Auto even when an older firmware left
        // an active mode value in NVS. Auto must calibrate this physical VIN.
        if (platform == Platform::P3 &&
            p3PacingRequested != cem::P3PacingRequest::Manual)
            searchMode = cem::SearchMode::Safe;
        // Older builds persisted an unattended P2 auto-resume arm. Preserve
        // its NVS bytes on boot, but never treat that bit or its part/module
        // tuple as proof of the physical CEM. A manual p2resume will clear it.
        value = 0;
        if (nvs_get_u8(cfgNvs, "p2_auto", &value) == ESP_OK && value > 1)
            setError("p2_auto_flag_invalid");
    } else setError("nvs_unavailable");
    framDriverReady = fram.begin();
    if (framDriverReady) {
        storageReady = journal.load();
        const bool markerReady = retestMarker.load();
        retestStorageReady = markerReady && retestJournal.load();
        retestActive = markerReady && retestMarker.active();
        activeJournal = retestActive ? &retestJournal : &journal;
    }
    p2_app::set_storage_ready(framDriverReady);
    p1_app::set_storage_ready(framDriverReady);
    p1_alt_app::set_found_pin_loader(loadP1VerifiedPinBound);
    p1_alt_app::set_storage_ready(framDriverReady);
    if (!storageReady) setError("fram_unready");
    if (storageReady) e2BootLoad();
    // Only the separately armed P3 workflow probes on boot. P2 retains its
    // FRAM checkpoint but waits for a confirmed p2resume command.
    probeRequested = p3Armed() && storageReady;
    if (p3Enabled() && !initCan()) setError("can_init_failed");
    if (!initBle()) setError("ble_init_failed");
    int64_t nextBleStatusUs = 0;
    int64_t nextP1VaultRetryUs = 0;
    while (true) {
        unlocked();
        if (p1Transfer && p1TransferLastActivityUs > 0 &&
            esp_timer_get_time() - p1TransferLastActivityUs >
                    P1TransferIdleTimeoutUs) {
            const bool exit_required =
                    p2_bench::snapshot().programming_mode;
            const p1_bench::StopResult stopped = closeP1Transfer();
            const char *cleanup = p1StopError(stopped, exit_required);
            setError(cleanup[0] ? cleanup : "p1_transfer_idle_timeout");
        }
        Command command;
        for (int i = 0; i < 4 && xQueueReceive(commandQueue, &command, 0) == pdTRUE; ++i)
            handleCommand(command);
        if (platform == Platform::P1 && !p1SessionPinVerified &&
            esp_timer_get_time() >= nextP1VaultRetryUs &&
            p1_alt_app::snapshot().has_pin) {
            nextP1VaultRetryUs = esp_timer_get_time() + 5000000;
            if (!cacheP1FoundPin()) setError("p1_vault_save_failed");
        }
        if (!framDriverReady && esp_timer_get_time() >= nextFramRetryUs &&
            e2State.load() != E2State::Running) {
            nextFramRetryUs = esp_timer_get_time() + FramRetryUs;
            if (fram.begin()) {
                framDriverReady = true;
                p2_app::set_storage_ready(true);
                p1_app::set_storage_ready(true);
                p1_alt_app::set_storage_ready(true);
                const bool markerReady = retestMarker.load();
                retestStorageReady = markerReady && retestJournal.load();
                retestActive = markerReady && retestMarker.active();
                activeJournal = retestActive ? &retestJournal : &journal;
            }
        }
        // FRAM may gain power after the ESP. Retry reads only; never format or
        // write a checkpoint until the complete journal validates.
        if (!storageReady && framDriverReady &&
            esp_timer_get_time() >= nextFramRetryUs &&
            e2State.load() != E2State::Running &&
            !p2_app::snapshot().running) {
            nextFramRetryUs = esp_timer_get_time() + FramRetryUs;
            if (journal.load()) {
                storageReady = true;
                current = nullptr;
                if (!retestStorageReady) {
                    const bool markerReady = retestMarker.load();
                    retestStorageReady = markerReady && retestJournal.load();
                    retestActive = markerReady && retestMarker.active();
                    activeJournal = retestActive ? &retestJournal : &journal;
                }
                e2BootLoad();
                probeRequested = p3Armed();
                nextVinProbeUs = 0;
                setError("");
            }
        }
        if (p3Armed() && storageReady && canReady && !running &&
            e2State.load() != E2State::Running) identifyCurrent();
        if (p3Armed() && confirmRequested &&
            e2State.load() != E2State::Running) confirmPending();
        if (p3Armed() && running &&
            e2State.load() != E2State::Running) searchStep();
        maybePersistP3Elapsed();
        // The P1 depth worker updates the RGB LED between complete ABBA
        // groups. RMT TX from this task during a group could perturb timing.
        if (!p1_depth_app::running()) ledUpdate();
        if (bleSubscribed.load() && esp_timer_get_time() >= nextBleStatusUs) {
            char status[StatusJsonCapacity];
            char enriched[StatusJsonCapacity];
            buildStatus(status, "status");
            const char *view = withGuardrailMetadata(status, enriched,
                                                    BleStatusJsonCapacity);
            publicSnapshot(view);
            sendBleChunks(bleConnection.load(), view);
            nextBleStatusUs = esp_timer_get_time() + 5LL * 1000 * 1000;
        }
        if (!running) vTaskDelay(pdMS_TO_TICKS(20));
    }
}
