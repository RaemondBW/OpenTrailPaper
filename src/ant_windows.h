#pragma once

#include <stdint.h>

// ANT ticks wrap every ~36 h. Only compare offsets within one sensor period.
// The MAC anchors next_slot to the timestamp of the first valid frame in
// each slot, doubles window on loss and resets it on the next good frame.
namespace ant_windows {
constexpr uint32_t ticksPerSec = 32768;
constexpr uint32_t scanLeadUs = 12500;  // at least one full 10 ms passive scan interval
constexpr uint32_t restartUs = 8000;    // task dispatch, modem wake and NimBLE restart
constexpr uint32_t minGapUs = 12000;    // coalesce nearby windows instead of cycling the scan
constexpr uint32_t ticksUs(uint32_t ticks) {
    return (uint64_t)ticks * 1000000 / ticksPerSec;
}

// Only the next gap is actionable. Leave the scanner on across overlapping
// windows and reconsider after each frame or miss, using the corrected phase.
struct Gap {
    bool blocked = false;
    uint32_t earliestUs = UINT32_MAX;

    void add(int32_t untilSlot, uint32_t halfWindow, uint32_t leadUs = scanLeadUs) {
        if (untilSlot <= 0) { blocked = true; return; }
        const uint32_t slotUs = ticksUs(untilSlot);
        const uint32_t windowUs = ticksUs(halfWindow);
        const uint32_t early = restartUs + (windowUs > leadUs ? windowUs : leadUs);
        if (slotUs <= early) { blocked = true; return; }
        if (slotUs - early < earliestUs) earliestUs = slotUs - early;
    }

    uint32_t idleUs(uint32_t elapsedUs = 0) const {
        if (blocked || earliestUs == UINT32_MAX || elapsedUs >= earliestUs) return 0;
        const uint32_t remaining = earliestUs - elapsedUs;
        return remaining >= minGapUs ? remaining : 0;
    }
};

// First acquire with continuous reception. After repeated losses leave the
// radio up for recovery, including the MAC's return to a learned-ID search.
struct Confidence {
    uint8_t good = 0, misses = 0;
    uint32_t previous = 0;
    bool received(uint32_t nextSlot) {
        if (good && previous == nextSlot) return false;
        previous = nextSlot;
        misses = 0;
        if (good < 3) ++good;
        return true;
    }
    void missed() {
        if (misses < 3) ++misses;
        if (misses >= 3 || good < 3) good = 0;
    }
    bool ready() const { return good >= 3; }
};
}  // namespace ant_windows
