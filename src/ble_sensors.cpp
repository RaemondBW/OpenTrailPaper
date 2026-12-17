#include "task_events.h"
#include "ble_sensors.h"
#include "sensor_discovery.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

#include "ride_state.h"
#include "settings.h"
#include "ride_recorder.h"
#include "routes.h"
#include "diag.h"
#include "power_mgmt.h"
#include "speed_source.h"
#include "wheel_speed.h"
#include <atomic>
#include "ant_sensors.h"

namespace {

const NimBLEUUID SVC_RADAR("6a4e3200-667b-11e3-949a-0800200c9a66");
const NimBLEUUID CHR_RADAR("6a4e3203-667b-11e3-949a-0800200c9a66");

const NimBLEUUID SVC_HR("180D");
const NimBLEUUID CHR_HR("2A37");
const NimBLEUUID SVC_POWER("1818");
const NimBLEUUID CHR_POWER("2A63");
const NimBLEUUID SVC_CSC("1816");
const NimBLEUUID CHR_CSC("2A5B");
const NimBLEUUID CHR_CSC_FEATURE("2A5C");

using ble_sensors::KIND_HR;
using ble_sensors::KIND_POWER;
using ble_sensors::KIND_CSC;
using ble_sensors::KIND_COUNT;
using ble_sensors::KIND_RADAR;
using ble_sensors::KIND_SPEED;
using SensorKind = ble_sensors::Kind;

struct Sensor {
    Sensor(const char* n, NimBLEUUID s, NimBLEUUID c) : name(n), svc(s), chr(c) {}
    const char* name;        // generic kind label ("HR"/"Power"/"Cadence")
    NimBLEUUID svc;
    NimBLEUUID chr;
    NimBLEAddress addr{};
    char advName[24] = "";   // the device's advertised name (e.g. assioma…)
    char make[32] = "";      // "Manufacturer Model" from Device Info Service
    bool found = false;      // discovered by scan, awaiting connect
    std::atomic<bool> connected{false};
    uint32_t connectedAtMs = 0;
    // Sensor task only. Read-only Battery Services share the existing task
    // wakeup. A notifying peripheral requires no periodic transactions.
    bool pollBattery = false;
    uint32_t batteryReadMs = 0;
    NimBLEClient* client = nullptr;
    // Speed & Cadence links only: what this device measures. From the CSC
    // Feature characteristic when it could be read (featureKnown), else learned
    // from the measurement flags as packets arrive.
    bool featureKnown = false;
    bool hasWheel = false;
    bool hasCrank = false;
};

Sensor sensors[KIND_COUNT] = {
    {"HR", SVC_HR, CHR_HR},
    {"Power", SVC_POWER, CHR_POWER},
    {"Cadence", SVC_CSC, CHR_CSC},
    {"Radar", SVC_RADAR, CHR_RADAR},
    // Same service as Cadence: a speed-only sensor, moved here from the
    // Cadence slot once its CSC Feature says so (see connectSensor).
    {"Speed", SVC_CSC, CHR_CSC},
};

bool isCsc(int kind) { return kind == KIND_CSC || kind == KIND_SPEED; }

// Cross-task telemetry: callbacks update counters; the sensor task reports them.
struct SleepWatch {
    std::atomic<uint32_t> notifications{0}, lastMs{0}, maxGapMs{0};
    std::atomic<uint32_t> sleepAtConnect{0}, connections{0}, disconnects{0};
    uint32_t ageMs(uint32_t now) const {
        // A callback may publish a newer timestamp after the task samples now.
        int32_t age = static_cast<int32_t>(now - lastMs.load());
        return age > 0 ? static_cast<uint32_t>(age) : 0;
    }
    bool silentAfterSleep(uint32_t now, uint32_t slept) const {
        return ageMs(now) > 15000 && slept != sleepAtConnect.load();
    }
    bool timeoutAfterSleep(int reason, uint32_t slept) const {
        return reason == 520 && slept != sleepAtConnect.load();
    }
};
SleepWatch sleepWatch[KIND_COUNT];
// A nonnegative value names the sensor that must return to health before
// a retry. Explicit OFF and a failed trial are never automatically rearmed.
enum SleepMode : int { SleepOff = -1, SleepArmed = -2, SleepTrial = -3 };
#ifdef PM_SENSOR_SLEEP
#ifndef PM_BLE_XTAL
#error "Sensor sleep requires the MAIN_XTAL controller profile"
#endif
std::atomic<int> sensorSleepMode{SleepArmed};
#else
std::atomic<int> sensorSleepMode{SleepOff};
#endif
uint32_t sleepCount() {
    uint32_t ok, rejected; uint64_t us;
    power_mgmt::sleepStats(ok, rejected, us);
    return ok;
}
bool sensorSleepAllowed() {
    const int mode = sensorSleepMode.load();
    return mode == SleepArmed || mode == SleepTrial;
}
void sensorSleepFallback(SensorKind kind, const char* reason) {
    int mode = sensorSleepMode.load();
    if (mode != SleepArmed && mode != SleepTrial) return;
    const int next = mode == SleepTrial ? int(SleepOff) : int(kind);
    if (!sensorSleepMode.compare_exchange_strong(mode, next)) return;
    diag::log("sensor sleep fallback: %s %s after sleep, %s", sensors[kind].name, reason,
              next == SleepOff ? "retry failed, staying awake with sensors" : "waiting for stable data");
}

// Sensor task only. A strap turning off at a stop shouldn't cost the rest
// of a ride. Require continuous fresh notifications from the affected kind
// and all other connected sensors. A second failure stops the experiment.
void serviceSensorSleep(uint32_t now, uint32_t sleeps, bool parked) {
    static int previous = SleepOff;
    static uint32_t since = 0, baseline = 0, lastSet = 0, lastConnections = 0;
    int mode = sensorSleepMode.load();
    if (mode == SleepOff || mode == SleepArmed) { previous = mode; return; }
    uint32_t active = 0, connections = 0;
    bool healthy = !parked;
    for (int k = 0; k < KIND_COUNT; ++k) {
        if (!sensors[k].connected) continue;
        active |= 1u << k;
        connections += sleepWatch[k].connections.load();
        healthy &= sleepWatch[k].ageMs(now) < 5000;
    }
    if (!active || (mode >= 0 && !(active & (1u << mode))) || !healthy) {
        previous = SleepOff;
        return;
    }
    if (previous != mode || lastSet != active || lastConnections != connections) {
        previous = mode;
        lastSet = active;
        lastConnections = connections;
        since = now;
        baseline = sleeps;
        return;
    }
    if (mode == SleepTrial) {
        if (now - since >= 300000 && sleeps != baseline &&
            sensorSleepMode.compare_exchange_strong(mode, SleepArmed))
            diag::log("sensor sleep: stable retry confirmed");
    } else if (now - since >= 120000) {
        for (auto& w : sleepWatch) w.sleepAtConnect = sleeps;
        if (sensorSleepMode.compare_exchange_strong(mode, SleepTrial))
            diag::log("sensor sleep: stable notifications for 120s, retrying");
    }
}
void noteNotification(SensorKind kind) {
    auto& w = sleepWatch[kind];
    uint32_t now = millis(), before = w.lastMs.exchange(now);
    if (w.notifications.fetch_add(1) && before) {
        int32_t elapsed = static_cast<int32_t>(now - before);
        uint32_t gap = elapsed > 0 ? static_cast<uint32_t>(elapsed) : 0;
        uint32_t peak = w.maxGapMs.load();
        while (gap > peak && !w.maxGapMs.compare_exchange_weak(peak, gap)) {}
    }
}

// Crank state for cadence-from-power-meter and CSC (ble_sensors::CrankState,
// shared with the ANT+ path). Event time is 1/1024 s.
using ble_sensors::CrankState;
using ble_sensors::cadenceFromCrank;
CrankState crankFromPower;
CrankState crankFromCsc[KIND_COUNT];   // per CSC link (Cadence / Speed slots)
wheel_speed::Estimator wheelEst[KIND_COUNT];   // per CSC link

// Last HR measurement payload, for the `sensors` console command.
ble_sensors::HrPacket lastHr{};

void onHrNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
    noteNotification(KIND_HR);
    if (len < 2) return;
    uint8_t flags = data[0];
    const bool wide = flags & 0x01;
    // A 16-bit value lives in data[1..2]; the old `len < 2` guard alone let a
    // 2-byte packet with the wide bit set read one byte past the payload.
    if (wide && len < 3) return;
    uint16_t hr = wide ? (uint16_t)(data[1] | (data[2] << 8)) : data[1];

    lastHr.flags = flags;
    lastHr.len = (uint8_t)len;
    lastHr.bpm = hr;
    lastHr.atMs = millis();

    // Diagnostic: the raw payload, so "a heart rate shows when I'm not wearing
    // the strap" is settled from the bytes instead of guessed at. Flags bit 2
    // says the strap supports contact detection, bit 1 says whether it has
    // contact right now.
    //
    // Do not trust bit 1 to catch an unworn strap: a damp one conducts, reports
    // contact=yes, and invents a plausible heart rate that decays as it dries
    // (observed: a strap on the bench sliding 165 -> 125 bpm over six minutes).
    // The RR intervals do not corroborate it either — the strap derives the BPM
    // from them, so phantom beats give a perfectly self-consistent pair.
    //
    // Once a minute, not every couple of seconds: at 2 s this line plus its pwr
    // twin overflowed the 48 KB diag ring roughly every eight minutes of a ride
    // and evicted everything else — the 2026-08-16 ride kept its hr/pwr spam
    // and lost every battery sample. One line a minute still settles the
    // phantom-heart-rate question.
    static uint32_t lastLog = 0;
    if (millis() - lastLog > 60000) {
        lastLog = millis();
        char hex[40];
        int p = 0;
        for (size_t i = 0; i < len && i < 12 && p < (int)sizeof(hex) - 3; ++i)
            p += snprintf(hex + p, sizeof(hex) - p, "%02X ", data[i]);
        diag::log("hr: len=%u flags=0x%02X contact=%s bpm=%u [%s]", (unsigned)len,
                  flags,
                  (flags & 0x04) ? ((flags & 0x02) ? "yes" : "NO") : "unsupported",
                  hr, hex);
    }

    ble_sensors::feedHr(hr);
}

// 3 s rolling power average for the hero display (design: "POWER · 3S").
// Sized for a fast meter (~10 Hz) over the 3 s window.
constexpr int PWR_RING = 40;
uint16_t powerRing[PWR_RING];
uint32_t powerRingTimes[PWR_RING];
int powerRingHead = 0;

void addPowerSample(uint16_t watts) {
    powerRing[powerRingHead] = watts;
    powerRingTimes[powerRingHead] = millis();
    powerRingHead = (powerRingHead + 1) % PWR_RING;
}

// Average of samples still within the last 3 s. Recomputed on every notify AND
// once a second by the task, so the value decays promptly when you ease off —
// otherwise a slow-notifying meter would leave a stale sample lingering > 3 s.
uint16_t power3sAvg() {
    uint32_t now = millis(), sum = 0, n = 0;
    for (int i = 0; i < PWR_RING; ++i) {
        if (powerRingTimes[i] && now - powerRingTimes[i] <= 3000) {
            sum += powerRing[i];
            n++;
        }
    }
    return n ? (uint16_t)(sum / n) : 0;
}

void onPowerNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
    noteNotification(KIND_POWER);
    if (len < 4) return;
    uint16_t flags = data[0] | (data[1] << 8);
    int16_t watts = (int16_t)(data[2] | (data[3] << 8));

    // Diagnostic: log the raw payload periodically so a power-reads-0 issue can
    // be inspected from the log (pedal, then download it). Once a minute — see
    // the matching throttle in onHrNotify for why not more often.
    static uint32_t lastLog = 0;
    if (millis() - lastLog > 60000) {
        lastLog = millis();
        char hex[40];
        int p = 0;
        for (size_t i = 0; i < len && i < 12 && p < (int)sizeof(hex) - 3; ++i)
            p += snprintf(hex + p, sizeof(hex) - p, "%02X ", data[i]);
        diag::log("pwr: len=%u flags=0x%04X watts=%d [%s]", (unsigned)len, flags,
                  watts, hex);
    }

    // Walk optional fields in flag order to reach crank revolution data.
    size_t off = 4;
    if (flags & 0x0001) off += 1;   // pedal power balance
    if (flags & 0x0004) off += 2;   // accumulated torque
    if (flags & 0x0010) off += 6;   // wheel revolution data (u32 + u16)
    uint8_t cad = 0xFF;
    // The crank-data FLAG is what makes this meter a cadence source — not
    // whether a number can be derived right now. A stationary crank sends
    // revs=0 and time=0 forever (observed: "20 00 00 00 00 00 00 00"), so
    // cadenceFromCrank correctly returns nothing and the sensor was never
    // marked connected until the rider happened to be pedalling.
    const bool hasCrank = (flags & 0x0020) && len >= off + 4;
    bool crankStopped = false;
    if (hasCrank) {
        uint16_t revs = data[off] | (data[off + 1] << 8);
        uint16_t t = data[off + 2] | (data[off + 3] << 8);
        crankStopped = crankFromPower.primed && revs == crankFromPower.revs;
        cad = cadenceFromCrank(crankFromPower, revs, t);
    }

    ble_sensors::feedPower(watts < 0 ? 0 : (uint16_t)watts, hasCrank, cad, crankStopped);
}

// Wheel data from a CSC link -> speed, distance, movement (wheel_speed.h),
// then re-arbitrate the displayed speed (speed_source.h).
void ingestWheel(SensorKind kind, const wheel_speed::Measurement& m) {
    // A combo sensor on the Cadence slot steps aside for a dedicated speed
    // sensor: two wheel sources would fight over the same fields.
    if (kind == KIND_CSC && sensors[KIND_SPEED].connected) return;
    wheel_speed::Estimator& est = wheelEst[kind];
    const uint32_t now = millis();
    const uint32_t glitchesBefore = est.glitches();
    const float dM = est.update(m.wheelRevs, m.wheelTime, now,
                                (uint16_t)settings::wheelCircMm());
    const float kmh = est.speedKmh(now);
    if (est.glitches() != glitchesBefore) {
        diag::log("csc: %s wheel counter glitch (revs=%lu t=%u) - reseeded",
                  sensors[kind].name, (unsigned long)m.wheelRevs, m.wheelTime);
    }
    g_state.with([&](RideState& s) {
        s.speedSensorConnected = true;
        s.wheelDataMs = now;
        if (dM > 0.0f) {
            s.wheelMoveMs = now;
            s.wheelDistM += dM;
        }
        s.wheelSpeedKmh = kmh;
        speed_source::publish(s, now);
    });
}

void ingestCrank(SensorKind kind, const wheel_speed::Measurement& m) {
    // Not turning: a real zero once the crank counter has sat still for a
    // few seconds. cadenceFromCrank alone held the last cadence (a duplicate
    // packet has dTime 0, which it reports as "no value") until the 15 s
    // staleness sweep blanked it.
    static uint16_t lastRevs[KIND_COUNT];
    static uint32_t lastTurnMs[KIND_COUNT];
    const uint32_t now = millis();
    if (m.crankRevs != lastRevs[kind] || !lastTurnMs[kind]) {
        lastRevs[kind] = m.crankRevs;
        lastTurnMs[kind] = now;
    }
    const bool crankStopped = now - lastTurnMs[kind] >= 3000;
    const uint8_t cad = cadenceFromCrank(crankFromCsc[kind], m.crankRevs, m.crankTime);
    if (cad == 0xFF && !crankStopped) return;
    g_state.with([&](RideState& s) {
        s.cadenceSource = kind;
        s.cadenceRpm = cad != 0xFF ? cad : 0;
        s.cadenceMs = now;
        s.cadenceConnected = true;
    });
}

void handleCsc(SensorKind kind, const uint8_t* data, size_t len) {
    noteNotification(kind);
    wheel_speed::Measurement m;
    if (!wheel_speed::parse(data, len, m)) return;
    Sensor& sensor = sensors[kind];
    // No readable Feature: learn the device's abilities from what it sends.
    if (m.hasWheel) sensor.hasWheel = true;
    if (m.hasCrank) sensor.hasCrank = true;

    // Raw values once a minute - same throttle and reason as hr/pwr above.
    static uint32_t lastLog[KIND_COUNT];
    if (millis() - lastLog[kind] > 60000) {
        lastLog[kind] = millis();
        diag::log("csc: %s len=%u flags=0x%02X wheel=%lu/%u crank=%u/%u kmh=%.1f circ=%dmm",
                  sensor.name, (unsigned)len, data[0], (unsigned long)m.wheelRevs,
                  m.wheelTime, m.crankRevs, m.crankTime,
                  wheelEst[kind].speedKmh(millis()), settings::wheelCircMm());
    }

    if (m.hasWheel) ingestWheel(kind, m);
    if (m.hasCrank) ingestCrank(kind, m);
}

void onCscNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
    handleCsc(KIND_CSC, data, len);
}
void onSpeedNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
    handleCsc(KIND_SPEED, data, len);
}

void onRadarNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
    noteNotification(KIND_RADAR);
    g_state.with([&](RideState& s) { radarIngest(s.radar, data, len, millis()); });
}

// Candidate registry for the Sensors screen
constexpr int MAX_CANDIDATES = 12;
ble_sensors::Candidate candidates[MAX_CANDIDATES];
int candidateCount = 0;
// An explicit selection gets first chance even when both bikes are nearby.
// Release the preference after connection or 15 s. Guarded by candMutex.
struct Selection { char addr[18] = ""; uint32_t at = 0; };
Selection selected[KIND_COUNT];
SemaphoreHandle_t candMutex = nullptr;
std::atomic<bool> scanAlways{false};
std::atomic<bool> pairRequested{false};
std::atomic<bool> scanHeld{false};
std::atomic<uint32_t> lastActivityMs{0};
// When any paired sensor was last actually connected, and whether one ever has
// been this boot. Gates the interaction-triggered hunt: see the task loop.
uint32_t lastLinkMs = 0;
bool everLinked = false;
// Set by the task whenever it is hunting for a paired sensor that isn't
// connected. Read by power_mgmt at 1 Hz — see radioBusy() in the header.
volatile bool huntingRadio = false;

uint8_t noteCandidate(const NimBLEAdvertisedDevice* dev, uint8_t kindsMask) {
    xSemaphoreTake(candMutex, portMAX_DELAY);
    std::string addrStr = dev->getAddress().toString();
    const char* addr = addrStr.c_str();
    int slot = -1;
    for (int i = 0; i < candidateCount; ++i) {
        if (strcmp(candidates[i].addr, addr) == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0 && candidateCount < MAX_CANDIDATES) {
        slot = candidateCount++;
        snprintf(candidates[slot].addr, sizeof(candidates[slot].addr), "%s", addr);
    }
    if (slot >= 0) {
        candidates[slot].kindsMask |= kindsMask;
        candidates[slot].rssi = (int8_t)dev->getRSSI();
        std::string name = dev->getName();
        if (!name.empty()) {
            snprintf(candidates[slot].name, sizeof(candidates[slot].name), "%s",
                     name.c_str());
        }
    }
    const uint32_t now = millis();
    for (int k = 0; k < KIND_COUNT; ++k) {
        auto& choice = selected[k];
        if (!choice.addr[0]) continue;
        if (now - choice.at >= 15000) choice.addr[0] = 0;
        else if (strcasecmp(choice.addr, addr)) kindsMask &= ~(1 << k);
    }
    xSemaphoreGive(candMutex);
    return kindsMask;
}

class ScanCallbacks : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice* dev) override {
        uint8_t mask = 0;
        for (int k = 0; k < KIND_COUNT; ++k) {
            if (dev->isAdvertisingService(sensors[k].svc)) mask |= 1 << k;
        }
        // Some Varia adverts expose only Garmin's member UUID. Limit the
        // fallback by model name; a Garmin watch must not become a radar.
        if (dev->isAdvertisingService(NimBLEUUID((uint16_t)0xfe1f))) {
            const std::string name = dev->getName();
            if (name.find("RTL") == 0 || name.find("RVR") == 0 ||
                name.find("RCT") == 0 || name.find("RearVue") == 0 ||
                name.find("Varia") == 0) mask |= 1 << KIND_RADAR;
        }
        if (!mask) return;
        mask = noteCandidate(dev, mask);

        std::string addr = dev->getAddress().toString();
        for (int k = 0; k < KIND_COUNT; ++k) {
            if (!(mask & (1 << k))) continue;
            Sensor& sensor = sensors[k];
            if (sensor.found || sensor.connected) continue;
            // Connect ONLY to the address the user explicitly paired for
            // this kind. With nothing paired we never auto-adopt a device
            // (that used to grab strangers' sensors). Pairing happens on
            // the Sensors screen.
            if (!settings::sensorPaired(k, addr.c_str())) continue;
            // One link per device: a CSC device paired in both slots (should
            // not happen - moveCscPairing re-files, never copies) is the
            // Cadence slot's.
            if (k == KIND_SPEED && settings::sensorPaired(KIND_CSC, addr.c_str())) continue;
            sensor.addr = dev->getAddress();
            sensor.found = true;
            std::string advName = dev->getName();
            snprintf(sensor.advName, sizeof(sensor.advName), "%s",
                     advName.empty() ? "(unnamed)" : advName.c_str());
            diag::log("found paired %s: %s [%s]", sensor.name, sensor.advName,
                      addr.c_str());
            events::sensors().post();
        }
    }
} scanCallbacks;

// The same client can be reused on another bike. Ignore an old subscription
// or a read that completed after this connection went away. Battery messages
// never count as heartbeats for the measurement stream or sleep recovery.
void batterySample(SensorKind kind, uint32_t connection, const uint8_t* data, size_t len) {
    if (!data || len != 1 || data[0] > 100) return;
    const uint8_t level = data[0];
    bool changed = false;
    g_state.with([&](RideState& s) {
        if (!sensors[kind].connected || sleepWatch[kind].connections != connection) return;
        auto& old = s.sensorBatteries.pct[kind];
        changed = old != level;
        old = level;
    });
    if (!changed) return;
    const char* warning = level <= ble_sensors::BATTERY_CRITICAL ? " CRITICAL" :
                          level <= ble_sensors::BATTERY_LOW ? " LOW" : "";
    // Both existing companion apps match "battery:" anywhere in a line
    // when plotting the head unit gauge. Keep this label distinct.
    diag::log("sensor battery level: %s %u%%%s", sensors[kind].name, (unsigned)level, warning);
}

void checkBattery(SensorKind kind, bool initial) {
    auto& sensor = sensors[kind];
    if (!sensor.connected || !sensor.client->isConnected()) return;
    const uint32_t connection = sleepWatch[kind].connections.load();
    sensor.batteryReadMs = millis();
    auto* service = sensor.client->getService(NimBLEUUID((uint16_t)0x180F));
    auto* chr = service ? service->getCharacteristic(NimBLEUUID((uint16_t)0x2A19)) : nullptr;
    if (!chr) {
        if (initial) diag::log("sensor battery level: %s unavailable (no Battery Level)", sensor.name);
        return;
    }
    bool subscribed = false;
    if (initial && (chr->canNotify() || chr->canIndicate())) {
        subscribed = chr->subscribe(chr->canNotify(),
            [kind, connection](NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
                batterySample(kind, connection, data, len);
            });
    }
    if (initial) sensor.pollBattery = !subscribed && chr->canRead();
    if (chr->canRead() && sensor.connected) {
        const auto value = chr->readValue();
        if (value.size() == 1 && value[0] <= 100) {
            batterySample(kind, connection, value.data(), value.size());
            return;
        }
    }
    if (sensor.connected)
        diag::log("sensor battery level: %s %s", sensor.name,
                  subscribed ? "waiting for notification" : "reading unavailable");
}

void markDisconnected(SensorKind kind) {
    uint8_t lastBattery = ble_sensors::BATTERY_UNKNOWN;
    g_state.with([&](RideState& s) {
        lastBattery = s.sensorBatteries.pct[kind];
        s.sensorBatteries.pct[kind] = ble_sensors::BATTERY_UNKNOWN;
        // The BLE battery belongs to the departing link, even if ANT+
        // continues supplying this kind. Wheel data is still BLE-only.
        const bool tracked = ant_sensors::tracking(kind);
        if (!tracked) s.sensorBatteries.connected &= ~(1u << kind);
        if (tracked && !isCsc(kind)) return;
        if (!tracked && s.cadenceSource == kind) {
            s.cadenceRpm = 0xFF;
            s.cadenceMs = 0;
            s.cadenceSource = -1;
        }
        if (kind == KIND_POWER || isCsc(kind)) {
            s.cadenceConnected = s.cadenceSource >= 0 || ant_sensors::tracking(KIND_CSC) ||
                (kind != KIND_CSC && sensors[KIND_CSC].connected && sensors[KIND_CSC].hasCrank) ||
                (kind != KIND_POWER && sensors[KIND_POWER].connected && crankFromPower.primed);
        }
        switch (kind) {
            case KIND_RADAR:
                s.radar = RadarState{};
                break;
            case KIND_HR:
                s.hrConnected = false;
                s.heartRateBpm = 0xFF;
                break;
            case KIND_POWER:
                s.powerConnected = false;
                s.powerW = 0xFFFF;
                s.power3sW = 0xFFFF;
                break;
            case KIND_CSC:
            case KIND_SPEED: {
                // Still a wheel source if the OTHER CSC link has one.
                const SensorKind other = kind == KIND_CSC ? KIND_SPEED : KIND_CSC;
                if (!(sensors[other].connected && sensors[other].hasWheel)) {
                    s.speedSensorConnected = false;
                    s.wheelSpeedKmh = 0.0f;
                }
                speed_source::publish(s, millis());   // fall back right now
                break;
            }
            default:
                break;
        }
    });
    if (lastBattery != ble_sensors::BATTERY_UNKNOWN)
        diag::log("sensor battery level: %s last reported %u%% before disconnect",
                  sensors[kind].name, (unsigned)lastBattery);
}

class ClientCallbacks : public NimBLEClientCallbacks {
public:
    explicit ClientCallbacks(SensorKind kind) : kind_(kind) {}
    void onDisconnect(NimBLEClient*, int reason) override {
        // diag::log, not Serial: a drop happens mid-ride with no console
        // attached, and the SD log is the only place it can be read afterwards.
        // reason 520 (0x208) is an HCI supervision timeout — the sensor stopped
        // answering (asleep, out of range) rather than closing the link.
        diag::log("%s sensor disconnected (reason %d)", sensors[kind_].name,
                  reason);
        ++sleepWatch[kind_].disconnects;
        if (sleepWatch[kind_].timeoutAfterSleep(reason, sleepCount()))
            sensorSleepFallback(kind_, "supervision timeout");
        sensors[kind_].connected = false;
        sensors[kind_].found = false;  // rediscover on next scan
        markDisconnected(kind_); events::sensors().post();
    }

private:
    SensorKind kind_;
};

ClientCallbacks hrCb(KIND_HR), powerCb(KIND_POWER), cscCb(KIND_CSC), radarCb(KIND_RADAR),
    speedCb(KIND_SPEED);
ClientCallbacks* clientCbs[KIND_COUNT] = {&hrCb, &powerCb, &cscCb, &radarCb, &speedCb};

// A Speed & Cadence device found in the wrong slot moves to the right one:
// re-file the pairing, drop this link, and let the scan connect it as `to`.
// Only on a definitive CSC Feature read, so it cannot ping-pong.
void moveCscPairing(SensorKind from, SensorKind to) {
    Sensor& sensor = sensors[from];
    std::string addr = sensor.addr.toString();
    const char* best = sensor.make[0] ? sensor.make : sensor.advName;
    settings::removeSensorAddr(from, addr.c_str());
    settings::addSensorAddr(to, addr.c_str());
    if (best[0]) settings::setSensorName(to, best);
    diag::log("csc: %s [%s] is a %s sensor - moving it to the %s slot",
              best[0] ? best : "(unnamed)", addr.c_str(),
              to == KIND_SPEED ? "speed-only" : "cadence", sensors[to].name);
    // Switch to it now if the target slot holds a different device, exactly
    // as pairCandidate does for a fresh pairing.
    if (sensors[to].connected &&
        strcasecmp(sensors[to].addr.toString().c_str(), addr.c_str()) != 0) {
        sensors[to].client->disconnect();
    }
    sensors[to].found = false;
    sensor.client->disconnect();
    sensor.found = false;
    // Keep the hunt alive long enough to reconnect it in its new slot.
    lastLinkMs = millis();
    everLinked = true;
    pairRequested = true;
    lastActivityMs = millis(); events::sensors().post();
}

bool connectSensor(SensorKind kind) {
    Sensor& sensor = sensors[kind];
    if (!sensor.client) {
        sensor.client = NimBLEDevice::createClient();
        if (!sensor.client) { sensor.found = false; return false; }
        sensor.client->setClientCallbacks(clientCbs[kind], false);
        sensor.client->setConnectTimeout(5000);
    }
    if (!sensor.client->connect(sensor.addr)) {
        sensor.found = false;
        return false;
    }

    NimBLERemoteService* svc = sensor.client->getService(sensor.svc);
    NimBLERemoteCharacteristic* chr = svc ? svc->getCharacteristic(sensor.chr) : nullptr;
    if (!chr || !chr->canNotify()) {
        sensor.client->disconnect();
        sensor.found = false;
        return false;
    }

    // Speed & Cadence: what does this device measure? The CSC Feature
    // characteristic (0x2A5C) is mandatory, but not every sensor gets it
    // right - unreadable means "learn from the packets" (handleCsc).
    if (isCsc(kind)) {
        sensor.featureKnown = sensor.hasWheel = sensor.hasCrank = false;
        if (NimBLERemoteCharacteristic* f = svc->getCharacteristic(CHR_CSC_FEATURE)) {
            if (f->canRead()) {
                std::string v = f->readValue();
                if (v.size() >= 2) {
                    const uint16_t feat = (uint8_t)v[0] | ((uint8_t)v[1] << 8);
                    sensor.featureKnown = true;
                    sensor.hasWheel = feat & wheel_speed::kFeatureWheel;
                    sensor.hasCrank = feat & wheel_speed::kFeatureCrank;
                    diag::log("csc: %s feature 0x%04X (wheel=%d crank=%d)", sensor.name,
                              feat, (int)sensor.hasWheel, (int)sensor.hasCrank);
                }
            }
        }
        // Wrong slot: a speed-only device in Cadence, or anything with a
        // crank in Speed (a combo belongs in Cadence, which feeds both).
        const bool speedOnly = sensor.featureKnown && sensor.hasWheel && !sensor.hasCrank;
        if ((kind == KIND_CSC && speedOnly) ||
            (kind == KIND_SPEED && sensor.featureKnown && sensor.hasCrank)) {
            moveCscPairing(kind, kind == KIND_CSC ? KIND_SPEED : KIND_CSC);
            return false;
        }
        wheelEst[kind].reset();
        crankFromCsc[kind] = CrankState{};
    }

    if (kind == KIND_POWER) {
        // A sleeping meter can restart its revolution and event counters.
        crankFromPower = CrankState{};
        memset(powerRingTimes, 0, sizeof(powerRingTimes));
    }
    sleepWatch[kind].sleepAtConnect = sleepCount();
    sleepWatch[kind].lastMs = millis();
    ++sleepWatch[kind].connections;
    if (kind == KIND_RADAR) {
        g_state.with([](RideState& s) { s.radar = RadarState{}; s.radar.connected = true; });
    }
    bool ok = false;
    switch (kind) {
        case KIND_HR:     ok = chr->subscribe(true, onHrNotify); break;
        case KIND_POWER:  ok = chr->subscribe(true, onPowerNotify); break;
        case KIND_CSC:    ok = chr->subscribe(true, onCscNotify); break;
        case KIND_SPEED:  ok = chr->subscribe(true, onSpeedNotify); break;
        case KIND_RADAR:  ok = chr->subscribe(true, onRadarNotify); break;
        default: break;
    }
    if (!ok) {
        markDisconnected(kind);
        sensor.client->disconnect();
        sensor.found = false;
        return false;
    }

    sensor.pollBattery = false;
    sensor.connected = true;
    sensor.connectedAtMs = millis();
    xSemaphoreTake(candMutex, portMAX_DELAY);
    if (!strcasecmp(selected[kind].addr, sensor.addr.toString().c_str())) selected[kind].addr[0] = 0;
    xSemaphoreGive(candMutex);

    // Read the Device Information Service (0x180A) for a human-readable make:
    // Manufacturer Name (0x2A29) + Model Number (0x2A24). Many sensors have no
    // advertised name (they show as a MAC), so this is what tells you the vendor.
    sensor.make[0] = 0;
    if (NimBLERemoteService* dis = sensor.client->getService(NimBLEUUID((uint16_t)0x180A))) {
        char mfr[24] = "", mdl[24] = "";
        if (auto* c = dis->getCharacteristic(NimBLEUUID((uint16_t)0x2A29))) {
            if (c->canRead()) snprintf(mfr, sizeof(mfr), "%s", c->readValue().c_str());
        }
        if (auto* c = dis->getCharacteristic(NimBLEUUID((uint16_t)0x2A24))) {
            if (c->canRead()) snprintf(mdl, sizeof(mdl), "%s", c->readValue().c_str());
        }
        if (mfr[0] && mdl[0]) snprintf(sensor.make, sizeof(sensor.make), "%s %s", mfr, mdl);
        else if (mfr[0])      snprintf(sensor.make, sizeof(sensor.make), "%s", mfr);
        else if (mdl[0])      snprintf(sensor.make, sizeof(sensor.make), "%s", mdl);
    }
    // Remember the best identity we have (persisted), so this sensor shows its
    // vendor/model next time even before it reconnects, and across reboots.
    {
        const char* best = sensor.make[0] ? sensor.make : sensor.advName;
        if (best[0]) settings::setSensorName(kind, best);
    }

    if (!sensor.connected || !sensor.client->isConnected()) return false;
    g_state.with([&](RideState& s) {
        if (!sensor.connected) return;
        s.sensorBatteries.connected |= 1u << kind;
        if (kind == KIND_HR) s.hrConnected = true;
        if (kind == KIND_POWER) s.powerConnected = true;
        // A Cadence-slot link is a cadence source unless its Feature says it
        // has no crank (a combo is both; a cadence-only sensor stays as
        // before). Speed shows as connected once wheel data flows - or now,
        // when the Feature promised it.
        if (kind == KIND_CSC && !(sensor.featureKnown && !sensor.hasCrank))
            s.cadenceConnected = true;
        if (isCsc(kind) && sensor.featureKnown && sensor.hasWheel &&
            !(kind == KIND_CSC && sensors[KIND_SPEED].connected))
            s.speedSensorConnected = true;
    });
    static const char* kn[KIND_COUNT] = {"HR", "power", "cadence", "radar", "speed"};
    diag::log("%s connected: %s [%s] make='%s', notify %s", kn[kind], sensor.advName,
              sensor.addr.toString().c_str(), sensor.make, ok ? "on" : "off");
    checkBattery(kind, true);
    return true;
}

}  // namespace

namespace ble_sensors {

void begin() {
    candMutex = xSemaphoreCreateMutex();
    NimBLEDevice::init("OpenTrailPaper");
    // Bond with the phone (Secure Connections). The iPhone's own Apple Media
    // Service only talks over an encrypted link, so the AMS client
    // (ams_client.cpp) needs the pairing; bonds persist in NVS, so pairing
    // happens once, not per ride. DISPLAY_ONLY + MITM: the panel shows a
    // 6-digit code (ble_server's onPassKeyDisplay) and the phone asks the
    // rider to type it — a pairing they can SEE is with their own device,
    // not whichever head unit happens to be in radio range at the trailhead.
    NimBLEDevice::setSecurityAuth(true, true, true);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);
    NimBLEScan* scan = NimBLEDevice::getScan();
    scan->setScanCallbacks(&scanCallbacks, false);
    // The shared passive scan can run for hours. We copy candidates in the
    // callback, so NimBLE need not retain every passing advertiser.
    scan->setMaxResults(0);
    scan->setActiveScan(true);
    // Lower duty cycle than before (was 60/100 = 60% radio-on) to save power;
    // still finds sensors within a few seconds.
    scan->setInterval(160);
    scan->setWindow(48);
}

void task(void*) {
    NimBLEScan* scan = NimBLEDevice::getScan();
    SensorDiscovery discovery;
    for (;;) {
        uint32_t paired = 0;
        for (int k = 0; k < KIND_COUNT; ++k)
            if (settings::sensorAddrCount(k)) paired |= 1u << k;
        const uint32_t connected = connectedMask();
        const uint32_t scanNow = millis();
        if (connected || ant_sensors::anyTracking()) { lastLinkMs = scanNow; everLinked = true; }
        const bool sensorsRecent = everLinked && scanNow - lastLinkMs < 15 * 60 * 1000;
        const bool recording = ride_recorder::isRecording();
        const bool navigating = routes::navActive();
        bool moving = false;
        if (recording || navigating) {
            g_state.with([&](RideState& s) {
                moving = s.deviceMoving || s.speedKmh > 5.0f ||
                    (s.powerW != 0xFFFF && s.powerW > 0 && scanNow - s.powerMs < 5000) ||
                    (s.cadenceRpm != 0xFF && s.cadenceRpm > 0 && scanNow - s.cadenceMs < 5000);
            });
        }
        const bool manual = scanAlways.load();
        const bool held = scanHeld.load();
        const bool pair = !held && pairRequested.exchange(false);
        bool lookNow = discovery.update({
            scanNow, paired, connected, recording, navigating,
            ride_recorder::longAutoPaused(), moving, manual, held, pair,
            sensorsRecent && scanNow - lastActivityMs.load() < 30000
        });

        bool pendingConnect = false;
        for (int k = 0; k < KIND_COUNT; ++k)
            if (sensors[k].found && !sensors[k].connected) pendingConnect = true;

        // A BLE hunt can share ANT's passive scan once all open channels
        // track their masters. Only windows around ANT slots are retuned.
        // During ANT searches the hunt needs its own scan, so it pre-empts
        // ANT except during explicit pairing. An open sensor list alternates
        // discovery between the two protocols in 5 s turns. Connections
        // always take priority over scanning.
        ant_sensors::scanWhileListOpen(manual && !held);
        // The ANT driver owns its explicit-start gate. Its scan cannot run
        // while the phone is updating bonds, even if a pair is pending.
        const bool antWant = !held && ant_sensors::wanted();
        if (antWant && ((manual && ((scanNow / 5000) & 1)) || ant_sensors::pairPending()))
            lookNow = false;
        const bool antNow = antWant && !pendingConnect &&
                            (!lookNow || ant_sensors::timeSynced());
        if (!antNow && ant_sensors::radioActive()) {
            ant_sensors::setRadio(false);
            if (scan->isScanning()) scan->stop();   // the perpetual passive one
            // (antScan is reset below, where the scan for the hunt is started)
        }

        // Keep the radio awake for the whole hunt — the scan AND the connect
        // attempts that follow it. Both need the controller listening on time.
        huntingRadio = lookNow || pendingConnect;

        // Which scan is running: ours (a BLE hunt, active, 5 s, 30 % duty) or
        // ANT's (passive, endless, continuous). NimBLE only knows "scanning".
        // A hunt that shares with a time-synced ANT is ANT's scan: passive, so
        // no scan responses, which reconnecting a paired sensor does not need
        // (it matches on the advertised service).
        static bool antScan = false;
        if (lookNow && !antNow && !scan->isScanning()) {
            scan->setActiveScan(true);
            scan->setInterval(160);
            scan->setWindow(48);
            scan->start(5000, false, true);
            antScan = false;
        } else if (!lookNow && scan->isScanning() && !antNow) {
            scan->stop();
            antScan = false;
        }

        // Connecting while a scan runs is unreliable; stop it first.
        for (int k = 0; k < KIND_COUNT; ++k) {
            if (sensors[k].found && !sensors[k].connected) {
                if (scan->isScanning()) scan->stop();
                connectSensor((SensorKind)k);
            }
        }

        // Start or resume the passive scan before doing potentially blocking
        // battery reads. The ANT watchdog must be running first.
        if (antNow) {
            if (scan->isScanning() && !antScan) scan->stop();   // a hunt's tail
            // Node BEFORE scan: the controller calls the scan's window-start
            // and -cancel callbacks through pointers captured when the scan
            // is created, so the ANT hooks must be installed first or the
            // windows are never retargeted (only the reschedule hook, which
            // goes through the function table, would fire).
            if (!ant_sensors::radioActive()) {
                if (scan->isScanning()) { scan->stop(); antScan = false; }
                ant_sensors::setRadio(true);
            }
            if (ant_sensors::radioActive() && !scan->isScanning()) {
                scan->setActiveScan(false);
                // NimBLE takes milliseconds. Stay below esp32-ant's 12.5 ms
                // lead time so a window starts before each expected frame.
                constexpr uint16_t intervalMs = 10;
                scan->setInterval(intervalMs);
                scan->setWindow(intervalMs);
                antScan = scan->start(0, false, true);
                ant_sensors::scanStarted(antScan);
            }
        }

        // Only read sensors that cannot push changes. No extra timer, scan,
        // or reconnect for a battery, and no GATT reads during a long stop.
        for (int k = 0; k < KIND_COUNT; ++k) {
            auto& sensor = sensors[k];
            if (sensor.connected && sensor.pollBattery &&
                millis() - sensor.batteryReadMs >= 15 * 60 * 1000 && !ride_recorder::longAutoPaused()) {
                huntingRadio = true;
                checkBattery(static_cast<SensorKind>(k), false);
                huntingRadio = lookNow || pendingConnect;
            }
        }

        // Recover a nominally connected radar that never subscribed cleanly
        // or stopped notifying. Never disconnect while holding g_state's lock.
        if (sensors[KIND_RADAR].connected) {
            const RadarState radar = g_state.snapshot().radar;
            const uint32_t last = radar.received ? radar.packetMs : sensors[KIND_RADAR].connectedAtMs;
            if (uint32_t(millis() - last) > 5000) {
                diag::log("radar stream silent; reconnecting");
                sensors[KIND_RADAR].client->disconnect();
            }
        }

        // Invalidate a reading whose packets have stopped arriving. Nothing
        // else does this while the LINK is still up: markDisconnected only runs
        // from the BLE disconnect callback, and ui_dashboard's staleness sweep
        // operates on its own render snapshot (g_state.snapshot()), so the
        // recorder and the phone never saw it. A strap that is connected but
        // off-body therefore left its last BPM in RideState forever — frozen on
        // the dashboard, and written into every FIT record and the ride's HR
        // average as if the rider were still wearing it.
        //
        // Only the VALUES are cleared, not the connected flags: onHrNotify does
        // not re-raise hrConnected, so clearing that here would grey the field
        // until the next full reconnect.
        constexpr uint32_t kStaleMs = 15000;   // ui_dashboard greys out at the same age
        bool expiring = false;
        g_state.with([&](RideState& s) {
            uint32_t now = millis();
            radarExpire(s.radar, now);
            if (s.heartRateBpm != 0xFF && now - s.hrMs > kStaleMs)
                s.heartRateBpm = 0xFF;
            if (s.powerW != 0xFFFF && now - s.powerMs > kStaleMs)
                s.powerW = s.power3sW = 0xFFFF;
            if (s.cadenceRpm != 0xFF && now - s.cadenceMs > kStaleMs)
                s.cadenceRpm = 0xFF;
            // A wheel that stops, or a sensor that goes quiet, sends nothing
            // to trigger a re-arbitration: this 1 Hz pass is what decays the
            // speed to 0 / hands it back to GPS.
            speed_source::publish(s, now);
            expiring = speed_source::phoneFresh(s, now) || speed_source::sensorFresh(s, now)
                    || s.heartRateBpm != 0xFF || s.powerW != 0xFFFF || s.cadenceRpm != 0xFF;
        });

        // Keep the 3 s power average current even between notifications so it
        // decays within 3 s when you stop pedaling (not "much longer").
        if (sensors[KIND_POWER].connected || ant_sensors::tracking(KIND_POWER)) {
            uint16_t w3s = power3sAvg();
            g_state.with([&](RideState& s) {
                if (s.powerW != 0xFFFF) s.power3sW = w3s;
            });
        }

        uint32_t now = millis(), slept = sleepCount();
        for (int k = 0; k < KIND_COUNT; ++k) {
            if (sensors[k].connected && sleepWatch[k].silentAfterSleep(now, slept))
                sensorSleepFallback(static_cast<SensorKind>(k), "no notifications for 15s");
        }
        serviceSensorSleep(now, slept, ride_recorder::longAutoPaused());
        static uint32_t lastSleepReport = 0;
        if (now - lastSleepReport >= 60000) {
            lastSleepReport = now;
            reportSleep();
            ant_sensors::logWindows();
        }
        if (ant_sensors::waitForGap(antNow && antScan && !lookNow && !manual &&
                                    !scanHeld && !pendingConnect)) continue;
        // The expiry sweep and scan pacing still need a clock when in use.
        const bool active = paired || connected || expiring || manual || pendingConnect || antWant;
        events::sensors().wait(pdMS_TO_TICKS(active ? 1000 : 15000));
    }
}

void setScanAlways(bool on) { scanAlways = on; events::sensors().post(); }

void holdScan(bool on) {
    scanHeld = on; events::sensors().post();
    if (on) {
        NimBLEScan* scan = NimBLEDevice::getScan();
        if (scan->isScanning()) scan->stop();
    }
}
void noteActivity() { lastActivityMs = millis(); events::sensors().post(); }
bool sleepAllowed() { return sensorSleepAllowed(); }
void setSleepAllowed(bool on) {
#ifdef PM_SENSOR_SLEEP
    // Restart observation windows when manually re-arming after a fallback.
    for (auto& w : sleepWatch) { w.sleepAtConnect = sleepCount(); w.lastMs = millis(); }
    sensorSleepMode = on ? SleepArmed : SleepOff;
#else
    sensorSleepMode = SleepOff;
    if (on) diag::log("sensor sleep: unavailable in this build profile");
#endif
    diag::log("sensor sleep: %s this boot", sensorSleepAllowed() ? "armed" : "OFF");
}
void reportSleep() {
    diag::log("sensor sleep: %s; hunt/connect still protected", sensorSleepAllowed() ? "armed" : "OFF");
    for (int k = 0; k < KIND_COUNT; ++k) {
        auto& w = sleepWatch[k];
        // Include paired-but-offline sensors, so absence cannot look like a
        // successful connected-sensor test. Unpaired kinds add no periodic log.
        if (!sensors[k].connected && !settings::sensorAddr(k)[0] && !w.connections.load()) continue;
        auto* c = sensors[k].client;
        float interval = sensors[k].connected && c ? c->getConnInfo().getConnInterval() * 1.25f : 0;
        diag::log("sensor sleep link: %s up=%d connections=%lu drops=%lu notifications=%lu age_ms=%lu max_gap_ms=%lu interval=%.1fms sleep_since_connect=%lu",
                  sensors[k].name, (int)sensors[k].connected.load(),
                  (unsigned long)w.connections.load(), (unsigned long)w.disconnects.load(),
                  (unsigned long)w.notifications.load(), (unsigned long)w.ageMs(millis()),
                  (unsigned long)w.maxGapMs.load(), interval,
                  (unsigned long)(sleepCount()-w.sleepAtConnect.load()));
    }
}

// Synchronized ANT+ has a per-window PM lock. Keep the slow power policy
// in charge of BLE discovery and continuous ANT+ acquisition.
bool radioBusy() {
    return huntingRadio || ant_sensors::requiresAwake();
}

uint32_t connectedMask() {
    uint32_t mask = 0;
    for (int k = 0; k < KIND_COUNT; ++k)
        if (sensors[k].connected) mask |= 1u << k;
    return mask;
}

bool anyConnected() {
    for (int k = 0; k < KIND_COUNT; ++k)
        if (sensors[k].connected) return true;
    return ant_sensors::anyTracking();
}

bool kindConnected(int kind) {
    return kind >= 0 && kind < KIND_COUNT && sensors[kind].connected;
}

// --- Shared sensor feed (header) --------------------------------------------

uint8_t cadenceFromCrank(CrankState& cs, uint16_t revs, uint16_t eventTime) {
    if (!cs.primed) {
        cs.revs = revs;
        cs.eventTime = eventTime;
        cs.primed = true;
        return 0xFF;
    }
    uint16_t dRevs = revs - cs.revs;
    uint16_t dTime = eventTime - cs.eventTime;  // wraps correctly, unsigned
    cs.revs = revs;
    cs.eventTime = eventTime;
    if (dTime == 0) return 0xFF;
    if (dRevs == 0) return 0;
    uint32_t rpm = (uint32_t)dRevs * 60 * 1024 / dTime;
    return rpm > 254 ? 254 : (uint8_t)rpm;
}

void feedHr(uint16_t bpm) {
    g_state.with([&](RideState& s) {
        s.heartRateBpm = bpm > 254 ? 254 : (uint8_t)bpm;
        s.hrMs = millis();
    });
}

void feedPower(uint16_t w, bool hasCrank, uint8_t cad, bool crankStopped) {
    addPowerSample(w);
    uint16_t w3s = power3sAvg();
    g_state.with([&](RideState& s) {
        s.powerW = w;
        s.power3sW = w3s;
        s.powerMs = millis();
        // A power meter with crank data IS a cadence sensor. Marking it
        // connected here is what makes the rest of the device agree: the
        // dashboard field, the menu's sensor line and the status bar all read
        // cadenceConnected, so without this a meter supplying cadence still
        // reported "Cadence --" and the field never counted as live.
        if (hasCrank) {
            s.cadenceConnected = true;
            s.cadenceMs = millis();
            if (cad != 0xFF || crankStopped) s.cadenceSource = KIND_POWER;
            if (cad != 0xFF) s.cadenceRpm = cad;
            else if (crankStopped) s.cadenceRpm = 0;
        }
    });
}

void feedCadence(uint8_t rpm) {
    g_state.with([&](RideState& s) {
        s.cadenceSource = KIND_CSC;
        s.cadenceRpm = rpm;
        s.cadenceMs = millis();
        s.cadenceConnected = true;   // any CSC device is a cadence source
    });
}

void feedWheelMove() {
    g_state.with([&](RideState& s) { s.wheelMoveMs = millis(); });
}

void feedConnected(int kind, bool on) {
    if (kind < 0 || kind >= KIND_COUNT) return;
    // Use the same cleanup as BLE, including cadence supplied by a meter.
    // A live BLE link owns the reading and battery for its kind.
    if (kindConnected(kind)) return;
    if (!on) {
        markDisconnected(static_cast<SensorKind>(kind));
        return;
    }
    g_state.with([&](RideState& s) {
        s.sensorBatteries.connected |= 1u << kind;
        if (kind == KIND_HR) s.hrConnected = true;
        if (kind == KIND_POWER) s.powerConnected = true;
        if (kind == KIND_CSC) s.cadenceConnected = true;
    });
}

HrPacket lastHrPacket() { return lastHr; }

static BatteryLevels batterySnapshot() {
    BatteryLevels levels;
    g_state.with([&](RideState& s) { levels = s.sensorBatteries; });
    return levels;
}

void links(Link* out) {
    const auto battery = batterySnapshot();
    for (int k = 0; k < KIND_COUNT; ++k) {
        Link& l = out[k];
        memset(&l, 0, sizeof(l));
        snprintf(l.kind, sizeof(l.kind), "%s", sensors[k].name);
        snprintf(l.pairedAddr, sizeof(l.pairedAddr), "%s", settings::sensorAddr(k));
        l.connected = sensors[k].connected;
        l.batteryPct = l.connected ? battery.pct[k] : BATTERY_UNKNOWN;
        if (l.connected) {
            snprintf(l.liveAddr, sizeof(l.liveAddr), "%s",
                     sensors[k].addr.toString().c_str());
        }
        const char* nm = sensors[k].make[0]         ? sensors[k].make
                       : settings::sensorName(k)[0] ? settings::sensorName(k)
                       : sensors[k].advName[0]      ? sensors[k].advName
                                                    : "";
        snprintf(l.name, sizeof(l.name), "%s", nm);
    }
}

bool disconnect(int kind) {
    if (kind < 0 || kind >= KIND_COUNT) return false;
    if (!sensors[kind].connected || !sensors[kind].client) return false;
    // connected/found are cleared by ClientCallbacks::onDisconnect, which also
    // blanks the displayed value — don't duplicate that here.
    sensors[kind].client->disconnect();
    return true;
}

// What a Speed & Cadence device is, as far as we know. The advert says only
// "0x1816", so an unknown one carries both bits ("speed/cadence"). Once
// paired, the slot it lives in says which — plus speed for a combo on the
// Cadence slot whose live link has wheel data.
static uint8_t refineCscMask(const char* addr, uint8_t mask) {
    constexpr uint8_t kCsc = 1 << KIND_CSC, kSpd = 1 << KIND_SPEED;
    if (!(mask & (kCsc | kSpd))) return mask;
    const bool pc = settings::sensorPaired(KIND_CSC, addr);
    const bool ps = settings::sensorPaired(KIND_SPEED, addr);
    if (!pc && !ps) return mask | kCsc | kSpd;
    mask &= ~(kCsc | kSpd);
    if (ps) mask |= kSpd;
    if (pc) {
        const Sensor& c = sensors[KIND_CSC];
        const bool live = c.connected &&
                          strcasecmp(c.addr.toString().c_str(), addr) == 0;
        if (!(live && c.featureKnown && !c.hasCrank)) mask |= kCsc;
        if (live && c.hasWheel) mask |= kSpd;
    }
    return mask;
}

// The "Manufacturer Model" read from a connected sensor's Device Info Service,
// or nullptr if that address isn't a connected sensor / had no DIS.
static const char* makeForAddr(const char* addr) {
    for (int k = 0; k < KIND_COUNT; ++k) {
        if (sensors[k].make[0] &&
            strcasecmp(sensors[k].addr.toString().c_str(), addr) == 0) {
            return sensors[k].make;
        }
    }
    return nullptr;
}

int getCandidates(Candidate* out, int maxOut) {
    const auto battery = batterySnapshot();
    xSemaphoreTake(candMutex, portMAX_DELAY);
    int n = candidateCount < maxOut ? candidateCount : maxOut;
    for (int i = 0; i < n; ++i) {
        out[i] = candidates[i];
        out[i].connected = false;
        out[i].batteryPct = BATTERY_UNKNOWN;
        out[i].paired = false;
        for (int k = 0; k < KIND_COUNT; ++k) {
            // A FORGET response can precede the asynchronous link teardown.
            if (!settings::sensorPaired(k, candidates[i].addr)) continue;
            out[i].paired = true;
            if (sensors[k].connected &&
                !strcasecmp(sensors[k].addr.toString().c_str(), candidates[i].addr)) {
                out[i].connected = true;
                out[i].batteryPct = battery.pct[k];
            }
        }
        out[i].kindsMask = refineCscMask(out[i].addr, out[i].kindsMask);
        // Prefer the human-readable make once we've connected and read the DIS.
        if (const char* mk = makeForAddr(out[i].addr)) {
            snprintf(out[i].name, sizeof(out[i].name), "%s", mk);
        }
    }
    xSemaphoreGive(candMutex);

    // A connected sensor stops advertising, so it drops out of the scan
    // candidates above — yet the user needs to see it as connected. Append a
    // persistent row for every paired kind whose address isn't already listed,
    // marking its live connection state. This keeps paired sensors visible
    // (connected or not) whether or not they're currently advertising.
    for (int k = 0; k < KIND_COUNT; ++k) {
      for (int pi = 0; pi < settings::sensorAddrCount(k) && n < maxOut; ++pi) {
        char paddr[18];
        snprintf(paddr, sizeof(paddr), "%s", settings::sensorAddrAt(k, pi));
        if (!paddr[0]) continue;
        bool already = false;
        for (int i = 0; i < n; ++i) {
            if (strcasecmp(out[i].addr, paddr) == 0) { already = true; break; }
        }
        if (already) continue;
        Candidate& c = out[n++];
        memset(&c, 0, sizeof(c));
        snprintf(c.addr, sizeof(c.addr), "%s", paddr);
        const bool live = sensors[k].connected &&
            strcasecmp(sensors[k].addr.toString().c_str(), paddr) == 0;
        // Live make (this session) > remembered name (NVS — kept for the most
        // recent pairing only) > advertised name > generic kind label.
        const char* nm = live && sensors[k].make[0]      ? sensors[k].make
                       : pi == 0 && settings::sensorName(k)[0]
                                                        ? settings::sensorName(k)
                       : live && sensors[k].advName[0]  ? sensors[k].advName
                                                        : sensors[k].name;
        snprintf(c.name, sizeof(c.name), "%s", nm);
        c.kindsMask = (uint8_t)(1 << k);
        c.paired = true;
        c.connected = live;
        c.batteryPct = live ? battery.pct[k] : BATTERY_UNKNOWN;
        c.rssi = 0;
        // Fold in any other kinds paired to the same address (e.g. power+cadence).
        for (int k2 = k + 1; k2 < KIND_COUNT; ++k2) {
            if (settings::sensorPaired(k2, paddr)) c.kindsMask |= (uint8_t)(1 << k2);
        }
        c.kindsMask = refineCscMask(paddr, c.kindsMask);
      }
    }

    // ANT+ rows. Addresses are "ant:<kind>" for a paired device and
    // "ant:pair:<kind>" for the action that pairs one, so the same pair/forget
    // entry points serve the Sensors screen and the phone app unchanged. A
    // paired ANT+ device is listed like a paired BLE one (connected = pages
    // arriving); a kind with nothing paired gets a "Pair ANT+ ..." row, but
    // only while a list screen is open (scanAlways) — the phone's snapshot
    // request and the console report do not need three permanent buttons.
    ant_sensors::Link al[ant_sensors::KIND_COUNT];
    ant_sensors::links(al);
    for (int k = 0; k < ant_sensors::KIND_COUNT && n < maxOut; ++k) {
        Candidate& c = out[n];
        memset(&c, 0, sizeof(c));
        c.batteryPct = BATTERY_UNKNOWN;
        c.kindsMask = (uint8_t)(1 << k);
        if (al[k].paired) {
            snprintf(c.addr, sizeof(c.addr), "ant:%d", k);
            snprintf(c.name, sizeof(c.name), "ANT+ %s %u", al[k].kind, al[k].deviceNum);
            c.paired = true;
            c.connected = al[k].tracking;
            c.rssi = al[k].tracking ? al[k].rssi : 0;
            n++;
        } else if (scanAlways) {
            snprintf(c.addr, sizeof(c.addr), "ant:pair:%d", k);
            snprintf(c.name, sizeof(c.name), "%sPair ANT+ %s",
                     al[k].pairing ? "* " : "", al[k].kind);
            n++;
        }
    }
    // Devices the ANT+ scan has heard (ant_sensors::scanSet): "ant:<type>:<num>".
    // Pairing one remembers it by id, no search needed.
    ant_sensors::Candidate ac[12];
    int an = ant_sensors::candidates(ac, 12);
    for (int i = 0; i < an && n < maxOut; ++i) {
        int k = ant_sensors::kindForType(ac[i].devType);
        if (k < 0) continue;                       // a type the dashboard has no field for
        if (al[k].paired && al[k].deviceNum == ac[i].devNum) continue;   // listed above
        if (millis() - ac[i].lastMs > 60000) continue;                    // gone
        Candidate& c = out[n++];
        memset(&c, 0, sizeof(c));
        c.batteryPct = BATTERY_UNKNOWN;
        snprintf(c.addr, sizeof(c.addr), "ant:%u:%u", ac[i].devType, ac[i].devNum);
        snprintf(c.name, sizeof(c.name), "ANT+ %s %u", ant_sensors::typeName(ac[i].devType),
                 ac[i].devNum);
        c.kindsMask = (uint8_t)(1 << k);
        c.rssi = ac[i].rssi;
    }
    return n;
}

// "ant:<kind>" / "ant:pair:<kind>" / "ant:<type>:<num>" — see getCandidates.
// -1 when not an ANT row; for the device form *devNum is set (else 0).
static int antKindOf(const char* addr, bool* pairAction, uint8_t* devType = nullptr,
                     uint16_t* devNum = nullptr) {
    if (devNum) *devNum = 0;
    if (strncmp(addr, "ant:", 4) != 0) return -1;
    const char* p = addr + 4;
    *pairAction = strncmp(p, "pair:", 5) == 0;
    if (*pairAction) p += 5;
    unsigned a = 0, b = 0;
    if (!*pairAction && sscanf(p, "%u:%u", &a, &b) == 2 && b) {
        if (devType) *devType = (uint8_t)a;
        if (devNum) *devNum = (uint16_t)b;
        return ant_sensors::kindForType((uint8_t)a);
    }
    int k = atoi(p);
    return (k >= 0 && k < ant_sensors::KIND_COUNT) ? k : -1;
}

void pairCandidate(const char* addr) {
    events::PostOnExit notify{events::sensors()};
    {
        bool pairAction = false;
        uint8_t devType = 0;
        uint16_t devNum = 0;
        int k = antKindOf(addr, &pairAction, &devType, &devNum);
        if (k >= 0 && devNum) {
            // A scanned device: its transmission type from the scan tally.
            ant_sensors::Candidate ac[12];
            int an = ant_sensors::candidates(ac, 12);
            uint8_t trans = 0;
            for (int i = 0; i < an; ++i)
                if (ac[i].devType == devType && ac[i].devNum == devNum) trans = ac[i].trans;
            ant_sensors::pairDevice(devType, devNum, trans);
            return;
        }
        if (k >= 0) {
            // Tapping a paired ANT+ row re-pairs it (a fresh proximity search
            // replaces the remembered device), like the button on a head unit.
            ant_sensors::pair(k);
            return;
        }
    }
    xSemaphoreTake(candMutex, portMAX_DELAY);
    uint8_t mask = 0;
    char advName[32] = "";
    for (int i = 0; i < candidateCount; ++i) {
        if (strcasecmp(candidates[i].addr, addr) == 0) {
            mask = candidates[i].kindsMask;
            snprintf(advName, sizeof(advName), "%s", candidates[i].name);
            break;
        }
    }
    xSemaphoreGive(candMutex);

    // A Speed & Cadence device advertises both slots' service. Pair it into
    // ONE: the Speed slot if it already lives there (re-pairing a known speed
    // sensor), else Cadence - connectSensor reads its Feature and moves a
    // speed-only device across.
    constexpr uint8_t kCsc = 1 << KIND_CSC, kSpd = 1 << KIND_SPEED;
    if ((mask & kCsc) && (mask & kSpd))
        mask &= settings::sensorPaired(KIND_SPEED, addr) ? ~kCsc : ~kSpd;

    for (int k = 0; k < KIND_COUNT; ++k) {
        if (!(mask & (1 << k))) continue;
        // ADDS to the kind's paired set (most recent first) — pairing a
        // trainer's simulated strap must not forget the real one, or the
        // real one never comes back on the road.
        xSemaphoreTake(candMutex, portMAX_DELAY);
        snprintf(selected[k].addr, sizeof(selected[k].addr), "%s", addr);
        selected[k].at = millis();
        xSemaphoreGive(candMutex);
        settings::addSensorAddr(k, addr);
        // Remember the advertised name now; upgraded to the DIS make on connect.
        if (advName[0]) settings::setSensorName(k, advName);
        // Switch to the newly paired device now if a different one is up.
        if (sensors[k].connected &&
            strcasecmp(sensors[k].addr.toString().c_str(), addr) != 0) {
            sensors[k].client->disconnect();
        }
        sensors[k].found = false;
    }
    if (mask) pairRequested = true;
    Serial.printf("[ble] paired %s (mask 0x%x)\n", addr, mask);
}

void forgetAll() {
    events::PostOnExit notify{events::sensors()};
    for (int k = 0; k < KIND_COUNT; ++k) {
        xSemaphoreTake(candMutex, portMAX_DELAY);
        selected[k].addr[0] = 0;
        xSemaphoreGive(candMutex);
        settings::clearSensorAddrs(k);
        if (sensors[k].connected) sensors[k].client->disconnect();
        sensors[k].found = false;
    }
    ant_sensors::forgetAll();
    Serial.println("[ble] pairings cleared");
}

void forget(const char* addr) {
    events::PostOnExit notify{events::sensors()};
    if (!addr || !addr[0]) return;
    {
        bool pairAction = false;
        int k = antKindOf(addr, &pairAction);
        if (k >= 0) {
            ant_sensors::forget(k);
            return;
        }
    }
    for (int k = 0; k < KIND_COUNT; ++k) {
        if (!settings::sensorPaired(k, addr)) continue;
        xSemaphoreTake(candMutex, portMAX_DELAY);
        if (!strcasecmp(selected[k].addr, addr)) selected[k].addr[0] = 0;
        xSemaphoreGive(candMutex);
        settings::removeSensorAddr(k, addr);
        if (sensors[k].connected &&
            strcasecmp(sensors[k].addr.toString().c_str(), addr) == 0) {
            sensors[k].client->disconnect();
        }
        sensors[k].found = false;
    }
    Serial.printf("[ble] forgot %s\n", addr);
}

}  // namespace ble_sensors
