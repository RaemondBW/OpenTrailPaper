#include "task_events.h"
#include "media.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <string.h>

#include "diag.h"

namespace {

MediaState g_state;
volatile uint32_t g_version = 0;
// millis() of the last AMS attribute update; 0 = never. Gates the app's
// metadata feed (Apple Music only) so it can't fight AMS over the same page.
uint32_t g_amsMs = 0;
constexpr uint32_t AMS_LIVE_MS = 20000;

void bump() {
    g_version = g_version + 1;
    events::link().post();
    events::server().post();
    events::ui().post();
}

// Incoming art staging: 8-bit grayscale, or tone indices the phone already
// dithered (base-5, three pixels per byte — see beginToneArt).
uint8_t* g_rx = nullptr;
size_t g_rxLen = 0, g_rxCap = 0;
int g_rxW = 0, g_rxH = 0;
bool g_rxTones = false;
// Bumped on every title change. Art records the generation it began under and
// is thrown away at commit if the track changed mid-transfer: art for the old
// track must never land under the new title. (A counter, not a free, because
// the title changes on the NimBLE host task while commit runs on the server
// task.)
volatile uint32_t g_trackGen = 0;
uint32_t g_rxGen = 0;

// AMS track identity changes (title/artist/album), for the app feed.
volatile uint32_t g_amsTrackVer = 0;
volatile uint32_t g_amsTrackMs = 0;
void amsTrackChanged() {
    g_amsTrackVer = g_amsTrackVer + 1;
    if (g_amsTrackVer == 0) g_amsTrackVer = 1;   // 0 means "never"
    g_amsTrackMs = millis();
}

// Published art (panel tones, one byte per pixel).
uint8_t* g_art = nullptr;

constexpr int ART_MAX = 320;   // the content column is 492 px; 320 is plenty

// The tones this panel actually renders. Nibbles 0x4-0xE read as white on this
// glass (see the panel-greys note in ui_render.h), so the palette is black,
// the three dark greys, and white. Tone-index art uses these indices 0-4.
const uint8_t kTone[5] = {0x00, 0x11, 0x22, 0x33, 0xFF};

void freeRx() {
    if (g_rx) { heap_caps_free(g_rx); g_rx = nullptr; }
    g_rxLen = g_rxCap = 0;
    g_rxW = g_rxH = 0;
    g_rxTones = false;
}

bool allocRx(int w, int h, size_t cap, bool tones) {
    freeRx();
    if (w <= 0 || h <= 0 || w > ART_MAX || h > ART_MAX) return false;
    g_rx = (uint8_t*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!g_rx) return false;
    g_rxCap = cap;
    g_rxW = w;
    g_rxH = h;
    g_rxLen = 0;
    g_rxTones = tones;
    g_rxGen = g_trackGen;
    return true;
}

void publishArt(uint8_t* out, const char* how) {
    if (g_art) heap_caps_free(g_art);
    g_art = out;
    g_state.art = g_art;
    g_state.artW = g_rxW;
    g_state.artH = g_rxH;
    diag::log("media: art %dx%d %s", g_rxW, g_rxH, how);
    freeRx();
    bump();
}

void copyStr(char* dst, size_t cap, const char* src) {
    if (!src) src = "";
    snprintf(dst, cap, "%s", src);
}

}  // namespace

namespace media {

const MediaState& get() { return g_state; }
uint32_t version() { return g_version; }

void dropArt() {
    if (g_art) { heap_caps_free(g_art); g_art = nullptr; }
    g_state.art = nullptr;
    g_state.artW = g_state.artH = 0;
}

bool amsLive() { return g_amsMs && millis() - g_amsMs < AMS_LIVE_MS; }
uint32_t amsTrackVersion() { return g_amsTrackVer; }
uint32_t amsTrackChangedMs() { return g_amsTrackMs; }

void setMeta(bool playing, uint16_t posSec, uint16_t durSec,
             const char* title, const char* artist, const char* album) {
    // AMS is authoritative while it flows: it sees every player, the app path
    // sees only Apple Music, and two writers disagreeing about "the" track
    // makes the page flicker between them.
    if (amsLive()) return;
    // A track change with the art from the last track under it is a lie worth
    // preventing: the phone always follows metadata with new art (or none),
    // so stale art is dropped the moment the title stops matching.
    if (strncmp(g_state.title, title ? title : "", sizeof(g_state.title)) != 0) {
        dropArt();
        g_trackGen = g_trackGen + 1;
    }
    g_state.present = true;
    g_state.playing = playing;
    g_state.posSec = posSec;
    g_state.posMs = (uint32_t)posSec * 1000;
    g_state.rate = 1.0f;
    g_state.durSec = durSec;
    g_state.posAtMs = millis();
    copyStr(g_state.title, sizeof(g_state.title), title);
    copyStr(g_state.artist, sizeof(g_state.artist), artist);
    copyStr(g_state.album, sizeof(g_state.album), album);
    bump();
}

bool beginArt(int w, int h) {
    return allocRx(w, h, (size_t)w * h, false);
}

bool beginToneArt(int w, int h) {
    return allocRx(w, h, ((size_t)w * h + 2) / 3, true);
}

void artData(const uint8_t* data, size_t len) {
    if (!g_rx) return;
    if (g_rxLen + len > g_rxCap) len = g_rxCap - g_rxLen;
    memcpy(g_rx + g_rxLen, data, len);
    g_rxLen += len;
}

void commitArt() {
    if (!g_rx || g_rxLen < g_rxCap) { freeRx(); return; }
    if (g_rxGen != g_trackGen) {
        diag::log("media: art for the previous track dropped");
        freeRx();
        return;
    }

    const size_t px = (size_t)g_rxW * g_rxH;
    uint8_t* out = (uint8_t*)heap_caps_malloc(px, MALLOC_CAP_SPIRAM);
    if (!out) { freeRx(); return; }

    if (g_rxTones) {
        // Already dithered on the phone: unpack base-5 triples, first pixel in
        // the lowest digit. A digit past 4 (byte > 124) is corrupt -> white.
        for (size_t i = 0; i < px; ++i) {
            uint8_t b = g_rx[i / 3];
            uint8_t d = i % 3 == 0 ? b % 5 : i % 3 == 1 ? (b / 5) % 5 : (b / 25) % 5;
            out[i] = b > 124 ? 0xFF : kTone[d];
        }
        publishArt(out, "tones");
        return;
    }

    // Floyd-Steinberg down to kTone, with their APPROXIMATE reflectances as
    // thresholds, not an even spread: crushing 0x11-0x33 into the midtones is
    // what keeps faces recognisable. The Android app runs the same dither
    // (ArtDither.kt) when it sends tone art instead.
    static const int kLum[5] = {0, 70, 120, 170, 255};

    // Error rows in internal RAM (2 x 322 ints), serpentine-free simple scan.
    const int W = g_rxW, H = g_rxH;
    int16_t* err = (int16_t*)calloc(2 * (W + 2), sizeof(int16_t));
    if (!err) { heap_caps_free(out); freeRx(); return; }
    int16_t* cur = err + 1;
    int16_t* nxt = err + (W + 2) + 1;
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            int v = g_rx[y * W + x] + cur[x];
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            int best = 0, bestD = 999;
            for (int k = 0; k < 5; ++k) {
                int d = v - kLum[k];
                if (d < 0) d = -d;
                if (d < bestD) { bestD = d; best = k; }
            }
            out[y * W + x] = kTone[best];
            int e = v - kLum[best];
            cur[x + 1] += e * 7 / 16;
            nxt[x - 1] += e * 3 / 16;
            nxt[x]     += e * 5 / 16;
            nxt[x + 1] += e * 1 / 16;
        }
        int16_t* t = cur; cur = nxt; nxt = t;
        memset(nxt - 1, 0, (W + 2) * sizeof(int16_t));
    }
    free(err);
    publishArt(out, "dithered");
}

void amsTitle(const char* title) {
    g_amsMs = millis();
    if (strncmp(g_state.title, title ? title : "",
                sizeof(g_state.title)) != 0) {
        dropArt();
        g_trackGen = g_trackGen + 1;
        amsTrackChanged();
        snprintf(g_state.title, sizeof(g_state.title), "%s",
                 title ? title : "");
        // A fresh track: elapsed restarts unless AMS says otherwise in the
        // PlaybackInfo that follows a track change.
        g_state.posSec = 0;
        g_state.posMs = 0;
        g_state.posAtMs = millis();
    }
    g_state.present = true;
    bump();
}

void amsArtist(const char* artist) {
    g_amsMs = millis();
    if (strncmp(g_state.artist, artist ? artist : "", sizeof(g_state.artist)) != 0)
        amsTrackChanged();
    snprintf(g_state.artist, sizeof(g_state.artist), "%s",
             artist ? artist : "");
    g_state.present = true;
    bump();
}

void amsAlbum(const char* album) {
    g_amsMs = millis();
    if (strncmp(g_state.album, album ? album : "", sizeof(g_state.album)) != 0)
        amsTrackChanged();
    snprintf(g_state.album, sizeof(g_state.album), "%s", album ? album : "");
    g_state.present = true;
    bump();
}

void amsPlayback(bool playing, float rate, float elapsedSec) {
    g_amsMs = millis();
    g_state.present = true;
    g_state.playing = playing;
    if (elapsedSec < 0) elapsedSec = 0;
    if (elapsedSec > 4000000.0f) elapsedSec = 4000000.0f;   // ~46 days: a stream
    g_state.posMs = (uint32_t)(elapsedSec * 1000.0f + 0.5f);
    g_state.posSec = g_state.posMs / 1000 > 0xFFFF ? 0xFFFF
                                                   : (uint16_t)(g_state.posMs / 1000);
    // A playing player always moves; one reporting rate 0 while "playing"
    // (seen mid-buffer) is held, which is what it is doing.
    g_state.rate = playing ? rate : 0.0f;
    g_state.posAtMs = millis();
    bump();
}

void amsDuration(uint16_t durSec) {
    g_amsMs = millis();
    g_state.durSec = durSec;
    bump();
}

void clearFromApp() {
    if (amsLive()) return;   // the app can't blank a track AMS still reports
    clear();
}

void toggleLocal() {
    if (!g_state.present) return;
    // Freeze the shown position at the moment of the press: pausing must stop
    // the bar, and resuming must not credit the paused time as playback.
    uint32_t now = millis();
    g_state.posMs = g_state.positionMs(now);
    g_state.posSec = g_state.posMs / 1000 > 0xFFFF ? 0xFFFF
                                                   : (uint16_t)(g_state.posMs / 1000);
    g_state.posAtMs = now;
    g_state.playing = !g_state.playing;
    if (g_state.playing && g_state.rate <= 0.0f) g_state.rate = 1.0f;
    bump();
}

void clear() {
    freeRx();
    if (g_art) { heap_caps_free(g_art); g_art = nullptr; }
    bool was = g_state.present;
    g_state = MediaState{};
    if (was) bump();
}

}  // namespace media
