#pragma once
#include <stdint.h>
#include "gps_sentence_audit.h"

// GPS task only. A complete no-fix sentence is good evidence of a healthy
// UART stream too. Keep receiver health independent of satellite visibility.
class GpsSleepRecovery {
public:
    bool held() const { return holding; }
    unsigned required() const { return 4u << penalty; }

    void observe(const GpsSentenceAudit::Counts& cur, const GpsSentenceAudit::Counts& prev,
                 uint32_t ms, bool slept, uint32_t good, uint32_t bad, bool uartError) {
        const uint32_t gga = cur.gga - prev.gga, rmc = cur.rmc - prev.rmc;
        const uint32_t lostGga = cur.missingGga - prev.missingGga;
        const uint32_t lostRmc = cur.missingRmc - prev.missingRmc;
        const bool loss = (primed && (gga < 8 || rmc < 8 || cur.bad - prev.bad >= 3 ||
                           lostGga >= 2 || lostRmc >= 2)) || (bad >= 20 && bad > good);
        if (gga >= 10 && rmc >= 10) primed = true;
        if (!holding && slept && loss) {
            if (retry && penalty < 2) ++penalty;
            holding = true;
            streak = 0;
            return;
        }
        if (!holding && !retry) return;
        // Reject partial windows, gaps and UART errors, including errors
        // invisible to TinyGPS. Only real sleep tests a previously failed link.
        const bool clean = ms >= 15000 && ms <= 18000 && gga >= ms / 1000 - 1 &&
            rmc >= ms / 1000 - 1 && !bad && !uartError && cur.bad == prev.bad &&
            cur.truncated == prev.truncated && !lostGga && !lostRmc;
        const bool expectedPowerState = holding ? !slept : slept;
        if (!clean || !expectedPowerState) { streak = 0; return; }
        if (++streak < (holding ? required() : 20u)) return;
        if (holding) {
            holding = false;
            retry = true;
        } else {
            retry = false;
            penalty = 0;  // five minutes of clean sleep windows
        }
        streak = 0;
    }
private:
    bool primed = false, holding = false, retry = false;
    unsigned streak = 0, penalty = 0;
};

// Serialized by the BLE server. All elapsed times use unsigned millis deltas.
// A timeout is evidence only if this admitted connection actually saw sleep.
class PhoneSleepRecovery {
public:
    explicit PhoneSleepRecovery(bool enabled) : enabled(enabled) {}
    bool allowed() const { return enabled && !holding; }
    uint32_t cooldownMs() const { return 120000u << penalty; }
    unsigned strikes() const { return count; }
    uint32_t sleeps(uint32_t calls) const { return connected ? calls - baseline : 0; }
    void configure(bool on, uint32_t calls) {
        enabled = on;
        holding = retry = timing = false;
        count = penalty = 0;
        baseline = calls;
    }
    void admit(uint32_t calls) {
        connected = true;
        timing = false;
        baseline = calls;
    }
    void disconnect(uint32_t now, uint32_t calls, bool timeout) {
        expire(now);
        if (timeout && allowed() && sleeps(calls)) {
            if (retry || count == 2) {
                if (retry && penalty < 3) ++penalty;
                holding = true;
                count = 0;
            } else {
                drops[count++] = now;
            }
        }
        connected = timing = false;
    }
    // Called from the existing interval governor. Return true only when
    // opening a new trial. No extra timer or radio activity.
    bool service(uint32_t now, uint32_t calls, bool idle) {
        expire(now);
        if (!connected || !enabled || !idle || (!holding && !retry)) {
            timing = false;
            return false;
        }
        if (!timing) { since = now; atStart = calls; timing = true; }
        if (holding && now - since >= cooldownMs()) {
            holding = timing = false;
            retry = true;
            baseline = calls;
            return true;
        }
        if (!holding && now - since >= windowMs) {
            if (calls != atStart) { retry = false; penalty = 0; }
            timing = false;
        }
        return false;
    }
private:
    static constexpr uint32_t windowMs = 300000;
    void expire(uint32_t now) {
        while (count && now - drops[0] >= windowMs) {
            drops[0] = drops[1];
            --count;
        }
    }
    bool enabled, connected = false, holding = false, retry = false, timing = false;
    unsigned count = 0, penalty = 0;
    uint32_t drops[2] = {}, baseline = 0, since = 0, atStart = 0;
};
