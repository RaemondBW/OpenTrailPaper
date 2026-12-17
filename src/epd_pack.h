#pragma once
#include <stddef.h>
#include <stdint.h>

// epdiy stores even x in the low nibble. Painter expects the first pixel
// in bits 7:6, followed by three more pixels in decreasing significance.
struct PanelPacker {
    uint8_t pair[256];
    void init(const uint8_t* levels) {
        for (int b = 0; b < 256; ++b)
            pair[b] = (uint8_t)((levels[b & 15] << 2) | levels[b >> 4]);
    }
    void pack(const uint8_t* src, uint8_t* dst, size_t outputBytes) const {
        for (size_t i = 0; i < outputBytes; ++i)
            dst[i] = (uint8_t)((pair[src[2 * i]] << 4) | pair[src[2 * i + 1]]);
    }
};
