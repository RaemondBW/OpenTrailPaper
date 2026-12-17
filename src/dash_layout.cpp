#include "dash_layout.h"

#include <string.h>
#include <stdio.h>

namespace {

// Field id (config file + BLE) and the caption drawn above the value. Indexed
// by DashField, so the order here must match the enum.
struct FieldInfo { const char* id; const char* label; };
const FieldInfo kFields[DF_COUNT] = {
    {"speed",      "SPEED"},
    {"avgspeed",   "AVG SPEED"},
    {"power3s",    "POWER · 3S"},
    {"power",      "POWER"},
    {"hr",         "HEART RATE"},
    {"cadence",    "CADENCE"},
    {"distance",   "DISTANCE"},
    {"ridetime",   "RIDE TIME"},
    {"movingtime", "MOVING TIME"},
    {"climb",      "CLIMB"},
    {"grade",      "GRADE"},
    {"altitude",   "ALTITUDE"},
    {"battery",    "BATTERY"},
    {"sats",       "SATELLITES"},
    {"clock",      "CLOCK"},
    {"routeleft",  "ROUTE LEFT"},
    {"radar",      "RADAR"},
    {"sensors",    "SENSORS"},
};

const char* kSizes[DZ_COUNT] = {"small", "medium", "large", "hero"};

bool tokenEq(const char* tok, size_t len, const char* candidate) {
    return strlen(candidate) == len && strncmp(tok, candidate, len) == 0;
}

}  // namespace

const DashLayout& dashDefaultLayout() {
    // Field for field what ui_render_dashboard drew before it was configurable:
    // the 3 s power hero, then heart rate / cadence and ride time / distance as
    // two half-width rows. A device with no config file must not look different.
    static DashLayout d = [] {
        DashLayout l;
        l.items[0] = {DF_POWER3S,    DZ_HERO,   false};
        l.items[1] = {DF_HEART_RATE, DZ_MEDIUM, true};
        l.items[2] = {DF_CADENCE,    DZ_MEDIUM, true};
        l.items[3] = {DF_RIDE_TIME,  DZ_MEDIUM, true};
        l.items[4] = {DF_DISTANCE,   DZ_MEDIUM, true};
        l.count = 5;
        return l;
    }();
    return d;
}

const char* dashFieldId(uint8_t field) {
    return field < DF_COUNT ? kFields[field].id : "";
}

const char* dashFieldLabel(uint8_t field) {
    return field < DF_COUNT ? kFields[field].label : "";
}

const char* dashSizeId(uint8_t size) {
    return size < DZ_COUNT ? kSizes[size] : "";
}

uint8_t dashFieldFromId(const char* id, size_t len) {
    for (uint8_t i = 0; i < DF_COUNT; ++i)
        if (tokenEq(id, len, kFields[i].id)) return i;
    return DF_COUNT;
}

uint8_t dashSizeFromId(const char* id, size_t len) {
    for (uint8_t i = 0; i < DZ_COUNT; ++i)
        if (tokenEq(id, len, kSizes[i])) return i;
    return DZ_COUNT;
}

const DashPages& dashDefaultPages() {
    static DashPages d = [] {
        DashPages p;
        p.pages[0].kind = DP_FIELDS;
        p.pages[0].layout = dashDefaultLayout();
        p.pages[1].kind = DP_MAP;
        p.count = 2;
        return p;
    }();
    return d;
}

int dashVerticalHeight(const int* rowHeights, int rowCount, int gutter, uint8_t heightPercent, bool bottomAligned) {
    if (rowCount <= 0) return 0;
    int total = (rowCount - 1) * gutter;
    for (int i = 0; i < rowCount; ++i) total += rowHeights[i];
    if (heightPercent >= 100) return total;
    const int wanted = total * heightPercent / 100;
    int bottom = 0;
    for (int i = 0; i < rowCount; ++i) {
        const int previous = i ? bottom - gutter : 0;
        bottom += rowHeights[bottomAligned ? rowCount - 1 - i : i];
        if (bottom + gutter >= wanted || i == rowCount - 1) {
            // A large hero above the bottom rows must not force a half-height
            // radar to fill the page. Prefer the closer row edge if readable.
            if (bottomAligned && previous >= 300 && wanted - previous < bottom - wanted)
                return previous;
            return bottom;
        }
        bottom += gutter;
    }
    return total;
}

void dashNormalizeLayout(DashLayout& layout) {
    bool hasVertical = false;
    int n = 0;
    for (int i = 0; i < layout.count && i < DASH_MAX_ITEMS; ++i) {
        DashItem item = layout.items[i];
        if (item.vertical) item.half = false; // migrate old numeric side tiles
        item.vertical = item.field == DF_RADAR;
        if (item.vertical) {
            if (hasVertical) continue;
            item.half = false;
            hasVertical = true;
        }
        if (!item.vertical || (item.heightPercent != 50 && item.heightPercent != 75))
            item.heightPercent = 100;
        if (!item.vertical) item.bottomAligned = false;
        layout.items[n++] = item;
    }
    layout.count = n;
}

bool dashParse(const char* text, DashLayout& out) {
    out.count = 0;
    if (!text) return false;

    const char* p = text;
    while (*p && out.count < DASH_MAX_ITEMS) {
        // One line at a time; `#` comments out the rest of it.
        const char* lineEnd = p;
        while (*lineEnd && *lineEnd != '\n') ++lineEnd;
        const char* cut = p;
        while (cut < lineEnd && *cut != '#') ++cut;

        // Field, size and placement tokens (vertical overrides half).
        const char* tok[6] = {};
        size_t tokLen[6] = {};
        int ntok = 0;
        const char* q = p;
        while (q < cut && ntok < 6) {
            while (q < cut && (*q == ' ' || *q == '\t' || *q == '\r')) ++q;
            if (q >= cut) break;
            const char* start = q;
            while (q < cut && *q != ' ' && *q != '\t' && *q != '\r') ++q;
            tok[ntok] = start;
            tokLen[ntok] = (size_t)(q - start);
            ++ntok;
        }

        if (ntok >= 1) {
            uint8_t f = dashFieldFromId(tok[0], tokLen[0]);
            // Skip the line, keep the file. A hand-edited config with one
            // misspelled field should cost that row, not the whole layout —
            // otherwise a typo silently reverts the rider to the default and
            // there is nothing on the panel to say why.
            if (f < DF_COUNT) {
                DashItem it;
                it.field = f;
                it.size = DZ_MEDIUM;
                it.half = false;
                if (ntok >= 2) {
                    uint8_t z = dashSizeFromId(tok[1], tokLen[1]);
                    if (z < DZ_COUNT) it.size = z;
                }
                for (int i = 1; i < ntok; ++i)
                    if (tokenEq(tok[i], tokLen[i], "half")) it.half = true;
                for (int i = 1; i < ntok; ++i)
                    if (tokenEq(tok[i], tokLen[i], "vertical")) it.vertical = true;
                for (int i = 1; i < ntok; ++i) {
                    if (tokenEq(tok[i], tokLen[i], "height=50")) it.heightPercent = 50;
                    if (tokenEq(tok[i], tokLen[i], "height=75")) it.heightPercent = 75;
                    if (tokenEq(tok[i], tokLen[i], "height=100")) it.heightPercent = 100;
                    if (tokenEq(tok[i], tokLen[i], "position=bottom")) it.bottomAligned = true;
                    if (tokenEq(tok[i], tokLen[i], "position=top")) it.bottomAligned = false;
                }
                out.items[out.count++] = it;
            }
        }

        if (!*lineEnd) break;
        p = lineEnd + 1;
    }

    // An empty result means the file was blank, all comments, or all typos —
    // in every case the caller is better off with the default than a blank panel.
    dashNormalizeLayout(out);
    return out.count > 0;
}

namespace {

// Append one layout's item lines; returns false on truncation.
bool serializeItems(const DashLayout& input, char* out, size_t cap, size_t& n) {
    DashLayout layout = input;
    dashNormalizeLayout(layout);
    for (int i = 0; i < layout.count; ++i) {
        const DashItem& it = layout.items[i];
        if (it.field >= DF_COUNT || it.size >= DZ_COUNT) continue;
        int w = snprintf(out + n, cap - n, "%-10s %-6s%s%s%s\n", dashFieldId(it.field),
                         dashSizeId(it.size), it.vertical ? " vertical" : it.half ? " half" : "",
                         it.heightPercent == 50 ? " height=50" : it.heightPercent == 75 ? " height=75" : "",
                         it.bottomAligned ? " position=bottom" : "");
        if (w < 0 || (size_t)w >= cap - n) return false;
        n += (size_t)w;
    }
    return true;
}

// Two lines, not five: this text crosses BLE on every sync, and the wire
// budget matters more than prose — the format is documented in dash_layout.h.
const char kHeader[] =
    "# OpenTrailPaper dashboard layout\n"
    "# <field> <small|medium|large|hero> [half|vertical] [height=50|75|100]; 'page' or 'page music' starts a new page\n";

}  // namespace

size_t dashSerialize(const DashLayout& layout, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    size_t n = 0;
    int w = snprintf(out, cap, "%s", kHeader);
    if (w < 0 || (size_t)w >= cap) return 0;
    n = (size_t)w;
    if (!serializeItems(layout, out, cap, n)) return 0;
    return n;
}

bool dashParsePages(const char* text, DashPages& out) {
    // Full reset, not just the count: a reused struct must not inherit the
    // previous parse's map-strip fields when the new text omits the `map` line.
    out = DashPages{};
    if (!text) return false;

    // Parse into a scratch page; commit it whenever a `page` line (or the end
    // of the text) closes it. A field page that collected nothing is dropped —
    // a config of nothing but `page` lines must not become blank panels.
    DashPage cur;
    bool sawMap = false;
    auto commit = [&] {
        dashNormalizeLayout(cur.layout);
        bool keep = cur.kind != DP_FIELDS || cur.layout.count > 0;
        if (cur.kind == DP_MAP) {
            if (sawMap) keep = false;   // exactly one map, first wins
            else sawMap = true;
        }
        if (keep && out.count < DASH_MAX_PAGES) out.pages[out.count++] = cur;
        cur = DashPage{};
    };

    const char* p = text;
    for (;;) {
        const char* lineEnd = p;
        while (*lineEnd && *lineEnd != '\n') ++lineEnd;
        const char* cut = p;
        while (cut < lineEnd && *cut != '#') ++cut;

        // Field, size, half, vertical and optional height; map uses four tokens.
        const char* tok[6] = {};
        size_t tokLen[6] = {};
        int ntok = 0;
        const char* q = p;
        while (q < cut && ntok < 6) {
            while (q < cut && (*q == ' ' || *q == '\t' || *q == '\r')) ++q;
            if (q >= cut) break;
            const char* start = q;
            while (q < cut && *q != ' ' && *q != '\t' && *q != '\r') ++q;
            tok[ntok] = start;
            tokLen[ntok] = (size_t)(q - start);
            ++ntok;
        }

        if (ntok >= 1 && tokenEq(tok[0], tokLen[0], "page")) {
            commit();
            if (ntok >= 2 && tokenEq(tok[1], tokLen[1], "music"))
                cur.kind = DP_MUSIC;
            else if (ntok >= 2 && tokenEq(tok[1], tokLen[1], "map"))
                cur.kind = DP_MAP;
            else if (ntok >= 2 && tokenEq(tok[1], tokLen[1], "workout"))
                cur.kind = DP_WORKOUT;
            else if (ntok >= 2 && tokenEq(tok[1], tokLen[1], "stopwatch"))
                cur.kind = DP_STOPWATCH;
            else if (ntok >= 2 && tokenEq(tok[1], tokLen[1], "segment")) {
                cur.kind = DP_SEGMENT;
                cur.autoShow = !(ntok >= 3 && tokenEq(tok[2], tokLen[2], "manual"));
            }
        } else if (ntok >= 1 && tokenEq(tok[0], tokLen[0], "map")) {
            // `map <field> <field> <field>` — the map screen's data strip.
            // Position-independent; a missing/typo'd token keeps that slot's
            // default rather than dropping the line.
            for (int i = 0; i < 3 && i + 1 < ntok; ++i) {
                uint8_t f = dashFieldFromId(tok[i + 1], tokLen[i + 1]);
                if (f < DF_COUNT && f != DF_RADAR && f != DF_SENSORS) out.mapFields[i] = f;
            }
        } else if (ntok >= 1 && cur.kind == DP_FIELDS &&
                   cur.layout.count < DASH_MAX_ITEMS) {
            uint8_t f = dashFieldFromId(tok[0], tokLen[0]);
            if (f < DF_COUNT) {
                DashItem it;
                it.field = f;
                it.size = DZ_MEDIUM;
                it.half = false;
                if (ntok >= 2) {
                    uint8_t z = dashSizeFromId(tok[1], tokLen[1]);
                    if (z < DZ_COUNT) it.size = z;
                }
                for (int i = 1; i < ntok; ++i)
                    if (tokenEq(tok[i], tokLen[i], "half")) it.half = true;
                for (int i = 1; i < ntok; ++i)
                    if (tokenEq(tok[i], tokLen[i], "vertical")) it.vertical = true;
                for (int i = 1; i < ntok; ++i) {
                    if (tokenEq(tok[i], tokLen[i], "height=50")) it.heightPercent = 50;
                    if (tokenEq(tok[i], tokLen[i], "height=75")) it.heightPercent = 75;
                    if (tokenEq(tok[i], tokLen[i], "height=100")) it.heightPercent = 100;
                    if (tokenEq(tok[i], tokLen[i], "position=bottom")) it.bottomAligned = true;
                    if (tokenEq(tok[i], tokLen[i], "position=top")) it.bottomAligned = false;
                }
                cur.layout.items[cur.layout.count++] = it;
            }
        }

        if (!*lineEnd) break;
        p = lineEnd + 1;
    }
    commit();
    // A config from before the map was a page: it belongs at the end, exactly
    // where the old fixed cycle put it.
    if (!sawMap && out.count < DASH_MAX_PAGES) {
        out.pages[out.count].kind = DP_MAP;
        out.pages[out.count].layout = DashLayout{};
        out.count++;
    }
    // A config that is ONLY the map has nothing to ride with — callers fall
    // back to the default, same as an empty file.
    bool content = false;
    for (int i = 0; i < out.count; ++i)
        if (out.pages[i].kind != DP_MAP) content = true;
    return content;
}

size_t dashSerializePages(const DashPages& pages, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    size_t n = 0;
    int w = snprintf(out, cap, "%s", kHeader);
    if (w < 0 || (size_t)w >= cap) return 0;
    n = (size_t)w;
    w = snprintf(out + n, cap - n, "map %s %s %s\n",
                 dashFieldId(pages.mapFields[0]), dashFieldId(pages.mapFields[1]),
                 dashFieldId(pages.mapFields[2]));
    if (w < 0 || (size_t)w >= cap - n) return 0;
    n += (size_t)w;
    for (int i = 0; i < pages.count; ++i) {
        const DashPage& pg = pages.pages[i];
        if (i > 0 || pg.kind != DP_FIELDS) {
            // The first field page needs no `page` line — that is exactly what
            // keeps a one-page config byte-compatible with the old format.
            w = snprintf(out + n, cap - n, "%s",
                         pg.kind == DP_MUSIC     ? "page music\n"
                         : pg.kind == DP_MAP     ? "page map\n"
                         : pg.kind == DP_WORKOUT ? "page workout\n"
                         : pg.kind == DP_STOPWATCH ? "page stopwatch\n"
                         : pg.kind == DP_SEGMENT
                             ? (pg.autoShow ? "page segment\n"
                                            : "page segment manual\n")
                             : "page\n");
            if (w < 0 || (size_t)w >= cap - n) return 0;
            n += (size_t)w;
        }
        if (pg.kind == DP_FIELDS && !serializeItems(pg.layout, out, cap, n))
            return 0;
    }
    return n;
}
