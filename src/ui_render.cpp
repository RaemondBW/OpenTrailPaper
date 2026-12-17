#include "gps_bars.h"
#include "ui_render.h"
#include "epd_compat.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "config.h"
#include "ride_state.h"
#include "speed_source.h"
#include "workout.h"
#include "stopwatch.h"
#include "segment_match.h"
// Faces at the design system's ACTUAL sizes. The drop's specimens are drawn 1:1
// with the panel, so its CSS px are device px — and the previously compiled
// faces were 2.1-2.4x those sizes (Impact_40 rendered a 68 px cap where the
// drop's 40 px Impact wants 29). Everything was therefore roughly double the
// intended scale, which is why captions collided and rows had to be truncated.
//
//   Arial_L   label      = drop's arialbold_14   (cap 11)
//   Arial_B   body       = drop's arialbold_20   (cap 15)
//   Impact_S  clock      = drop's impact_28      (cap 20)
//   Impact_T  row/button = drop's impact_40      (cap 29)
//   Impact_V  cell value = drop's impact_64      (cap 46)
//   Impact_H  hero       = drop's impact_128     (cap 95)
#include "vfont_faces.h"

// Where this frame's greyed-out cells are, for ui_render_dashboard_toned_rects().
static EpdRect g_tonedRects[ui_render_kMaxTonedRects];
static int g_tonedCount = 0;

static void noteToned(const EpdRect& r) {
    if (g_tonedCount < ui_render_kMaxTonedRects) g_tonedRects[g_tonedCount++] = r;
}

// Summary footer touch targets (design 1g: two 100+ px tall actions)
// BUTTON — h 96, three across the content column with a 12 px gutter:
// (492 - 2*12) / 3 = 156. Hit rects are the drawn rects here, both past the
// 88 px minimum.
// SHEET buttons: SAVE and DISCARD side by side (gap 12), RESUME full width
// beneath them (gap 20). All 96 px tall, inset on the sheet's 24 px padding.
const EpdRect kSaveButton    = {24, 700, 240, 96};
const EpdRect kDiscardButton = {276, 700, 240, 96};
const EpdRect kResumeButton  = {24, 816, 492, 96};

namespace {
constexpr const char* kSensorLabels[] = {"HR", "PWR", "CAD", "RDR", "SPD"};
static_assert(sizeof(kSensorLabels) / sizeof(*kSensorLabels) == ble_sensors::KIND_COUNT, "battery labels");

// Defined further down with the other formatters; declared here so the status
// bar and the CLOCK dashboard field share one implementation.
void formatClock(char* out, size_t len, const RideState& s);
}

namespace ui {

void text(const EpdFont* font, int x, int y, const char* str, uint8_t* fb,
          EpdFontFlags align, uint8_t color) {
    EpdFontProperties props = epd_font_properties_default();
    props.flags = align;
    props.fg_color = color >> 4;
    epd_write_string(font, str, &x, &y, fb, &props);
}

int textWidth(const EpdFont* font, const char* str) {
    EpdFontProperties props = epd_font_properties_default();
    EpdRect r = epd_get_string_rect(font, str, 0, 0, 0, &props);
    return r.width;
}

// Tracked-out label: draws characters individually with a few extra
// pixels of letterspacing, matching the design. UTF-8 aware.
// Rendered width of a tracked label. Same arithmetic as label() below, exposed
// so callers can pick a font that FITS before drawing — tracking adds 3 px per
// character, so a plain textWidth() underestimates by enough to overflow a
// half-width cell on a long caption like "MOVING TIME".
int labelWidth(const EpdFont* font, const char* str) {
    if (!font) font = &Arial_L;
    constexpr int TRACK = 3;
    char ch[8];
    int total = -TRACK;
    for (const char* p = str; *p;) {
        int len = 1;
        if (*p & 0x80) { while ((p[len] & 0xC0) == 0x80) len++; }
        memcpy(ch, p, len);
        ch[len] = 0;
        p += len;
        total += textWidth(font, ch) + TRACK;
    }
    return total < 0 ? 0 : total;
}

void label(int cx, int y, const char* str, uint8_t* fb, uint8_t color,
           const EpdFont* font) {
    if (!font) font = &Arial_L;
    constexpr int TRACK = 3;
    char ch[8];
    auto nextChar = [&](const char*& p) {
        int len = 1;
        if (*p & 0x80) {
            while ((p[len] & 0xC0) == 0x80) len++;
        }
        memcpy(ch, p, len);
        ch[len] = 0;
        p += len;
    };

    int total = -TRACK;
    for (const char* p = str; *p;) {
        nextChar(p);
        total += textWidth(font, ch) + TRACK;
    }

    int x = cx - total / 2;
    for (const char* p = str; *p;) {
        nextChar(p);
        text(font, x, y, ch, fb, EPD_DRAW_ALIGN_LEFT, color);
        x += textWidth(font, ch) + TRACK;
    }
}

void valueWithUnit(const EpdFont* valueFont, int x0, int x1, int baselineY,
                   const char* value, const char* unit, uint8_t* fb,
                   uint8_t color) {
    int vw = textWidth(valueFont, value);
    int uw = unit && unit[0] ? textWidth(&Arial_L, unit) + 10 : 0;
    int startX = x0 + ((x1 - x0) - (vw + uw)) / 2;
    if (startX < x0) startX = x0;   // never spill past the left bound / screen edge
    text(valueFont, startX, baselineY, value, fb, EPD_DRAW_ALIGN_LEFT, color);
    if (uw) {
        text(&Arial_L, startX + vw + 10, baselineY, unit, fb,
             EPD_DRAW_ALIGN_LEFT, color);
    }
}

namespace {

// Checkmark drawn with primitives (the font has no U+2713).
void check(int x, int y, uint8_t* fb, uint8_t color = 0x00) {
    for (int t = 0; t < 3; ++t) {
        epd_draw_line(x, y - 6 + t, x + 5, y - 1 + t, color, fb);
        epd_draw_line(x + 5, y - 1 + t, x + 14, y - 14 + t, color, fb);
    }
}

void batteryIcon(int rightX, int cy, uint8_t percent, bool charging,
                 uint8_t* fb, uint8_t color = 0x00) {
    const int w = 44, h = 24;
    int x = rightX - w - 6;
    EpdRect body = {x, cy - h / 2, w, h};
    epd_draw_rect(body, color, fb);
    EpdRect body2 = {x + 1, cy - h / 2 + 1, w - 2, h - 2};
    epd_draw_rect(body2, color, fb);
    EpdRect tip = {x + w, cy - 5, 5, 10};
    epd_fill_rect(tip, color, fb);
    int fillW = (w - 8) * percent / 100;
    if (fillW > 0) {
        EpdRect fill = {x + 4, cy - h / 2 + 4, fillW, h - 8};
        epd_fill_rect(fill, color, fb);
    }
    (void)charging;
}

// Small downward lightning bolt centered at (cx, cy) — the "charging" glyph.
void drawBolt(int cx, int cy, uint8_t color, uint8_t* fb) {
    epd_fill_triangle(cx + 4, cy - 9, cx - 3, cy + 2, cx + 2, cy + 1, color, fb);
    epd_fill_triangle(cx - 4, cy + 9, cx + 3, cy - 2, cx - 2, cy - 1, color, fb);
}

}  // namespace

void statusBar(const RideState& s, uint8_t* fb) {
    const int W = epd_rotated_display_width();

    // Clock from GPS time (local), 24h or 12h per the setting.
    char clock[10];
    formatClock(clock, sizeof(clock), s);
    const int clockX = 16;
    text(&Impact_S, clockX, 41, clock, fb);
    // Lay the rest of the left cluster out FROM the clock's measured width. It
    // was hardcoded at x=96, which is fine for "14:25" but not for the 12-hour
    // format: "12:45p" is a character wider and ran straight into the phone
    // glyph. Widths differ per string ("1:05a" vs "12:45p"), so measure.
    int leftX = clockX + textWidth(&Impact_S, clock) + 14;

    // Companion-app connection: a small phone glyph just after the clock (on the
    // left, out of the crowded battery cluster). Absent = not connected.
    if (s.phoneConnected) {
        const int pw = 15, ph = 26, px = leftX, py = 30 - ph / 2;
        epd_fill_rect({px, py, pw, ph}, 0x00, fb);            // phone body
        epd_fill_rect({px + 3, py + 4, pw - 6, ph - 10}, 0xFF, fb);  // screen
        epd_fill_circle(px + pw / 2, py + ph - 4, 1, 0xFF, fb);      // home dot
    }

    // GPS signal dots + sensor labels, left-anchored after the clock/phone. The
    // "GPS" text label is dropped — the dots read as signal strength and the
    // saved width keeps "· PWR" clear of the battery %.
    if (s.phoneConnected) leftX += 15 + 14;   // phone glyph width + gap
    int dotsW = 4 * 16;
    int x = leftX;
    const int bars = s.statusGpsBars == 0xFF ? gpsBars(s.gpsFix, s.satellites) : s.statusGpsBars;
    for (int i = 0; i < 4; ++i) {
        if (i < bars) epd_fill_circle(x + i * 16, 32, 5, 0x00, fb);
        else epd_draw_circle(x + i * 16, 32, 5, 0x00, fb);
    }
    x += dotsW;
    // No usable SD card: nothing is being recorded and maps/routes are off, so
    // it leads the chips — the rider should see it before setting off, not at
    // the end of the ride. Rare, so it costs nothing on a normal day.
    if (s.sdCard != SD_CARD_OK) {
        const char* label = s.sdCard == SD_CARD_UNREADABLE ? " · SD ERR" : " · NO SD";
        text(&Arial_L, x, 40, label, fb);
        x += textWidth(&Arial_L, label);
    } else if (s.recording && s.cardFull) {
        // The card filled mid-ride: the timer runs on but nothing more reaches
        // the ride file. Same place as NO SD, for the same reason.
        text(&Arial_L, x, 40, " · SD FULL", fb);
        x += textWidth(&Arial_L, " · SD FULL");
    }
    // The "· HR" / "· PWR" labels only appear when connected, so they need no
    // extra checkmark — keeping them text-only frees room for the battery %.
    if (s.hrConnected) {
        text(&Arial_L, x, 40, " · HR", fb);
        x += textWidth(&Arial_L, " · HR");
    }
    if (s.powerConnected) {
        text(&Arial_L, x, 40, " · PWR", fb);
        x += textWidth(&Arial_L, " · PWR");
    }
    // The wheel sensor, only while it is what the speed reads from — the
    // same quiet cue as the map's "PHONE GPS": a speed that is not coming
    // from GPS says so. Dropped rather than crowding the battery %.
    if (s.speedSource == speed_source::SENSOR) {
        if (x + textWidth(&Arial_L, " · SPD") < W - 132)
            text(&Arial_L, x, 40, " · SPD", fb);
        x += textWidth(&Arial_L, " · SPD");
    }
    if (s.radar.connected && !s.ridePaused) {
        const char* label = s.radar.live ? " · RDR" : " · RDR?";
        if (x + textWidth(&Arial_L, label) < W - 132)
            text(&Arial_L, x, 40, label, fb);
    }
    // Auto-pause: the frozen ride timer is the real signal, but a frozen number
    // needs a caption or it reads as a hang. Same label cluster as HR/PWR.
    if (s.ridePaused) {
        text(&Arial_L, x, 40, " · PAUSED", fb);
        x += textWidth(&Arial_L, " · PAUSED");
    }

    batteryIcon(W - 12, 30, s.batteryPercent, s.charging, fb);

    // Numeric battery level left of the icon — the fill bar alone is hard to
    // read on e-paper. Battery body left edge = (W-12) - 44 - 6 = W-62. A
    // reading of 0 means "not yet measured" (a real 0% would have shut down),
    // so show "--" rather than a bogus 0% right after boot/install.
    char pct[8];
    if (s.batteryPercent == 0) snprintf(pct, sizeof(pct), "--%%");
    else snprintf(pct, sizeof(pct), "%u%%", s.batteryPercent);
    int pctRight = W - 62 - 8;
    text(&Impact_S, pctRight, 41, pct, fb, EPD_DRAW_ALIGN_RIGHT);

    // Lightning bolt left of the % when charging.
    if (s.charging) {
        int pctLeft = pctRight - textWidth(&Impact_S, pct);
        drawBolt(pctLeft - 10, 30, 0x00, fb);
    }

    epd_fill_rect({0, STATUS_H - 3, W, 3}, 0x00, fb);
}


// --- Screentones ----------------------------------------------------------
// Tone, not grey. A mid grey inside a 1 Hz region ghosts (the driver's model
// loses lightened pixels), so anything that must read as "less than black"
// while it changes is built from 1-bit pixels instead.
void fillTone(const EpdRect& r, Tone t, uint8_t* fb) {
    for (int y = r.y; y < r.y + r.height; ++y) {
        for (int x = r.x; x < r.x + r.width; ++x) {
            bool on = false;
            switch (t) {
                // 25%: one pixel in every 2x2. This was one in every 4x4 —
                // 6.25%, four times lighter than the name says, which is why a
                // greyed-out cell barely read as greyed out at all.
                case TONE_25: on = ((x & 1) == 0) && ((y & 1) == 0); break;
                case TONE_30: on = ((x + y) % 3) == 0; break;         // 45 deg
                case TONE_50: on = ((x >> 1) + (y >> 1)) % 2 == 0; break;
                case TONE_33: on = (y % 3) == 0; break;               // scanline
            }
            if (on) epd_draw_pixel(x, y, INK, fb);
        }
    }
}

// --- CELL -----------------------------------------------------------------
// Specimen: 240 x 150, border 2, pad 16. Label top-LEFT (arialbold_14, tracked),
// value left-aligned 10 px below it in impact, unit baseline-aligned 6 px along.
// Nothing here is centred — the drop aligns the whole cell to its left padding.
// Fine-grained on purpose: the rider asked for values as large as the box
// allows, and a coarse ladder lands well under the ceiling (46 -> 69 -> 95 left
// a 60 px gap where a 66 px face would have fitted).
//
// STRICTLY DESCENDING by digit height, and it has to stay that way — the two
// things that read this ladder both assume it. valueFontIndex() returns the
// FIRST face that fits, so an out-of-order entry hands back a smaller face than
// the cell could have taken; worse, the dashboard equalises a size class by
// keeping the LARGEST INDEX any of its cells needed, which is only "the
// smallest face" if the order holds — otherwise a class renders at a face too
// big for one of its cells and the value overflows the box. Impact_H (95) sat
// ahead of Impact_C (120), so both happened at once.
// Heights: 158, 120, 95, 81, 69, 58, 46, 30, 15.
const EpdFont* const kValueLadder[VALUE_LADDER_N] = {
    &Impact_XL, &Impact_C, &Impact_H, &Impact_B, &Impact_M,
    &Impact_A,  &Impact_V, &Impact_T, &Arial_B};

// Index of the largest ladder face that fits; 3 (the smallest) if none do.
int valueFontIndex(const EpdFont* const* ladder, const char* value, int availW,
                   int availH, int unitW) {
    for (int i = 0; i < VALUE_LADDER_N; ++i) {
        if (epdc_digit_height(ladder[i]) <= availH &&
            textWidth(ladder[i], value) + unitW <= availW)
            return i;
    }
    return VALUE_LADDER_N - 1;
}

const EpdFont* const kLabelLadder[LABEL_LADDER_N] = {&ArialBold_20, &Arial_B,
                                                     &Arial_L};

void cell(const EpdRect& r, const char* labelStr, const char* value,
          const char* unit, uint8_t* fb, bool stale, const EpdFont* forced,
          const EpdFont* forcedLabel) {
    for (int b = 0; b < RULE; ++b)
        epd_draw_rect({r.x + b, r.y + b, r.width - 2 * b, r.height - 2 * b}, INK, fb);

    // NO DATA: scanline tone behind the VALUE only. Running it across the whole
    // cell (as a 10%-opacity wash does on screen) buried the label here — this
    // is 1-bit, so the tone is as black as the type sitting on it.
    // A field whose sensor is not connected is GREYED OUT: the system's dot tone
    // across the whole cell, drawn first so the caption and the no-data rule sit
    // on top of it in ink. The dot (25%, 4 px pitch) rather than the scanline —
    // the scanline is dense enough to bury a caption at this size, and the point
    // is to read as inactive, not as damaged.
    if (stale) {
        const EpdRect tone = {r.x + RULE, r.y + RULE, r.width - 2 * RULE, r.height - 2 * RULE};
        fillTone(tone, TONE_25, fb);
        noteToned(tone);
    }
    const bool toneValue = false;

    const int lx = r.x + CELL_PAD;
    const int ly = r.y + CELL_PAD + Arial_B.ascender + 6;
    // Labels step down too. "HEART RATE" at 20 pt is wider than a 240 px cell,
    // and a caption that runs into its neighbour is worse than a smaller one.
    const int labelAvail = r.width - 2 * CELL_PAD;
    const EpdFont* lf = forcedLabel;
    if (!lf) {
        lf = kLabelLadder[LABEL_LADDER_N - 1];
        for (int i = 0; i < LABEL_LADDER_N; ++i)
            if (labelWidth(kLabelLadder[i], labelStr) <= labelAvail) {
                lf = kLabelLadder[i];
                break;
            }
    }
    const int lw = labelWidth(lf, labelStr);
    label(lx + lw / 2, ly, labelStr, fb, INK, lf);

    // Value box: everything below the label, less the bottom padding.
    const int top = ly + 10;
    const int bot = r.y + r.height - CELL_PAD;
    const int avail = r.width - 2 * CELL_PAD;
    const int unitW = (unit && unit[0]) ? textWidth(&Arial_B, unit) + 4 : 0;

    // Impact_M (the sheet face) is the top step: on real glass the drop's cell
    // size read small, and a tall cell has the room for it.
    const EpdFont* vf = forced;
    if (!vf) {
        const int idx = valueFontIndex(kValueLadder, value, avail, bot - top, unitW);
        vf = kValueLadder[idx];
    }
    int vh = epdc_digit_height(vf);
    // CENTRE the value in the space below the label. The specimen hangs it off
    // the bottom padding, which is right in a 150 px cell where the number all
    // but fills the box — but wrong the moment a cell is tall (a field left
    // alone after its neighbours' sensors dropped out inherits the whole
    // panel), where it stranded the value at the very bottom under a void.
    const int baseline = top + ((bot - top) + vh) / 2;

    // The value and its unit are ONE object, centred in the cell as a pair —
    // centring the number alone would push it off-axis by half the unit's
    // width. The label stays pinned top-left; only the figure is centred.
    const int vw = textWidth(vf, value);
    const int startX = r.x + (r.width - vw - unitW) / 2;
    if (toneValue) {
        // NO DATA is drawn, not typed. A hyphen's ink is a short thin bar
        // whatever face it is set in, so "--" at the same font as its
        // neighbours still rendered a fraction of their size and read as a
        // typographic bug. A rule scaled to the digit height sits at the weight
        // the number would have had, which is what makes the cell read as
        // "no source" rather than "broken".
        const int barW = vh * 5 / 8, barH = vh / 6 < 4 ? 4 : vh / 6;
        const int gap = barW / 3;
        const int totalW = barW * 2 + gap;
        const int bx = r.x + (r.width - totalW - unitW) / 2;
        const int by = baseline - vh / 2 - barH / 2;
        epd_fill_rect({bx, by, barW, barH}, INK, fb);
        epd_fill_rect({bx + barW + gap, by, barW, barH}, INK, fb);
        if (unitW)
            text(&Arial_B, bx + totalW + 4, baseline, unit, fb,
                 EPD_DRAW_ALIGN_LEFT, INK);
    } else {
        text(vf, startX, baseline, value, fb, EPD_DRAW_ALIGN_LEFT, INK);
        if (unitW)
            text(&Arial_B, startX + vw + 4, baseline, unit, fb,
                 EPD_DRAW_ALIGN_LEFT, INK);
    }
    (void)vh;
}

}  // namespace ui

namespace {

// Impact carries NO lowercase glyphs, so any caller-supplied string set in it
// silently loses every lowercase character ("Turn left onto Valencia" drew as
// "T V S"). Uppercase before drawing; this has bitten list titles, sheet heroes
// and the nav banner in turn.
void upperCopy(char* out, size_t len, const char* in) {
    size_t n = 0;
    for (; in[n] && n < len - 1; ++n)
        out[n] = (in[n] >= 'a' && in[n] <= 'z') ? (char)(in[n] - 32) : in[n];
    out[n] = 0;
}

void formatHms(char* out, size_t len, uint32_t secs) {
    snprintf(out, len, "%lu:%02lu:%02lu", (unsigned long)(secs / 3600),
             (unsigned long)((secs / 60) % 60), (unsigned long)(secs % 60));
}

// Local time of day, 24 h or 12 h per the rider's setting. Shared by the status
// bar and the CLOCK dashboard field so the two can never disagree about the
// format — they are inches apart on the same screen.
void formatClock(char* out, size_t len, const RideState& s) {
    snprintf(out, len, "--:--");
    if (!s.timeValid) return;
    time_t local = s.utc + (time_t)s.tzMin * 60;
    struct tm tmv;
    gmtime_r(&local, &tmv);
    if (s.clock24h) {
        snprintf(out, len, "%d:%02d", tmv.tm_hour, tmv.tm_min);
    } else {
        int h = tmv.tm_hour % 12;
        if (h == 0) h = 12;
        snprintf(out, len, "%d:%02d%c", h, tmv.tm_min, tmv.tm_hour < 12 ? 'a' : 'p');
    }
}

// Both power fields drive the FTP zone bar and want the same hero treatment.
bool isPowerField(uint8_t f) { return f == DF_POWER3S || f == DF_POWER; }

// Seven FTP zone segments, filled up to the current zone. Only drawn under a
// hero-sized power cell — at grid size the segments are too fine to read.
void drawPowerZoneBar(const RideState& s, const EpdRect& cell, int y, uint8_t* fb) {
    uint16_t p = s.power3sW != 0xFFFF ? s.power3sW : s.powerW;
    int ftp = s.ftpW;
    int zone = 0;
    if (p != 0xFFFF && ftp > 0) {
        float pct = 100.0f * p / ftp;
        zone = pct < 55 ? 1 : pct < 75 ? 2 : pct < 90 ? 3 : pct < 105 ? 4
               : pct < 120 ? 5 : pct < 150 ? 6 : 7;
    }
    // Seven segments across the hero cell's inner width, on the 12 px step.
    const int barX = cell.x + ui::CELL_PAD;
    const int barW = cell.width - 2 * ui::CELL_PAD;
    const int segW = (barW - 6 * ui::HALF_STEP) / 7;
    for (int i = 0; i < 7; ++i) {
        EpdRect seg = {barX + i * (segW + ui::HALF_STEP), y, segW, 18};
        if (i < zone) epd_fill_rect(seg, 0x00, fb);
        else epd_draw_rect(seg, 0x00, fb);
    }
}

// One bordered grid cell: tracked label on top, big value below.
void cell(int x0, int y0, int x1, int y1, const char* labelStr,
          const char* value, const char* unit, uint8_t* fb) {
    int cx = (x0 + x1) / 2;
    const int labelY = y0 + 36;
    ui::label(cx, labelY, labelStr, fb);
    // Big value centered in the space between the label and the bottom-anchored
    // unit caption; the unit sits at the cell bottom. Always reserve the unit
    // slot (even when there's no unit) so the value baseline lines up across
    // cells — e.g. RIDE TIME aligns with DISTANCE beside it. The Impact_40
    // baseline sits ~half a cap-height below the target center.
    int unitTop = y1 - 28;
    int vcy = (y0 + 46 + unitTop) / 2;
    int vBaseline = vcy + 14;
    // Impact_40's glyphs are ~58 px tall; in short cells (the ride-summary grid)
    // the centered value would ride up into the label, so push the baseline down
    // until the glyph top clears it. Roomy cells (dashboard) are unaffected.
    const int kValueCapH = 58;
    int minBaseline = labelY + 8 + kValueCapH;
    if (vBaseline < minBaseline) vBaseline = minBaseline;
    ui::text(&Impact_T, cx, vBaseline, value, fb, EPD_DRAW_ALIGN_CENTER, 0x00);
    if (unit && unit[0]) {
        ui::text(&Arial_L, cx, y1 - 12, unit, fb, EPD_DRAW_ALIGN_CENTER, 0x00);
    }
}

}  // namespace

// Format one configurable field into value + unit text. Everything here reads
// something the device already measures — a BLE sensor, the recorder, the GPS,
// the map DEM — so a new field is a case here, not new plumbing.
//
// "--" for absent data rather than a zero: a rider glancing down must be able to
// tell "no heart-rate strap paired" from "heart rate is 0".
void dashFieldValue(uint8_t field, const RideState& s, char* val, size_t valCap,
                    const char** unit) {
    *unit = "";
    switch (field) {
        case DF_SPEED: {
            double v = units::speed(s.speedKmh, s.useMiles);
            snprintf(val, valCap, "%.1f", v);
            *unit = units::speedLabel(s.useMiles);
            break;
        }
        case DF_AVG_SPEED: {
            double avgKmh = s.movingS > 0
                ? (s.distanceM / 1000.0) / (s.movingS / 3600.0)
                : 0.0;
            double v = units::speed(avgKmh, s.useMiles);
            snprintf(val, valCap, "%.1f", v);
            *unit = units::speedLabel(s.useMiles);
            break;
        }
        case DF_POWER3S:
            if (s.power3sW != 0xFFFF) snprintf(val, valCap, "%u", s.power3sW);
            else snprintf(val, valCap, "--");
            *unit = "W";
            break;
        case DF_POWER:
            if (s.powerW != 0xFFFF) snprintf(val, valCap, "%u", s.powerW);
            else snprintf(val, valCap, "--");
            *unit = "W";
            break;
        case DF_HEART_RATE:
            if (s.heartRateBpm != 0xFF) snprintf(val, valCap, "%u", s.heartRateBpm);
            else snprintf(val, valCap, "--");
            *unit = "BPM";
            break;
        case DF_CADENCE:
            if (s.cadenceRpm != 0xFF) snprintf(val, valCap, "%u", s.cadenceRpm);
            else snprintf(val, valCap, "--");
            *unit = "RPM";
            break;
        case DF_DISTANCE:
            snprintf(val, valCap, "%.1f", units::distM(s.distanceM, s.useMiles));
            *unit = units::distLabel(s.useMiles);
            break;
        case DF_RIDE_TIME:   formatHms(val, valCap, s.elapsedS); break;
        case DF_MOVING_TIME: formatHms(val, valCap, s.movingS); break;
        case DF_CLIMB:
            snprintf(val, valCap, "%.0f", units::elev(s.climbedM, s.useMiles));
            *unit = units::elevLabel(s.useMiles);
            break;
        case DF_GRADE:
            if (s.gradeValid) snprintf(val, valCap, "%.1f", s.gradePercent);
            else snprintf(val, valCap, "--");
            *unit = "%";
            break;
        case DF_ALTITUDE:
            // The barometer when one is fitted, else the map DEM — and never
            // the GPS chip's altitude, which is far too noisy (see the README's
            // "Elevation without a barometer").
            //
            // These are not two rival readings: the DEM is what CALIBRATES the
            // barometer's sea-level reference (aux_sensors), so the barometric
            // number starts from the map's idea of the ground and then resolves
            // the metre-by-metre change the grid cannot — a bridge, an
            // overpass, the climb between two grid posts.
            if (s.baroValid)
                snprintf(val, valCap, "%.0f", units::elev(s.baroAltM, s.useMiles));
            else if (s.mapElevationValid)
                snprintf(val, valCap, "%.0f", units::elev(s.mapElevationM, s.useMiles));
            else snprintf(val, valCap, "--");
            *unit = units::elevLabel(s.useMiles);
            break;
        case DF_BATTERY:
            snprintf(val, valCap, "%u", s.batteryPercent);
            *unit = "%";
            break;
        case DF_SATELLITES:
            snprintf(val, valCap, "%u", s.satellites);
            break;
        case DF_CLOCK: {
            char clk[16];
            formatClock(clk, sizeof(clk), s);
            snprintf(val, valCap, "%s", clk);
            break;
        }
        case DF_ROUTE_LEFT:
            if (s.routeActive)
                snprintf(val, valCap, "%.1f", units::dist(s.routeRemainingKm, s.useMiles));
            else snprintf(val, valCap, "--");
            *unit = units::distLabel(s.useMiles);
            break;
        default:
            snprintf(val, valCap, "--");
            break;
    }
}

// HERO cell — one per screen, never two.
//
// Its own path because impact_128 is not in the shared cell ladder and needs a
// width fallback the grid cells do not: "1:47:12" at impact_128 is 684 px on a
// 540 px panel, so an unchecked hero runs straight off both edges. Falls back
// to impact_40 rather than clipping.
void heroCell(const EpdRect& r, const char* labelStr, const char* value,
              const char* unit, const RideState& s, bool zoneBar, bool isSpeed,
              bool stale, uint8_t* fb) {
    epd_draw_rect(r, ui::INK, fb);
    epd_draw_rect({r.x + 1, r.y + 1, r.width - 2, r.height - 2}, ui::INK, fb);

    // Greyed out exactly like a grid cell when its sensor is gone — the hero
    // used to skip this entirely, so a dropped-out power meter kept the biggest,
    // most authoritative number on the panel looking live. Tone first, content
    // over the top. The zone bar needs no special case: with no power it
    // computes zone 0 and draws seven empty outlines.
    if (stale) {
        const EpdRect tone = {r.x + 2, r.y + 2, r.width - 4, r.height - 4};
        fillTone(tone, ui::TONE_25, fb);
        noteToned(tone);
    }

    char buf[32];
    snprintf(buf, sizeof(buf), "%s", value);
    // impact_128 holds about three glyphs, so a hero speed keeps its decimal
    // only below 10 — "round numbers until the churn stops".
    if (isSpeed) {
        double v = strtod(value, nullptr);
        snprintf(buf, sizeof(buf), v < 10.0 ? "%.1f" : "%.0f", v);
        unit = "";
    }

    const int cx = r.x + r.width / 2;
    ui::label(cx, r.y + ui::CELL_PAD + Arial_B.ascender, labelStr, fb, ui::INK,
              &Arial_B);

    const int innerW = r.width - 2 * ui::CELL_PAD;
    const int unitW = (unit && unit[0]) ? ui::textWidth(&Arial_B, unit) + 10 : 0;
    // Largest face that fits the hero cell in both directions. Our hero cell is
    // taller than the drop's hero region (the layout is rider-configurable), so
    // impact_128 alone left it looking half-empty — step up when there is room.
    const int barH = zoneBar ? 18 + ui::STEP : 0;
    const int top = r.y + ui::CELL_PAD + Arial_B.ascender + ui::HALF_STEP;
    const int bot = r.y + r.height - ui::CELL_PAD - barH;
    static const EpdFont* const heroLadder[] = {&Impact_XL, &Impact_H, &Impact_M,
                                                &Impact_V};
    const EpdFont* vf = &Impact_V;
    for (const EpdFont* f : heroLadder) {
        if (ui::textWidth(f, buf) + unitW <= innerW &&
            epdc_digit_height(f) <= bot - top) {
            vf = f; break;
        }
    }

    const int vh = epdc_digit_height(vf);
    const int baseline = top + ((bot - top) + vh) / 2;

    const int vw = ui::textWidth(vf, buf);
    const int startX = r.x + (r.width - vw - unitW) / 2;
    ui::text(vf, startX, baseline, buf, fb, EPD_DRAW_ALIGN_LEFT, ui::INK);
    if (unitW)
        ui::text(&Arial_B, startX + vw + 10, baseline, unit, fb,
                 EPD_DRAW_ALIGN_LEFT, ui::INK);
    if (zoneBar) drawPowerZoneBar(s, r, r.y + r.height - ui::CELL_PAD - 18, fb);
}

// The WIDEST string a field can ever produce, used to choose its type size.
//
// Sizing from the live value made the type resize mid-ride: distance goes
// "0.0" -> "10.5" and ride time rolls past an hour, so the class stepped a face
// and every cell in it visibly grew or shrank. On e-paper that is also a full
// repaint of the row for no new information. Size for the worst case once and
// the number stays put for the whole ride.
const char* dashSizingHint(uint8_t field) {
    switch (field) {
        case DF_SPEED:
        case DF_AVG_SPEED:   return "88.8";
        case DF_POWER3S:
        case DF_POWER:       return "888";
        case DF_HEART_RATE:
        case DF_CADENCE:     return "888";
        case DF_DISTANCE:
        case DF_ROUTE_LEFT:  return "888.8";
        case DF_RIDE_TIME:
        case DF_MOVING_TIME: return "88:88:88";
        case DF_CLIMB:
        case DF_ALTITUDE:    return "8888";
        case DF_GRADE:       return "88.8";
        case DF_BATTERY:     return "888";
        case DF_SATELLITES:  return "88";
        case DF_CLOCK:       return "88:88";
        default:             return "888";
    }
}

// One packed row: the items sharing it, and the height share it asked for.
struct DashRow { int first, count, weight; };

// Is there a source for this field right now?
//
// Only PAIRING-level state counts. A dashboard that reflows every time a value
// goes momentarily invalid would be unreadable — and on e-paper each reflow is
// a full repaint — so this asks "is the strap paired?", not "did a packet
// arrive this second". Grade and altitude are deliberately NOT here even though
// they can read "--": their source is the map DEM, whose validity flips as you
// ride in and out of downloaded coverage, and a field that vanishes at a tile
// boundary would be worse than one showing a dash.
bool dashFieldAvailable(uint8_t field, const RideState& s) {
    switch (field) {
        case DF_POWER3S:
        case DF_POWER:       return s.powerConnected;
        case DF_HEART_RATE:  return s.hrConnected;
        // Just the flag now: cadence from a power meter's crank data sets it
        // too. The old "or powerConnected" guessed that any meter implies
        // cadence, which showed an empty CADENCE cell for meters that send no
        // crank revolutions.
        case DF_CADENCE:     return s.cadenceConnected;
        case DF_ROUTE_LEFT:  return s.routeActive;
        default:             return true;
    }
}

// A dashboard cell that adapts to the height it is given.
//
// cell() above cannot: its label, value and unit sit at FIXED offsets tuned for
// the old 256 px grid, so in a short cell the Impact_40 value grows straight
// through both. A configurable layout hands out cells from ~90 px (a row of
// `small` fields) to ~300 px, so the type has to be chosen for the box, and the
// caption and unit dropped when there is genuinely no room rather than
// overlapped. Measured cap heights, matching the constants cell() already uses.
void dashCell(int x0, int y0, int x1, int y1, const char* labelStr,
              const char* value, const char* unit, uint8_t* fb) {
    const int cx = (x0 + x1) / 2;

    // Bound the content band before laying anything out.
    //
    // The caption pins to the top of the cell and the unit to the bottom, which
    // reads correctly at anything near the natural size. It falls apart when a
    // cell is enormous: with sensors unpaired their fields are dropped and the
    // survivors can inherit the whole panel, which left a value floating in the
    // middle with its unit stranded 400 px beneath it. So a very tall cell gets
    // a natural-height band centred inside it, and the surrounding space is
    // simply left empty — deliberate air rather than stretched furniture.
    constexpr int kMaxBand = 260;
    if (y1 - y0 > kMaxBand) {
        const int mid = (y0 + y1) / 2;
        y0 = mid - kMaxBand / 2;
        y1 = mid + kMaxBand / 2;
    }
    const int h = y1 - y0;

    // Caption and unit bands, INCLUDING the air around them, scaled to the cell.
    //
    // Two failure modes to sit between. Reserving only the glyphs (the first
    // pass) drew the caption at a fixed y0+24 and the unit at y1-8, welding both
    // to the cell's rules. Reserving a fixed generous band instead then starved
    // short cells: a `small` row could no longer afford a caption at all, and a
    // battery reading "76" with no label above it says nothing.
    //
    // So the air is a fraction of the cell, clamped: tall cells get room to
    // breathe, short ones keep their caption by giving up padding rather than
    // meaning.
    const int pad = h / 12 < 6 ? 6 : (h / 12 > 14 ? 14 : h / 12);

    // Usable width. Everything below has to fit inside this, not just inside
    // the height — a long value ("1:47:12") or a long caption ("MOVING TIME")
    // in a half-width cell overflows sideways at a size the height alone would
    // happily allow, and nothing was checking for it.
    const int availW = (x1 - x0) - 20;

    auto lineH = [](const EpdFont* f) { return f->ascender - f->descender; };

    // Caption: step up to the larger face when the cell can afford it both
    // ways. A big cell with a 14 pt caption looks unfinished next to its
    // numerals.
    const EpdFont* labelFont = &Arial_L;
    if (h >= 200 && ui::labelWidth(&Arial_B, labelStr) <= availW &&
        Arial_B.ascender + pad + 40 < h) {
        labelFont = &Arial_B;
    }

    const int kLabelH = pad + labelFont->ascender;
    const int kUnitH = pad + 20;     // unit glyphs + air
    const int kLabelBase = pad + labelFont->ascender;
    const int kUnitGap = pad;        // unit baseline, up from the cell bottom

    // Drop the least important thing first when space runs out: the unit
    // (usually inferable — BPM under a heart rate), then the caption.
    const int floorH = Arial_L.ascender;
    bool showLabel = h >= kLabelH + floorH + 4;
    bool showUnit = unit && unit[0] && h >= kLabelH + floorH + kUnitH + 4;

    int top = y0 + (showLabel ? kLabelH : 0);
    int bottom = y1 - (showUnit ? kUnitH : 0);
    int valueH = bottom - top;

    // Largest face that fits the box in BOTH directions. Bitmap fonts, so this
    // is a ladder rather than a scale factor — but it is the difference between
    // a value sized for its cell and one that either wastes half of it or runs
    // out the side.
    // Largest face whose DIGITS fit the box, in both directions.
    //
    // Height is measured with epdc_digit_height (the '0' glyph's bitmap), not
    // the font's line box and not epd_get_string_rect's height — both include
    // the full ascender-to-descender band, which for Impact_40 is 103 px around
    // 58 px of actual digits. Testing against the band rejected the big face in
    // every cell under ~180 px and quietly dropped half the dashboard to 20 pt.
    // Width matters just as much: "1:47:12" at Impact_40 is 214 px and a
    // half-width cell has 250 px, so a longer value must step down or run out
    // the side — nothing was checking that at all before.
    static const EpdFont* const kLadder[] = {&Impact_V, &Impact_T, &Arial_B,
                                            &Arial_L};
    const EpdFont* valueFont = &Arial_L;
    int vH = epdc_digit_height(&Arial_L);
    for (const EpdFont* f : kLadder) {
        const int ih = epdc_digit_height(f);
        if (ih + 4 <= valueH && ui::textWidth(f, value) <= availW) {
            valueFont = f;
            vH = ih;
            break;
        }
    }

    if (showLabel) ui::label(cx, y0 + kLabelBase, labelStr, fb, 0x00, labelFont);
    // Centre the ink box. Digits (and ':' and '.') have no descender, so the
    // bottom of that box IS the baseline ui::text() wants.
    int baseline = top + (valueH + vH) / 2;
    if (baseline > bottom) baseline = bottom;
    ui::text(valueFont, cx, baseline, value, fb, EPD_DRAW_ALIGN_CENTER, 0x00);
    if (showUnit)
        ui::text(&Arial_L, cx, y1 - kUnitGap, unit, fb, EPD_DRAW_ALIGN_CENTER, 0x00);
}

// Set while laying the fields out, read by ui_render_dashboard_toned(). A
// plain file-static because only the UI task ever renders.
bool g_dashToned = false;

uint8_t dashBatteryWarning(uint8_t field, const RideState& s) {
    using namespace ble_sensors;
    const auto& levels = s.sensorBatteries;
    int kind;
    switch (field) {
        case DF_HEART_RATE: kind = KIND_HR; break;
        case DF_POWER:
        case DF_POWER3S: kind = KIND_POWER; break;
        case DF_CADENCE: kind = s.cadenceSource; break;
        case DF_SPEED:
            if (s.speedSource != speed_source::SENSOR) return 0;
            // A dedicated wheel link takes priority over a combo CSC sensor.
            kind = levels.connected & (1u << KIND_SPEED) ? KIND_SPEED : KIND_CSC;
            break;
        case DF_RADAR: kind = KIND_RADAR; break;
        case DF_SENSORS: kind = levels.lowestWarning(); break;
        default: return 0;
    }
    if (kind < 0 || kind >= KIND_COUNT || !(levels.connected & (1u << kind))) return 0;
    const uint8_t pct = levels.pct[kind];
    return pct <= BATTERY_CRITICAL ? 2 : pct <= BATTERY_LOW ? 1 : 0;
}

// A fixed 32 x 17 glyph. In narrow half cells the battery fits above even
// the longest caption. No animation or changing fill level on e-paper.
static void lowBatteryIcon(const EpdRect& r, uint8_t warning, uint8_t* fb,
                           uint8_t ink = ui::INK, int top = 9) {
    if (!warning || r.height < top + 20) return;
    const uint8_t paper = ink == ui::INK ? ui::PAPER : ui::INK;
    const int x = r.x + r.width - 44, y = r.y + top;
    epd_fill_rect({x, y, 28, 17}, ink, fb);
    epd_fill_rect({x + 28, y + 5, 4, 7}, ink, fb);
    if (warning == 1) {
        epd_fill_rect({x + 2, y + 2, 24, 13}, paper, fb);
        epd_fill_rect({x + 4, y + 4, 5, 9}, ink, fb);
    }
    const uint8_t mark = warning == 1 ? ink : paper;
    const int ex = x + (warning == 1 ? 16 : 12);
    epd_fill_rect({ex, y + 3, 4, 7}, mark, fb);
    epd_fill_rect({ex, y + 11, 4, 3}, mark, fb);
}

void ui_render_radar(const RideState& s, const EpdRect& r, uint8_t* fb) {
    const RadarState& radar = s.radar;
    const int cx = r.x + r.width / 2;
    const bool live = radar.connected && radar.live;
    const bool near = live && radar.count && radar.targets[0].distanceM < 40;
    epd_fill_rect(r, ui::PAPER, fb);
    epd_draw_rect(r, ui::INK, fb);
    epd_draw_rect({r.x + 1, r.y + 1, r.width - 2, r.height - 2}, ui::INK, fb);
    if (near) epd_fill_rect({r.x + 2, r.y + 2, r.width - 4, 72}, ui::INK, fb);
    const uint8_t ink = near ? ui::PAPER : ui::INK;
    const char* title = !radar.connected ? "OFFLINE" : !live ? "NO SIGNAL"
                         : !radar.count ? "ALL CLEAR" : near ? "CAR BACK" : "BEHIND";
    ui::label(cx, r.y + 25, title, fb, ink);
    // Beside the count so the alert never covers CAR BACK or NO SIGNAL.
    lowBatteryIcon(r, dashBatteryWarning(DF_RADAR, s), fb, ink, 40);
    char count[8];
    if (live) snprintf(count, sizeof(count), "%u", radar.count);
    else snprintf(count, sizeof(count), "--");
    ui::text(&Impact_T, cx, r.y + 63, count, fb, EPD_DRAW_ALIGN_CENTER, ink);
    epd_fill_rect({r.x, r.y + 74, r.width, 2}, ui::INK, fb);
    const int riderBottom = r.height < 600 ? 120 : 130;
    epd_fill_triangle(r.x + 32, r.y + riderBottom - 39, r.x + 19, r.y + riderBottom - 20,
                      r.x + 45, r.y + riderBottom - 20, ui::INK, fb);
    ui::text(&Arial_B, r.x + 58, r.y + riderBottom - 20, "YOU", fb);
    epd_fill_rect({r.x, r.y + riderBottom, r.width, 2}, ui::INK, fb);
    // Keep zero-distance labels below YOU and far labels above the range legend.
    const int laneTop = r.y + riderBottom + 34, laneBottom = r.y + r.height - 78;
    const int laneHeight = laneBottom - laneTop;
    epd_fill_rect({r.x + 13, laneTop, 2, laneHeight + 1}, ui::INK, fb);
    for (int i = 1; i <= 3; ++i)
        epd_fill_rect({r.x + 5, laneTop + laneHeight * i / 3, 10, 2}, ui::INK, fb);
    ui::label(cx, r.y + r.height - 17, s.useMiles ? "492 FT+" : "150 M+", fb);
    if (!live) {
        ui::label(cx, laneTop + laneHeight / 2, "CHECK", fb);
        ui::label(cx, laneTop + laneHeight / 2 + 25, "RADAR", fb);
        return;
    }
    // Marks stay at measured distance even when several cars overlap. Labels
    // are suppressed when crowded, nearest first; the header still counts all
    // tracks. Nothing is displaced to imply a distance the radar did not report.
    int labelBottom = laneTop - 31;
    for (int i = 0; i < radar.count; ++i) {
        const RadarTarget& target = radar.targets[i];
        const int d = target.distanceM < 150 ? target.distanceM : 150;
        const int y = laneTop + laneHeight * d / 150;
        const EpdRect car = {r.x + 24, y - 11, 44, 22};
        if (target.distanceM < 40) epd_fill_rect(car, ui::INK, fb);
        else {
            epd_fill_rect(car, ui::PAPER, fb);
            if (target.distanceM <= 100) ui::fillTone(car, ui::TONE_25, fb);
            epd_draw_rect(car, ui::INK, fb);
            epd_draw_rect({car.x + 1, car.y + 1, car.width - 2, car.height - 2}, ui::INK, fb);
        }
        epd_fill_rect({r.x + 13, y, 10, 2}, ui::INK, fb);
        if (y - 30 <= labelBottom) continue;
        char distance[16];
        const int value = int(units::elev(target.distanceM, s.useMiles) + 0.5);
        snprintf(distance, sizeof(distance), "%d", value);
        ui::text(&Impact_T, r.x + 116, y + 8, distance, fb, EPD_DRAW_ALIGN_CENTER);
        ui::text(&Arial_L, r.x + 116, y + 29, s.useMiles ? "ft" : "m", fb, EPD_DRAW_ALIGN_CENTER);
        labelBottom = y + 36;
    }
}

// One slot per physical BLE connection. Reserve space for 100% so a changed
// reading does not resize its neighbours. Highlight just the low labels.
static void sensorBatteryCell(const EpdRect& r, const RideState& s, uint8_t* fb) {
    const auto& levels = s.sensorBatteries;
    for (int b = 0; b < ui::RULE; ++b)
        epd_draw_rect({r.x+b, r.y+b, r.width-2*b, r.height-2*b}, ui::INK, fb);
    int slots[ble_sensors::KIND_COUNT], n = 0, lowest = 0;
    for (int k = 0; k < ble_sensors::KIND_COUNT; ++k) {
        if (!(levels.connected & (1u << k))) continue;
        if (!n || levels.pct[k] < levels.pct[lowest]) lowest = k;
        slots[n++] = k;
    }
    const int cx = r.x + r.width / 2;
    const int cols = n == 0 ? 1 : std::min(n, std::max(1, (r.width - 12) / 90));
    const int rows = n == 0 ? 1 : (n + cols - 1) / cols;
    const int header = r.height >= rows * 25 + 50 ? 36 : 0;
    if (header) {
        const auto* font = r.width >= 210 && r.height >= 130 ? &Arial_B : &Arial_L;
        const int x = r.x + ui::CELL_PAD + ui::labelWidth(font, "SENSORS") / 2;
        ui::label(x, r.y + 27, "SENSORS", fb, ui::INK, font);
        lowBatteryIcon(r, dashBatteryWarning(DF_SENSORS, s), fb);
    }
    const int h = (r.height - header - 12) / rows;
    const int w = (r.width - 12) / cols;
    if (!n || h < 25) {
        // Very short half tiles beside radar: keep the lowest level visible.
        if (r.height < 20) return;
        char line[32] = "NO SENSORS";
        const bool low = n && levels.pct[lowest] <= ble_sensors::BATTERY_LOW;
        if (n) {
            const auto pct = levels.pct[lowest];
            char extra[8] = "";
            if (n > 1) snprintf(extra, sizeof(extra), " +%d", n - 1);
            if (pct <= 100)
                snprintf(line, sizeof(line), "%s %u%%%s%s", kSensorLabels[lowest],
                         (unsigned)pct, pct <= ble_sensors::BATTERY_CRITICAL ? "!" : "", extra);
            else snprintf(line, sizeof(line), "%s --%s", kSensorLabels[lowest], extra);
        }
        if (low) epd_fill_rect({r.x + 4, r.y + 4, r.width - 8, r.height - 8}, ui::INK, fb);
        ui::text(&Arial_L, cx, r.y + (r.height + header) / 2 + 5, line, fb,
                 EPD_DRAW_ALIGN_CENTER, low ? ui::PAPER : ui::INK);
        return;
    }
    const bool stacked = h >= 70;
    const auto* font = &Arial_L;
    if (stacked) {
        for (const auto* face : ui::kValueLadder) {
            if (epdc_digit_height(face) <= h - 40 && ui::textWidth(face, "100%") <= w - 16) {
                font = face;
                break;
            }
        }
    } else if (w >= 134 && h >= 32) font = &Arial_B;
    for (int i = 0; i < n; ++i) {
        const int k = slots[i], row = i / cols, col = i % cols;
        const int x = cx + (2 * col + 1 - std::min(cols, n - row * cols)) * w / 2;
        const int y = r.y + header + 6 + row * h + h / 2;
        const uint8_t pct = levels.pct[k];
        const bool low = pct <= ble_sensors::BATTERY_LOW;
        const uint8_t fg = low ? ui::PAPER : ui::INK;
        if (low && !stacked)
            epd_fill_rect({x - w/2 + 3, y - h/2 + 2, w - 6, h - 4}, ui::INK, fb);
        char value[12] = "--";
        if (pct <= 100)
            snprintf(value, sizeof(value), "%u%%%s", (unsigned)pct,
                     pct <= ble_sensors::BATTERY_CRITICAL ? "!" : "");
        if (stacked) {
            const int height = epdc_digit_height(font);
            if (low) epd_fill_rect({x - 26, y - height/2 - 15, 52, 19}, ui::INK, fb);
            ui::label(x, y - height/2, kSensorLabels[k], fb, fg);
            ui::text(font, x, y + height/2 + 9, value, fb, EPD_DRAW_ALIGN_CENTER);
        } else {
            char line[24];
            snprintf(line, sizeof(line), "%s %s", kSensorLabels[k], value);
            ui::text(font, x, y + (font == &Arial_B ? 8 : 6), line, fb, EPD_DRAW_ALIGN_CENTER, fg);
        }
    }
}

void ui_render_dashboard(const RideState& s, bool navActive,
                         const DashLayout& layout, uint8_t* fb) {
    const int W = epd_rotated_display_width();
    const int H = epd_rotated_display_height();
    char buf[32];
    g_dashToned = false;
    g_tonedCount = 0;

    ui::statusBar(s, fb);

    // The turn banner owns the 138 px under the status bar while navigating, so
    // the fields pack into whatever is left rather than being drawn over it.
    const int top = ui::STATUS_H + (navActive ? 138 : 0);

    DashLayout src = layout.count > 0 ? layout : dashDefaultLayout();
    dashNormalizeLayout(src);

    // --- Drop fields with nothing behind them ----------------------------
    // A configured field whose sensor is not paired is REMOVED, and what is
    // left expands to fill the panel; it comes back, in its configured place,
    // the moment the sensor connects.
    //
    // The alternative shipped briefly and was wrong: a hero POWER cell with no
    // power meter quietly rendered SPEED instead. It kept the panel full, but a
    // number that changes identity is a worse lie than a missing one — the
    // caption is the only clue, and nobody reads the caption on a number they
    // check at 30 km/h.
    DashLayout L;
    int vertical = -1;
    for (int i = 0; i < src.count; ++i) {
        // Vertical tiles never disappear on disconnect: no-signal is useful
        // information and the traffic lane must not jump between layouts.
        if (src.items[i].vertical) { vertical = i; continue; }
        if (s.showOffline || dashFieldAvailable(src.items[i].field, s))
            L.items[L.count++] = src.items[i];
    }

    // Everything configured is unavailable — a fresh device with a power-only
    // layout and no sensors yet. Speed always has a source, so the panel shows
    // something rather than going blank.
    if (L.count == 0) {
        L.items[0] = {DF_SPEED, DZ_HERO, false};
        L.count = 1;
    }

    // --- Pack items into rows -------------------------------------------
    // A `half` item pairs with the NEXT item if that one is also `half`;
    // otherwise it takes the full width on its own. Note this runs AFTER the
    // filter, so a pair whose partner dropped out becomes a full-width row on
    // its own — which is the reflow the rider sees when a strap disconnects.
    // Two per row is the limit: three columns of Impact digits on a 540 px
    // panel is unreadable, and silently shrinking the font would break the
    // alignment between rows that makes the grid scannable.
    DashRow rows[DASH_MAX_ITEMS];
    int rowCount = 0;
    // Height share per size. Roughly the proportions of the original design:
    // the hero was ~3x a grid cell.
    static const int kWeight[DZ_COUNT] = {2, 3, 4, 8};
    for (int i = 0; i < L.count && rowCount < DASH_MAX_ITEMS; ) {
        int n = 1;
        if (L.items[i].half && i + 1 < L.count && L.items[i + 1].half) n = 2;
        int w = kWeight[L.items[i].size < DZ_COUNT ? L.items[i].size : DZ_MEDIUM];
        if (n == 2) {
            int w2 = kWeight[L.items[i + 1].size < DZ_COUNT ? L.items[i + 1].size
                                                            : DZ_MEDIUM];
            if (w2 > w) w = w2;   // a row is as tall as its tallest member
        }
        rows[rowCount++] = {i, n, w};
        i += n;
    }
    if (rowCount == 0) return;

    int totalWeight = 0;
    for (int r = 0; r < rowCount; ++r) totalWeight += rows[r].weight;

    // --- Lay out, then pick one face per size class, then draw --------------
    // Two passes on purpose. A cell that fits its own value independently makes
    // same-sized cells disagree: "1:47:12" is wider than "54.8", so it stepped
    // down a face and rendered visibly smaller in an identical box. The size a
    // rider CONFIGURED has to be the size they see, so every cell of a given
    // size class uses the smallest face any of them needs.
    struct Placed {
        EpdRect r;
        uint8_t field, size;
        bool hero, stale;
        char value[32];
        const char* unit;
    } placed[DASH_MAX_ITEMS];
    int placedN = 0;

    const int gutters = (rowCount - 1) * ui::GUTTER;
    const int availH = (H - top - ui::MARGIN) - gutters;
    const int gridTop = top + ui::MARGIN - ui::STEP;
    int rowHeights[DASH_MAX_ITEMS];
    int gridY = gridTop;
    for (int r = 0; r < rowCount; ++r) {
        rowHeights[r] = r == rowCount - 1 ? H - ui::MARGIN - gridY
                                          : availH * rows[r].weight / totalWeight;
        gridY += rowHeights[r] + ui::GUTTER;
    }
    // The rail spans whole rows, including their gutters. Its lower border is
    // the same border as the last adjacent numeric row, even with navigation.
    const bool bottomAligned = vertical >= 0 && src.items[vertical].bottomAligned;
    const int railHeight = dashVerticalHeight(rowHeights, rowCount, ui::GUTTER,
        vertical >= 0 ? src.items[vertical].heightPercent : 100, bottomAligned);
    const EpdRect rail = {DASH_VERTICAL_X,
        bottomAligned ? H - ui::MARGIN - railHeight : gridTop, DASH_VERTICAL_W, railHeight};
    if (vertical >= 0 && src.items[vertical].field == DF_RADAR)
        ui_render_radar(s, rail, fb);
    int y = gridTop;
    for (int r = 0; r < rowCount; ++r) {
        const int rowH = rowHeights[r];
        const DashRow& row = rows[r];
        const int contentW = vertical >= 0 && y + rowH > rail.y && y < rail.y + rail.height
                             ? DASH_VERTICAL_X - ui::GUTTER - ui::CONTENT_X : ui::CONTENT_W;
        const int halfW = (contentW - ui::GUTTER) / 2;
        for (int c = 0; c < row.count; ++c) {
            const DashItem& it = L.items[row.first + c];
            Placed& p = placed[placedN];
            p.r.y = y;
            p.r.height = rowH;
            if (row.count == 2) {
                p.r.x = c == 0 ? ui::CONTENT_X : ui::CONTENT_X + halfW + ui::GUTTER;
                p.r.width = halfW;
            } else {
                p.r.x = ui::CONTENT_X;
                p.r.width = contentW;
            }
            if (it.field == DF_SENSORS) {
                sensorBatteryCell(p.r, s, fb);
                continue;
            }
            ++placedN;
            p.field = it.field;
            p.size = it.size;
            p.hero = (it.size == DZ_HERO && row.count == 1 && rowH >= 200);
            p.unit = "";
            dashFieldValue(p.field, s, p.value, sizeof(p.value), &p.unit);
            // Grey on the SENSOR, not on the text. Keying off a "--" value meant
            // a power meter that dropped out while its last reading lingered in
            // the shared state kept rendering a live-looking number. The field
            // is inactive the moment its source is gone, whatever it last said.
            p.stale = !dashFieldAvailable(p.field, s) ||
                      (p.value[0] == '-' && p.value[1] == '-');
            if (p.stale) g_dashToned = true;
        }
        y += rowH + ui::GUTTER;
    }

    // Smallest face any cell of each (size class, width) needs.
    //
    // Keyed on WIDTH as well as size: a full-width cell and a half-width cell
    // are not "fields of a similar size", and lumping them together let a long
    // value in a narrow box ("0:00:00" in 240 px) hold down a full-width SPEED
    // cell with twice the room — which is how the biggest cell on the panel
    // ended up with the smallest type.
    int classIdx[DZ_COUNT][2];
    for (int i = 0; i < DZ_COUNT; ++i) classIdx[i][0] = classIdx[i][1] = 0;
    // ONE caption size for the whole screen. Values scale with their cell —
    // that is the hierarchy the rider configured — but captions are chrome, and
    // a "SPEED" larger than "DISTANCE" reads as emphasis nobody asked for.
    int labelIdx = 0;
    for (int i = 0; i < placedN; ++i) {
        const Placed& p = placed[i];
        if (p.hero) continue;   // the hero has its own ladder
        const int availW = p.r.width - 2 * ui::CELL_PAD;
        const int unitW = (p.unit && p.unit[0])
                              ? ui::textWidth(&Arial_B, p.unit) + 6 : 0;
        const int valH = p.r.height - ui::CELL_PAD * 2 - Arial_B.ascender
                         - ui::HALF_STEP;
        const int idx = ui::valueFontIndex(ui::kValueLadder,
                                           dashSizingHint(p.field), availW,
                                           valH, unitW);
        const int wb = (p.r.width > ui::CONTENT_W * 3 / 4) ? 1 : 0;
        if (idx > classIdx[p.size][wb]) classIdx[p.size][wb] = idx;
        // Captions equalise the same way: "GRADE" fitted the 20 pt face while
        // "ALTITUDE" did not, so two cells in one row wore different captions.
        int li = ui::LABEL_LADDER_N - 1;
        for (int k = 0; k < ui::LABEL_LADDER_N; ++k)
            if (ui::labelWidth(ui::kLabelLadder[k], dashFieldLabel(p.field))
                <= availW) { li = k; break; }
        if (li > labelIdx) labelIdx = li;
    }

    for (int i = 0; i < placedN; ++i) {
        const Placed& p = placed[i];
        if (p.hero) {
            heroCell(p.r, dashFieldLabel(p.field), p.value, p.unit, s,
                     isPowerField(p.field),
                     p.field == DF_SPEED || p.field == DF_AVG_SPEED,
                     p.stale, fb);
        } else {
            const int wb = (p.r.width > ui::CONTENT_W * 3 / 4) ? 1 : 0;
            ui::cell(p.r, dashFieldLabel(p.field), p.value, p.unit, fb, p.stale,
                     ui::kValueLadder[classIdx[p.size][wb]],
                     ui::kLabelLadder[labelIdx]);
        }
        const auto warning = dashBatteryWarning(p.field, s);
        if (warning) {
            // Share the caption line when there is room, otherwise the top
            // margin. Keep every other tile's caption and value size fixed.
            const int labelW = ui::labelWidth(ui::kLabelLadder[labelIdx], dashFieldLabel(p.field));
            const int top = p.hero ? 19 : labelW + ui::CELL_PAD + 50 <= p.r.width ? 24 : 6;
            lowBatteryIcon(p.r, warning, fb, ui::INK, top);
        }
    }
}

bool ui_render_dashboard_toned() { return g_dashToned; }

int ui_render_dashboard_toned_rects(const EpdRect** rects) {
    *rects = g_tonedRects;
    return g_tonedCount;
}

void ui_render_pairing(uint32_t code, uint8_t* fb) {
    const int W = epd_rotated_display_width();
    // A centred card over the live screen — same double-border language as the
    // zoom/volume buttons, sized so the code is readable from the cockpit.
    const EpdRect card = {24, 300, W - 48, 372};
    epd_fill_rect(card, 0xFF, fb);
    epd_draw_rect(card, 0x00, fb);
    epd_draw_rect({card.x + 2, card.y + 2, card.width - 4, card.height - 4},
                  0x00, fb);
    ui::label(W / 2, card.y + 64, "PAIR WITH PHONE", fb);
    char grouped[16];
    snprintf(grouped, sizeof(grouped), "%03lu %03lu",
             (unsigned long)(code / 1000), (unsigned long)(code % 1000));
    ui::text(&Impact_B, W / 2, card.y + 230, grouped, fb,
             EPD_DRAW_ALIGN_CENTER);
    ui::text(&Arial_B, W / 2, card.y + 316, "Enter this code on your phone",
             fb, EPD_DRAW_ALIGN_CENTER, ui::DARK);
}

// ---------------------------------------------------------------------------
// MUSIC page — phone media controls + album art.
// ---------------------------------------------------------------------------

#include "media_state.h"

// Transport row: three targets filling the footer band, all comfortably past
// TOUCH_MIN. Play/pause gets the middle and the extra width — it is the one a
// rider actually hits mid-ride.
const EpdRect kMediaPrev = {24, 780, 140, 120};
const EpdRect kMediaPlay = {176, 780, 188, 120};
const EpdRect kMediaNext = {376, 780, 140, 120};
// Volume: a vertical stepper on the right edge beside the art, drawn in the
// map's zoom-button style (same x, same 76 px double-bordered square) so it
// reads as the same control the thumb already knows. It moves the PHONE's
// system volume, so it works whatever app is playing — including the players
// iOS won't let us see the metadata of.
const EpdRect kMediaVolUp = {540 - 78, 140, 76, 76};
const EpdRect kMediaVolDown = {540 - 78, 232, 76, 76};

namespace {

// Copy `src` into `dst`, dropping whole characters until it fits `availW` in
// `font`, with an ellipsis when anything was cut. Multi-byte UTF-8 sequences
// are dropped atomically so a truncated title can't end mid-character.
void truncToWidth(const EpdFont* font, const char* src, int availW,
                  char* dst, size_t cap) {
    snprintf(dst, cap, "%s", src);
    if (ui::textWidth(font, dst) <= availW) return;
    size_t len = strlen(dst);
    while (len > 0) {
        do { --len; } while (len > 0 && (dst[len] & 0xC0) == 0x80);
        dst[len] = 0;
        if (len + 3 < cap) {
            memcpy(dst + len, "...", 4);
            if (ui::textWidth(font, dst) <= availW) return;
            dst[len] = 0;
        }
    }
}

// Solid playback glyphs built from the fill primitives, centred in `r`.
void mediaGlyph(const EpdRect& r, char kind, uint8_t* fb) {
    const int cx = r.x + r.width / 2;
    const int cy = r.y + r.height / 2;
    const int s = 22;   // glyph half-height
    switch (kind) {
        case 'p':   // play: right-pointing triangle
            epd_fill_triangle(cx - s + 4, cy - s, cx - s + 4, cy + s,
                              cx + s, cy, 0x00, fb);
            break;
        case 'u':   // pause: two bars
            epd_fill_rect({cx - s + 2, cy - s, 14, 2 * s}, 0x00, fb);
            epd_fill_rect({cx + s - 16, cy - s, 14, 2 * s}, 0x00, fb);
            break;
        case '>':   // next: triangle + bar
            epd_fill_triangle(cx - s - 2, cy - s + 6, cx - s - 2, cy + s - 6,
                              cx + s - 12, cy, 0x00, fb);
            epd_fill_rect({cx + s - 8, cy - s + 6, 10, 2 * s - 12}, 0x00, fb);
            break;
        case '<':   // prev: bar + triangle
            epd_fill_rect({cx - s - 2, cy - s + 6, 10, 2 * s - 12}, 0x00, fb);
            epd_fill_triangle(cx + s + 2, cy - s + 6, cx + s + 2, cy + s - 6,
                              cx - s + 12, cy, 0x00, fb);
            break;
    }
}

// Zoom-button twin (ui_map_draw_zoom_button): double border, heavy +/- mark.
void volButton(const EpdRect& r, bool up, uint8_t* fb) {
    epd_draw_rect(r, 0x00, fb);
    epd_draw_rect({r.x + 1, r.y + 1, r.width - 2, r.height - 2}, 0x00, fb);
    int cx = r.x + r.width / 2, cy = r.y + r.height / 2;
    epd_fill_rect({cx - 14, cy - 2, 28, 5}, 0x00, fb);
    if (up) epd_fill_rect({cx - 2, cy - 14, 5, 28}, 0x00, fb);
}

void fmtClockSec(char* out, size_t cap, int sec) {
    if (sec >= 3600) snprintf(out, cap, "%d:%02d:%02d", sec / 3600,
                              (sec / 60) % 60, sec % 60);
    else snprintf(out, cap, "%d:%02d", sec / 60, sec % 60);
}

}  // namespace

void ui_render_media(const RideState& s, const MediaState& m, uint8_t* fb) {
    g_dashToned = false;   // set below when grey art lands on the glass
    g_tonedCount = 0;
    ui::statusBar(s, fb);

    const int W = epd_rotated_display_width();

    // --- Album art -----------------------------------------------------
    // A fixed 324 px frame whatever arrives: the art centres inside it, so a
    // phone that sends 200 px art doesn't reflow the text below.
    const int frame = 324;
    const EpdRect artBox = {(W - frame) / 2, 96, frame, frame};
    epd_draw_rect(artBox, 0x00, fb);
    if (m.art && m.artW > 0 && m.artW <= frame - 4 && m.artH <= frame - 4) {
        g_dashToned = true;   // greys on the glass: entry needs the tone scrub
        const int x0 = artBox.x + (frame - m.artW) / 2;
        const int y0 = artBox.y + (frame - m.artH) / 2;
        for (int y = 0; y < m.artH; ++y) {
            const uint8_t* row = m.art + (size_t)y * m.artW;
            for (int x = 0; x < m.artW; ++x)
                if (row[x] != 0xFF)
                    epd_draw_pixel(x0 + x, y0 + y, row[x], fb);
        }
    } else {
        // No art: a record, not an empty box.
        const int cx = artBox.x + frame / 2, cy = artBox.y + frame / 2;
        epd_draw_circle(cx, cy, 104, 0x00, fb);
        epd_draw_circle(cx, cy, 103, 0x00, fb);
        epd_fill_circle(cx, cy, 34, 0x00, fb);
        epd_fill_circle(cx, cy, 12, 0xFF, fb);
    }

    // --- Track / artist / album -----------------------------------------
    char line[80];
    const int availW = ui::CONTENT_W;
    if (!m.present) {
        ui::text(&Impact_T, W / 2, 508, "NOTHING PLAYING", fb,
                 EPD_DRAW_ALIGN_CENTER);
        ui::text(&Arial_B, W / 2, 556, "Start playback on your phone", fb,
                 EPD_DRAW_ALIGN_CENTER, ui::DARK);
    } else {
        // Impact_T is subsetted to caps + digits (it exists for buttons and
        // menu rows), so the title is uppercased — ASCII only, multi-byte
        // sequences pass through untouched.
        char title[sizeof(m.title)];
        snprintf(title, sizeof(title), "%s", m.title[0] ? m.title : "UNTITLED");
        for (char* c = title; *c; ++c)
            if (*c >= 'a' && *c <= 'z') *c -= 32;
        truncToWidth(&Impact_T, title, availW, line, sizeof(line));
        ui::text(&Impact_T, W / 2, 508, line, fb, EPD_DRAW_ALIGN_CENTER);
        truncToWidth(&Arial_B, m.artist, availW, line, sizeof(line));
        ui::text(&Arial_B, W / 2, 556, line, fb, EPD_DRAW_ALIGN_CENTER);
        truncToWidth(&Arial_L, m.album, availW, line, sizeof(line));
        ui::text(&Arial_L, W / 2, 592, line, fb, EPD_DRAW_ALIGN_CENTER,
                 ui::DARK);
    }

    // --- Progress --------------------------------------------------------
    // Position advances locally between phone reports while playing, clamped
    // to the track: the phone only speaks on state changes, and a frozen bar
    // under a playing track reads as a hang.
    const EpdRect bar = {ui::CONTENT_X, 640, ui::CONTENT_W, 14};
    epd_draw_rect(bar, 0x00, fb);
    if (m.present && m.durSec > 0) {
        int pos = m.posSec;
        if (pos > m.durSec) pos = m.durSec;
        const int w = (int)((int64_t)(bar.width - 4) * pos / m.durSec);
        if (w > 0) epd_fill_rect({bar.x + 2, bar.y + 2, w, bar.height - 4},
                                 0x00, fb);
        char t[16];
        fmtClockSec(t, sizeof(t), pos);
        ui::text(&Arial_L, bar.x, 690, t, fb, EPD_DRAW_ALIGN_LEFT, ui::DARK);
        fmtClockSec(t, sizeof(t), m.durSec);
        ui::text(&Arial_L, bar.x + bar.width, 690, t, fb,
                 EPD_DRAW_ALIGN_RIGHT, ui::DARK);
    }

    // --- Transport -------------------------------------------------------
    epd_draw_rect(kMediaPrev, 0x00, fb);
    epd_draw_rect(kMediaPlay, 0x00, fb);
    epd_draw_rect(kMediaNext, 0x00, fb);
    mediaGlyph(kMediaPrev, '<', fb);
    mediaGlyph(kMediaPlay, m.playing ? 'u' : 'p', fb);
    mediaGlyph(kMediaNext, '>', fb);

    // --- Volume, zoom-style on the right edge ----------------------------
    ui::label(kMediaVolUp.x + kMediaVolUp.width / 2, kMediaVolUp.y - 12, "VOL",
              fb);
    volButton(kMediaVolUp, true, fb);
    volButton(kMediaVolDown, false, fb);
}

// Defined below with the list helpers; declared here so the sheet can clamp
// its body lines to the content column.
static void fitText(const EpdFont* font, const char* str, int maxW,
                    char* out, size_t outSize);

// Primary buttons are solid, secondary are outlined; one primary per screen.
static void sheetButton(const EpdRect& r, const char* text, bool primary,
                        uint8_t* fb) {
    if (primary) {
        epd_fill_rect(r, ui::INK, fb);
    } else {
        for (int e = 0; e < 3; ++e)   // specimen: secondary border is 3 px
            epd_draw_rect({r.x + e, r.y + e, r.width - 2 * e, r.height - 2 * e},
                          ui::INK, fb);
    }
    // Specimen sets button text in impact_40; step down only if it will not fit.
    const EpdFont* f = ui::textWidth(&Impact_T, text) <= r.width - 16
                           ? &Impact_T : &Impact_T;
    ui::text(f, r.x + r.width / 2, r.y + r.height / 2 + epdc_digit_height(f) / 2,
             text, fb, EPD_DRAW_ALIGN_CENTER, primary ? ui::PAPER : ui::INK);
}

void ui_render_summary(const RideSummary& r, uint8_t* fb, bool interrupted) {
    const int W = epd_rotated_display_width();
    const int H = epd_rotated_display_height();
    char buf[64];

    // SHEET — a MODAL over whatever screen is behind it, not a page of its own.
    // Specimen: the screen behind is scrimmed with a 2 px checker, then a
    // 520 px panel is anchored to the bottom with a 6 px top rule and 40/24/24
    // padding. The scrim is a 1-bit tone, never a grey: this sits over a live
    // screen and a mid grey would ghost.
    const int sheetY = H - 520;
    ui::fillTone({0, 0, W, sheetY}, ui::TONE_50, fb);
    epd_fill_rect({0, sheetY, W, H - sheetY}, ui::PAPER, fb);
    epd_fill_rect({0, sheetY, W, 6}, ui::INK, fb);

    const int x = ui::MARGIN;                 // sheet padding: 24 sides
    int y = sheetY + 6 + 40;                  // 6 px rule + 40 px top padding

    // Tracked label, then the hero figure with its unit set INLINE in impact —
    // the specimen reads "54.8 KM" as one line, not a value with a superscript.
    const char* title = interrupted ? "RIDE INTERRUPTED" : "END OF RIDE";
    const int lw = ui::labelWidth(&Arial_L, title);
    ui::label(x + lw / 2, y + Arial_L.ascender, title, fb);
    y += Arial_L.ascender + 8;

    snprintf(buf, sizeof(buf), "%.1f %s", units::distM(r.distanceM, r.useMiles),
             units::distLabel(r.useMiles));
    const int heroH = epdc_digit_height(&Impact_M);
    ui::text(&Impact_M, x, y + heroH, buf, fb, EPD_DRAW_ALIGN_LEFT, ui::INK);
    y += heroH + 12;

    char rideTime[16];
    snprintf(rideTime, sizeof(rideTime), "%lu:%02lu:%02lu",
             (unsigned long)(r.elapsedS / 3600),
             (unsigned long)((r.elapsedS / 60) % 60),
             (unsigned long)(r.elapsedS % 60));
    if (r.avgPowerW > 0)
        snprintf(buf, sizeof(buf), "%s ride · %.0f %s ascent · %d W avg", rideTime,
                 units::elev(r.climbedM, r.useMiles), r.useMiles ? "ft" : "m",
                 r.avgPowerW);
    else
        snprintf(buf, sizeof(buf), "%s ride · %.0f %s ascent · %d bpm", rideTime,
                 units::elev(r.climbedM, r.useMiles), r.useMiles ? "ft" : "m",
                 r.avgHrBpm);
    char line[72];
    fitText(&Arial_B, buf, W - 2 * ui::MARGIN, line, sizeof(line));
    ui::text(&Arial_B, x, y + Arial_B.ascender, line, fb, EPD_DRAW_ALIGN_LEFT,
             ui::INK);

    // SAVE still keeps the ride, up to where the card filled: say so before
    // the rider picks, not after.
    if (r.cardFull) {
        y += Arial_B.ascender + 16;
        fitText(&Arial_B, "SD card full: saved up to when it filled", W - 2 * ui::MARGIN,
                line, sizeof(line));
        ui::text(&Arial_B, x, y + Arial_B.ascender, line, fb, EPD_DRAW_ALIGN_LEFT,
                 ui::INK);
    }

    sheetButton(kSaveButton, "SAVE", true, fb);
    sheetButton(kDiscardButton, "DISCARD", false, fb);
    sheetButton(kResumeButton, interrupted ? "CONTINUE" : "RESUME", false, fb);
}

void ui_render_update_overlay(const char* phase, int pct, uint8_t* fb) {
    const int W = epd_rotated_display_width();
    const int H = epd_rotated_display_height();

    // Centered modal card.
    const int bw = W - 56, bh = 340;
    const int bx = (W - bw) / 2, by = (H - bh) / 2;
    const int innerW = bw - 16;   // text must stay inside this (with margin)
    epd_fill_rect({bx, by, bw, bh}, 0xFF, fb);
    for (int i = 0; i < 4; ++i) epd_draw_rect({bx + i, by + i, bw - 2 * i, bh - 2 * i}, 0x00, fb);

    // Pick the largest font that keeps a centered string inside the card.
    auto fitFont = [&](const char* s) -> const EpdFont* {
        return ui::textWidth(&Arial_B, s) <= innerW ? &Arial_B : &Arial_L;
    };

    // Inverted title band
    epd_fill_rect({bx, by, bw, 76}, 0x00, fb);
    ui::text(fitFont("UPDATING FIRMWARE"), W / 2, by + 50, "UPDATING FIRMWARE", fb,
             EPD_DRAW_ALIGN_CENTER, 0xFF);

    char sub[48];
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    snprintf(sub, sizeof(sub), "%s  %d%%", phase, pct);
    ui::text(fitFont(sub), W / 2, by + 138, sub, fb, EPD_DRAW_ALIGN_CENTER, 0x00);

    // Progress bar
    const int pbx = bx + 40, pby = by + 170, pbw = bw - 80, pbh = 44;
    epd_draw_rect({pbx, pby, pbw, pbh}, 0x00, fb);
    epd_draw_rect({pbx + 1, pby + 1, pbw - 2, pbh - 2}, 0x00, fb);
    int fillw = (pbw - 8) * pct / 100;
    if (fillw > 0) epd_fill_rect({pbx + 4, pby + 4, fillw, pbh - 8}, 0x00, fb);

    ui::text(&Arial_L, W / 2, by + 270, "Keep the app open and the", fb,
             EPD_DRAW_ALIGN_CENTER, 0x00);
    ui::text(&Arial_L, W / 2, by + 300, "device nearby until it finishes.", fb,
             EPD_DRAW_ALIGN_CENTER, 0x00);
}

// Copy `str` into `out`, truncating with a trailing ".." if it would exceed
// `maxW` px in `font`. UTF-8 safe (never cuts mid-character). Use for any
// variable-length text (sensor/route names, turn instructions) so it can never
// run past its bounds.
static void fitText(const EpdFont* font, const char* str, int maxW,
                    char* out, size_t outSize) {
    if (ui::textWidth(font, str) <= maxW || outSize < 4) {
        snprintf(out, outSize, "%s", str);
        return;
    }
    size_t n = strlen(str);
    while (n > 1) {
        n--;
        while (n > 0 && ((unsigned char)str[n] & 0xC0) == 0x80) n--;  // UTF-8 boundary
        snprintf(out, outSize, "%.*s..", (int)n, str);
        if (ui::textWidth(font, out) <= maxW) return;
    }
    snprintf(out, outSize, "..");
}

// LIST ROW internals, straight off the specimen: 492 x 148, padding 24/16, the
// title/subtitle block vertically centred, and a solid right-pointing triangle
// (20 wide, 28 tall) as the affordance. The block is centred as a unit — the
// specimen uses align-items:center on a flex row, not fixed baselines.
static void drawListRowText(int x, int rowY, const char* title, const char* sub,
                            uint8_t fg, uint8_t* fb) {
    // "No lowercase in impact. Ever." — the face carries no lowercase glyphs at
    // all, so a title like "Start Ride" silently drew as "S R". Uppercasing here
    // rather than at each call site means no caller can reintroduce it, and the
    // titles come from data (sensor names, route filenames) that we do not own.
    char up[48];
    size_t n = 0;
    for (const char* p = title; *p && n < sizeof(up) - 1; ++p, ++n)
        up[n] = (*p >= 'a' && *p <= 'z') ? (char)(*p - 32) : *p;
    up[n] = 0;
    title = up;

    const int titleH = epdc_digit_height(&Impact_T);
    const int gap = 8;
    const int subH = Arial_B.ascender;
    const int blockH = titleH + gap + subH;
    const int top = rowY + (ui::ROW_H - blockH) / 2;
    ui::text(&Impact_T, x, top + titleH, title, fb, EPD_DRAW_ALIGN_LEFT, fg);
    ui::text(&Arial_B, x, top + titleH + gap + subH, sub, fb,
             EPD_DRAW_ALIGN_LEFT, fg);
}

static void drawRowMarker(int rowY, uint8_t fg, uint8_t* fb) {
    const int x = ui::CONTENT_X + ui::CONTENT_W - ui::CELL_PAD - 20;
    const int cy = rowY + ui::ROW_H / 2;
    epd_fill_triangle(x, cy - 14, x, cy + 14, x + 20, cy, fg, fb);
}

// A third line in the Paired Devices tile. It sits below the chevron, so
// all five links fit at the smaller label size without truncation or paging.
static void menuSensorLevels(const MenuInfo& m, int count, int x, int y, uint8_t* fb) {
    const bool compact = count > 3;
    const EpdFont* font = compact ? &Arial_L : &Arial_B;
    for (int k = 0; k < ble_sensors::KIND_COUNT; ++k) {
        if (!(m.sensorBatteries.connected & (1u << k))) continue;
        const uint8_t pct = m.sensorBatteries.pct[k];
        char label[16];
        if (pct == ble_sensors::BATTERY_UNKNOWN)
            snprintf(label, sizeof(label), "%s --", kSensorLabels[k]);
        else
            snprintf(label, sizeof(label), "%s %u%%%s", kSensorLabels[k], (unsigned)pct,
                     pct <= ble_sensors::BATTERY_CRITICAL ? "!" : "");
        const int width = ui::textWidth(font, label);
        const bool low = pct <= ble_sensors::BATTERY_LOW;
        if (low) epd_fill_rect({x - 5, y - 14, width + 10, 28}, ui::INK, fb);
        ui::text(font, x, y + (compact ? 6 : 8), label, fb, EPD_DRAW_ALIGN_LEFT,
                 low ? ui::PAPER : ui::INK);
        x += width + (compact ? 18 : 24);
    }
}

void ui_render_menu(const MenuInfo& m, uint8_t* fb) {
    const int W = epd_rotated_display_width();
    const int H = epd_rotated_display_height();
    char sub[64];

    // Header: MENU left (inset to match the rows), battery percent right
    // No rule here: kMenuRowTop sits on the status band, whose own 3 px rule
    // is already the separator. Drawing one too made two lines with a gap.

    struct Row {
        const char* title;
        const char* subtitle;
        bool inverted;
    };

    const int ns = __builtin_popcount(m.sensorBatteries.connected);
    char startSub[64], sensorSub[64], historySub[64], settingsSub[64];
    if (m.recording) {
        const uint32_t sec = m.rideElapsedS;
        snprintf(startSub, sizeof(startSub), "%lu:%02lu:%02lu · %.1f %s",
                 (unsigned long)(sec / 3600),
                 (unsigned long)((sec / 60) % 60),
                 (unsigned long)(sec % 60),
                 units::distM(m.rideDistanceM, m.useMiles),
                 m.useMiles ? "mi" : "km");
    } else if (!m.sdOk) {
        // startRide() refuses without a card; say why the tap does nothing.
        snprintf(startSub, sizeof(startSub), "no SD card · can't record");
    } else {
        snprintf(startSub, sizeof(startSub), "%s · %d sensor%s connected",
                 m.gpsReady ? "GPS ready" : "waiting for GPS", ns,
                 ns == 1 ? "" : "s");
    }
    // Count physical links so a power meter delivering cadence appears once.
    {
        char phone[48];
        if (m.phonePaired)
            snprintf(phone, sizeof(phone), "Phone: %s",
                     m.phoneName[0] ? m.phoneName : "paired");
        else
            snprintf(phone, sizeof(phone), "No phone paired");
        snprintf(sensorSub, sizeof(sensorSub), "%s · %d sensor%s", phone, ns,
                 ns == 1 ? "" : "s");
    }
    if (m.sdOk) snprintf(historySub, sizeof(historySub), "%d ride%s on card",
                         m.rideCount, m.rideCount == 1 ? "" : "s");
    else snprintf(historySub, sizeof(historySub), "no SD card");
    snprintf(settingsSub, sizeof(settingsSub), "FTP · timezone");

    const Row rows[kMenuRowCount] = {
        {m.recording ? "Stop Ride" : "Start Ride", startSub, true},
        {"Navigate", m.routeLine, false},
        {"Paired Devices", sensorSub, false},
        {"Ride History", historySub, false},
        {"Settings", settingsSub, false},
    };

    // Same LIST row recipe as ui_render_list: 492 x 148 inset on the margin,
    // condensed_28 title over a sentence-case subtitle, 2 px rule below, and a
    // full invert for the selected row.
    const int tx = ui::CONTENT_X + ui::CELL_PAD;
    // Reserve the row marker: the specimen's 20 px triangle plus a 16 px gap.
    const int textW = ui::CONTENT_W - 2 * ui::CELL_PAD - 36;
    for (int i = 0; i < kMenuRowCount; ++i) {
        int y = kMenuRowTop + i * ui::ROW_H;
        uint8_t fg = ui::INK;
        if (rows[i].inverted) {
            // Full-bleed: a selected row is dark all the way across.
            epd_fill_rect({0, y, W, ui::ROW_H}, ui::INK, fb);
            fg = ui::PAPER;
        }
        char mt[48], ms[64];
        fitText(&Impact_T, rows[i].title, textW, mt, sizeof(mt));
        fitText(&Arial_B, rows[i].subtitle, textW, ms, sizeof(ms));
        const bool showLevels = i == 2 && ns > 0;
        drawListRowText(tx, y - (showLevels ? 18 : 0), mt, ms, fg, fb);
        if (showLevels) menuSensorLevels(m, ns, tx, y + 116, fb);
        drawRowMarker(y, fg, fb);
        if (!rows[i].inverted)
            epd_fill_rect({0, y + ui::ROW_H - ui::RULE, W, ui::RULE}, ui::INK, fb);
    }

    // Footer status line
    if (m.sdOk) {
        snprintf(sub, sizeof(sub), FIRMWARE_VERSION " · %lu MB free · %s",
                 (unsigned long)m.sdFreeMB, m.gpsReady ? "GPS lock" : "no GPS");
    } else {
        snprintf(sub, sizeof(sub), FIRMWARE_VERSION " · no SD card · %s",
                 m.gpsReady ? "GPS lock" : "no GPS");
    }
    ui::text(&Arial_L, W / 2, H - 24, sub, fb, EPD_DRAW_ALIGN_CENTER, 0x00);
}

// A turn arrow read from the instruction text: left, right, straight or
// U-turn. Drawn as a shaft plus a solid head — no glyph exists for these, and
// the system prefers a drawn mark to an icon font.
static void drawTurnArrow(int cx, int cy, const char* instruction, uint8_t fg,
                          uint8_t* fb) {
    bool left = false, right = false, uturn = false;
    for (const char* p = instruction; *p; ++p) {
        if (strncasecmp(p, "left", 4) == 0) left = true;
        if (strncasecmp(p, "right", 5) == 0) right = true;
        if (strncasecmp(p, "u-turn", 6) == 0 || strncasecmp(p, "uturn", 5) == 0)
            uturn = true;
    }
    const int t = 6;

    // Centre the SHAPE, not the shaft. A right turn draws its elbow and head
    // entirely to one side, so anchoring on the shaft left the glyph hard
    // against the text with a column of empty space on the other side — every
    // arrow appeared to hang at a different offset.
    if (left || right) {
        const int dir = left ? -1 : 1;
        const int elbow = 20, head = 14;
        // Extent runs from the shaft edge to the head tip on the turn side.
        const int lo = dir < 0 ? -(elbow + head) : -t / 2;
        const int hi = dir < 0 ? t / 2 : (elbow + head);
        const int ox = cx - (lo + hi) / 2;
        epd_fill_rect({ox - t / 2, cy - 4, t, 22}, fg, fb);              // shaft
        epd_fill_rect({dir < 0 ? ox - elbow : ox, cy - 4, elbow, t}, fg, fb);
        const int hx = ox + dir * elbow;
        epd_fill_triangle(hx, cy - 16, hx, cy + 12, hx + dir * head, cy - 2, fg, fb);
    } else if (uturn) {
        const int lo = -18, hi = 18;
        const int ox = cx - (lo + hi) / 2;
        epd_fill_rect({ox - 12, cy - 18, t, 30}, fg, fb);
        epd_fill_rect({ox - 12, cy - 18, 24, t}, fg, fb);
        epd_fill_rect({ox + 12 - t, cy - 18, t, 18}, fg, fb);
        epd_fill_triangle(ox + 12 - t - 8, cy, ox + 12 + 8, cy, ox + 12 - t / 2,
                          cy + 16, fg, fb);
    } else {
        epd_fill_rect({cx - t / 2, cy - 2, t, 22}, fg, fb);
        epd_fill_triangle(cx - 12, cy - 2, cx + 12, cy - 2, cx, cy - 20, fg, fb);
    }
}

void ui_render_list(const char* title, const ListRow* rows, int count,
                    const char* footer, uint8_t* fb, bool turnArrows,
                    bool paged) {
    const int W = epd_rotated_display_width();

    // LIST template: title in the status band, rows on the 24 px margin, one
    // 96 px BACK strip as the single exit. Rows are 148 px with a 2 px rule
    // below — the rule is chrome and is drawn once, never inside a fast region.
    // No rule here: kMenuRowTop sits on the status band, whose own 3 px rule
    // is already the separator. Drawing one too made two lines with a gap.

    const int textW = ui::CONTENT_W - 2 * ui::CELL_PAD - (turnArrows ? 64 : 36);
    for (int i = 0; i < count && i < kMenuRowCount; ++i) {
        int y = kMenuRowTop + i * ui::ROW_H;
        uint8_t fg = ui::INK;
        if (rows[i].inverted) {
            // Selected state is a full invert of the rectangle — the system's
            // one way to show state, and the only one a DU pass renders cleanly.
            // Full-bleed: a selected row is dark all the way across.
            epd_fill_rect({0, y, W, ui::ROW_H}, ui::INK, fb);
            fg = ui::PAPER;
        }
        char t[40], sub[64];
        fitText(&Impact_T, rows[i].title, textW, t, sizeof(t));
        fitText(&Arial_B, rows[i].subtitle, textW, sub, sizeof(sub));
        // Title on the row's own 24 px inset, subtitle a step below it. Two
        // faces, one voice each: condensed_28 titles, sentence-case body.
        // Text sits on the row's own padding, so an inverted row keeps an even
        // black border around its content instead of bleeding to the panel edge.
        // With arrows the text starts clear of them, and the right-edge marker
        // goes away — a row that already shows its turn does not need a second
        // affordance pointing at nothing.
        const int tx = ui::CONTENT_X + ui::CELL_PAD + (turnArrows ? 64 : 0);
        drawListRowText(tx, y, t, sub, fg, fb);
        if (turnArrows)
            drawTurnArrow(ui::CONTENT_X + ui::CELL_PAD + 24, y + ui::ROW_H / 2,
                          rows[i].title, fg, fb);
        else
            drawRowMarker(y, fg, fb);
        if (!rows[i].inverted)
            epd_fill_rect({0, y + ui::ROW_H - ui::RULE, W, ui::RULE}, ui::INK, fb);
    }
    if (count == 0) {
        // Say what is absent, never leave the field empty.
        ui::text(&Arial_B, W / 2, kMenuRowTop + 80, "Nothing found", fb,
                 EPD_DRAW_ALIGN_CENTER, ui::INK);
    }

    if (footer && footer[0]) {
        // Paged, the bottom 100 px is the pager; the line sits in the gap
        // between the last row (kMenuRowTop + 5 rows = 804) and its rule.
        ui::text(&Arial_L, W / 2, paged ? kPagerTop - 22 : kContentBottom,
                 footer, fb, EPD_DRAW_ALIGN_CENTER, ui::INK);
    }
}

namespace {
// A pager box: the tiles' 2 px border.
void pagerButton(const EpdRect& r, uint8_t* fb) {
    for (int e = 0; e < ui::RULE; ++e)
        epd_draw_rect({r.x + e, r.y + e, r.width - 2 * e, r.height - 2 * e},
                      ui::INK, fb);
}
}  // namespace

void ui_render_pager(int first, int count, int total, const char* action,
                     uint8_t* fb, bool single, bool rule) {
    const bool haveAction = action && action[0];
    const EpdRect& where = haveAction ? kPagerWhere : kPagerWhereWide;
    const int textY = kPagerY + kPagerH / 2 + epdc_digit_height(&Arial_B) / 2;
    if (haveAction) {
        pagerButton(kPagerAction, fb);
        ui::text(&Arial_B, kPagerAction.x + kPagerAction.width / 2, textY,
                 action, fb, EPD_DRAW_ALIGN_CENTER);
    }
    if (total <= 0) return;

    if (rule) epd_fill_rect({0, kPagerTop, 540, 3}, ui::INK, fb);
    pagerButton(where, fb);
    // An arrow that can't go anywhere is not drawn at all — no box, no
    // triangle — and its column stays blank, so the indicator and the action
    // button never move. On a list that fits one page neither arrow shows.
    // (The caller's tap handling already ignores a tap there.)
    const bool canUp = first > 0;
    const bool canDown = first + count < total;
    const int cy = kPagerY + kPagerH / 2;
    if (canUp) {
        pagerButton(kPagerUp, fb);
        const int cx = kPagerUp.x + kPagerUp.width / 2;
        epd_fill_triangle(cx, cy - 16, cx - 16, cy + 10, cx + 16, cy + 10, ui::INK, fb);
    }
    if (canDown) {
        pagerButton(kPagerDown, fb);
        const int cx = kPagerDown.x + kPagerDown.width / 2;
        epd_fill_triangle(cx, cy + 16, cx - 16, cy - 10, cx + 16, cy - 10, ui::INK, fb);
    }
    char buf[24];
    if (single) snprintf(buf, sizeof(buf), "%d / %d", first + 1, total);
    else snprintf(buf, sizeof(buf), "%d-%d / %d", first + 1, first + count, total);
    ui::text(&Arial_B, where.x + where.width / 2, textY, buf, fb,
             EPD_DRAW_ALIGN_CENTER);
}

// iOS-style pill switch: black filled pill with a white knob on the right
// when on; white outlined pill with a black knob on the left when off.
// SWITCH — drawn 120 x 52, no radii (the system forbids them, and the driver
// has no antialiasing to make a curve read as one anyway). State is the whole
// rectangle inverted, which is the one state cue a DU pass renders cleanly.
// The hit rect is 120 x 88; only the drawn shape is this size.
// SWITCH — 120 x 52, border 2, split into two halves; the ACTIVE half is filled
// and carries its word in reverse. Not a single filled rectangle: the specimen
// shows position, so "off" is still a legible state rather than an empty box.
void ui_settings_toggle(int x, int y, int w, int h, bool on, uint8_t* fb,
                        const char* onText, const char* offText) {
    for (int b = 0; b < ui::RULE; ++b)
        epd_draw_rect({x + b, y + b, w - 2 * b, h - 2 * b}, ui::INK, fb);
    const int half = w / 2;
    const int fx = on ? x : x + half;      // ON fills the left half, OFF the right
    epd_fill_rect({fx + ui::RULE, y + ui::RULE, half - ui::RULE,
                   h - 2 * ui::RULE}, ui::INK, fb);
    // Only the filled half is labelled — the empty half is left blank, which is
    // what makes the switch read as a position rather than two competing words.
    ui::label(fx + half / 2, y + h / 2 + 6, on ? onText : offText, fb, ui::PAPER);
}

void ui_render_settings(const SettingsInfo& si, uint8_t* fb) {
    const int W = epd_rotated_display_width();

    // No rule here: kMenuRowTop sits on the status band, whose own 3 px rule
    // is already the separator. Drawing one too made two lines with a gap.

    struct Row {
        const char* label;
        char value[16];
        bool toggle;   // switch instead of a +/- stepper
        bool on;
    } rows[kSettingsRowCount];
    snprintf(rows[0].value, sizeof(rows[0].value), "%d", si.ftpW);
    rows[0].label = "FTP";
    rows[0].toggle = false;
    int tzH = si.tzMin / 60, tzM = abs(si.tzMin % 60);
    snprintf(rows[1].value, sizeof(rows[1].value), "%+d:%02d", tzH, tzM);
    rows[1].label = "TIMEZONE";
    rows[1].toggle = false;
    // UPPERCASE: impact carries no lowercase glyphs, so "Med" drew as "M".
    static const char* BL[] = {"OFF", "LOW", "MED", "BRIGHT"};
    snprintf(rows[2].value, sizeof(rows[2].value), "%s",
             BL[si.backlight < 0 ? 0 : si.backlight > 3 ? 3 : si.backlight]);
    rows[2].label = "BACKLIGHT";
    rows[2].toggle = false;
    snprintf(rows[3].value, sizeof(rows[3].value), "%s", si.useMiles ? "Miles" : "Km");
    rows[3].label = "UNITS";
    rows[3].toggle = true;
    rows[3].on = si.useMiles;
    snprintf(rows[4].value, sizeof(rows[4].value), "%s", si.usbDrive ? "On" : "Off");
    rows[4].label = "USB DRIVE";
    rows[4].toggle = true;
    rows[4].on = si.usbDrive;
    // Keep unpaired sensor fields on the dashboard rather than dropping them.
    snprintf(rows[5].value, sizeof(rows[5].value), "%s", si.showOffline ? "On" : "Off");
    rows[5].label = "SHOW OFFLINE";
    rows[5].toggle = true;
    rows[5].on = si.showOffline;
    // The same switch the phone's Mesh tab drives, surfaced here so the radio can
    // be shut off without a phone — it is the one setting on this page that costs
    // battery continuously while it is on.
    snprintf(rows[6].value, sizeof(rows[6].value), "%s", si.meshOn ? "On" : "Off");
    rows[6].label = "MESH RADIO";
    rows[6].toggle = true;
    rows[6].on = si.meshOn;

    for (int i = 0; i < kSettingsRowCount; ++i) {
        const int y = kMenuRowTop + i * kSettingsRowH;
        const int midY = y + kSettingsRowH / 2;

        // Label: tracked uppercase arialbold_14, left-aligned on the content
        // column. label() centres, so anchor it at its own half width.
        // Specimen: the row label is arialbold_20 sentence-weight, left-aligned
        // on the 16 px padding — not a tracked 14 pt label.
        const int labelRoom = (rows[i].toggle ? settingsToggleX(i) : kSettingsMinusX)
                              - (ui::CONTENT_X + ui::CELL_PAD) - ui::HALF_STEP;
        char lab[24];
        fitText(&Arial_B, rows[i].label, labelRoom, lab, sizeof(lab));
        ui::text(&Arial_B, ui::CONTENT_X + ui::CELL_PAD, midY + 8, lab, fb,
                 EPD_DRAW_ALIGN_LEFT, ui::INK);

        if (rows[i].toggle) {
            // Switch only. The row previously showed BOTH a value ("Km") and a
            // switch reading OFF, which said the same thing twice and disagreed
            // about which way round it was. The system's switch component is a
            // label and the state, nothing else.
            // A switch reading ON/OFF beside "UNITS" says nothing — on what?
            // The two positions ARE the choice, so they carry the unit names.
            const bool isUnits = (i == kSettingsUnitsRow);
            ui_settings_toggle(settingsToggleX(i), midY - kSettingsToggleH / 2,
                           settingsToggleW(i), kSettingsToggleH, rows[i].on, fb,
                           isUnits ? "MILES" : "ON", isUnits ? "KM" : "OFF");
        } else {
            // STEPPER: 88 x 88 targets, value centred in the 88 px between them.
            // The old layout drew the value from the row centre, so "250 W" and
            // "UTC-7" ran straight through both buttons.
            for (int b = 0; b < 2; ++b) {
                const int bx = b == 0 ? kSettingsMinusX : kSettingsPlusX;
                const EpdRect r = {bx, midY - kSettingsBtn / 2, kSettingsBtn,
                                   kSettingsBtn};
                for (int e = 0; e < ui::RULE; ++e)
                    epd_draw_rect({r.x + e, r.y + e, r.width - 2 * e,
                                   r.height - 2 * e}, ui::INK, fb);
                // impact_40 weight glyphs, drawn as bars so they match the
                // face's stroke rather than sitting thin inside an 88 px box.
                const int cx = r.x + r.width / 2, cy = r.y + r.height / 2;
                epd_fill_rect({cx - 18, cy - 3, 36, 7}, ui::INK, fb);
                if (b == 1) epd_fill_rect({cx - 3, cy - 18, 7, 36}, ui::INK, fb);
            }
            const int vx = kSettingsMinusX + kSettingsBtn + kSettingsGap
                           + kSettingsValueW / 2;
            const EpdFont* vf =
                ui::textWidth(&Impact_T, rows[i].value) <= kSettingsValueW
                    ? &Impact_T : &Impact_T;
            ui::text(vf, vx, midY + epdc_digit_height(vf) / 2, rows[i].value, fb,
                     EPD_DRAW_ALIGN_CENTER, ui::INK);
        }
        epd_fill_rect({0, y + kSettingsRowH - ui::RULE, W, ui::RULE}, ui::INK, fb);
    }

    // Navigation row, drawn with the LIST recipe so it reads as the same
    // component it is on every other screen — and kept to ONE dense row. With
    // the BACK strip gone there is 174 px left at the foot of the page, but
    // stretching the row to fill it made a single tappable line as tall as two
    // settings rows, with its text stranded at the top. The page just ends
    // instead; rows are a fixed height in this system.
    const int ny = kMenuRowTop + kSettingsGpsRow * kSettingsRowH;
    ui::text(&Impact_T, ui::CONTENT_X + ui::CELL_PAD, ny + 40, "GPS DEBUG", fb);
    ui::text(&Arial_B, ui::CONTENT_X + ui::CELL_PAD, ny + 72,
             "Receiver diagnostics", fb, EPD_DRAW_ALIGN_LEFT, ui::INK);
    epd_fill_rect({0, ny + kSettingsRowH - ui::RULE, W, ui::RULE}, ui::INK, fb);
}

void ui_render_gps_debug(const GpsDebugView& g, uint8_t* fb) {
    const int W = epd_rotated_display_width();

    // No rule here: kMenuRowTop sits on the status band, whose own 3 px rule
    // is already the separator. Drawing one too made two lines with a gap.

    struct Line {
        const char* label;
        char value[40];
    } lines[16];
    int n = 0;
#define DBG_LINE(lbl, ...)                                            \
    do {                                                              \
        lines[n].label = lbl;                                         \
        snprintf(lines[n].value, sizeof(lines[n].value), __VA_ARGS__); \
        n++;                                                          \
    } while (0)

    DBG_LINE("MODULE", "%s", g.moduleDetected ? g.module : "NOT DETECTED");
    DBG_LINE("NMEA BYTES", "%lu", (unsigned long)g.chars);
    DBG_LINE("CHECKSUM", "%lu / %lu", (unsigned long)g.passedCksum,
             (unsigned long)g.failedCksum);
    DBG_LINE("WITH FIX", "%lu", (unsigned long)g.withFix);
    DBG_LINE("SATS IN VIEW", "%d", g.satsInView);
    DBG_LINE("SATS IN USE", "%d", g.satsInUse);
    if (g.bestSnr > 0) DBG_LINE("BEST SIGNAL", "%d dB-Hz", g.bestSnr);
    else DBG_LINE("BEST SIGNAL", "--");
    if (g.hdop > 0) DBG_LINE("HDOP", "%.1f", g.hdop);
    else DBG_LINE("HDOP", "--");
    if (g.locValid) {
        DBG_LINE("FIX", "yes · age %lu ms", (unsigned long)g.locAgeMs);
        DBG_LINE("LAT / LON", "%.5f  %.5f", g.lat, g.lon);
        DBG_LINE("ALT / SPEED", "%.0f %s · %.1f %s",
                 units::elev(g.altM, g.useMiles), units::elevLabel(g.useMiles),
                 units::speed(g.speedKmh, g.useMiles), units::speedLabel(g.useMiles));
    } else {
        DBG_LINE("FIX", "NO FIX");
        DBG_LINE("LAT / LON", "--");
        DBG_LINE("ALT / SPEED", "--");
    }
    if (g.hour >= 0) DBG_LINE("UTC TIME", "%02d:%02d:%02d", g.hour, g.minute,
                              g.second);
    else DBG_LINE("UTC TIME", "--");
#undef DBG_LINE

    // This page repaints every second via the fast 1-bit DU refresh, which
    // snaps any gray to white — so every mark here must be pure black.
    // Spacing is derived so all rows fit between the header and the bottom.
    // Label left, value right, on the content column — the same left/right
    // cluster the status bar uses. Tracked uppercase labels, values in the body
    // face; rules inset to 492 like every other row on the device.
    const int y0 = kMenuRowTop + ui::STEP;
    const int step = n > 0 ? (kContentBottom - ui::STEP - y0) / n : 40;
    const int lx = ui::CONTENT_X + ui::CELL_PAD;
    const int rx = ui::CONTENT_X + ui::CONTENT_W - ui::CELL_PAD;
    for (int i = 0; i < n; ++i) {
        const int y = y0 + i * step + step - ui::STEP;
        // Fit the label to whatever the value leaves — a long label and a long
        // value previously overlapped in the middle of the row.
        const int room = rx - ui::textWidth(&Arial_B, lines[i].value)
                         - ui::STEP - lx;
        char lab[32];
        fitText(&Arial_L, lines[i].label, room, lab, sizeof(lab));
        ui::label(lx + ui::labelWidth(&Arial_L, lab) / 2, y, lab, fb);
        ui::text(&Arial_B, rx, y, lines[i].value, fb, EPD_DRAW_ALIGN_RIGHT,
                 ui::INK);
        if (i > 0) epd_fill_rect({0, y0 + i * step, W, 1}, ui::INK, fb);
    }
}

// Bottom sheet: ~360 px tall, drawn over the live screen behind it.
// SHEET geometry, shared with the end-of-ride modal: a 520 px panel anchored to
// the bottom with a 6 px top rule and 24 px side padding. The buttons sit on the
// same rows the summary uses, so all three modals are the same object.
const EpdRect kPowerSheet = {0, 440, 540, 520};
const EpdRect kPowerShutdown = {24, 700, 492, 96};
const EpdRect kPowerCancel = {24, 816, 492, 96};

// Draws the shared modal shell: scrim over the live screen, bottom panel, rule.
// The end-of-ride sheet, the power dialog and the navigation prompt are ONE
// component with different words in it.
// `scrim` tones what is behind the sheet, to push it back and say the modal has
// the input. Pass false when what is behind IS the thing being decided about —
// the route preview under the NAVIGATE prompt, where a 50% checker over fine map
// lines is exactly what stops the rider recognising the route they are being
// asked to accept.
static void sheetShell(uint8_t* fb, bool scrim = true) {
    const int W = epd_rotated_display_width();
    const int H = epd_rotated_display_height();
    const int y = H - 520;
    // Scrim EVERYTHING above the sheet, status band included. This used to
    // start at STATUS_H to keep the clock and battery readable, which left the
    // band crisp over a toned screen — on the power dialog (and the POWERING
    // OFF band that shutdownDevice() paints straight over it) the device looked
    // half still-on. The end-of-ride summary already tones from y = 0; all the
    // sheets now read as the same object. The sheet's own words sit on the
    // white panel below, so nothing the modal says is under the checker.
    if (scrim) fillTone({0, 0, W, y}, ui::TONE_50, fb);
    epd_fill_rect({0, y, W, H - y}, ui::PAPER, fb);
    epd_fill_rect({0, y, W, 6}, ui::INK, fb);
}

// Title + hero line + one detail line, at the summary's sizes exactly.
// Returns the baseline of the detail line (or where it would be), so a caller
// can add a line under it: the hero steps down a size for long text, which
// moves everything below it.
static int sheetHead(const char* label, const char* hero, const char* detail,
                     uint8_t* fb) {
    const int W = epd_rotated_display_width();
    const int H = epd_rotated_display_height();
    const int x = ui::MARGIN;
    int y = (H - 520) + 6 + 40;

    const int lw = ui::labelWidth(&Arial_L, label);
    ui::label(x + lw / 2, y + Arial_L.ascender, label, fb);
    y += Arial_L.ascender + 8;

    // Impact carries no lowercase, no '_' and no '.' beyond its ASCII run, so a
    // route filename ("mission_dolores.gpx") drew as a row of blanks. Uppercase
    // it, turn separators into spaces and drop the extension — which is also
    // how a rider would read the name aloud.
    char clean[48];
    size_t n = 0;
    for (const char* p = hero; *p && n < sizeof(clean) - 1; ++p) {
        char c = *p;
        if (c == '.' && (strcasecmp(p, ".gpx") == 0)) break;
        if (c == '_' || c == '-' || c == '.') c = ' ';
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c < ' ' || c > 'Z') continue;      // outside the compiled charset
        clean[n++] = c;
    }
    clean[n] = 0;

    // Step the hero DOWN to fit rather than truncating it: a route called
    // "MISSION DOL.." tells the rider less than the same name a size smaller.
    // Descending, like every other step-down ladder here: Impact_B (81) is
    // TALLER than Impact_M (69), so listing M first stepped a name that would
    // have fitted the bigger face straight down to it.
    static const EpdFont* const heroSteps[] = {&Impact_B, &Impact_M, &Impact_T};
    const EpdFont* hf = &Impact_T;
    for (const EpdFont* f : heroSteps)
        if (ui::textWidth(f, clean) <= W - 2 * ui::MARGIN) { hf = f; break; }
    char fit[48];
    fitText(hf, clean, W - 2 * ui::MARGIN, fit, sizeof(fit));
    const int heroH = epdc_digit_height(hf);
    ui::text(hf, x, y + heroH, fit, fb, EPD_DRAW_ALIGN_LEFT, ui::INK);
    y += heroH + 12;

    if (detail && detail[0]) {
        char line[72];
        fitText(&Arial_B, detail, W - 2 * ui::MARGIN, line, sizeof(line));
        ui::text(&Arial_B, x, y + Arial_B.ascender, line, fb,
                 EPD_DRAW_ALIGN_LEFT, ui::INK);
    }
    return y + Arial_B.ascender;
}

void ui_render_power_sheet(bool recording, uint8_t* fb) {
    sheetShell(fb);
    sheetHead("POWER", "SHUT DOWN?",
              recording ? "A ride is recording — it will be saved first."
                        : "The device sleeps until you press the button.",
              fb);
    sheetButton(kPowerShutdown, "SHUT DOWN", true, fb);
    sheetButton(kPowerCancel, "CANCEL", false, fb);
}

// Same sheet, same two button rows, for the fixed-pairing unpair. Destructive
// action on the primary (filled) button, exactly where SHUT DOWN sits, so the
// confirm step reads as the one the rider already knows.
void ui_render_unpair_sheet(bool paired, const char* name, int count, uint8_t* fb) {
    sheetShell(fb);
    if (!paired) {
        sheetHead("PHONE", "NOT PAIRED",
                  "Open the OpenTrailPaper app to pair a phone.", fb);
        sheetButton(kPowerCancel, "CLOSE", false, fb);
        return;
    }
    char detail[72];
    const char* who = name && name[0] ? name : "The paired phone";
    if (count > 1)
        snprintf(detail, sizeof(detail), "%s + %d more will be forgotten.",
                 who, count - 1);
    else
        snprintf(detail, sizeof(detail), "%s will be forgotten.", who);
    const int detailBase = sheetHead("PHONE", "UNPAIR PHONE?", detail, fb);
    // A second line straight under sheetHead's detail line, same face: what
    // happens next. Placed from the detail's real baseline — a fixed offset
    // assumed the smaller hero face, and "UNPAIR PHONE?" fits the big one, so
    // this line landed on top of the phone's name.
    const int W = epd_rotated_display_width();
    char next[72];
    fitText(&Arial_B, "It disconnects now; the next phone can pair.",
            W - 2 * ui::MARGIN, next, sizeof(next));
    ui::text(&Arial_B, ui::MARGIN,
             detailBase + (Arial_B.ascender - Arial_B.descender) + 6, next, fb,
             EPD_DRAW_ALIGN_LEFT, ui::INK);
    sheetButton(kPowerShutdown, "UNPAIR", true, fb);
    sheetButton(kPowerCancel, "CANCEL", false, fb);
}

// Instant acknowledgment band for a tap that triggers seconds of work before
// the next repaint (saving a ride, powering off). Painted over whatever is on
// the glass; without it the press got no visible response and read as a
// missed tap. Same geometry as the farewell screen's band.
void ui_render_busy_band(const char* title, const char* sub, uint8_t* fb,
                         int bandY, int bandH) {
    const int W = epd_rotated_display_width();
    epd_fill_rect({0, bandY, W, bandH}, 0x00, fb);
    epd_fill_rect({0, bandY - 3, W, 3}, 0xFF, fb);
    epd_fill_rect({0, bandY + bandH, W, 3}, 0xFF, fb);
    ui::label(W / 2, bandY + bandH / 2 - 8, title, fb, 0xFF, &Arial_B);
    ui::text(&Arial_L, W / 2, bandY + bandH / 2 + 32, sub, fb,
             EPD_DRAW_ALIGN_CENTER, 0xFF);
}

void ui_render_shutdown_ack(bool savingRide, uint8_t* fb) {
    ui_render_busy_band("POWERING OFF",
                        savingRide ? "saving ride..." : "one moment...", fb);
}

static void drawAppIcon(int cx, int topY, int height, uint8_t* fb, bool halo);

void ui_render_shutdown_screen(uint8_t* fb) {
    const int W = epd_rotated_display_width();
    const int cx = W / 2;
    // The device's front door, on the way out too: mark and wordmark above the
    // band, over the map. The icon gets a white halo shell and the wordmark a
    // white outline — both sit on whatever the map drew there.
    drawAppIcon(cx, 200, 168, fb, /*halo=*/true);

    // A solid band so the text stays legible over the map backdrop behind it.
    const int bandY = 402, bandH = 116;
    epd_fill_rect({0, bandY, W, bandH}, 0x00, fb);
    epd_fill_rect({0, bandY - 3, W, 3}, 0xFF, fb);
    epd_fill_rect({0, bandY + bandH, W, 3}, 0xFF, fb);
    ui::label(cx, bandY + 50, "POWERED OFF", fb, 0xFF, &Arial_B);
    ui::text(&Arial_L, cx, bandY + 90, "press the BOOT button to wake", fb,
             EPD_DRAW_ALIGN_CENTER, 0xFF);   // white on the black band
}

// The app icon, drawn with primitives so the device and the phone show the same
// mark without carrying a bitmap. Proportions measured off
// companion-ios/.../AppIcon-1024.png: within a 290x358 shape the border is 30,
// the compass ring sits at centre (144.5, 208.5) with outer radius 86.5 and
// thickness 21, the stem is 24 wide in two segments with a notch between, and
// the heading arrow spans 75x92. All scaled from that reference here.
//
// A 264 px bitmap of the same thing cost 35 KB of flash and resampled badly on a
// 4-grey panel; this costs nothing and stays crisp at any size.
static void drawAppIcon(int cx, int topY, int height, uint8_t* fb,
                        bool halo = false) {
    const float k = (float)height / 358.0f;          // reference shape is 358 tall
    auto S = [&](float v) { return (int)(v * k + 0.5f); };
    const int W = S(290);
    const int x0 = cx - W / 2, y0 = topY;

    // Rounded rectangle, filled — no primitive for it, so a cross of two rects
    // plus four corner circles.
    auto roundRect = [&](int x, int y, int w, int h, int r, uint8_t c) {
        epd_fill_rect({x + r, y, w - 2 * r, h}, c, fb);
        epd_fill_rect({x, y + r, w, h - 2 * r}, c, fb);
        epd_fill_circle(x + r, y + r, r, c, fb);
        epd_fill_circle(x + w - 1 - r, y + r, r, c, fb);
        epd_fill_circle(x + r, y + h - 1 - r, r, c, fb);
        epd_fill_circle(x + w - 1 - r, y + h - 1 - r, r, c, fb);
    };

    const int border = S(30), radius = S(46);
    // On a busy backdrop (the farewell map) the black shell needs separation:
    // a white shell inflated by 6 px behind it reads as an outline.
    if (halo)
        roundRect(x0 - 6, y0 - 6, W + 12, S(358) + 12, radius + 6, 0xFF);
    roundRect(x0, y0, W, S(358), radius, 0x00);                     // shell
    roundRect(x0 + border, y0 + border, W - 2 * border, S(358) - 2 * border,
              radius - border > 2 ? radius - border : 2, 0xFF);     // inner face

    // Stem: two segments with a notch, joining the shell to the compass.
    const int stemW = S(24), stemX = cx - stemW / 2;
    epd_fill_rect({stemX, y0 + S(30), stemW, S(37)}, 0x00, fb);
    epd_fill_rect({stemX, y0 + S(94), stemW, S(40)}, 0x00, fb);

    // Compass ring.
    const int ringX = x0 + S(144.5f), ringY = y0 + S(208.5f);
    epd_fill_circle(ringX, ringY, S(86.5f), 0x00, fb);
    epd_fill_circle(ringX, ringY, S(65.5f), 0xFF, fb);

    // Heading arrow. The accent is orange in the app; on this panel only
    // 0x00..0x33 render at all, so it takes the mid tone — black would collapse
    // it into the ring and lose the two-tone reading.
    const int apexY = y0 + S(163), baseY = y0 + S(255), notchY = y0 + S(230);
    const int lx = x0 + S(107), rx = x0 + S(182);
    epd_fill_triangle(cx, apexY, lx, baseY, cx, notchY, 0x33, fb);
    epd_fill_triangle(cx, apexY, rx, baseY, cx, notchY, 0x33, fb);
}

// Boot progress screen. Drawn from setup() as each subsystem comes up, so the
// glass shows what the firmware is doing instead of holding the previous
// session's image for the several seconds setup() takes. That wait is worst
// exactly when something is wrong — a failing SD mount alone burns ~1.5 s in
// sdWait() timeouts — which is precisely when a blank-looking device is most
// alarming.
//
// Composition: the mark and wordmark sit on the upper third, the step list runs
// from the optical centre, and the version anchors the foot. Only 0x00 and the
// 0x22/0x33 greys are used — this panel renders 0x44 and lighter as plain white.
void ui_render_boot_screen(const char* version, const char* const* lines,
                           const int8_t* state, const char (*detail)[28],
                           const uint32_t* ms, int count, uint8_t* fb) {
    const int W = epd_rotated_display_width();
    const int H = epd_rotated_display_height();
    epd_fill_rect({0, 0, W, H}, ui::PAPER, fb);

    // Kernel-style boot log. The rider cannot fix a boot problem, but they can
    // SEE one — which step is slow, which subsystem failed, how long the card
    // took. That is worth more on a device with no console than a progress bar
    // is, and it is why the timings are on the glass rather than only in the
    // diag file.
    // Mark and wordmark first — this is still the device's front door, and the
    // log is what it is doing, not what it is. Both sized to leave the log the
    // lower two thirds.
    const int cx = W / 2;
    drawAppIcon(cx, ui::MARGIN + ui::STEP, 168, fb);
    ui::label(cx, 268, "OPEN TRAIL PAPER", fb, ui::INK, &Impact_T);
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "firmware %s · esp32-s3 · 540x960 epd", version);
    ui::text(&Arial_L, cx, 296, hdr, fb, EPD_DRAW_ALIGN_CENTER, ui::INK);

    int y = 320;
    epd_fill_rect({0, y, W, ui::RULE}, ui::INK, fb);
    y += ui::STEP + Arial_L.ascender + 6;

    const int lineH = Arial_L.ascender + 14;
    const int statusX = W - ui::MARGIN;
    for (int i = 0; i < count; ++i) {
        char stamp[16];
        snprintf(stamp, sizeof(stamp), "[%3lu.%02lu]",
                 (unsigned long)(ms[i] / 1000), (unsigned long)((ms[i] % 1000) / 10));
        ui::text(&Arial_L, ui::MARGIN, y, stamp, fb, EPD_DRAW_ALIGN_LEFT, ui::INK);

        char body[64];
        if (detail && detail[i] && detail[i][0])
            snprintf(body, sizeof(body), "%s  %s", lines[i], detail[i]);
        else
            snprintf(body, sizeof(body), "%s", lines[i]);

        // Status bracket, right-aligned: the column the eye scans.
        const char* st = state[i] == BOOT_OK ? "[ OK ]"
                       : state[i] == BOOT_FAIL ? "[FAIL]" : "[ .. ]";

        // Clamp the body to what is left before that column. A long detail used
        // to run straight under the bracket — "42 rides[ OK ]" with no gap —
        // and the status is the part that has to stay readable, because it is
        // the whole reason someone is looking at this screen.
        const int bodyX = ui::MARGIN + 82;
        const int bodyMax = statusX - ui::textWidth(&Arial_B, st) - ui::STEP - bodyX;
        char fitted[64];
        fitText(&Arial_B, body, bodyMax, fitted, sizeof(fitted));
        ui::text(&Arial_B, bodyX, y, fitted, fb, EPD_DRAW_ALIGN_LEFT, ui::INK);
        ui::text(&Arial_B, statusX, y, st, fb, EPD_DRAW_ALIGN_RIGHT, ui::INK);
        y += lineH;
    }

    // Cursor block on the line still running, so a long step reads as busy
    // rather than as a frozen list.
    if (count > 0 && state[count - 1] == BOOT_PENDING)
        epd_fill_rect({ui::MARGIN, y - Arial_L.ascender, 10, Arial_L.ascender},
                      ui::INK, fb);
}

void ui_render_nav_prompt(const char* routeName, int turns, uint8_t* fb) {
    char sub[64];
    snprintf(sub, sizeof(sub), "%d turn%s · tap START to follow it", turns,
             turns == 1 ? "" : "s");
    sheetShell(fb, /*scrim=*/false);   // the route preview must stay readable
    // The route name is the hero line here, at impact_96 like the summary's
    // distance — it was previously set at body size and unreadable at a glance.
    sheetHead("NAVIGATE", routeName, sub, fb);
    sheetButton(kPowerShutdown, "START", true, fb);
    sheetButton(kPowerCancel, "LATER", false, fb);
}

void ui_render_nav_banner(const char* instruction, float distanceM,
                          bool useMiles, uint8_t* fb) {
    const int W = epd_rotated_display_width();
    const int top = ui::STATUS_H;
    const int h = 138;
    epd_fill_rect({0, top, W, h}, 0x00, fb);   // inverted band

    // Direction arrow inferred from the instruction text.
    bool left = strstr(instruction, "left") || strstr(instruction, "Left");
    bool right = strstr(instruction, "right") || strstr(instruction, "Right");
    int ax = 60, ay = top + 60;
    if (left || right) {
        // Turn arrow: a stem that sweeps through a quarter-circle into the head,
        // so it reads like a road bending rather than a right-angled elbow.
        //
        // The curve is stamped as a run of filled circles along the arc. That
        // gives a constant stroke weight and round joins for free, and avoids
        // needing a polygon rasteriser — epdiy only offers rects, triangles and
        // circles.
        //
        // NOTE EpdRect.width is UNSIGNED. An earlier version drew the arm as
        // {ax, y, dir * 30, 8} with dir = -1 for a left turn; the width wrapped
        // to a huge value, so the arm never landed where it should and the head
        // appeared detached. Nothing here passes a signed width.
        const int dir = left ? -1 : 1;
        const int strokeW = 11;             // stroke weight
        const int r = strokeW / 2;
        const int R = 26;                   // radius of the turn
        const int arcTopY = ay + 6;         // where the stem meets the curve
        const int stemBottom = ay + 34;
        const int headLen = 18, headHalf = 15;

        // Straight stem, from the bottom up to where the curve begins.
        epd_fill_rect({ax - r, arcTopY, strokeW, stemBottom - arcTopY}, 0xFF, fb);

        // Quarter arc. Centre sits beside the stem on the side we turn toward,
        // so theta = 0 lands exactly on the stem top and theta = 90 ends
        // travelling horizontally, ready for the head.
        const int cx = ax + dir * R;
        for (int i = 0; i <= 24; ++i) {
            const float t = (float)i / 24.0f * (float)M_PI / 2.0f;
            const int px = cx - (int)lroundf(dir * R * cosf(t));
            const int py = arcTopY - (int)lroundf(R * sinf(t));
            epd_fill_circle(px, py, r, 0xFF, fb);
        }

        // Head at the end of the arc, pointing the way we turn. Its base sits ON
        // the arc's last stamp, so body and head are always joined.
        const int endX = cx, endY = arcTopY - R;
        epd_fill_triangle(endX + dir * headLen, endY,
                          endX, endY - headHalf,
                          endX, endY + headHalf, 0xFF, fb);
    } else {
        // Straight ahead: head on top of a stem, overlapping so they join.
        const int stemW = 10, headHalf = 17, headH = 20;
        epd_fill_rect({ax - stemW / 2, ay - 6, stemW, 34}, 0xFF, fb);
        epd_fill_triangle(ax, ay - 6 - headH,
                          ax - headHalf, ay - 4,
                          ax + headHalf, ay - 4, 0xFF, fb);
    }

    // Arrow and distance form the left cluster; the INSTRUCTION sits to their
    // right at the largest size that fits. It used to run full-width along the
    // bottom of the band in the 14 pt label face — the one thing the rider needs
    // to read at speed, set smaller than everything around it.
    char draw[16], d[16];
    units::navDist(draw, sizeof(draw), distanceM, useMiles);
    upperCopy(d, sizeof(d), draw);
    const int distX = 104;
    ui::text(&Impact_T, distX, top + 78, d, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);

    const int textX = distX + ui::textWidth(&Impact_T, d) + 28;
    const int textW = W - textX - ui::MARGIN;

    // Two lines if one will not do: a turn instruction is a phrase, and
    // shrinking it to a single line costs more legibility than wrapping does.
    char instrU[80];
    upperCopy(instrU, sizeof(instrU), instruction);

    // Prefer the LARGEST face that fits in at most two lines, not the largest
    // that fits on one. Choosing by single-line fit dropped a turn instruction
    // to the 14 pt label face while a 40 pt one would have fitted across two —
    // and this is the single most important string on the screen.
    auto wrapAt = [&](const EpdFont* f, const char* t, char* a, size_t an,
                      char* b, size_t bn) -> bool {
        const size_t n = strlen(t);
        if (ui::textWidth(f, t) <= textW) { snprintf(a, an, "%s", t); b[0] = 0; return true; }
        size_t cut = 0;
        for (size_t i = 0; i < n; ++i) {
            char probe[96];
            if (i + 1 >= sizeof(probe)) break;
            memcpy(probe, t, i + 1);
            probe[i + 1] = 0;
            if (ui::textWidth(f, probe) > textW) break;
            if (t[i] == ' ') cut = i;
        }
        if (!cut) return false;                       // no break point that fits
        snprintf(a, an, "%.*s", (int)cut, t);
        snprintf(b, bn, "%s", t + cut + 1);
        return ui::textWidth(f, b) <= textW;          // tail must fit too
    };

    static const EpdFont* const steps[] = {&Impact_T, &Arial_B, &Arial_L};
    const EpdFont* f = &Arial_L;
    char l1[96] = "", l2[96] = "";
    for (const EpdFont* c : steps) {
        const char* t = (c == &Impact_T) ? instrU : instruction;
        char a[96], b[96];
        if (wrapAt(c, t, a, sizeof(a), b, sizeof(b))) {
            f = c;
            snprintf(l1, sizeof(l1), "%s", a);
            snprintf(l2, sizeof(l2), "%s", b);
            break;
        }
    }
    if (!l1[0]) fitText(f, instruction, textW, l1, sizeof(l1));

    if (l2[0]) {
        ui::text(f, textX, top + 58, l1, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);
        ui::text(f, textX, top + 108, l2, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);
    } else {
        ui::text(f, textX, top + 82, l1, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);
    }
}

void ui_render_pause_banner(uint8_t* fb) {
    // Same inverted band, in the same place, as the turn banner — the rider
    // already knows that band means "the device is telling you something".
    // Deliberately STATIC: an earlier version showed the paused duration
    // counting up, which forced a panel refresh every second of a stop. The
    // frame differ (shadowFb in ui_dashboard) drops identical frames, so a
    // banner with nothing ticking lets a paused screen coast at ~one refresh
    // a minute (the status-bar clock) instead of sixty.
    const int W = epd_rotated_display_width();
    const int top = ui::STATUS_H;
    epd_fill_rect({0, top, W, 138}, 0x00, fb);

    // Pause glyph: two bars, sized to read at a glance from the saddle.
    const int ax = 60, ay = top + 66;
    epd_fill_rect({ax - 19, ay - 24, 14, 48}, 0xFF, fb);
    epd_fill_rect({ax + 5, ay - 24, 14, 48}, 0xFF, fb);

    const int textX = 104;
    ui::text(&Impact_T, textX, top + 78, "AUTO-PAUSED", fb,
             EPD_DRAW_ALIGN_LEFT, 0xFF);
    // The band is tappable (resumes the ride and restarts the sensor hunt) —
    // say so, or the only rider who finds out is the one who taps by accident.
    ui::text(&Arial_L, textX, top + 116, "TAP TO RESUME", fb,
             EPD_DRAW_ALIGN_LEFT, 0xFF);
}

void ui_render_mesh_notice(const char* from, const char* channel,
                           const char* text, uint8_t* fb) {
    // The band the rider already reads as "the device is telling you
    // something" (turn, pause). Static while it is up, so it costs one paint
    // arriving and one leaving.
    const int W = epd_rotated_display_width();
    const int top = ui::STATUS_H;
    epd_fill_rect({0, top, W, 138}, 0x00, fb);

    // Speech bubble: a rounded body and a tail, white on the band.
    const int bx = 36, by = top + 40, bw = 48, bh = 34, r = 8;
    epd_fill_rect({bx + r, by, bw - 2 * r, bh}, 0xFF, fb);
    epd_fill_rect({bx, by + r, bw, bh - 2 * r}, 0xFF, fb);
    epd_fill_circle(bx + r, by + r, r, 0xFF, fb);
    epd_fill_circle(bx + bw - r - 1, by + r, r, 0xFF, fb);
    epd_fill_circle(bx + r, by + bh - r - 1, r, 0xFF, fb);
    epd_fill_circle(bx + bw - r - 1, by + bh - r - 1, r, 0xFF, fb);
    epd_fill_triangle(bx + 10, by + bh - 1, bx + 24, by + bh - 1, bx + 8,
                      by + bh + 14, 0xFF, fb);

    const int textX = 104;
    const int textW = W - textX - ui::MARGIN;

    char head[80], fromU[40], chanU[16], line[96];
    upperCopy(fromU, sizeof(fromU), from);
    upperCopy(chanU, sizeof(chanU), channel);
    snprintf(head, sizeof(head), "%s · %s", fromU, chanU);
    fitText(&Arial_L, head, textW, line, sizeof(line));
    ui::text(&Arial_L, textX, top + 34, line, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);

    // The message: first line breaks at the last space that fits, the rest
    // is fitted (with an ellipsis) onto the second.
    char l1[96] = "", l2[96] = "";
    const size_t n = strlen(text);
    if (ui::textWidth(&Arial_B, text) <= textW) {
        snprintf(l1, sizeof(l1), "%s", text);
    } else {
        size_t cut = 0, fit = 0;
        for (size_t i = 0; i < n && i + 1 < sizeof(l1); ++i) {
            char probe[96];
            memcpy(probe, text, i + 1);
            probe[i + 1] = 0;
            if (ui::textWidth(&Arial_B, probe) > textW) break;
            fit = i + 1;
            if (text[i] == ' ') cut = i;
        }
        if (!cut) cut = fit;                       // one long word: hard break
        // Never split a UTF-8 sequence across the two lines.
        while (cut > 0 && ((uint8_t)text[cut] & 0xC0) == 0x80) cut--;
        snprintf(l1, sizeof(l1), "%.*s", (int)cut, text);
        const char* rest = text + cut;
        while (*rest == ' ') rest++;
        fitText(&Arial_B, rest, textW, l2, sizeof(l2));
    }
    ui::text(&Arial_B, textX, top + 80, l1, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);
    if (l2[0])
        ui::text(&Arial_B, textX, top + 120, l2, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);
}

// --- Workout page ------------------------------------------------------------
// The Zwift-style trainer view, in e-paper terms: the current 3 s power huge,
// the target under it, a full-width ADD/EASE banner that flips to inverse video
// when the rider is out of the band (the panel's strongest possible signal),
// and the whole workout's profile as a strip with elapsed time shaded. All
// tones are INK/DARK/LIGHT — nibbles 4+ read as white on this glass.

// Touch targets, exported for ui_dashboard's hit-testing. From the Claude
// Design "Workout View" frames: the prev/next BLOCK strips are themselves the
// navigation (tap the block you want and it starts), and the footer holds
// only pause and the full-session list. The list screen pages eight 88 px
// rows at a time with the shared pager footer (ui_render_pager).
const EpdRect kWorkoutRedo = {24, 754, 240, 104};        // <- redo prev block
const EpdRect kWorkoutStartNext = {276, 754, 240, 104};  // start next block ->
const EpdRect kWorkoutPause = {24, 868, 240, 80};
const EpdRect kWorkoutAll = {276, 868, 240, 80};
// The list's row band: rows are 88 px starting here (see workoutListRow).
const int kWorkoutRowTop = 143, kWorkoutRowH = 88, kWorkoutRowsPerPage = 8;

namespace {

// The design's three block states are TONE, not colour: done is hatched,
// now is solid, upcoming is dotted. Both textures stay legible at the
// panel's 1-bit end of the tone range.
void hatchRect(const EpdRect& r, uint8_t* fb) {
    for (int y = 0; y < r.height; ++y)
        for (int x = (6 - ((r.x + r.y + y) % 6)) % 6; x < r.width; x += 6)
            epd_draw_pixel(r.x + x, r.y + y, ui::INK, fb);
}
void dotRect(const EpdRect& r, uint8_t* fb) {
    for (int y = (4 - (r.y % 4)) % 4; y < r.height; y += 4)
        for (int x = (4 - (r.x % 4)) % 4; x < r.width; x += 4)
            epd_draw_pixel(r.x + x, r.y + y, ui::INK, fb);
}

uint16_t workoutBlockWatts(const WorkoutSeg& s) {
    return (uint16_t)(((int)s.startW + (int)s.endW) / 2);
}

// A block's display name is its zone's — ERG files carry no titles.
void workoutBlockTitle(const WorkoutSeg& s, uint16_t ftp, char* zone,
                       size_t zcap, char* name, size_t ncap) {
    int z = workoutZone(workoutBlockWatts(s), ftp);
    snprintf(zone, zcap, z ? "Z%d" : "--", z);
    snprintf(name, ncap, "%s", z ? workoutZoneName(z) : "BLOCK");
}

void workoutFmt(char* out, size_t cap, uint32_t sec) {
    snprintf(out, cap, "%lu:%02lu", (unsigned long)(sec / 60),
             (unsigned long)(sec % 60));
}

}  // namespace

void ui_render_workout(const RideState& s, const WorkoutView& v, uint8_t* fb) {
    ui::statusBar(s, fb);
    char buf[64], zone[8], name[24];

    if (!v.loaded) {
        ui::text(&Impact_T, 270, 400, "NO WORKOUT LOADED", fb,
                 EPD_DRAW_ALIGN_CENTER);
        ui::text(&Arial_B, 270, 456, "Put .erg / .mrc files in /workouts",
                 fb, EPD_DRAW_ALIGN_CENTER, ui::DARK);
        ui::text(&Arial_B, 270, 492, "then: workout list / workout load",
                 fb, EPD_DRAW_ALIGN_CENTER, ui::DARK);
        return;
    }

    const WorkoutSeg& cs = v.wk->segs[v.segIdx];
    const uint32_t segDur = cs.endSec - cs.startSec;

    // --- Header: what session, where in it, total elapsed. ---------------
    ui::text(&Arial_L, 24, 92, v.name, fb, EPD_DRAW_ALIGN_LEFT);
    snprintf(buf, sizeof(buf), "BLOCK %d OF %d", v.segIdx + 1, v.segCount);
    ui::text(&Arial_B, 24, 126, buf, fb, EPD_DRAW_ALIGN_LEFT);
    // No elapsed clock up here — the footer already carries elapsed/left,
    // and the header reads cleaner as just the session and where you are.
    epd_fill_rect({0, 140, 540, 3}, ui::INK, fb);

    // --- The block being executed: the hero answers "how much longer". ---
    workoutBlockTitle(cs, v.ftpW, zone, sizeof(zone), name, sizeof(name));
    char dur[16];
    workoutFmt(dur, sizeof(dur), segDur);

    // --- The dark block: everything "right now" in one reversed panel —
    // your power and the correction at full size, the target under them,
    // the block's countdown and progress smaller along the bottom. One
    // repaint region instead of three.
    const EpdRect blk = {0, 143, 540, 381};
    epd_fill_rect(blk, ui::INK, fb);
    const bool havePower = s.power3sW != 0xFFFF && s.powerConnected;
    const int tol = 8;
    int diff = havePower ? (int)s.power3sW - (int)v.targetW : 0;

    // Caps row: what the numbers are, and which way to go.
    ui::text(&Arial_L, 24, 188, "YOUR POWER · 3S", fb, EPD_DRAW_ALIGN_LEFT,
             0xFF);
    const char* dir = !havePower    ? "NO POWER"
                      : diff < -tol ? "GO HARDER"
                      : diff > tol  ? "EASE OFF"
                                    : "IN RANGE";
    ui::text(&Arial_L, 516, 188, dir, fb, EPD_DRAW_ALIGN_RIGHT, 0xFF);

    // The two hero numbers: current power left, the correction right.
    if (havePower) snprintf(buf, sizeof(buf), "%u", s.power3sW);
    else snprintf(buf, sizeof(buf), "--");
    ui::text(&Impact_H, 24, 342, buf, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);
    int vw = ui::textWidth(&Impact_H, buf);
    ui::text(&Arial_B, 24 + vw + 10, 342, "W", fb, EPD_DRAW_ALIGN_LEFT, 0xFF);
    if (havePower) {
        snprintf(buf, sizeof(buf), "%d",
                 diff < -tol || diff > tol ? (diff < 0 ? -diff : diff) : 0);
        ui::text(&Impact_H, 462, 342, buf, fb, EPD_DRAW_ALIGN_RIGHT, 0xFF);
        const int ax = 494, ay = 300;
        if (diff < -tol)
            epd_fill_triangle(ax, ay - 26, ax - 22, ay + 16, ax + 22, ay + 16,
                              0xFF, fb);
        else if (diff > tol)
            epd_fill_triangle(ax, ay + 26, ax - 22, ay - 16, ax + 22, ay - 16,
                              0xFF, fb);
        else {
            epd_fill_rect({ax - 20, ay - 14, 40, 9}, 0xFF, fb);
            epd_fill_rect({ax - 20, ay + 7, 40, 9}, 0xFF, fb);
        }
    }

    // Target, in words the numbers above are measured against.
    snprintf(buf, sizeof(buf), "TARGET %d-%d W · %d%% FTP",
             v.targetW > tol ? v.targetW - tol : 0, v.targetW + tol,
             v.ftpW ? (int)v.targetW * 100 / v.ftpW : 0);
    ui::text(&Arial_L, 24, 386, buf, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);
    // What this block IS, one small line under its target: the zone and the
    // block's full length. Used to be its own row above the panel.
    snprintf(buf, sizeof(buf), "%s %s · %s BLOCK", zone, name, dur);
    ui::text(&Arial_L, 24, 412, buf, fb, EPD_DRAW_ALIGN_LEFT, 0xFF);

    // Bottom of the block: the block's progress bar, and the countdown at a
    // deliberate step down from the power numbers.
    epd_draw_rect({24, 452, 300, 20}, 0xFF, fb);
    epd_draw_rect({25, 453, 298, 18}, 0xFF, fb);
    if (segDur) {
        int w = (int)((int64_t)296 * (segDur - v.segRemainSec) / segDur);
        if (w > 0) epd_fill_rect({26, 454, w, 16}, 0xFF, fb);
    }
    const char* timeLabel = v.done      ? "DONE"
                            : v.paused  ? "PAUSED"
                            : v.running ? "LEFT"
                                        : "READY";
    ui::text(&Arial_L, 516, 434, timeLabel, fb, EPD_DRAW_ALIGN_RIGHT, 0xFF);
    workoutFmt(buf, sizeof(buf), v.segRemainSec);
    ui::text(&Impact_T, 516, 496, buf, fb, EPD_DRAW_ALIGN_RIGHT, 0xFF);

    // --- Session profile: width is duration, height is intensity, state is
    // tone (done hatched / now solid / upcoming dotted). ------------------
    ui::text(&Arial_L, 24, 562, "SESSION PROFILE", fb,
             EPD_DRAW_ALIGN_LEFT);
    {
        const int cx0 = 24, cw = 492, cbase = 706, ctop = 574;
        uint16_t maxW = 1;
        for (int i = 0; i < v.segCount; ++i) {
            uint16_t w = workoutBlockWatts(v.wk->segs[i]);
            if (w > maxW) maxW = w;
        }
        const int gaps = 2 * (v.segCount - 1);
        int x = cx0;
        for (int i = 0; i < v.segCount; ++i) {
            const WorkoutSeg& b = v.wk->segs[i];
            int bw = (int)((int64_t)(cw - gaps) * (b.endSec - b.startSec) /
                           v.totalSec);
            if (i == v.segCount - 1) bw = cx0 + cw - x;   // absorb rounding
            if (bw < 4) bw = 4;
            int bh = 24 + (int)(100.0f * workoutBlockWatts(b) / maxW);
            EpdRect bar = {x, cbase - bh, bw, bh};
            if (i < v.segIdx) hatchRect(bar, fb);
            else if (i == v.segIdx) epd_fill_rect(bar, ui::INK, fb);
            else dotRect(bar, fb);
            epd_draw_rect(bar, ui::INK, fb);
            if (i == v.segIdx)
                epd_draw_rect({bar.x + 1, bar.y + 1, bar.width - 2,
                               bar.height - 2}, ui::INK, fb);
            x += bw + 2;
        }
        epd_fill_rect({cx0, cbase - 3, cw, 3}, ui::INK, fb);
        if (v.totalSec) {
            int mx = cx0 + (int)((int64_t)cw * v.elapsedSec / v.totalSec);
            if (mx > cx0 + cw - 3) mx = cx0 + cw - 3;
            epd_fill_rect({mx, ctop - 6, 3, cbase - ctop + 6}, ui::INK, fb);
        }
    }
    ui::text(&Arial_L, 24, 726, "0:00", fb, EPD_DRAW_ALIGN_LEFT);
    workoutFmt(buf, sizeof(buf), v.totalSec);
    ui::text(&Arial_L, 516, 726, buf, fb, EPD_DRAW_ALIGN_RIGHT);
    epd_fill_rect({0, 744, 540, 3}, ui::INK, fb);

    // --- Prev / next block strips — tap to start them. -------------------
    epd_draw_rect(kWorkoutRedo, ui::INK, fb);
    epd_draw_rect({kWorkoutRedo.x + 1, kWorkoutRedo.y + 1,
                   kWorkoutRedo.width - 2, kWorkoutRedo.height - 2}, ui::INK,
                  fb);
    if (workoutViewReady(v)) {
        // Loaded, not started: there is nothing to redo yet, so the left
        // strip is the way back to the picker (it unloads this workout).
        ui::text(&Arial_L, 38, 780, "< BACK", fb, EPD_DRAW_ALIGN_LEFT);
        ui::text(&Arial_B, 38, 812, "ALL WORKOUTS", fb, EPD_DRAW_ALIGN_LEFT);
        ui::text(&Arial_L, 38, 846, "PICK ANOTHER", fb, EPD_DRAW_ALIGN_LEFT,
                 ui::DARK);
    } else {
        hatchRect({kWorkoutRedo.x + 2, kWorkoutRedo.y + 2,
                   kWorkoutRedo.width - 4, kWorkoutRedo.height - 4}, fb);
        // White chips under the hatched button's text keep it readable.
        auto chip = [&](const EpdFont* f, int x, int y, const char* t) {
            epd_fill_rect({x - 2, y - f->ascender - 2,
                           ui::textWidth(f, t) + 10, f->ascender + 8}, 0xFF,
                          fb);
            ui::text(f, x, y, t, fb, EPD_DRAW_ALIGN_LEFT);
        };
        if (v.segIdx > 0) {
            const WorkoutSeg& pb = v.wk->segs[v.segIdx - 1];
            workoutBlockTitle(pb, v.ftpW, zone, sizeof(zone), name,
                              sizeof(name));
            snprintf(buf, sizeof(buf), "< REDO · %s", zone);
            chip(&Arial_L, 38, 780, buf);
            chip(&Arial_B, 38, 812, name);
            snprintf(buf, sizeof(buf), "%u W", workoutBlockWatts(pb));
            epd_fill_rect({36, 820, ui::textWidth(&Impact_T, buf) + 10, 34},
                          0xFF, fb);
            ui::text(&Impact_T, 38, 848, buf, fb, EPD_DRAW_ALIGN_LEFT);
        } else {
            chip(&Arial_L, 38, 780, "< REDO");
            chip(&Arial_B, 38, 812, "SESSION START");
        }
    }
    epd_draw_rect(kWorkoutStartNext, ui::INK, fb);
    epd_draw_rect({kWorkoutStartNext.x + 1, kWorkoutStartNext.y + 1,
                   kWorkoutStartNext.width - 2, kWorkoutStartNext.height - 2},
                  ui::INK, fb);
    if (v.segIdx + 1 < v.segCount) {
        const WorkoutSeg& nb = v.wk->segs[v.segIdx + 1];
        workoutBlockTitle(nb, v.ftpW, zone, sizeof(zone), name, sizeof(name));
        snprintf(buf, sizeof(buf), "START NEXT · %s >", zone);
        ui::text(&Arial_L, 290, 780, buf, fb, EPD_DRAW_ALIGN_LEFT);
        workoutFmt(dur, sizeof(dur), nb.endSec - nb.startSec);
        snprintf(buf, sizeof(buf), "%s · %s", name, dur);
        char fit[32];
        truncToWidth(&Arial_B, buf, 216, fit, sizeof(fit));
        ui::text(&Arial_B, 290, 812, fit, fb, EPD_DRAW_ALIGN_LEFT);
        snprintf(buf, sizeof(buf), "%u W", workoutBlockWatts(nb));
        ui::text(&Impact_T, 290, 848, buf, fb, EPD_DRAW_ALIGN_LEFT);
    } else {
        ui::text(&Arial_L, 290, 780, "NEXT >", fb, EPD_DRAW_ALIGN_LEFT);
        ui::text(&Arial_B, 290, 812, "SESSION COMPLETE", fb,
                 EPD_DRAW_ALIGN_LEFT);
    }

    // --- Footer: pause, and the whole session as a list. -----------------
    for (int e = 0; e < 3; ++e) {
        epd_draw_rect({kWorkoutPause.x + e, kWorkoutPause.y + e,
                       kWorkoutPause.width - 2 * e, kWorkoutPause.height - 2 * e},
                      ui::INK, fb);
        epd_draw_rect({kWorkoutAll.x + e, kWorkoutAll.y + e,
                       kWorkoutAll.width - 2 * e, kWorkoutAll.height - 2 * e},
                      ui::INK, fb);
    }
    ui::text(&Arial_B, kWorkoutPause.x + kWorkoutPause.width / 2, 914,
             v.running ? "PAUSE BLOCK" : "START BLOCK", fb,
             EPD_DRAW_ALIGN_CENTER);
    ui::text(&Arial_B, kWorkoutAll.x + kWorkoutAll.width / 2, 914,
             "ALL BLOCKS", fb, EPD_DRAW_ALIGN_CENTER);
}

void ui_render_workout_list(const RideState& s, const WorkoutView& v, int page,
                            uint8_t* fb) {
    ui::statusBar(s, fb);
    char buf[64], zone[8], name[24];

    ui::text(&Arial_L, 24, 92, "START A BLOCK", fb, EPD_DRAW_ALIGN_LEFT);
    char total[16];
    workoutFmt(total, sizeof(total), v.totalSec);
    snprintf(buf, sizeof(buf), "%s · %s", v.name, total);
    ui::text(&Impact_T, 24, 134, buf, fb, EPD_DRAW_ALIGN_LEFT);
    epd_fill_rect({0, 140, 540, 3}, ui::INK, fb);

    const int first = page * kWorkoutRowsPerPage;
    for (int r = 0; r < kWorkoutRowsPerPage; ++r) {
        int i = first + r;
        if (i >= v.segCount) break;
        const WorkoutSeg& b = v.wk->segs[i];
        const int top = kWorkoutRowTop + r * kWorkoutRowH;
        const bool done = i < v.segIdx, now = i == v.segIdx;
        epd_fill_rect({0, top + kWorkoutRowH - 1, 540, 1}, ui::INK, fb);
        int x = 24;
        if (now) {
            epd_fill_rect({0, top, 8, kWorkoutRowH}, ui::INK, fb);
            x = 16;
        }
        // Tone chip: the same done/now/upcoming vocabulary as the chart.
        EpdRect tc = {x, top + 18, 10, 52};
        if (done) hatchRect(tc, fb);
        else if (now) epd_fill_rect(tc, ui::INK, fb);
        epd_draw_rect(tc, ui::INK, fb);
        epd_draw_rect({tc.x + 1, tc.y + 1, tc.width - 2, tc.height - 2},
                      ui::INK, fb);
        workoutBlockTitle(b, v.ftpW, zone, sizeof(zone), name, sizeof(name));
        ui::text(&Arial_B, x + 24, top + 52, zone, fb,
                 EPD_DRAW_ALIGN_LEFT);
        ui::text(&Arial_B, x + 82, top + 40, name, fb,
                 EPD_DRAW_ALIGN_LEFT);
        ui::text(&Arial_L, x + 82, top + 66,
                 done ? "DONE" : now ? "RUNNING NOW" : "TAP TO START", fb,
                 EPD_DRAW_ALIGN_LEFT, ui::DARK);
        workoutFmt(buf, sizeof(buf), b.endSec - b.startSec);
        ui::text(&Impact_T, 396, top + 58, buf, fb, EPD_DRAW_ALIGN_RIGHT);
        snprintf(buf, sizeof(buf), "%uW", workoutBlockWatts(b));
        ui::text(&Impact_T, 516, top + 58, buf, fb, EPD_DRAW_ALIGN_RIGHT);
    }

    int last = first + kWorkoutRowsPerPage;
    if (last > v.segCount) last = v.segCount;
    // The rows end on their own rule; a second one under it would double up.
    ui_render_pager(first, last - first, v.segCount, "CLOSE", fb, false, false);
}

namespace {

// Session length for the picker: m:ss under an hour, h:mm:ss over.
void workoutFmtLong(char* out, size_t cap, uint32_t sec) {
    if (sec >= 3600)
        snprintf(out, cap, "%lu:%02lu:%02lu", (unsigned long)(sec / 3600),
                 (unsigned long)(sec / 60 % 60), (unsigned long)(sec % 60));
    else
        workoutFmt(out, cap, sec);
}

}  // namespace

void ui_render_workout_picker(const RideState& s, const WorkoutPickPage& p,
                              uint8_t* fb) {
    ui::statusBar(s, fb);
    char buf[64];

    // Nothing to list: one centred message, and REFRESH unless the card is
    // being read right now.
    const char* head = nullptr;
    const char* l1 = nullptr;
    const char* l2 = nullptr;
    if (p.state == WLIST_SCANNING) {
        head = "READING THE CARD";
        l1 = "Looking for workouts in /workouts";
    } else if (p.state == WLIST_NO_CARD) {
        head = "NO SD CARD";
        l1 = "Insert a card to pick a workout,";
        l2 = "or unplug the computer using it.";
    } else if (p.total == 0) {
        head = "NO WORKOUTS ON THE CARD";
        l1 = "Add them from the app.";
        l2 = "(.erg / .mrc files in /workouts)";
    }
    if (head) {
        ui::text(&Impact_T, 270, 400, head, fb, EPD_DRAW_ALIGN_CENTER);
        if (l1)
            ui::text(&Arial_B, 270, 456, l1, fb, EPD_DRAW_ALIGN_CENTER,
                     ui::DARK);
        if (l2)
            ui::text(&Arial_B, 270, 492, l2, fb, EPD_DRAW_ALIGN_CENTER,
                     ui::DARK);
        if (p.state != WLIST_SCANNING) ui_render_pager(0, 0, 0, "REFRESH", fb);
        return;
    }

    // --- Header: what this is, how many, and a failed load if any. -------
    if (p.error[0]) {
        char fit[64];
        snprintf(buf, sizeof(buf), "Couldn't load %s", p.error);
        truncToWidth(&Arial_L, buf, 492, fit, sizeof(fit));
        ui::text(&Arial_L, 24, 92, fit, fb, EPD_DRAW_ALIGN_LEFT);
    } else {
        ui::text(&Arial_L, 24, 92, "TAP A WORKOUT TO LOAD IT", fb,
                 EPD_DRAW_ALIGN_LEFT);
    }
    snprintf(buf, sizeof(buf), "%d WORKOUT%s", p.total,
             p.total == 1 ? "" : "S");
    ui::text(&Impact_T, 24, 134, buf, fb, EPD_DRAW_ALIGN_LEFT);
    epd_fill_rect({0, 140, 540, 3}, ui::INK, fb);

    // --- Rows: title over an intensity sparkline; length and blocks right.
    for (int r = 0; r < p.count && r < kWorkoutRowsPerPage; ++r) {
        const WorkoutFileInfo& e = p.rows[r];
        const int top = kWorkoutRowTop + r * kWorkoutRowH;
        // The row a tap is loading reads reversed until the page flips.
        const bool loading = p.loading[0] && !strcmp(p.loading, e.file);
        const uint8_t fg = loading ? 0xFF : ui::INK;
        if (loading)
            epd_fill_rect({0, top, 540, kWorkoutRowH - 1}, ui::INK, fb);
        epd_fill_rect({0, top + kWorkoutRowH - 1, 540, 1}, ui::INK, fb);

        char fit[48];
        truncToWidth(&Arial_B, e.title, 340, fit, sizeof(fit));
        ui::text(&Arial_B, 24, top + 34, fit, fb, EPD_DRAW_ALIGN_LEFT, fg);

        if (loading) {
            ui::text(&Arial_L, 24, top + 70, "LOADING...", fb,
                     EPD_DRAW_ALIGN_LEFT, fg);
        } else if (!e.ok) {
            ui::text(&Arial_L, 24, top + 70, "CAN'T READ THIS FILE", fb,
                     EPD_DRAW_ALIGN_LEFT, ui::DARK);
        } else {
            // 48 bars of 6 px. Height is the target against the session's
            // own peak, so a recovery spin and a VO2 set both fill the
            // strip: the SHAPE is what tells them apart.
            const int sx = 24, sbase = top + 76, sh = 28;
            for (int i = 0; i < WORKOUT_SPARK_N; ++i) {
                int h = 2 + (int)e.spark[i] * (sh - 2) / 255;
                epd_fill_rect({sx + i * 6, sbase - h, 5, h}, ui::INK, fb);
            }
        }
        if (e.ok) {
            workoutFmtLong(buf, sizeof(buf), e.totalSec);
            ui::text(&Impact_T, 516, top + 52, buf, fb, EPD_DRAW_ALIGN_RIGHT,
                     fg);
            snprintf(buf, sizeof(buf), "%u BLOCK%s", e.segCount,
                     e.segCount == 1 ? "" : "S");
            ui::text(&Arial_L, 516, top + 76, buf, fb, EPD_DRAW_ALIGN_RIGHT,
                     loading ? fg : ui::DARK);
        }
    }

    // --- Footer: page up / down, where we are, REFRESH. ------------------
    // The rows end on their own rule; a second one under it would double up.
    ui_render_pager(p.first, p.count, p.total, "REFRESH", fb, false, false);
}

// ---------------------------------------------------------------------------
// STOPWATCH page — the rider's own clock (stopwatch.h), with laps and their
// average speed and power.
//
// Two layouts. Before the first LAP the page is the time, as big as the panel
// allows, with the run's averages under it. Once there are laps, the total
// moves up (smaller), the lap in progress and its live averages sit under it,
// and the completed laps list below, newest first: split, avg speed, avg
// power.
//
// Refresh cost is the point of both: at 1 Hz only the running numbers change,
// so the driver's delta engine repaints those bands and nothing else. The lap
// list changes only when a lap is added — its splits carry tenths because
// they are frozen — and the buttons only when the state does.
// ---------------------------------------------------------------------------

// Three fixed buttons, left to right: START/PAUSE, RESET, LAP. Each keeps its
// place whatever the state — a gloved thumb learns positions, not labels — and
// one that can't act right now is drawn disabled rather than relabelled.
// START/PAUSE gets the wide target (it is the one hit most); RESET and LAP
// are 132 x 156, still well past TOUCH_MIN. 204 + 12 + 132 + 12 + 132 = 492,
// the content column, inside kContentBottom.
const EpdRect kStopwatchToggle = {24, 780, 204, 156};
const EpdRect kStopwatchReset = {240, 780, 132, 156};
const EpdRect kStopwatchLap = {384, 780, 132, 156};

namespace {

// Largest first. Impact_128 (219 px digits) leads: on a page that is nothing
// but the time, "00:00" can take the whole content column.
const EpdFont* const kStopwatchLadder[] = {&Impact_128, &Impact_XL, &Impact_C,
                                           &Impact_H,   &Impact_B,  &Impact_V};

// Lap list geometry: a caption row, then fixed rows down to the footer rule.
constexpr int kSwListTop = 344;      // rule under the lap in progress
constexpr int kSwRowTop = 384;       // first lap row
constexpr int kSwRowH = 52;
constexpr int kSwRows = 7;           // 384 + 7 * 52 = 748, above the rule at 756
// Value columns (SPLIT, then the metrics) share the width after the lap
// number evenly, right edges `step` apart ending on the content edge — so
// fewer metrics means roomier columns, never a gap. TOTAL (cumulative) is not
// a column: the total is at the top of the page.
constexpr int kSwColsLeft = 72;
constexpr int kSwRight = ui::CONTENT_X + ui::CONTENT_W;
// The LAP AVERAGE row's values start after its caption.
constexpr int kSwAvgLeft = 160;

// The optional metrics, in column order. Speed is always shown (it has its
// own "--"); cadence and power only when Stopwatch::showCadence/showPower.
enum SwMetric : uint8_t { SW_SPEED, SW_CADENCE, SW_POWER };
struct SwMetrics {
    SwMetric m[3];
    int n = 0;
};
SwMetrics swMetrics(const Stopwatch& sw) {
    SwMetrics out;
    out.m[out.n++] = SW_SPEED;
    if (sw.showCadence()) out.m[out.n++] = SW_CADENCE;
    if (sw.showPower()) out.m[out.n++] = SW_POWER;
    return out;
}

// Lap row digits: the largest face whose widest split fits its column, down
// from 38 px (the row is 52). Five columns shrink it only as far as needed.
#ifdef VFONT
const EpdFont* swRowFace(int i) {
    static const int px[] = {38, 34, 30, 26, 22};
    return i < 5 ? vf_face_digit(VF_VALUES, px[i]) : nullptr;
}
#else
const EpdFont* swRowFace(int i) {
    return i == 0 ? &Impact_T : i == 1 ? &Impact_S : nullptr;
}
#endif

void stopwatchButton(const EpdRect& r, const char* text, bool primary,
                     bool enabled, uint8_t* fb) {
    if (primary) {
        epd_fill_rect(r, ui::INK, fb);
    } else {
        // Secondary: the pager's 3 px outline. Disabled keeps a single rule
        // so the target is still visibly there, just not asking for a tap.
        for (int e = 0; e < (enabled ? 3 : 1); ++e)
            epd_draw_rect({r.x + e, r.y + e, r.width - 2 * e, r.height - 2 * e},
                          ui::INK, fb);
    }
    ui::text(&Impact_T, r.x + r.width / 2,
             r.y + r.height / 2 + epdc_digit_height(&Impact_T) / 2, text, fb,
             EPD_DRAW_ALIGN_CENTER,
             primary ? ui::PAPER : enabled ? ui::INK : ui::LIGHT);
}

// Running time: MM:SS under the hour (fixed width), H:MM:SS over.
void swFmt(char* out, size_t cap, uint32_t ms) {
    const uint32_t sec = ms / 1000;
    if (sec >= 3600)
        snprintf(out, cap, "%lu:%02lu:%02lu", (unsigned long)(sec / 3600),
                 (unsigned long)(sec / 60 % 60), (unsigned long)(sec % 60));
    else
        snprintf(out, cap, "%02lu:%02lu", (unsigned long)(sec / 60),
                 (unsigned long)(sec % 60));
}

// A frozen lap time: tenths under the hour (it never ticks, so they cost
// nothing), H:MM:SS over.
void swFmtLap(char* out, size_t cap, uint32_t ms) {
    const uint32_t sec = ms / 1000;
    if (sec >= 3600)
        snprintf(out, cap, "%lu:%02lu:%02lu", (unsigned long)(sec / 3600),
                 (unsigned long)(sec / 60 % 60), (unsigned long)(sec % 60));
    else
        snprintf(out, cap, "%lu:%02lu.%lu", (unsigned long)(sec / 60),
                 (unsigned long)(sec % 60), (unsigned long)(ms % 1000 / 100));
}

// Average speed in the rider's units, one decimal; "--" with no source.
void swFmtSpeed(char* out, size_t cap, float kmh, bool miles) {
    if (kmh < 0) snprintf(out, cap, "--");
    else snprintf(out, cap, "%.1f", units::speed(kmh, miles));
}
// Power (W) or cadence (rpm): an integer, "--" with no data.
void swFmtInt(char* out, size_t cap, int v) {
    if (v < 0) snprintf(out, cap, "--");
    else snprintf(out, cap, "%d", v);
}

// One metric's value for the lap in progress (lap < 0) or completed lap i.
void swMetricValue(const Stopwatch& sw, SwMetric m, int lap, bool miles,
                   char* out, size_t cap) {
    switch (m) {
        case SW_SPEED:
            swFmtSpeed(out, cap,
                       lap < 0 ? sw.currentAvgSpeedKmh() : sw.lapAvgSpeedKmh(lap),
                       miles);
            break;
        case SW_CADENCE:
            swFmtInt(out, cap, lap < 0 ? sw.currentAvgCadenceRpm()
                                       : sw.lapAvgCadenceRpm(lap));
            break;
        case SW_POWER:
            swFmtInt(out, cap, lap < 0 ? sw.currentAvgPowerW()
                                       : sw.lapAvgPowerW(lap));
            break;
    }
}
const char* swMetricUnit(SwMetric m, bool miles) {
    return m == SW_SPEED ? units::speedLabel(miles) : m == SW_CADENCE ? "RPM"
                                                                      : "W";
}

// Largest ladder face that fits `hint` in `availW` and stays within `maxH`.
// Sized against the WIDEST string of the current form, not the string
// itself, so the numerals never change size as they tick — only once, on the
// hour, when the hours column appears.
const EpdFont* swFace(uint32_t ms, int maxH, int availW = ui::CONTENT_W) {
    const uint32_t sec = ms / 1000;
    const char* hint = sec >= 36000 ? "00:00:00" : sec >= 3600 ? "0:00:00"
                                                               : "00:00";
    const int n = sizeof(kStopwatchLadder) / sizeof(kStopwatchLadder[0]);
    for (int i = 0; i < n; ++i)
        if (epdc_digit_height(kStopwatchLadder[i]) <= maxH &&
            ui::textWidth(kStopwatchLadder[i], hint) <= availW)
            return kStopwatchLadder[i];
    return kStopwatchLadder[n - 1];
}

// "31.4 KM/H" / "248 W": the value in Impact_T right-aligned at `right`
// minus the unit's width, the unit in the label face after it, so a column
// of them lines up on the digits.
void swValueUnit(const char* value, const char* unit, int right, int base,
                 uint8_t* fb) {
    const int uw = ui::textWidth(&Arial_L, unit);
    ui::text(&Impact_T, right - uw - 6, base, value, fb, EPD_DRAW_ALIGN_RIGHT);
    ui::text(&Arial_L, right, base, unit, fb, EPD_DRAW_ALIGN_RIGHT, ui::DARK);
}

// A row of metric averages (value + unit each) across [left, right]: evenly
// spaced, each pair centred in its share.
void swAverages(const Stopwatch& sw, const SwMetrics& ms, bool miles, int left,
                int right, int base, uint8_t* fb) {
    const int share = (right - left) / ms.n;
    for (int i = 0; i < ms.n; ++i) {
        char v[16];
        swMetricValue(sw, ms.m[i], -1, miles, v, sizeof(v));
        const char* unit = swMetricUnit(ms.m[i], miles);
        const int w = ui::textWidth(&Impact_T, v) + 6 +
                      ui::textWidth(&Arial_L, unit);
        const int cx = left + share * i + share / 2;
        swValueUnit(v, unit, cx + w / 2, base, fb);
    }
}

}  // namespace

void ui_render_stopwatch(const RideState& s, const Stopwatch& sw, uint32_t now,
                         uint8_t* fb) {
    g_dashToned = false;
    g_tonedCount = 0;
    ui::statusBar(s, fb);

    const int W = epd_rotated_display_width();
    const uint32_t elapsed = sw.elapsedMs(now);
    const int footerRule = kStopwatchToggle.y - 24;
    // Which metrics this frame carries. It is derived from sensor presence
    // and lap data, so it only changes when a sensor appears or drops out or
    // on LAP/RESET — never tick to tick.
    const SwMetrics ms = swMetrics(sw);
    char t[16];
    swFmt(t, sizeof(t), elapsed);

    if (sw.lapCount == 0) {
        // --- No laps: the time alone, centred in the body. ----------------
        const EpdFont* f = swFace(elapsed, 1000);
        const int mid = (ui::STATUS_H + footerRule) / 2 - 50;
        const int dh = epdc_digit_height(f);
        ui::text(f, W / 2, mid + dh / 2, t, fb, EPD_DRAW_ALIGN_CENTER);
        // What the clock is doing, in words: a paused time and a running
        // one look identical between two refreshes.
        const char* state = sw.running ? "RUNNING"
                            : elapsed == 0 ? "READY"
                                           : "PAUSED";
        ui::label(W / 2, mid + dh / 2 + 70, state, fb, ui::INK, &Arial_B);
        // The run's averages so far (the lap in progress IS the run).
        if (elapsed > 0) {
            const int base = mid + dh / 2 + 150;
            ui::label(W / 2, base - 52, "AVERAGE", fb, ui::DARK, &Arial_L);
            // Narrower for one or two metrics so they sit together under
            // the clock rather than at the panel's edges.
            const int span = ms.n == 1 ? 200 : ms.n == 2 ? 340 : ui::CONTENT_W;
            swAverages(sw, ms, s.useMiles, W / 2 - span / 2, W / 2 + span / 2,
                       base, fb);
        }
    } else {
        // --- Total, smaller, at the top: the same shape as the lap row
        // below it (label pair on the left, digits flush right on the same
        // edge), so the two read as a matched pair. The digits get the
        // column minus the label's 140 px, which H:MM:SS still fits.
        const int right = ui::CONTENT_X + ui::CONTENT_W;
        const EpdFont* f = swFace(elapsed, 95, ui::CONTENT_W - 140);
        const int totalBase = ui::STATUS_H + 24 + epdc_digit_height(f);
        ui::text(&Arial_B, ui::CONTENT_X, totalBase - 30, "TOTAL", fb,
                 EPD_DRAW_ALIGN_LEFT);
        ui::text(&Arial_L, ui::CONTENT_X, totalBase,
                 sw.running ? "RUNNING" : "PAUSED", fb, EPD_DRAW_ALIGN_LEFT,
                 ui::DARK);
        ui::text(f, right, totalBase, t, fb, EPD_DRAW_ALIGN_RIGHT);

        // --- The lap in progress: number, state, time, live averages. -------
        char buf[24];
        const int lapBase = 284, avgBase = 328;
        snprintf(buf, sizeof(buf), "LAP %d", sw.lapCount + 1);
        ui::text(&Arial_B, ui::CONTENT_X, lapBase - 30, buf, fb,
                 EPD_DRAW_ALIGN_LEFT);
        ui::text(&Arial_L, ui::CONTENT_X, lapBase,
                 sw.running ? "IN PROGRESS" : "PAUSED", fb,
                 EPD_DRAW_ALIGN_LEFT, ui::DARK);
        swFmt(buf, sizeof(buf), sw.currentLapMs(now));
        ui::text(&Impact_B, ui::CONTENT_X + ui::CONTENT_W, lapBase, buf, fb,
                 EPD_DRAW_ALIGN_RIGHT);
        ui::text(&Arial_L, ui::CONTENT_X, avgBase, "LAP AVERAGE", fb,
                 EPD_DRAW_ALIGN_LEFT, ui::DARK);
        swAverages(sw, ms, s.useMiles, kSwAvgLeft, kSwRight, avgBase, fb);
        epd_fill_rect({0, kSwListTop, W, ui::RULE}, ui::INK, fb);

        // --- Completed laps, newest first. ----------------------------------
        // Column geometry from the metric count; the face from the widest
        // split this list can show (an hour-long lap needs H:MM:SS).
        const int cols = 1 + ms.n;
        const int step = (kSwRight - kSwColsLeft) / cols;
        auto colRight = [&](int c) {
            return c == cols - 1 ? kSwRight : kSwColsLeft + step * (c + 1);
        };
        bool hourLap = false;
        for (int r = 0; r < kSwRows && sw.lapCount - 1 - r >= 0; ++r)
            if (sw.lapSplitMs(sw.lapCount - 1 - r) >= 3600000u) hourLap = true;
        const char* splitHint = hourLap ? "0:00:00" : "00:00.0";
        const EpdFont* rf = &Impact_T;
        for (int k = 0; const EpdFont* f = swRowFace(k); ++k) {
            rf = f;
            if (ui::textWidth(f, splitHint) <= step - 10) break;
        }
        const int rowDh = epdc_digit_height(rf);

        const int capBase = kSwRowTop - 12;
        ui::text(&Arial_L, ui::CONTENT_X, capBase, "LAP", fb,
                 EPD_DRAW_ALIGN_LEFT, ui::DARK);
        ui::text(&Arial_L, colRight(0), capBase, "SPLIT", fb,
                 EPD_DRAW_ALIGN_RIGHT, ui::DARK);
        for (int c = 0; c < ms.n; ++c)
            ui::text(&Arial_L, colRight(c + 1), capBase,
                     ms.m[c] == SW_POWER ? "WATTS"
                                         : swMetricUnit(ms.m[c], s.useMiles),
                     fb, EPD_DRAW_ALIGN_RIGHT, ui::DARK);
        for (int r = 0; r < kSwRows; ++r) {
            const int i = sw.lapCount - 1 - r;
            if (i < 0) break;
            const int top = kSwRowTop + r * kSwRowH;
            const int base = top + (kSwRowH + rowDh) / 2;
            epd_fill_rect({0, top, W, 1}, ui::INK, fb);
            snprintf(buf, sizeof(buf), "%d", i + 1);
            ui::text(rf, ui::CONTENT_X, base, buf, fb, EPD_DRAW_ALIGN_LEFT);
            swFmtLap(buf, sizeof(buf), sw.lapSplitMs(i));
            ui::text(rf, colRight(0), base, buf, fb, EPD_DRAW_ALIGN_RIGHT);
            for (int c = 0; c < ms.n; ++c) {
                swMetricValue(sw, ms.m[c], i, s.useMiles, buf, sizeof(buf));
                ui::text(rf, colRight(c + 1), base, buf, fb,
                         EPD_DRAW_ALIGN_RIGHT);
            }
        }
    }

    epd_fill_rect({0, footerRule, W, ui::RULE_HEAVY}, ui::INK, fb);
    // START is the filled primary when there is something to start; while
    // running, PAUSE is outlined like the others so the solid block flipping
    // is itself the cue that the clock changed state.
    stopwatchButton(kStopwatchToggle, sw.running ? "PAUSE" : "START",
                    !sw.running, true, fb);
    stopwatchButton(kStopwatchReset, "RESET", false, sw.canReset(), fb);
    stopwatchButton(kStopwatchLap, "LAP", false, sw.canLap(), fb);
}

// ---------------------------------------------------------------------------
// SEGMENT page — live Strava segments (segment_match.h). Design "A · Tiles".
//
// Everything sits in 2 px-bordered tiles on the content column (24 px side
// margins, 14 px gaps), labelled with tracked bold caps, values in the
// condensed numeral faces. Three layouts:
//
//   On segment (ACTIVE, and an ABANDONED effort's note):
//     map tile (name + length · grade header; ridden part thick and solid,
//     the rest thin and dashed; start ring, finish flag, the rider an arrow
//     in a white disc; scale bar) / elevation tile (ridden part solid, the
//     rest hatched under its outline, a rule at the rider) / SEGMENT TIME
//     and the PR delta (the tile inverts while AHEAD) / POWER and HEART RATE,
//     each only while that sensor reports (one alone spans the row; with
//     neither the row is dropped and the map takes its height). The map and
//     elevation tiles fill the column down to the footer.
//   Approaching (IDLE with a segment within 5 km, and ARMED): the same map
//     and elevation, the whole line solid and the profile all hatched, then
//     TO START (an arrow, north up like the map, and the distance) and YOUR
//     PR, and a TIMING STARTS AT THE LINE strip.
//   Finished (DONE): a small map and profile side by side, NAME · DONE, the
//     time huge, a detail line (length, grade, average speed, and power and
//     heart rate when they were there), then the PR band: solid with NEW PR,
//     WAS m:ss and the delta; bordered with PR m:ss and the delta otherwise.
//
// The map is the line alone, north up, fitted to its tile, no basemap: the
// map screen's tiles are projected full-screen under a per-frame budget and
// drawn without clipping, so an inset would be a second projection pass every
// frame on the UI task.
//
// Refresh: the frame is static chrome (tiles, labels, the line) plus a few
// values. During an effort the page repaints once a second for the clock;
// between two frames only the numbers, the rider's marker and the profile's
// rule change, so the driver's delta engine repaints those, not the panels.
// The status bar carries no title on this page; with two or more segments
// the list pager sits across the bottom. No footer either: the tiles run to the bottom margin. Strava's attribution is
// on the apps' Starred segments row, where the data is synced.
// ---------------------------------------------------------------------------

namespace {

// Geometry.
constexpr int kSegX = ui::CONTENT_X;            // 24
constexpr int kSegW = ui::CONTENT_W;            // 492
constexpr int kSegGap = 14;
constexpr int kSegTop = ui::STATUS_H + kSegGap; // 78
constexpr int kSegHalfW = (kSegW - kSegGap) / 2;  // 239
constexpr int kSegPad = 16;                     // inside a tile
// With two or more relevant segments the page wears the list pager
// (ui_render_pager) across the bottom, like Navigate and Ride History: the
// map gives up the height from the tiles' bottom margin (936) to the
// pager's top (kPagerTop, 14 px over its boxes).
constexpr int kSegPagedShrink = 936 - kPagerTop;   // 84

// M:SS under the hour, H:MM:SS over.
void segFmtTime(char* out, size_t cap, uint32_t ms) {
    const uint32_t sec = ms / 1000;
    if (sec >= 3600)
        snprintf(out, cap, "%lu:%02lu:%02lu", (unsigned long)(sec / 3600),
                 (unsigned long)(sec / 60 % 60), (unsigned long)(sec % 60));
    else
        snprintf(out, cap, "%lu:%02lu", (unsigned long)(sec / 60),
                 (unsigned long)(sec % 60));
}

// "+0:12" behind, "-0:08" ahead; whole seconds, rounded.
void segFmtDelta(char* out, size_t cap, int32_t ms) {
    const int32_t a = ms < 0 ? -ms : ms;
    const uint32_t sec = (uint32_t)(a + 500) / 1000;
    const char sign = sec == 0 ? ' ' : ms < 0 ? '-' : '+';
    if (sec >= 3600)
        snprintf(out, cap, "%c%lu:%02lu:%02lu", sign, (unsigned long)(sec / 3600),
                 (unsigned long)(sec / 60 % 60), (unsigned long)(sec % 60));
    else
        snprintf(out, cap, "%c%lu:%02lu", sign, (unsigned long)(sec / 60),
                 (unsigned long)(sec % 60));
    if (sign == ' ') memmove(out, out + 1, strlen(out));
}

// Distance in the rider's units, upper case: "819 M", "1.2 KM", "0.5 MI".
void segFmtDist(char* out, size_t cap, float m, bool miles) {
    units::navDist(out, cap, m, miles);
    for (char* p = out; *p; ++p)
        if (*p >= 'a' && *p <= 'z') *p -= 32;
}
// The same split into number and unit.
void segDistParts(float m, bool miles, char* num, size_t cap, const char** unit) {
    segFmtDist(num, cap, m, miles);
    char* sp = strchr(num, ' ');
    *unit = "";
    if (sp) { *sp = 0; *unit = sp + 1; }
}

// Upper case inside the faces' ASCII charset (the app has already folded
// accents away).
void segUpper(const char* in, char* out, size_t cap) {
    size_t n = 0;
    for (const char* p = in; *p && n + 1 < cap; ++p) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c < ' ' || c > '~') continue;
        out[n++] = c;
    }
    out[n] = 0;
}

// A tile: 2 px border, or solid ink when inverted.
void segTile(const EpdRect& r, bool inverted, uint8_t* fb) {
    if (inverted) {
        epd_fill_rect(r, ui::INK, fb);
        return;
    }
    for (int e = 0; e < ui::RULE; ++e)
        epd_draw_rect({r.x + e, r.y + e, r.width - 2 * e, r.height - 2 * e}, ui::INK, fb);
}

// The tile's tracked caps label, top left; returns its baseline.
int segLabel(const EpdRect& r, const char* text, uint8_t color, uint8_t* fb) {
    const int base = r.y + 14 + 15;
    ui::label(r.x + kSegPad + ui::labelWidth(&Arial_L, text) / 2, base, text, fb,
              color, &Arial_L);
    return base;
}

// A run of strings with a drawn middle dot between them (the faces carry no
// U+00B7). Left-aligned at x, or centred on x when `centre`.
int segDotsWidth(const EpdFont* f, const char* const* parts, int n) {
    int w = 0;
    for (int i = 0; i < n; ++i) w += ui::textWidth(f, parts[i]) + (i ? 22 : 0);
    return w;
}
void segDots(const EpdFont* f, int x, int base, const char* const* parts, int n,
             bool centre, uint8_t color, uint8_t* fb) {
    if (centre) x -= segDotsWidth(f, parts, n) / 2;
    const int dotY = base - epdc_digit_height(f) / 2 - 2;
    for (int i = 0; i < n; ++i) {
        if (i) {
            epd_fill_rect({x + 9, dotY, 4, 4}, color, fb);
            x += 22;
        }
        ui::text(f, x, base, parts[i], fb, EPD_DRAW_ALIGN_LEFT, color);
        x += ui::textWidth(f, parts[i]);
    }
}

// Largest of `faces` (largest first) whose `hint` fits `w` x `h`.
const EpdFont* segFit(const EpdFont* const* faces, int n, const char* hint, int w, int h) {
    for (int i = 0; i < n; ++i)
        if (epdc_digit_height(faces[i]) <= h && ui::textWidth(faces[i], hint) <= w)
            return faces[i];
    return faces[n - 1];
}

// A round-capped stroke: discs stamped along it.
void segThick(int x0, int y0, int x1, int y1, int r, uint8_t* fb) {
    const int dx = x1 - x0, dy = y1 - y0;
    const int n = (int)sqrtf((float)(dx * dx + dy * dy));
    for (int i = 0; i <= n; ++i) {
        const int x = n ? x0 + dx * i / n : x0, y = n ? y0 + dy * i / n : y0;
        if (r <= 1) epd_fill_rect({x - r, y - r, 2 * r + 1, 2 * r + 1}, ui::INK, fb);
        else epd_fill_circle(x, y, r, ui::INK, fb);
    }
}

// A dashed stroke `w` px wide; `phase` carries the pattern across legs so a
// many-pointed line reads as one even dash.
void segDashed(int x0, int y0, int x1, int y1, int w, float on, float period,
               float& phase, uint8_t* fb) {
    const float dx = (float)(x1 - x0), dy = (float)(y1 - y0);
    const float len = sqrtf(dx * dx + dy * dy);
    for (float d = 0; d <= len; d += 1.0f) {
        if (fmodf(phase + d, period) < on) {
            const int x = x0 + (int)(len > 0 ? dx * d / len : 0);
            const int y = y0 + (int)(len > 0 ? dy * d / len : 0);
            epd_fill_rect({x - w / 2, y - w / 2, w, w}, ui::INK, fb);
        }
    }
    phase = fmodf(phase + len, period);
}

// The arrow of the TO START tile and the rider marker: a notched dart
// pointing `deg` (0 = up), `len` px tip to tail.
void segArrow(int cx, int cy, float deg, float len, uint8_t color, uint8_t* fb) {
    const float a = deg * 0.0174533f, s = sinf(a), c = cosf(a);
    auto pt = [&](float px, float py, int& x, int& y) {   // dart frame: +y down
        x = cx + (int)lroundf(px * c - py * s);
        y = cy + (int)lroundf(px * s + py * c);
    };
    int tx, ty, lx, ly, rx, ry, nx, ny;
    pt(0, -len / 2, tx, ty);
    pt(-len * 0.4f, len / 2, lx, ly);
    pt(len * 0.4f, len / 2, rx, ry);
    pt(0, len * 0.27f, nx, ny);
    epd_fill_triangle(tx, ty, lx, ly, nx, ny, color, fb);
    epd_fill_triangle(tx, ty, nx, ny, rx, ry, color, fb);
}

// A tidy scale-bar length: the largest 1/2/5 x 10^n in the rider's units
// that fits `maxM`. Returns metres; `label` gets "500 M" / "0.5 MI".
float segScaleLen(float maxM, bool miles, char* label, size_t cap) {
    static const float steps[] = {1, 2, 5};
    const float unitM = miles ? 1609.344f : 1.0f;
    float best = 0;
    for (float p = miles ? 0.01f : 10.0f; p <= 100000; p *= 10)
        for (float st : steps)
            if (st * p * unitM <= maxM) best = st * p;
    if (best <= 0) best = miles ? 0.01f : 10.0f;
    if (miles) {
        if (best < 0.1f) snprintf(label, cap, "%d FT", (int)lroundf(best * 5280));
        else snprintf(label, cap, "%g MI", best);
    } else if (best >= 1000) {
        snprintf(label, cap, "%g KM", best / 1000);
    } else {
        snprintf(label, cap, "%d M", (int)best);
    }
    return best * unitM;
}

enum SegMapMode : uint8_t { MAP_APPROACH, MAP_ACTIVE, MAP_DONE };

// "2.1 KM", "5.7%": the facts for a header.
void segFacts(const seg::Segment& sg, bool miles, char* d, size_t dcap, char* g,
              size_t gcap) {
    segFmtDist(d, dcap, sg.lenM, miles);
    snprintf(g, gcap, "%.1f%%", sg.gradeD / 10.0f);
}

// The map tile. `header` draws the name and length · grade across its top.
void segMapTile(const seg::View& v, const seg::Segment& sg, const EpdRect& r,
                SegMapMode mode, float doneM, bool header, bool scaleBar, bool miles,
                uint8_t* fb) {
    segTile(r, false, fb);
    const seg::SegmentDb& db = *v.db;
    const float* X = db.x + sg.first;
    const float* Y = db.y + sg.first;
    const float* C = db.cum + sg.first;
    int top = r.y + 14;
    if (header) {
        char d[16], g[16], name[seg::NAME_BYTES + 1], fit[seg::NAME_BYTES + 3];
        segFacts(sg, miles, d, sizeof(d), g, sizeof(g));
        const char* parts[] = {d, g};
        const int fw = segDotsWidth(&Arial_L, parts, 2);
        const int base = r.y + 14 + epdc_digit_height(&Arial_B);
        segDots(&Arial_L, r.x + r.width - kSegPad - fw, base, parts, 2, false, ui::INK, fb);
        segUpper(sg.name, name, sizeof(name));
        fitText(&Arial_B, name, r.width - 2 * kSegPad - fw - 16, fit, sizeof(fit));
        ui::text(&Arial_B, r.x + kSegPad, base, fit, fb, EPD_DRAW_ALIGN_LEFT);
        top = base + 16;
    }
    // The drawing box, inside the tile, above the scale bar's strip.
    const int pad = mode == MAP_DONE ? 22 : 26;
    const int bx = r.x + pad, by = top + (header ? 8 : pad - 6);
    const int bw = r.width - 2 * pad;
    const int bh = r.y + r.height - (scaleBar ? 34 : pad) - by;
    float minX = sg.minX, maxX = sg.maxX, minY = sg.minY, maxY = sg.maxY;
    // Approaching: the rider in the frame too, when the start is close.
    const bool riderNear = mode == MAP_APPROACH && v.riderValid &&
                           sqrtf(v.riderX * v.riderX + v.riderY * v.riderY) < 1500;
    if (riderNear) {
        minX = fminf(minX, v.riderX); maxX = fmaxf(maxX, v.riderX);
        minY = fminf(minY, v.riderY); maxY = fmaxf(maxY, v.riderY);
    }
    const float spanX = fmaxf(maxX - minX, 50.0f), spanY = fmaxf(maxY - minY, 50.0f);
    const float k = fminf(bw / spanX, bh / spanY);
    const float midX = (minX + maxX) / 2, midY = (minY + maxY) / 2;
    const int cx = bx + bw / 2, cy = by + bh / 2;
    auto sx = [&](float x) { return cx + (int)lroundf((x - midX) * k); };
    auto sy = [&](float y) { return cy - (int)lroundf((y - midY) * k); };

    if (riderNear) {   // a dotted lead-in from the rider to the start
        float ph = 0;
        segDashed(sx(v.riderX), sy(v.riderY), sx(X[0]), sy(Y[0]), 2, 4, 9, ph, fb);
        epd_fill_circle(sx(v.riderX), sy(v.riderY), 6, ui::INK, fb);
    }
    if (mode == MAP_ACTIVE) {
        // Still to ride, thin and dashed; then the ridden part over it.
        float phase = 0;
        for (int i = 0; i + 1 < sg.nPts; ++i) {
            if (doneM >= C[i + 1]) continue;
            float ax = X[i], ay = Y[i];
            if (doneM > C[i]) {
                const float t = (doneM - C[i]) / fmaxf(C[i + 1] - C[i], 1e-3f);
                ax = X[i] + t * (X[i + 1] - X[i]);
                ay = Y[i] + t * (Y[i + 1] - Y[i]);
            }
            segDashed(sx(ax), sy(ay), sx(X[i + 1]), sy(Y[i + 1]), 3, 7, 14, phase, fb);
        }
        for (int i = 0; i + 1 < sg.nPts && doneM > C[i]; ++i) {
            float ex = X[i + 1], ey = Y[i + 1];
            if (doneM < C[i + 1]) {
                const float t = (doneM - C[i]) / fmaxf(C[i + 1] - C[i], 1e-3f);
                ex = X[i] + t * (X[i + 1] - X[i]);
                ey = Y[i] + t * (Y[i + 1] - Y[i]);
            }
            segThick(sx(X[i]), sy(Y[i]), sx(ex), sy(ey), 4, fb);
        }
    } else {
        const int rr = mode == MAP_DONE ? 4 : 2;
        for (int i = 0; i + 1 < sg.nPts; ++i)
            segThick(sx(X[i]), sy(Y[i]), sx(X[i + 1]), sy(Y[i + 1]), rr, fb);
    }

    // Start: an open circle. Finish: a flag square, two quarters filled.
    const int sr = mode == MAP_DONE ? 9 : 11;
    epd_fill_circle(sx(X[0]), sy(Y[0]), sr, ui::INK, fb);
    epd_fill_circle(sx(X[0]), sy(Y[0]), sr - 4, ui::PAPER, fb);
    const int fs = mode == MAP_DONE ? 16 : 18;
    const int fx = sx(X[sg.nPts - 1]) - fs / 2, fy = sy(Y[sg.nPts - 1]) - fs / 2;
    epd_fill_rect({fx, fy, fs, fs}, ui::INK, fb);
    epd_fill_rect({fx + 3, fy + 3, fs - 6, fs - 6}, ui::PAPER, fb);
    epd_fill_rect({fx, fy, fs / 2, fs / 2}, ui::INK, fb);
    epd_fill_rect({fx + fs / 2, fy + fs / 2, fs / 2, fs / 2}, ui::INK, fb);

    // The rider mid-effort: an arrow along the line, in a white disc.
    if (mode == MAP_ACTIVE && v.riderValid) {
        const int rx = sx(v.riderX), ry = sy(v.riderY);
        int i = 0;
        while (i + 2 < sg.nPts && C[i + 1] < doneM) ++i;
        const float dir = atan2f(X[i + 1] - X[i], Y[i + 1] - Y[i]) * 57.29578f;
        epd_fill_circle(rx, ry, 20, ui::INK, fb);
        epd_fill_circle(rx, ry, 17, ui::PAPER, fb);
        segArrow(rx, ry, dir, 24, ui::INK, fb);
    }

    if (scaleBar) {
        char lab[16];
        const float barM = segScaleLen(bw / 4.0f / k, miles, lab, sizeof(lab));
        const int barW = (int)lroundf(barM * k);
        const int sbx = r.x + kSegPad, sby = r.y + r.height - 18;
        epd_fill_rect({sbx, sby, barW, 3}, ui::INK, fb);
        ui::text(&Arial_L, sbx + barW + 8, sby + 5, lab, fb, EPD_DRAW_ALIGN_LEFT);
    }
}

// The elevation tile. `doneM` < 0 = nothing ridden (all hatched); >= lenM =
// all ridden (all solid). `rightText` goes in the header's right.
void segProfileTile(const seg::View& v, const seg::Segment& sg, const EpdRect& r,
                    float doneM, bool marker, const char* rightText, uint8_t* fb) {
    segTile(r, false, fb);
    const int lb = segLabel(r, "ELEVATION", ui::INK, fb);
    ui::text(&Arial_L, r.x + r.width - kSegPad, lb, rightText, fb, EPD_DRAW_ALIGN_RIGHT);
    const int x0 = r.x + kSegPad, w = r.width - 2 * kSegPad;
    const int top = lb + 12, base = r.y + r.height - 12;
    if (!sg.hasElev || sg.lenM <= 0) {
        epd_fill_rect({x0, base, w, 2}, ui::INK, fb);
        ui::text(&Arial_L, r.x + r.width / 2, (top + base) / 2 + 6, "NO ELEVATION - SYNC AGAIN",
                 fb, EPD_DRAW_ALIGN_CENTER, ui::DARK);
        return;
    }
    // A flat segment must not look like a wall: at least 20 m of range.
    float lo = sg.minElevM, hi = sg.maxElevM;
    if (hi - lo < 20) {
        const float mid = (hi + lo) / 2;
        lo = mid - 10;
        hi = mid + 10;
    }
    const int h = base - top;
    const int doneX = doneM < 0 ? x0 - 1 : x0 + (int)lroundf(fminf(doneM / sg.lenM, 1) * w);
    const seg::SegmentDb& db = *v.db;
    int prevY = -1;
    for (int c = 0; c < w; ++c) {
        const float e = seg::elevAt(db, sg, (c + 0.5f) / w * sg.lenM);
        const int y = base - (int)lroundf((e - lo) / (hi - lo) * h);
        const int x = x0 + c;
        if (x < doneX) {
            epd_fill_rect({x, y, 1, base - y}, ui::INK, fb);
        } else {
            // 45 degree hatch, 2 px lines every 6, under a 3 px outline.
            for (int yy = y; yy < base; ++yy)
                if ((x + yy) % 6 < 2) epd_draw_pixel(x, yy, ui::INK, fb);
            const int ya0 = prevY < 0 ? y : prevY;
            const int ya = ya0 < y ? ya0 : y, yb = ya0 < y ? y : ya0;
            epd_fill_rect({x, ya - 1, 1, yb - ya + 3}, ui::INK, fb);
        }
        prevY = y;
    }
    epd_fill_rect({x0, base, w, 2}, ui::INK, fb);
    if (marker && doneM >= 0 && doneM < sg.lenM)
        epd_fill_rect({doneX - 1, top - 6, 3, base - top + 6}, ui::INK, fb);
}

// "68 - 200 M" in the rider's units.
void segElevRange(const seg::Segment& sg, bool miles, char* out, size_t cap) {
    if (!sg.hasElev) { snprintf(out, cap, "--"); return; }
    snprintf(out, cap, "%d - %d %s", (int)lroundf(units::elev(sg.minElevM, miles)),
             (int)lroundf(units::elev(sg.maxElevM, miles)), units::elevLabel(miles));
}

// A tile with a label and one big value (and an optional unit after it),
// centred in the space under the label.
void segValueTile(const EpdRect& r, const char* label, const char* value,
                  const char* unit, bool inverted, uint8_t* fb) {
    static const EpdFont* const faces[] = {&Impact_B, &Impact_M, &Impact_A, &Impact_V, &Impact_T};
    segTile(r, inverted, fb);
    const uint8_t fg = inverted ? ui::PAPER : ui::INK;
    const int lb = segLabel(r, label, fg, fb);
    const int uw = unit && unit[0] ? ui::textWidth(&Arial_L, unit) + 8 : 0;
    const int maxH = r.height >= 150 ? 72 : 48;
    const EpdFont* f = segFit(faces, 5, value, r.width - 2 * kSegPad - uw, maxH);
    const int dh = epdc_digit_height(f);
    const int base = unit && unit[0] ? r.y + r.height - 16
                                     : (lb + 6 + r.y + r.height) / 2 + dh / 2;
    const int vw = ui::textWidth(f, value);
    const int x = r.x + (r.width - vw - uw) / 2;
    ui::text(f, x, base, value, fb, EPD_DRAW_ALIGN_LEFT, fg);
    if (uw) ui::text(&Arial_L, x + vw + 8, base - 6, unit, fb, EPD_DRAW_ALIGN_LEFT, fg);
}

// Centred message block for the states with nothing to draw.
void segMessage(int mid, const char* head, const char* l1, const char* l2,
                uint8_t* fb) {
    const int W = epd_rotated_display_width();
    ui::text(&Impact_M, W / 2, mid, head, fb, EPD_DRAW_ALIGN_CENTER);
    char line[96];
    if (l1 && l1[0]) {
        fitText(&Arial_B, l1, ui::CONTENT_W, line, sizeof(line));
        ui::text(&Arial_B, W / 2, mid + 56, line, fb, EPD_DRAW_ALIGN_CENTER, ui::DARK);
    }
    if (l2 && l2[0]) {
        fitText(&Arial_B, l2, ui::CONTENT_W, line, sizeof(line));
        ui::text(&Arial_B, W / 2, mid + 88, line, fb, EPD_DRAW_ALIGN_CENTER, ui::DARK);
    }
}

// --- The three layouts --------------------------------------------------

void segOnSegment(const RideState& s, const seg::View& v, const seg::Segment* sg,
                  int shrink, uint8_t* fb) {
    const bool power = s.powerConnected, hr = s.hrConnected;
    const bool sensors = power || hr;
    int y = kSegTop;
    char t[24], u[24];

    // Map and elevation take what the time / delta and sensor rows leave,
    // down to the footer; the map gets the sensor row's height when there
    // is none.
    const EpdRect map = {kSegX, y, kSegW, (sensors ? 396 : 522) - shrink};
    if (sg) segMapTile(v, *sg, map, MAP_ACTIVE, v.doneM, true, true, s.useMiles, fb);
    else segTile(map, false, fb);
    if (v.phase == seg::ACTIVE && v.offRoute) {
        const EpdRect band = {map.x, map.y + map.height - 52, map.width, 52};
        epd_fill_rect(band, ui::INK, fb);
        ui::label(band.x + band.width / 2, band.y + 34, "OFF THE SEGMENT - GET BACK ON",
                  fb, ui::PAPER, &Arial_L);
    }
    y += map.height + kSegGap;
    const EpdRect elev = {kSegX, y, kSegW, 142};
    if (sg) {
        segElevRange(*sg, s.useMiles, t, sizeof(t));
        segProfileTile(v, *sg, elev, v.doneM, true, t, fb);
    } else {
        segTile(elev, false, fb);
    }
    y += elev.height + kSegGap;

    // SEGMENT TIME and the PR delta.
    segFmtTime(t, sizeof(t), v.elapsedMs);
    segValueTile({kSegX, y, kSegHalfW, 166}, "SEGMENT TIME", t, nullptr, false, fb);
    const char* label;
    bool inv = false;
    if (v.phase == seg::ABANDONED) {
        label = "ABANDONED";
        snprintf(u, sizeof(u), "--");
    } else if (!v.haveDelta) {
        label = "NO PR YET";
        snprintf(u, sizeof(u), "--");
    } else {
        segFmtDelta(u, sizeof(u), v.deltaMs);
        const bool even = u[0] != '+' && u[0] != '-';
        label = even ? "ON PR PACE" : v.deltaMs < 0 ? "AHEAD OF PR" : "BEHIND PR";
        inv = !even && v.deltaMs < 0;
    }
    segValueTile({kSegX + kSegHalfW + kSegGap, y, kSegHalfW, 166}, label, u, nullptr, inv, fb);
    y += 166 + kSegGap;

    // POWER / HEART RATE, only while they report; one alone spans the row.
    if (sensors) {
        const int w = power && hr ? kSegHalfW : kSegW;
        int x = kSegX;
        if (power) {
            const uint16_t p = s.power3sW != 0xFFFF ? s.power3sW : s.powerW;
            if (p == 0xFFFF) snprintf(t, sizeof(t), "--");
            else snprintf(t, sizeof(t), "%u", (unsigned)p);
            segValueTile({x, y, w, 112}, "POWER", t, "W", false, fb);
            x += w + kSegGap;
        }
        if (hr) {
            if (s.heartRateBpm == 0xFF) snprintf(t, sizeof(t), "--");
            else snprintf(t, sizeof(t), "%u", (unsigned)s.heartRateBpm);
            segValueTile({x, y, w, 112}, "HEART RATE", t, "BPM", false, fb);
        }
    }
}

void segApproach(const RideState& s, const seg::View& v, const seg::Segment& sg,
                 int shrink, uint8_t* fb) {
    char t[24];
    int y = kSegTop;
    segMapTile(v, sg, {kSegX, y, kSegW, 360 - shrink}, MAP_APPROACH, -1, true, true,
               s.useMiles, fb);
    y += 360 - shrink + kSegGap;
    segElevRange(sg, s.useMiles, t, sizeof(t));
    segProfileTile(v, sg, {kSegX, y, kSegW, 180}, -1, false, t, fb);
    y += 180 + kSegGap;

    // TO START: an arrow (north up, like the map) and the distance.
    float distM = v.nearestM, brg = v.nearestBearingDeg;
    if (v.phase == seg::ARMED && v.riderValid) {
        distM = sqrtf(v.riderX * v.riderX + v.riderY * v.riderY);
        brg = seg::bearingDeg(-v.riderX, -v.riderY);
    }
    const EpdRect ts = {kSegX, y, kSegHalfW, 224};
    segTile(ts, false, fb);
    segLabel(ts, "TO START", ui::INK, fb);
    const char* unit;
    segDistParts(distM, s.useMiles, t, sizeof(t), &unit);
    static const EpdFont* const faces[] = {&Impact_A, &Impact_V, &Impact_T};
    const int uw = ui::textWidth(&Arial_L, unit);
    const EpdFont* f = segFit(faces, 3, t, ts.width - 2 * kSegPad - 50 - uw - 8, 60);
    const int vw = ui::textWidth(f, t);
    const int total = 40 + 10 + vw + 6 + uw;
    const int x0 = ts.x + (ts.width - total) / 2;
    const int base = ts.y + 44 + (ts.height - 44) / 2 + epdc_digit_height(f) / 2;
    segArrow(x0 + 20, base - epdc_digit_height(f) / 2, brg, 34, ui::INK, fb);
    ui::text(f, x0 + 50, base, t, fb, EPD_DRAW_ALIGN_LEFT);
    ui::text(&Arial_L, x0 + 50 + vw + 6, base - 4, unit, fb, EPD_DRAW_ALIGN_LEFT);

    if (sg.prSec > 0) segFmtTime(t, sizeof(t), sg.prSec * 1000u);
    else snprintf(t, sizeof(t), "--");
    segValueTile({kSegX + kSegHalfW + kSegGap, y, kSegHalfW, 224}, "YOUR PR", t, nullptr,
                 false, fb);
    y += 224 + kSegGap;

    const EpdRect strip = {kSegX, y, kSegW, 52};
    segTile(strip, false, fb);
    ui::label(strip.x + strip.width / 2, strip.y + 33,
              v.phase == seg::ARMED ? "READY - TIMING STARTS AS YOU GO"
                                    : "TIMING STARTS AT THE LINE",
              fb, ui::INK, &Arial_L);
}

void segDone(const RideState& s, const seg::View& v, const seg::Segment* sg,
             uint8_t* fb) {
    char t[24], buf[64];
    int y = kSegTop;
    const EpdRect map = {kSegX, y, kSegHalfW, 300};
    const EpdRect elev = {kSegX + kSegHalfW + kSegGap, y, kSegHalfW, 300};
    if (sg) {
        segMapTile(v, *sg, map, MAP_DONE, sg->lenM, false, false, s.useMiles, fb);
        if (sg->hasElev)
            snprintf(t, sizeof(t), "+%d %s", (int)lroundf(units::elev(sg->gainM, s.useMiles)),
                     units::elevLabel(s.useMiles));
        else
            snprintf(t, sizeof(t), "--");
        segProfileTile(v, *sg, elev, 1e9f, false, t, fb);
    } else {
        segTile(map, false, fb);
        segTile(elev, false, fb);
    }
    y += 300 + kSegGap;

    // NAME · DONE, the time, the details.
    char name[seg::NAME_BYTES + 1], fit[seg::NAME_BYTES + 3];
    segUpper(v.name, name, sizeof(name));
    const int doneW = ui::labelWidth(&Arial_L, "DONE");
    fitText(&Arial_L, name, kSegW - doneW - 40, fit, sizeof(fit));
    const int lb = y + 24;
    const int nw = ui::labelWidth(&Arial_L, fit);
    ui::label(kSegX + nw / 2, lb, fit, fb, ui::INK, &Arial_L);
    epd_fill_rect({kSegX + nw + 9, lb - 7, 4, 4}, ui::INK, fb);
    ui::label(kSegX + nw + 22 + doneW / 2, lb, "DONE", fb, ui::INK, &Arial_L);
    segFmtTime(t, sizeof(t), v.elapsedMs);
    static const EpdFont* const big[] = {&Impact_XL, &Impact_C, &Impact_H, &Impact_B};
    const EpdFont* tf = segFit(big, 4, t, kSegW, 170);
    const int tb = lb + 14 + epdc_digit_height(tf);
    ui::text(tf, kSegX - 4, tb, t, fb, EPD_DRAW_ALIGN_LEFT);

    char d[16], g[16], spd[24], pw[16], hb[24];
    units::navDist(d, sizeof(d), v.lenM, s.useMiles);
    snprintf(g, sizeof(g), "%.1f%%", v.gradeD / 10.0f);
    const float kmh = v.elapsedMs > 0 ? v.lenM / (v.elapsedMs / 1000.0f) * 3.6f : 0;
    snprintf(spd, sizeof(spd), "%.1f %s", units::speed(kmh, s.useMiles),
             s.useMiles ? "mph" : "km/h");
    const char* parts[5];
    int n = 0;
    parts[n++] = d;
    parts[n++] = g;
    parts[n++] = spd;
    if (v.avgPowerW != 0xFFFF) {
        snprintf(pw, sizeof(pw), "%u W", (unsigned)v.avgPowerW);
        parts[n++] = pw;
    }
    if (v.avgHrBpm) {
        snprintf(hb, sizeof(hb), "%u bpm", (unsigned)v.avgHrBpm);
        parts[n++] = hb;
    }
    // "avg" closes the line; on the last part so the dots stay between values.
    snprintf(buf, sizeof(buf), "%s avg", parts[n - 1]);
    parts[n - 1] = buf;
    // The body face when it fits, the label face when it doesn't; a part
    // dropped from the end only if even that is too wide.
    const EpdFont* df = segDotsWidth(&Arial_B, parts, n) <= kSegW ? &Arial_B : &Arial_L;
    while (n > 3 && segDotsWidth(df, parts, n) > kSegW) --n;
    segDots(df, kSegX, tb + 34, parts, n, false, ui::INK, fb);
    y = tb + 34 + 26;

    // The PR band.
    const EpdRect band = {kSegX, y, kSegW, 150};
    const bool pr = v.newPr;
    segTile(band, pr, fb);
    const uint8_t fg = pr ? ui::PAPER : ui::INK;
    char head[24], sub[32];
    if (pr && v.prSec > 0) {
        snprintf(head, sizeof(head), "NEW PR");
        segFmtTime(t, sizeof(t), v.prSec * 1000u);
        snprintf(sub, sizeof(sub), "WAS %s", t);
    } else if (pr) {
        snprintf(head, sizeof(head), "NEW PR");
        snprintf(sub, sizeof(sub), "YOUR FIRST EFFORT");
    } else {
        segFmtTime(t, sizeof(t), v.prSec * 1000u);
        snprintf(head, sizeof(head), "PR %s", t);
        snprintf(sub, sizeof(sub), v.haveDelta && v.deltaMs == 0 ? "TIED" : "SLOWER THAN YOUR PR");
    }
    const int hb2 = band.y + band.height / 2 + 6;
    ui::text(&Impact_V, band.x + 28, hb2, head, fb, EPD_DRAW_ALIGN_LEFT, fg);
    ui::label(band.x + 28 + ui::labelWidth(&Arial_L, sub) / 2, hb2 + 32, sub, fb, fg, &Arial_L);
    if (v.haveDelta) {
        segFmtDelta(t, sizeof(t), v.deltaMs);
        ui::text(&Impact_M, band.x + band.width - 28, band.y + band.height / 2 +
                 epdc_digit_height(&Impact_M) / 2, t, fb, EPD_DRAW_ALIGN_RIGHT, fg);
    }
}

}  // namespace

void ui_render_segment(const RideState& s, const seg::View& v, uint8_t* fb) {
    g_dashToned = false;
    g_tonedCount = 0;
    // No title: the bar as the ride pages wear it, clock and phone, the
    // GPS / sensor / pause chips, battery.
    ui::statusBar(s, fb);
    // Two or more relevant segments: the list pager across the bottom
    // (ui_render_pager, as Navigate and Ride History), "n / N" between its
    // arrows; the tiles above give up its height. The finished layout ends
    // above it anyway.
    const bool paged = v.listCount >= 2;
    const int shrink = paged ? kSegPagedShrink : 0;
    // No rule: the tiles' own borders end the content, as between tiles.
    if (paged) ui_render_pager(v.listPos - 1, 1, v.listCount, nullptr, fb, true, false);
    char buf[96];

    const seg::Segment* sg =
        v.db && v.segIndex >= 0 && v.segIndex < v.db->count ? &v.db->segs[v.segIndex] : nullptr;

    switch (v.phase) {
        case seg::ACTIVE:
        case seg::ABANDONED:
            segOnSegment(s, v, sg, shrink, fb);
            return;
        case seg::DONE:
            segDone(s, v, sg, fb);
            return;
        case seg::ARMED:
            if (sg) { segApproach(s, v, *sg, shrink, fb); return; }
            break;
        case seg::IDLE:
            if (v.haveNearest && sg) { segApproach(s, v, *sg, shrink, fb); return; }
            break;
    }
    if (v.count <= 0) {
        segMessage(420, "NO SEGMENTS", "Star segments on Strava, then in the app:",
                   "Settings > Accounts > Strava > Sync.", fb);
        return;
    }
    snprintf(buf, sizeof(buf), "%d starred segment%s on the device.", v.count,
             v.count == 1 ? "" : "s");
    segMessage(420, s.gpsFix || s.phoneFixValid ? "NONE NEARBY" : "NO GPS FIX",
               s.gpsFix || s.phoneFixValid ? "None of them starts within 5 km."
                                           : "Waiting for a position.",
               buf, fb);
}
