#pragma once

#include <cstdio>   // snprintf, for units::navDist below

#include <cstdint>
#include <ctime>
#include "radar.h"
#include "ble_sensors.h"

// The SD card as the UI reports it (ride_recorder::sdCardState()). UNREADABLE
// is a card that answered but would not mount: exFAT or unformatted, since the
// FAT driver is built without exFAT — the fix is reformatting it as FAT32.
enum SdCardState : uint8_t {
    SD_CARD_OK = 0,           // mounted (or lent to a USB host)
    SD_CARD_NONE = 1,         // nothing answered: no card in the slot
    SD_CARD_UNREADABLE = 2,   // a card answered, the filesystem did not mount
};

// Single shared snapshot of everything the UI and recorder consume.
// Producers (GPS task, BLE callbacks, battery poll) take the lock, update
// their fields, release. Consumers copy the whole struct under the lock.
//
// Plain data — also compiled on the host by tools/preview to render
// screen previews, so no Arduino dependencies in the struct itself.

struct RideState {
    // GPS
    bool     gpsFix = false;
    bool     everHadFix = false;   // lat/lon hold the last known position
    double   latitude = 0.0;
    double   longitude = 0.0;
    // millis() when latitude/longitude last came from a fix: tells a new fix
    // from the same one read twice, and stamps it (the segment matcher).
    uint32_t gpsFixMs = 0;
    float    altitudeM = 0.0f;
    // THE speed: what the dashboard shows, the recorder times "moving" by and
    // the phone gets. Arbitrated by speed_source::publish() from the sources
    // below — wheel sensor, then the device's GPS, then the phone — and never
    // written directly by a producer.
    float    speedKmh = 0.0f;
    uint8_t  speedSource = 0;      // speed_source::Source behind speedKmh
    // The receiver's own ground speed, 0 without a fresh fix (gps_service).
    float    gpsSpeedKmh = 0.0f;
    float    courseDeg = 0.0f;     // heading over ground, valid when moving
    uint8_t  satellites = 0;
    uint8_t  statusGpsBars = 0xFF; // UI snapshot only. 0xFF uses raw satellite count.
    bool     timeValid = false;
    time_t   utc = 0;              // unix time from GPS

    // Companion-phone live position: warm-starts the receiver and acts as a
    // fallback location (+ altitude) when the device's own GPS has no fix.
    // phoneFixMs is the device millis() at receipt (staleness check).
    bool     phoneFixValid = false;
    double   phoneLat = 0.0;
    double   phoneLon = 0.0;
    float    phoneAltM = 0.0f;
    uint32_t phoneFixMs = 0;
    // Horizontal accuracy the phone reported, in metres (0 = it didn't say).
    // The recorder will only put a phone position in the ride file if this is
    // good enough, so a cell-tower-grade fix cannot quietly become track data.
    float    phoneAccM = 0.0f;
    // The phone's own clock at that fix. Better than ours for stamping a
    // record: with no GPS lock our time comes from the RTC, which drifts.
    time_t   phoneUtc = 0;
    // Speed and direction of travel from the phone stream (phone_motion.h):
    // the phone's own values when it sent them, else derived from successive
    // fixes. speed_source::publish() uses them when neither a wheel sensor nor the
    // receiver has a fix to offer.
    float    phoneSpeedKmh = 0.0f;
    bool     phoneCourseValid = false;   // stays set: a stopped rider keeps it
    float    phoneCourseDeg = 0.0f;

    // Terrain elevation at the current position, from the DEM baked into the
    // map tiles (set by the UI task). Used for ascent/grade instead of the
    // noisy GPS-chip altitude.
    bool     mapElevationValid = false;
    float    mapElevationM = 0.0f;

    // BLE sensors (0xFF/0xFFFF = no data, matching FIT invalid values)
    uint8_t  heartRateBpm = 0xFF;
    uint16_t powerW = 0xFFFF;      // instantaneous
    uint16_t power3sW = 0xFFFF;    // 3 s rolling average (hero display)
    uint8_t  cadenceRpm = 0xFF;
    int8_t   cadenceSource = -1;  // BLE kind responsible for this reading
    bool     hrConnected = false;
    bool     powerConnected = false;
    bool     cadenceConnected = false;
    bool     phoneConnected = false;   // companion app is connected over BLE
    // millis() of the last reading from each sensor. A link can stay nominally
    // up long after the sensor has stopped talking (a power meter that sleeps,
    // or one that has rolled out of range), so "connected" is judged by DATA
    // arriving, not by the stack's opinion of the link — see ui_dashboard.
    uint32_t hrMs = 0, powerMs = 0, cadenceMs = 0;
    // Wheel speed sensor (CSC wheel data — wheel_speed.h, fed by ble_sensors).
    // wheelMoveMs: millis() of the last NEW wheel revolution — movement
    // evidence for auto-pause. wheelDataMs: millis() of the last packet with
    // wheel data at all, moving or not — the sensor is alive and a source.
    // wheelSpeedKmh is the speed at the last revolution; speed_source decays it
    // to 0 by wheelMoveMs. wheelDistM only ever grows (plausible revolutions x
    // circumference since boot); the recorder takes per-tick deltas of it.
    bool     speedSensorConnected = false;
    uint32_t wheelMoveMs = 0;
    uint32_t wheelDataMs = 0;
    float    wheelSpeedKmh = 0.0f;
    double   wheelDistM = 0.0;

    RadarState radar;

    // Ride accumulation (owned by the recorder)
    bool     recording = false;
    bool     ridePaused = false;   // auto-pause: timer frozen until movement
    double   distanceM = 0.0;
    uint32_t elapsedS = 0;
    uint32_t movingS = 0;
    float    gradePercent = 0.0f;
    bool     gradeValid = false;
    float    climbedM = 0.0f;
    // The SD card filled mid-ride: the ride keeps timing but its file stopped
    // growing. The status bar says SD FULL.
    bool     cardFull = false;

    // Loaded route progress, mirrored here (rather than read from routes::) so
    // the dashboard's ROUTE LEFT field stays renderable on the host preview
    // build, which has no routes module.
    bool     routeActive = false;
    float    routeRemainingKm = 0.0f;
    // SdCardState, mirrored the same way for the status bar's "NO SD" chip.
    uint8_t  sdCard = SD_CARD_OK;

    // Optional Qwiic sensors (aux_sensors.h). All absent-safe: baroValid and
    // compassValid stay false when the chips are not fitted, and every consumer
    // falls back to what it did before.
    bool     baroValid = false;
    float    baroAltM = 0.0f;      // barometric altitude, m
    float    pressurePa = 0.0f;
    float    baroTempC = 0.0f;     // the barometer's own die, NOT air temp
    bool     compassValid = false; // false until the magnetometer has calibrated
    float    compassDeg = 0.0f;    // magnetic heading, degrees clockwise
    bool     deviceMoving = false; // from the accelerometer, independent of GPS

    // Battery
    ble_sensors::BatteryLevels sensorBatteries;
    uint8_t  batteryPercent = 0;
    bool     charging = false;

    // Rider config (mirrored from settings so renderers stay host-safe)
    uint16_t ftpW = 250;
    int16_t  tzMin = -420;
    bool     useMiles = false;   // display units: false = km, true = miles
    bool     clock24h = true;    // status-bar clock: true = 24h, false = 12h
    // Keep unpaired sensor fields on the dashboard instead of removing them.
    bool     showOffline = false;
};

// End-of-ride stats for the summary screen (design 1g).
struct RideSummary {
    double   distanceM = 0.0;
    uint32_t movingS = 0;
    uint32_t elapsedS = 0;
    float    avgSpeedKmh = 0.0f;
    uint16_t avgPowerW = 0;        // 0 = no power data
    uint16_t normPowerW = 0;       // 0 = no power data
    uint8_t  avgHrBpm = 0;         // 0 = no HR data
    float    climbedM = 0.0f;
    time_t   startUtc = 0;
    time_t   endUtc = 0;
    int16_t  tzMin = -420;
    bool     useMiles = false;
    bool     cardFull = false;     // the SD card filled: the saved track ends early
};

// Metric <-> imperial display helpers. Host-safe (used by the preview harness
// too). Storage is always metric; these convert only at render time.
namespace units {
inline double dist(double km, bool miles)  { return miles ? km * 0.621371 : km; }
inline double distM(double m, bool miles)  { return miles ? m * 0.000621371 : m / 1000.0; }
inline double speed(double kmh, bool miles) { return miles ? kmh * 0.621371 : kmh; }
inline double elev(double m, bool miles)   { return miles ? m * 3.28084 : m; }
inline const char* distLabel(bool miles)  { return miles ? "MI" : "KM"; }
inline const char* speedLabel(bool miles) { return miles ? "MPH" : "KM/H"; }
inline const char* elevLabel(bool miles)  { return miles ? "FT" : "M"; }

// Navigation distance-to-turn: feet/miles or metres/km, switching at 1000 of
// the small unit. Used by BOTH the turn banner and the directions list — they
// showed different units when the list open-coded its own formatting.
inline void navDist(char* out, size_t len, float m, bool miles) {
    if (miles) {
        float ft = m * 3.28084f;
        if (ft >= 1000) snprintf(out, len, "%.1f mi", m * 0.000621371f);
        else            snprintf(out, len, "%d ft", (int)(ft + 0.5f));
    } else if (m >= 1000) {
        snprintf(out, len, "%.1f km", m / 1000);
    } else {
        snprintf(out, len, "%d m", (int)(m + 0.5f));
    }
}
}

#ifdef ARDUINO
#include <Arduino.h>

// Copy-out under lock; mutate under lock via with().
class SharedRideState {
public:
    void begin() { mutex_ = xSemaphoreCreateMutex(); }

    RideState snapshot() {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        RideState copy = state_;
        xSemaphoreGive(mutex_);
        return copy;
    }

    template <typename F>
    void with(F&& fn) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        fn(state_);
        xSemaphoreGive(mutex_);
    }

private:
    RideState state_;
    SemaphoreHandle_t mutex_ = nullptr;
};

extern SharedRideState g_state;
#endif
