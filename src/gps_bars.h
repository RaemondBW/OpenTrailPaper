#pragma once
#include <stdint.h>

inline uint8_t gpsBars(bool fix, uint8_t satellites) {
    return !fix ? 0 : satellites >= 9 ? 4 : satellites >= 6 ? 3 : satellites >= 4 ? 2 : 1;
}

// Only the decorative status dots are filtered. A fix transition always wins.
struct GpsBarsFilter {
    uint8_t shown = 0, candidate = 0;
    uint32_t since = 0;
    uint8_t update(bool fix, uint8_t satellites, uint32_t now) {
        const uint8_t bars = gpsBars(fix, satellites);
        if (candidate != bars) { candidate = bars; since = now; }
        if (!bars || !shown || now - since >= 3000) shown = bars;
        return shown;
    }
};
