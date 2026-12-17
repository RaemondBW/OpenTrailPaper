#!/usr/bin/env python3
"""Exercise the actual injected driver guard with a virtual tick counter."""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import epd_completion_patch as patch

driver = ROOT / '.pio/libdeps/t5s3-painter/EPD Painter/src'
inputs = tuple((driver / ('EPD_Painter.' + ext)).read_text() for ext in ('h', 'cpp'))
patched = patch.patched(*inputs)
assert patch.patched(*patched) == patched
assert patch.GUARD in patched[0]
assert patched[1].count('PanelPowerGuard guard(*this)') == 3
try:
    patch.patched('unrecognized', '')
except ValueError:
    pass
else:
    raise AssertionError('unexpected driver accepted')

test = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
using TickType_t = uint32_t;
using SemaphoreHandle_t = int*;
constexpr unsigned portMAX_DELAY = UINT32_MAX;
constexpr int pdPASS = 1;
#define pdMS_TO_TICKS(n) (n)
static unsigned now = UINT32_MAX - 1500, locks, starts, stops;
static int sems[3], nsem = 0;
static void (*worker)(void*);
static int* xSemaphoreCreateMutex() { return &sems[nsem++]; }
static int* xSemaphoreCreateBinary() { return &sems[nsem++]; }
static void vSemaphoreDelete(int*) {}
static void xSemaphoreGive(int* s) { *s = 1; }
static TickType_t xTaskGetTickCount() { return now; }
static int xTaskCreate(void (*task)(void*), const char*, int, void*, int, void*) {
    worker = task;
    return pdPASS;
}
static bool otpPanelBegin() { ++locks; return true; }
static void otpPanelEnd(bool held) { assert(held && locks); --locks; }

// Run a single event or timeout through the real worker loop. A second
// wait suspends the mock task and reports its newly chosen deadline.
static int turns;
static void xSemaphoreTake(int* s, TickType_t delay) {
    if (s == &sems[1] && turns++) throw delay;
    if (s == &sems[2] && !*s) now += delay;
    *s = 0;
}
static unsigned step() {
    turns = 0;
    try { worker(nullptr); } catch (TickType_t timeout) { return timeout; }
    abort();
}
struct EPD_Painter {
    int _idle_timeout_s = 4;
    void powerOn() { assert(locks); ++starts; }
    void powerOff() { assert(locks == 1); ++stops; }
''' + patch.GUARD + r'''
};
int main() {
    using Guard = EPD_Painter::PanelPowerGuard;
    EPD_Painter panel;
    assert(Guard::begin(panel));
    assert(Guard::waitOff(1));
    {
        Guard clear(panel);
        { Guard paint(panel); assert(locks == 2 && starts == 1); }
        now += 6000; // Wrap during a drive longer than the timeout.
        assert(step() == portMAX_DELAY && !stops && locks == 1);
    }
    assert(!locks && step() == 4000);
    now += 3999;
    assert(step() == 1 && !stops);
    {
        Guard again(panel);
        now += 50;
        assert(step() == portMAX_DELAY && !stops);
    }
    assert(step() == 4000 && !locks && starts == 1);
    assert(!Guard::waitOff(400));
    assert(step() == 3600);
    now += 3600;
    assert(step() == portMAX_DELAY && stops == 1 && !locks);
    assert(Guard::waitOff(1));
    { Guard again(panel); }
    assert(starts == 2 && !Guard::waitOff(10)); // stale off token
    assert(step() == 3990);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = str(Path(tmp) / 'panel')
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-x', 'c++',
                    '-o', exe, '-'], input=test, text=True, check=True)
    subprocess.run([exe], timeout=5, check=True)
print('Panel nested drive, wrap, rearm, timeout and stale completion passed')
