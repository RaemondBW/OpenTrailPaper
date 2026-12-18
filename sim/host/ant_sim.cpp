// The host has no ESP32 controller. Keep the firmware's real BLE discovery,
// arbitration and sensor-list code running without starting an ANT+ radio.
#include "ant_sensors.h"
#include <Arduino.h>
#include <atomic>

// Only discovery is simulated. The head unit still constructs and sends the
// list, including its separate search actions, through the normal phone link.
static std::atomic<uint16_t> nearbyHR{0};
static std::atomic<bool> listing{false};
void simAntHR(uint16_t number) { nearbyHR = number; }

namespace ant_sensors {
bool wanted() { return false; }
bool pairPending() { return false; }
bool radioActive() { return false; }
bool requiresAwake() { return false; }
bool waitForGap(bool) { return false; }
void setWindowSleep(bool) {}
void scanStarted(bool) {}
bool timeSynced() { return false; }
bool tracking(int) { return false; }
bool anyTracking() { return false; }
void links(Link* out) {
    out[0] = {"HR"};
    out[1] = {"Power"};
    out[2] = {"Cadence"};
}
bool pair(int) { return false; }
bool pairDevice(uint8_t, uint16_t, uint8_t) { return false; }
bool forget(int) { return false; }
void forgetAll() {}
int candidates(Candidate* out, int capacity) {
    const uint16_t number = nearbyHR.load();
    if (!listing || !number || capacity < 1) return 0;
    out[0] = {120, number, 1, -71, static_cast<uint32_t>(millis()), 1};
    return 1;
}
int kindForType(uint8_t type) { return type == 120 ? 0 : -1; }
const char* typeName(uint8_t type) { return type == 120 ? "HR" : ""; }
void scanWhileListOpen(bool on) { listing = on; }
void scanSet(bool) {}
void setRadio(bool) {}
void setHold(bool) {}
void printReport() {}
void logWindows() {}
void printBootTrace() {}
void tap(int) {}
void types(bool) {}
void dumpEm(unsigned, unsigned) {}
void setCsFormat(uint8_t) {}
void setProximity(int8_t) {}
void setCoexistChannel(uint8_t) {}
void setKeepCrc(bool) {}
void setGate(bool) {}
void setPatchMask(uint8_t) {}
void setMhz(uint16_t) {}
void setSyncOverride(const char*) {}
void setCsOverride(uint8_t, uint8_t) {}
}  // namespace ant_sensors
