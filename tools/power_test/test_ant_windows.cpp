// Run the same BLE-task controller against a fake clock and scanner. Every
// transition checks the ordering of scan cancellation, watchdog and PM lock.
#include <atomic>
#include <cassert>
#include <initializer_list>
#include <cstdio>
#include <cstring>
#include "ant_espphy.h"
#include "ant_windows.h"
#include "ant_mac.h"

using esp_pm_lock_handle_t = void*;
using esp_timer_handle_t = void*;
using SemaphoreHandle_t = void*;
#define ESP_ERROR_CHECK(x) assert((x) == 0)
#define ESP_OK 0
#define portMAX_DELAY 0xffffffff
#define pdMS_TO_TICKS(ms) (ms)
#define PM_BLE_XTAL 1
constexpr unsigned KIND_COUNT = 3;
struct {
    ant_mac_t mac{};
    void* lock = nullptr;
    ant_espphy_t phy{};
} node;
ant_windows::Confidence confidence[KIND_COUNT];
uint32_t us = 0xffff1000, now = 0xfffffc00;
bool nodeUp = true, searching = false, tapRemaining = false, pairing = false;
bool locked = true, scanning = true, timer = true, xtal = true, armed = true;
#include "knobs.inc"
bool early = false, stopFail = false, timerFail = false, macLock = false;
int cancelUs = 1000;
uint32_t ant_espphy_ticks() { assert(macLock); return now; }
int64_t esp_timer_get_time() { return us; }
bool board_ble_xtal_clock_ready() { return xtal; }
bool scanActive() { return searching; }
bool pairPending() { return pairing; }
namespace ble_sensors { bool sleepAllowed() { return armed; } }
namespace diag { void log(const char*, ...) {} }
void xSemaphoreTakeRecursive(void*, unsigned) { assert(!macLock); macLock = true; }
void xSemaphoreGiveRecursive(void*) { assert(macLock); macLock = false; }
void vTaskDelay(int) { assert(timer && locked); us += 1000; }
bool esp_timer_is_active(void*) { return timer; }
int esp_timer_stop(void*) {
    assert(!scanning && locked && !node.phy.win_active && timer);
    timer = false;
    return 0;
}
int esp_timer_start_periodic(void*, int period) {
    assert(!scanning && locked && !timer && period == 1000);
    timer = !timerFail;
    return timerFail ? -1 : 0;
}
int esp_pm_lock_release(void*) { assert(!scanning && !timer && locked); locked = false; return 0; }
int esp_pm_lock_acquire(void*) { assert(!locked); locked = true; return 0; }
namespace events {
struct Signal {
    void post() {}
    void wait(unsigned ms) {
        assert(!macLock && !timer && !locked && !scanning && ms >= 12 && ms < 250);
        us += early ? 1000 : ms * 1000;
    }
};
Signal& sensors() { static Signal sig; return sig; }
}
struct NimBLEDevice {
    static NimBLEDevice* getScan() { static NimBLEDevice scan; return &scan; }
    bool isScanning() { return scanning; }
    bool stop() {
        assert(!macLock && scanning && locked && timer);
        us += cancelUs;
        scanning = stopFail;
        return !stopFail;
    }
};
void setRadio(bool on) { assert(!on && !scanning && locked); nodeUp = false; }
#include "controller.inc"

static void resume(unsigned delayUs = 1000) {
    assert(locked && timer && !scanning);
    scanning = true;
    us += delayUs;
    scanStarted(true);
}

int main() {
    using namespace ant_windows;
    // Each switch from BLE discovery to ANT starts a new receiver. The
    // firmware must preserve the driver's shared CRC setting every time.
    for (int i = 0; i < 3; ++i) {
        node.phy = {};
        node.phy.win_keep_crc = true;
        applyKnobs();
        assert(node.phy.win_keep_crc);
        assert(!node.phy.gate_off);
    }
    windowLock = &node;
    node.phy.win_timer = &node;
    auto& hr = node.mac.ch[0];
    assert(!waitForGap(true));
    hr.state = ANT_MAC_CH_TRACKING;
    hr.slot_done = hr.armed = true;
    hr.next_slot = now + 8070u;
    hr.window = 252;
    for (int i = 0; i < 3; ++i) {
        assert(!waitForGap(true));
        assert(confidence[0].received(i));
        assert(!confidence[0].received(i));
    }
    assert(waitForGap(true) && !requiresAwake());
    assert(stoppedMs == 224 && gaps == 1);  // two clocks wrap, 1 ms to cancel
    resume();
    assert(!late);
    // Earliest of two sensors, then no stop inside an adjacent or open slot.
    auto& power = node.mac.ch[1];
    power = hr;
    power.next_slot = now + 3277;
    confidence[1] = confidence[0];
    uint32_t before = stoppedMs;
    assert(waitForGap(true) && stoppedMs - before == 78);
    resume();
    power.next_slot = now + 900;
    assert(!waitForGap(true));
    power.next_slot = now - 1;
    assert(!waitForGap(true));
    power.state = ANT_MAC_CH_SEARCHING;
    assert(!waitForGap(true) && requiresAwake());
    power.state = ANT_MAC_CH_UNASSIGNED;
    hr.slot_done = false;
    assert(!waitForGap(true));
    hr.slot_done = true;
    node.mac.rx_on = true;
    assert(!waitForGap(true));
    node.mac.rx_on = false;
    // Wider windows advance wakeup. After three misses stay up until relocked.
    for (int i = 0; i < 2; ++i) {
        hr.window *= 2;
        confidence[0].missed();
        before = stoppedMs;
        assert(waitForGap(true));
        assert(stoppedMs - before == (i ? 206u : 221u));
        resume();
    }
    confidence[0].missed();
    assert(!waitForGap(true) && requiresAwake());
    for (int i = 0; i < 3; ++i) confidence[0].received(i);
    hr.window = 252;
    for (auto* flag : {&searching, &pairing, &tapRemaining}) {
        *flag = true;
        assert(!waitForGap(true));
        *flag = false;
    }
    for (auto* flag : {&xtal, &armed}) {
        *flag = false;
        assert(!waitForGap(true));
        *flag = true;
    }
    setWindowSleep(false);
    assert(!waitForGap(true));
    setWindowSleep(true);
    assert(!waitForGap(false));
    early = true;
    before = stoppedMs;
    assert(waitForGap(true) && stoppedMs - before == 1);
    resume();
    early = false;
    cancelUs = 222000;
    before = gaps;
    assert(waitForGap(true) && gaps == before);
    resume();
    cancelUs = 1000;
    for (int i = 0; i < 3; ++i) {
        assert(waitForGap(true));
        resume(12000);
    }
    assert(late == 3 && fault && !waitForGap(true));
    setWindowSleep(true);
    stopFail = true;
    assert(!waitForGap(true) && fault && scanning && timer);
    stopFail = false;
    setWindowSleep(true);
    node.phy.win_active = true;
    assert(waitForGap(true) && timer && fault);
    resume();
    node.phy.win_active = false;
    setWindowSleep(true);
    timerFail = true;
    assert(waitForGap(true) && !scanning && !nodeUp && fault);
    puts("ANT window arbitration, clock wrap, recovery and PM/watchdog guards passed");
}
