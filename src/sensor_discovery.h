#pragma once
#include <stdint.h>

// One BLE scan hears every paired address, even on another bike. A sensor
// kind needs one live link. Remember only this outing's successful links.
class SensorDiscovery {
public:
    struct Input {
        uint32_t now;
        uint32_t paired;
        uint32_t connected;
        bool recording;
        bool navigating;
        bool longPause;
        bool moving;
        bool manual;
        bool held;
        bool pairRequest;
        bool recentActivity;
    };

    bool update(const Input& s) {
        if (s.now >= 90000) bootExpired = true;
        if (s.pairRequest) { pairing = true; pairAt = s.now; }
        if (s.now - pairAt >= 30000) pairing = false;
        const bool trip = s.recording || s.navigating;
        const bool started = (s.recording && !recording) || (trip && !onTrip);
        const uint32_t missing = s.paired & ~s.connected;
        const uint32_t lost = lastConnected & missing;
        const bool resumed = wasPaused && !s.longPause && trip;
        if (started || !trip) {
            seen = 0;
            rolled = false;
            stationary = false;
            initial = retry = 0;
        }
        if (trip) seen = (seen | s.connected) & s.paired;
        // Motion can precede the recorder clearing its pause by one tick.
        const bool firstMotion = trip && !rolled && (s.moving || resumed);
        const bool movingAgain = trip && stationary && s.moving && s.now - stoppedAt >= 120000;
        if (trip && s.moving && !s.longPause) {
            rolled = true;
            stationary = false;
        } else if (trip && rolled && !stationary) {
            stationary = true;
            stoppedAt = s.now;
        }

        // A new ride or first real movement gives slow starters a full
        // window. After that only a lost link, a return from a stop with
        // a missing ride sensor, or explicit pairing can restart a search.
        // After a dropout, stop as soon as the relevant links return.
        // The unpowered radar from another bike must not prolong a retry.
        // Retrying a dropped strap must neither cancel nor extend the
        // original window for a power meter that has yet to wake up.
        if (s.now - startedAt >= duration || s.longPause) initial = 0;
        if (s.now - retryAt >= duration || s.longPause) retry = 0;
        initial &= missing;
        retry &= missing;
        if (trip && !s.longPause) {
            if (started || firstMotion) {
                initial = missing;
                startedAt = s.now;
                retry = 0;
            } else if (lost || ((resumed || movingAgain) && (seen & missing))) {
                retry = seen & missing;
                retryAt = s.now;
            }
        }
        // With no GPS under cover, the recorder may need a wheel or
        // pedal packet to resume. A movement edge can wake the radio
        // briefly without resuming the ride on vibration alone.
        if (!s.longPause || !trip) {
            probe = cooling = false;
        } else {
            if (s.now - probeAt >= 120000) cooling = false;
            const uint32_t wanted = rolled ? (missing & seen) : missing;
            if (s.moving && !wasMoving && !cooling && wanted) {
                probeAt = s.now;
                probe = cooling = true;
            }
            if (s.now - probeAt >= 30000 || !wanted) probe = false;
        }
        wasMoving = s.moving;
        recording = s.recording;
        onTrip = trip;
        wasPaused = s.longPause;
        lastConnected = s.connected;
        if (s.held) return false;
        if (s.manual) return true;
        if (!missing) { pairing = false; return false; }
        if (pairing) return true;
        if (s.longPause) return probe;
        if (!trip) return !bootExpired || s.recentActivity;
        return (initial && inWindow(s.now - startedAt)) ||
               (retry && inWindow(s.now - retryAt));
    }

private:
    uint32_t lastConnected = 0, seen = 0, startedAt = 0, stoppedAt = 0;
    static constexpr uint32_t duration = 300000;
    static bool inWindow(uint32_t elapsed) {
        return elapsed < 60000 || elapsed % 30000 < 5000;
    }
    uint32_t initial = 0, retry = 0, retryAt = 0, pairAt = 0;
    uint32_t probeAt = 0;
    bool probe = false, cooling = false, wasMoving = false;
    bool onTrip = false, recording = false, wasPaused = false;
    bool rolled = false, stationary = false, pairing = false, bootExpired = false;
};
