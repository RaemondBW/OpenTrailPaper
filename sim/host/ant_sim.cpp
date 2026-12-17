// The host has no ESP32 controller. Keep the firmware's real BLE discovery,
// arbitration and sensor-list code running without starting an ANT+ radio.
#include "ant_sensors.h"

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
    for (int k = 0; k < KIND_COUNT; ++k) out[k] = {};
}
bool pair(int) { return false; }
bool pairDevice(uint8_t, uint16_t, uint8_t) { return false; }
bool forget(int) { return false; }
void forgetAll() {}
int candidates(Candidate*, int) { return 0; }
int kindForType(uint8_t) { return -1; }
const char* typeName(uint8_t) { return ""; }
void scanWhileListOpen(bool) {}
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
