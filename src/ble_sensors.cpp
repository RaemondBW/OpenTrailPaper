#include "ble_sensors.h"

#include <Arduino.h>
#include <NimBLEDevice.h>

#include "ride_state.h"
#include "settings.h"
#include "ride_recorder.h"
#include "routes.h"
#include "diag.h"
#include "power_mgmt.h"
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

using ble_sensors::KIND_HR;
using ble_sensors::KIND_POWER;
using ble_sensors::KIND_CSC;
using ble_sensors::KIND_COUNT;
using ble_sensors::KIND_RADAR;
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
    NimBLEClient* client = nullptr;
};

Sensor sensors[KIND_COUNT] = {
    {"HR", SVC_HR, CHR_HR},
    {"Power", SVC_POWER, CHR_POWER},
    {"Cadence", SVC_CSC, CHR_CSC},
    {"Radar", SVC_RADAR, CHR_RADAR},
};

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
#ifdef PM_SENSOR_SLEEP
#ifndef PM_BLE_XTAL
#error "Sensor sleep requires the MAIN_XTAL controller profile"
#endif
std::atomic<bool> sensorSleepEnabled{true};
#else
std::atomic<bool> sensorSleepEnabled{false};
#endif
uint32_t sleepCount() {
    uint32_t ok, rejected; uint64_t us;
    power_mgmt::sleepStats(ok, rejected, us);
    return ok;
}
void sensorSleepFallback(SensorKind kind, const char* reason) {
    if (!sensorSleepEnabled.exchange(false)) return;
    // A conservative correlation, not proof that sleep caused the loss. The
    // PM task restores CPU/modem holds; retain the reason even if SD is down.
    diag::log("sensor sleep fallback: %s %s after sleep; established-link sleep OFF this boot", sensors[kind].name, reason);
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
CrankState crankFromPower, crankFromCsc;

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
    static uint16_t lastRevs = 0;
    static bool haveLastRevs = false;
    bool crankStopped = false;
    if (hasCrank) {
        uint16_t revs = data[off] | (data[off + 1] << 8);
        uint16_t t = data[off + 2] | (data[off + 3] << 8);
        cad = cadenceFromCrank(crankFromPower, revs, t);
        // Not turning: report a real zero rather than holding the last value.
        crankStopped = haveLastRevs && revs == lastRevs;
        lastRevs = revs;
        haveLastRevs = true;
    }

    ble_sensors::feedPower(watts < 0 ? 0 : (uint16_t)watts, hasCrank, cad, crankStopped);
}

void onCscNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
    noteNotification(KIND_CSC);
    if (len < 1) return;
    uint8_t flags = data[0];
    size_t off = 1;
    if ((flags & 0x01) && len >= off + 6) {
        // Wheel revolution data: cumulative revs (u32) + last event time. Only
        // the "did the counter advance" bit is consumed — that is movement
        // evidence for auto-pause, and unlike a speed it needs no wheel
        // circumference configured. First notify after (re)connect only seeds
        // the counter: a cumulative value looks like a huge advance otherwise.
        uint32_t revs = data[off] | (data[off + 1] << 8) |
                        ((uint32_t)data[off + 2] << 16) |
                        ((uint32_t)data[off + 3] << 24);
        static uint32_t lastWheelRevs = 0;
        static bool haveWheelRevs = false;
        if (haveWheelRevs && revs != lastWheelRevs) ble_sensors::feedWheelMove();
        lastWheelRevs = revs;
        haveWheelRevs = true;
    }
    if (flags & 0x01) off += 6;  // past the wheel revolution data
    if ((flags & 0x02) && len >= off + 4) {
        uint16_t revs = data[off] | (data[off + 1] << 8);
        uint16_t t = data[off + 2] | (data[off + 3] << 8);
        uint8_t cad = cadenceFromCrank(crankFromCsc, revs, t);
        if (cad != 0xFF) ble_sensors::feedCadence(cad);
    }
}

void onRadarNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
    noteNotification(KIND_RADAR);
    g_state.with([&](RideState& s) { radarIngest(s.radar, data, len, millis()); });
}

// Candidate registry for the Sensors screen
constexpr int MAX_CANDIDATES = 12;
ble_sensors::Candidate candidates[MAX_CANDIDATES];
int candidateCount = 0;
SemaphoreHandle_t candMutex = nullptr;
bool scanAlways = false;
uint32_t lastActivityMs = 0;
// When any paired sensor was last actually connected, and whether one ever has
// been this boot. Gates the interaction-triggered hunt: see the task loop.
uint32_t lastLinkMs = 0;
bool everLinked = false;
// Set by the task whenever it is hunting for a paired sensor that isn't
// connected. Read by power_mgmt at 1 Hz — see radioBusy() in the header.
volatile bool huntingRadio = false;

void noteCandidate(const NimBLEAdvertisedDevice* dev, uint8_t kindsMask) {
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
    xSemaphoreGive(candMutex);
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
        noteCandidate(dev, mask);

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
            sensor.addr = dev->getAddress();
            sensor.found = true;
            std::string advName = dev->getName();
            snprintf(sensor.advName, sizeof(sensor.advName), "%s",
                     advName.empty() ? "(unnamed)" : advName.c_str());
            diag::log("found paired %s: %s [%s]", sensor.name, sensor.advName,
                      addr.c_str());
        }
    }
} scanCallbacks;

void markDisconnected(SensorKind kind) {
    // The ANT+ path may be serving this kind at the same time (a rider with
    // both a BLE strap and an ANT+ one paired); its readings stay up.
    if (ant_sensors::tracking(kind)) return;
    g_state.with([&](RideState& s) {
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
                s.cadenceConnected = false;
                break;
            default:
                break;
        }
    });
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
        markDisconnected(kind_);
    }

private:
    SensorKind kind_;
};

ClientCallbacks hrCb(KIND_HR), powerCb(KIND_POWER), cscCb(KIND_CSC), radarCb(KIND_RADAR);
ClientCallbacks* clientCbs[KIND_COUNT] = {&hrCb, &powerCb, &cscCb, &radarCb};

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
        case KIND_RADAR:  ok = chr->subscribe(true, onRadarNotify); break;
        default: break;
    }
    if (!ok) {
        markDisconnected(kind);
        sensor.client->disconnect();
        sensor.found = false;
        return false;
    }

    sensor.connected = true;
    sensor.connectedAtMs = millis();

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

    g_state.with([&](RideState& s) {
        if (kind == KIND_HR) s.hrConnected = true;
        if (kind == KIND_POWER) s.powerConnected = true;
        if (kind == KIND_CSC) s.cadenceConnected = true;
    });
    static const char* kn[KIND_COUNT] = {"HR", "power", "cadence", "radar"};
    diag::log("%s connected: %s [%s] make='%s', notify %s", kn[kind], sensor.advName,
              sensor.addr.toString().c_str(), sensor.make, ok ? "on" : "off");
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
    scan->setActiveScan(true);
    // Lower duty cycle than before (was 60/100 = 60% radio-on) to save power;
    // still finds sensors within a few seconds.
    scan->setInterval(160);
    scan->setWindow(48);
}

void task(void*) {
    NimBLEScan* scan = NimBLEDevice::getScan();
    for (;;) {
        // "All connected" means every PAIRED sensor is connected. A kind the
        // user never paired (no saved address) can never connect, so counting
        // it here would leave allConnected=false forever and keep the radio
        // active-scanning for the entire ride (recording holds wantScan true) —
        // burning power hunting for a power meter / cadence sensor that doesn't
        // exist. Only paired kinds gate scanning; once they're up, scanning stops.
        bool allConnected = true;
        for (int k = 0; k < KIND_COUNT; ++k) {
            bool paired = settings::sensorAddrCount(k) > 0;
            if (paired && !sensors[k].connected) allConnected = false;
        }

        // A link event — any paired sensor currently up — marks "sensors are in
        // play today". Refreshed while connected (not just on the connect), so
        // an HR strap that drops NEAR the end of a long ride still counts as
        // recent afterwards.
        for (int k = 0; k < KIND_COUNT; ++k) {
            if (sensors[k].connected || ant_sensors::tracking(k)) {
                lastLinkMs = millis();
                everLinked = true;
            }
        }

        // Only scan when it's actually useful: while recording or navigating,
        // while the Sensors screen is open, in the first moments after power-on
        // (the trailhead flow: switch on wearing the strap, sensors appear
        // before the ride starts), or shortly after the user interacts WHILE
        // sensors have been seen recently. That last condition is load-bearing:
        // a bare touch used to arm a 30 s hunt, so anything that kept touching
        // the glass — a jacket in a bag, a cable resting on the screen — held
        // the radio (and through power_mgmt the whole SoC) out of sleep for
        // hours at ~175 mA. Aug 15-16 logs: two full days with zero light-sleep
        // samples, every one of them 'sensor hunt ON' with no rider anywhere
        // near the bike. A midnight menu-poker who is hours from their last
        // sensor contact does not want a scan; a rider whose strap dropped out
        // at the coffee stop does, and still gets one.
        const bool sensorsRecent = everLinked && millis() - lastLinkMs < 15 * 60 * 1000;
        // A ride parked in a long auto-pause does NOT hunt: the sensors are
        // asleep or heading there (an Assioma naps within minutes of the
        // cranks stopping), and a hunt would hold the CPU awake for a stop
        // that could last an hour. The moment the ride resumes, this term
        // flips back and the hunt restarts with its full first-minute
        // continuous look — reconnection happens as the rider pulls away,
        // at full radio quality.
        const bool ridingNow = ride_recorder::isRecording() &&
                               !ride_recorder::longAutoPaused();
        // scanAlways stands on its own, OUTSIDE the allConnected gate. That
        // gate is vacuously true with nothing paired, and the Sensors screen
        // and the app's scan exist precisely to pair the first sensor — a
        // factory-fresh device that cannot scan can never pair anything.
        // (Every device had pairings until a factory reset exposed this.)
        const bool sensorsWanted = scanAlways || ridingNow ||
                                   routes::navActive() || millis() < 90000 ||
                                   (millis() - lastActivityMs < 30000 && sensorsRecent);
        bool wantScan = scanAlways || (!allConnected && sensorsWanted);

        // A sensor that is actually coming back — the meter waking on the first
        // pedal stroke, a strap re-wetting — starts advertising within seconds,
        // so the first minute of a hunt looks continuously. After that the
        // missing sensor probably isn't coming back this ride (left at home,
        // flat cell) and every scan second costs light sleep (power_mgmt holds
        // the SoC awake for the hunt), so drop to a 5 s look every 30 s: a
        // reappearing sensor is picked up within half a minute, and the radio
        // — and CPU — sleep through the other five-sixths of a long hunt.
        static uint32_t huntStartMs = 0;
        // Resuming from an auto-pause restarts the continuous minute even if a
        // hunt clock was already running: screen taps during a coffee stop can
        // keep wantScan alive (activity term) long enough that the clock reads
        // "old" by the time the rider pulls away, which would put the comeback
        // — the moment the meter and strap are actually waking — on the lazy
        // 5 s/30 s duty cycle instead of the full first-minute look.
        static bool wasRiding = false;
        if (ridingNow && !wasRiding) huntStartMs = 0;
        wasRiding = ridingNow;
        if (!wantScan) huntStartMs = 0;
        else if (!huntStartMs) huntStartMs = millis();
        uint32_t hunted = huntStartMs ? millis() - huntStartMs : 0;
        // scanAlways means the user is sitting on a Sensors screen watching the
        // list fill in — never duty-cycle that.
        bool lookNow = wantScan &&
                       (scanAlways || hunted < 60000 || (hunted / 5000) % 6 == 0);

        bool pendingConnect = false;
        for (int k = 0; k < KIND_COUNT; ++k)
            if (sensors[k].found && !sensors[k].connected) pendingConnect = true;

        // ANT+ shares this radio (see ant_sensors.h): it receives on the
        // windows of a perpetual PASSIVE scan and, while it does, no BLE
        // advertisement is heard. So the two take turns, and this loop is the
        // only place that decides who has the scan. ANT gets it whenever it has
        // a paired sensor and sensors are in play — the same terms that arm a
        // BLE hunt, plus "already tracking" (a live ANT strap is a link, and is
        // held like one) — except while a BLE hunt or connect is running, which
        // takes priority: it is short and duty-cycled, and ANT reacquires its
        // remembered device without a search when it gets the radio back. A
        // pair request is the one thing that pre-empts the hunt: the rider is
        // standing there waiting for it.
        // While a sensors list is open (screen or phone) both radios get to
        // discover: the BLE hunt and the ANT+ scan alternate in 5 s turns.
        ant_sensors::scanWhileListOpen(scanAlways);
        const bool antScanTurn = scanAlways && ((millis() / 5000) & 1);
        if (antScanTurn) lookNow = false;
        const bool antPairing = ant_sensors::pairPending();
        const bool antWant = ant_sensors::wanted() &&
                             (antPairing || ant_sensors::anyTracking() || sensorsWanted ||
                              ant_sensors::hold() || ant_sensors::scanning());
        if (antPairing) lookNow = false;
        const bool antNow = antWant && !lookNow && !pendingConnect;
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
        static bool antScan = false;
        if (lookNow && !scan->isScanning()) {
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

        // ANT's turn: a passive scan with no end (interval == window, so the
        // radio listens continuously — an ANT+ strap sends 4 pages a second
        // and a slot missed is a slot lost) and the node on top of it. The
        // scan must be up BEFORE the node starts (the coexist backend hooks the
        // scan path of a running host), and it is restarted here if a connect
        // above stopped it.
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
            if (!scan->isScanning()) {
                scan->setActiveScan(false);
                scan->setInterval(16);   // 10 ms == window: listen continuously
                scan->setWindow(16);
                scan->start(0, false, true);
                antScan = true;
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
        g_state.with([&](RideState& s) {
            uint32_t now = millis();
            radarExpire(s.radar, now);
            if (s.heartRateBpm != 0xFF && now - s.hrMs > kStaleMs)
                s.heartRateBpm = 0xFF;
            if (s.powerW != 0xFFFF && now - s.powerMs > kStaleMs)
                s.powerW = s.power3sW = 0xFFFF;
            if (s.cadenceRpm != 0xFF && now - s.cadenceMs > kStaleMs)
                s.cadenceRpm = 0xFF;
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
        static uint32_t lastSleepReport = 0;
        if (now - lastSleepReport >= 60000) {
            lastSleepReport = now;
            reportSleep();
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void setScanAlways(bool on) { scanAlways = on; }
void noteActivity() { lastActivityMs = millis(); }
bool radioBusy() { return huntingRadio; }
bool sleepAllowed() { return sensorSleepEnabled.load(); }
void setSleepAllowed(bool on) {
#ifdef PM_SENSOR_SLEEP
    // Restart observation windows when manually re-arming after a fallback.
    for (auto& w : sleepWatch) { w.sleepAtConnect = sleepCount(); w.lastMs = millis(); }
    sensorSleepEnabled = on;
#else
    sensorSleepEnabled = false;
    if (on) diag::log("sensor sleep: unavailable in this build profile");
#endif
    diag::log("sensor sleep: %s this boot", sensorSleepEnabled ? "armed" : "OFF");
}
void reportSleep() {
    diag::log("sensor sleep: %s; hunt/connect still protected", sensorSleepEnabled ? "armed" : "OFF");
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

// An ANT node that is up but not yet hearing its sensor is a hunt too: the
// scan windows are its radio, and light sleep would move them off the ANT
// slots exactly as it moves a BLE scan window off an advertisement.
bool radioBusy() {
    return huntingRadio || (ant_sensors::radioActive() && !ant_sensors::anyTracking());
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
            if (cad != 0xFF) s.cadenceRpm = cad;
            else if (crankStopped) s.cadenceRpm = 0;
        }
    });
}

void feedCadence(uint8_t rpm) {
    g_state.with([&](RideState& s) {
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
    if (!on) {
        // markDisconnected already refuses while ANT tracks the kind; the BLE
        // side of the same question is kindConnected(), which the caller asks.
        if (sensors[kind].connected) return;
        g_state.with([&](RideState& s) {
            switch (kind) {
                case KIND_HR:    s.hrConnected = false; s.heartRateBpm = 0xFF; break;
                case KIND_POWER: s.powerConnected = false; s.powerW = s.power3sW = 0xFFFF; break;
                case KIND_CSC:   s.cadenceConnected = false; break;
                default: break;
            }
        });
        return;
    }
    g_state.with([&](RideState& s) {
        if (kind == KIND_HR) s.hrConnected = true;
        if (kind == KIND_POWER) s.powerConnected = true;
        if (kind == KIND_CSC) s.cadenceConnected = true;
    });
}

HrPacket lastHrPacket() { return lastHr; }

void links(Link* out) {
    for (int k = 0; k < KIND_COUNT; ++k) {
        Link& l = out[k];
        memset(&l, 0, sizeof(l));
        snprintf(l.kind, sizeof(l.kind), "%s", sensors[k].name);
        snprintf(l.pairedAddr, sizeof(l.pairedAddr), "%s", settings::sensorAddr(k));
        l.connected = sensors[k].connected;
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
    xSemaphoreTake(candMutex, portMAX_DELAY);
    int n = candidateCount < maxOut ? candidateCount : maxOut;
    for (int i = 0; i < n; ++i) {
        out[i] = candidates[i];
        out[i].connected = false;
        out[i].paired = false;
        for (int k = 0; k < KIND_COUNT; ++k) {
            if (sensors[k].connected &&
                strcasecmp(sensors[k].addr.toString().c_str(),
                           candidates[i].addr) == 0) {
                out[i].connected = true;
            }
            if (settings::sensorPaired(k, candidates[i].addr)) {
                out[i].paired = true;
            }
        }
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
        c.rssi = 0;
        // Fold in any other kinds paired to the same address (e.g. power+cadence).
        for (int k2 = k + 1; k2 < KIND_COUNT; ++k2) {
            if (settings::sensorPaired(k2, paddr)) c.kindsMask |= (uint8_t)(1 << k2);
        }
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

    for (int k = 0; k < KIND_COUNT; ++k) {
        if (!(mask & (1 << k))) continue;
        // ADDS to the kind's paired set (most recent first) — pairing a
        // trainer's simulated strap must not forget the real one, or the
        // real one never comes back on the road.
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
    Serial.printf("[ble] paired %s (mask 0x%x)\n", addr, mask);
}

void forgetAll() {
    for (int k = 0; k < KIND_COUNT; ++k) {
        settings::clearSensorAddrs(k);
        if (sensors[k].connected) sensors[k].client->disconnect();
        sensors[k].found = false;
    }
    ant_sensors::forgetAll();
    Serial.println("[ble] pairings cleared");
}

void forget(const char* addr) {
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
