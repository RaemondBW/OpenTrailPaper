#include <cassert>
#include <cstdio>
#include <vector>
#include "epd_compat.h"
#include "epd_pack.h"
#include "gps_bars.h"
#include "ui_render.h"

int main() {
    uint8_t levels[16];
    for (int i = 0; i < 16; ++i) levels[i] = ((15 - i) * 3 + 7) / 15;
    PanelPacker packer;
    packer.init(levels);
    for (unsigned word = 0; word < 65536; ++word) {
        const uint8_t src[] = {uint8_t(word), uint8_t(word >> 8)};
        uint8_t packed = 0, expected = 0;
        for (int p = 0; p < 4; ++p)
            expected = (expected << 2) | levels[(word >> (p * 4)) & 15];
        packer.pack(src, &packed, 1);
        assert(packed == expected);
    }

    GpsBarsFilter dots;
    assert(dots.update(true, 9, 0) == 4);
    for (int i = 1; i < 20; ++i)
        assert(dots.update(true, 9 - i % 2, i * 1000) == 4);
    assert(dots.update(true, 9, 21000) == 4);
    assert(dots.update(true, 5, UINT32_MAX - 1500) == 4);
    assert(dots.update(true, 5, 1498) == 4);
    assert(dots.update(true, 5, 1499) == 2);
    assert(dots.update(false, 5, 1500) == 0);
    assert(dots.update(true, 6, 1501) == 3);

    for (auto rotation : {EPD_ROT_PORTRAIT, EPD_ROT_LANDSCAPE,
                          EPD_ROT_INVERTED_PORTRAIT, EPD_ROT_INVERTED_LANDSCAPE}) {
        epd_set_rotation(rotation);
        const int w = epd_rotated_display_width(), h = epd_rotated_display_height();
        for (auto tone : {ui::TONE_25, ui::TONE_30, ui::TONE_33, ui::TONE_50}) {
            std::vector<uint8_t> expected(w * h / 2, 0xab), actual = expected;
            ui::fillTone({-2, -2, w + 5, h + 5}, tone, actual.data());
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const bool ink = tone == ui::TONE_25 ? !(x % 2 || y % 2)
                                   : tone == ui::TONE_30 ? (x + y) % 3 == 0
                                   : tone == ui::TONE_33 ? y % 3 == 0
                                   : (x / 2 + y / 2) % 2 == 0;
                    if (ink) epd_fill_rect({x, y, 1, 1}, ui::INK, expected.data());
                }
            assert(actual == expected);
        }
    }
    puts("Packed levels, GPS dots, all tones and all rotations passed");
}
