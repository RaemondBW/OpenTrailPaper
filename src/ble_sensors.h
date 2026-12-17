#pragma once

#include <cstdint>

// BLE central for standard cycling sensors:
//   Heart Rate           0x180D / measurement 0x2A37
//   Cycling Power        0x1818 / measurement 0x2A63 (also yields cadence
//                        when the meter reports crank revolutions)
//   Varia legacy radar   6a4e3200 / measurement 6a4e3203
//   Speed & Cadence      0x1816 / measurement 0x2A5B, feature 0x2A5C
//
// Speed & Cadence covers three kinds of device behind one service UUID:
// cadence-only, speed-only, and combo. The advert cannot tell them apart, so a
// fresh 0x1816 candidate is offered as "speed/cadence" (both bits) and pairs
// into the Cadence slot; on connect the CSC Feature characteristic says what
// it is, and a speed-only sensor moves itself to the Speed slot. That gives a
// separate speed sensor and cadence sensor a link each, while a combo keeps
// one link (Cadence slot) feeding both.
//
// Pairing: we connect ONLY to the address saved for a kind. With nothing
// saved for a kind, that kind never connects — no device is ever adopted
// automatically. The Sensors screen (and the phone) list scan candidates and
// pair/forget explicitly. Note that this is a saved MAC, not a BLE bond:
// these profiles are unauthenticated, so the address is the only thing
// keeping us off someone else's strap.

namespace ble_sensors {

// Values are wire- and NVS-visible (the phone's kindsMask bits, settings keys):
// append only.
enum Kind { KIND_HR = 0, KIND_POWER = 1, KIND_CSC = 2, KIND_RADAR = 3, KIND_SPEED = 4,
            KIND_COUNT = 5 };

// Battery Level (0x180F / 0x2A19). Zero is valid. An unsupported or
// disconnected sensor must never be confused with a flat one.
constexpr uint8_t BATTERY_UNKNOWN = 0xff;
constexpr uint8_t BATTERY_LOW = 20;
constexpr uint8_t BATTERY_CRITICAL = 5;
struct BatteryLevels {
    uint8_t connected = 0;  // bit per physical link, including those without a reading
    uint8_t pct[KIND_COUNT];
    BatteryLevels() { for (auto& p : pct) p = BATTERY_UNKNOWN; }

    // Stable order on a tie, with no timer-driven cycling on e-paper.
    int lowestWarning() const {
        int lowest = -1;
        for (int k = 0; k < KIND_COUNT; ++k)
            if (pct[k] <= BATTERY_LOW && (lowest < 0 || pct[k] < pct[lowest])) lowest = k;
        return lowest;
    }
};

struct Candidate {
    char name[32];      // advertised name, or "Manufacturer Model" once connected
    char addr[18];
    uint8_t kindsMask;  // bit per Kind
    int8_t rssi;
    uint8_t batteryPct;
    bool connected;     // currently connected to us
    bool paired;        // saved in settings
};

// One kind's pairing/link state, for the `sensors` console command. The UI
// shows a sensor by name once it knows one, so the saved MAC — the only thing
// that actually decides what we connect to — is otherwise invisible.
struct Link {
    char kind[12];         // "HR" / "Power" / "Cadence" / "Radar" / "Speed"
    char pairedAddr[18];   // saved in NVS; "" when nothing is paired
    char liveAddr[18];     // address of the live link; "" when not connected
    char name[32];         // best identity known: DIS make > NVS > advertised
    bool connected;
    uint8_t batteryPct;
};

// The last Heart Rate Measurement (0x2A37) payload we received. Flags bit 0 is
// the 8/16-bit value format, bit 1 is "contact detected", bit 2 is "contact
// detection supported" — the pair that says whether an unworn strap's number
// means anything.
struct HrPacket {
    uint8_t  flags;
    uint8_t  len;
    uint16_t bpm;
    uint32_t atMs;   // millis() on arrival; 0 = nothing received yet
};
HrPacket lastHrPacket();

void begin();
void task(void* arg);

// Fills KIND_COUNT entries, one per kind, in Kind order.
void links(Link* out);

// Drop the live link for one kind. The pairing is untouched, so the next discovery
// window can reconnect it — use forget() to make it stick.
// Returns false if that kind wasn't connected.
bool disconnect(int kind);

// Sensors screen support
void setScanAlways(bool on);            // keep scanning while the UI is open
// Hold scanning off (and stop a running scan) while the phone server deletes
// bonds: NimBLE refuses to drop an IRK from the resolving list mid-scan.
void holdScan(bool on);
void noteActivity();                    // user interacted — scan for a while
int getCandidates(Candidate* out, int maxOut);
void pairCandidate(const char* addr);   // saves for every kind it advertises
void forget(const char* addr);          // clear one paired address
void forgetAll();

// Hold off light sleep during a BLE hunt or connection attempt and whenever
// the ANT node is up, including when tracking between slots.
bool radioBusy();

// True while any sensor link is up. PM normally holds sleep off; the explicit
// MAIN_XTAL sensor-sleep profile can release that hold after stable notifications.
bool anyConnected();
// One bit per physical BLE link, even when one sensor supplies several fields.
uint32_t connectedMask();
// Per-boot established-link experiment; PM also requires the retained crystal.
bool sleepAllowed();
void setSleepAllowed(bool on);
void reportSleep();

// --- Shared sensor feed -----------------------------------------------------
// The ANT+ path (ant_sensors) delivers the same readings from a different
// radio. It publishes through these so RideState is written in exactly one
// place per field and the dashboard / recorder / FIT writer never learn which
// radio a number came from.
struct CrankState {
    uint16_t revs = 0;
    uint16_t eventTime = 0;   // 1/1024 s (BLE CSC/CPS and ANT+ agree on this)
    bool primed = false;
};
// Cadence from two cumulative crank samples; 0xFF = nothing to say yet.
uint8_t cadenceFromCrank(CrankState& cs, uint16_t revs, uint16_t eventTime);
void feedHr(uint16_t bpm);
// hasCrank: this meter is a cadence source (flag, not a derived number);
// cad 0xFF = no rpm this sample; crankStopped: report a real zero.
void feedPower(uint16_t watts, bool hasCrank, uint8_t cad, bool crankStopped);
void feedCadence(uint8_t rpm);
void feedWheelMove();
// Raise or drop a kind's connected flag (dropping also blanks its values).
// A drop is ignored while the OTHER radio still serves that kind.
void feedConnected(int kind, bool on);
// A BLE link is up for this kind (ant_sensors asks before blanking a field).
bool kindConnected(int kind);

}
