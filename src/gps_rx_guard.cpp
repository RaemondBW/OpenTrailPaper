#include "gps_rx_guard.h"
#include <Arduino.h>
#include "diag.h"
#ifdef PM_GPS_RX_GUARD
#include <esp_private/pm_impl.h>
#include <esp_idf_version.h>
#if !defined(PM_BLE_XTAL) || !CONFIG_IDF_TARGET_ESP32S3 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(4, 4, 6)
#error "GPS RX guard requires the audited ESP32-S3 / IDF 4.4.6 MAIN_XTAL profile"
#endif
#include <esp_sleep.h>
#include <esp_timer.h>
#include <driver/gpio.h>
#include <soc/gpio_struct.h>
#include <soc/uart_struct.h>
#include "config.h"
#include "power_mgmt.h"

namespace {
DRAM_ATTR portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
DRAM_ATTR bool ready = false, held = false;
DRAM_ATTR int64_t lastActivity = 0;
DRAM_ATTR uint32_t starts = 0, deferred = 0, releases = 0;
static_assert(BOARD_GPS_RXD >= 32 && BOARD_GPS_RXD < 49, "RX pin must be in GPIO.in1");
#ifdef PM_GPS_EVENT_RX
constexpr int64_t QUIET_US = 10000;
#else
constexpr int64_t QUIET_US = 50000;
#endif

#ifdef OTP_GPS_PREWAKE
// At 115200 baud the first byte can be gone before the CPU wakes on RX.
// Learn the first UART batch of a 1 Hz burst, not the time of the last
// sentence. The GPS task's timed wait wakes the CPU before the next one.
// All access under mux. A missing burst expires without periodic polling.
DRAM_ATTR int64_t previousBatch = -1, burstStart = -1, expected = 0;
constexpr int32_t MIN_LEAD = 40000, MAX_LEAD = 120000;
DRAM_ATTR int32_t lead = MIN_LEAD, late = 60000;
DRAM_ATTR uint32_t steady = 0, misses = 0, predictions = 0, resyncs = 0;
DRAM_ATTR int32_t lastError = 0;

void noteBatch(int64_t now) {
    if (previousBatch < 0 || now - previousBatch > 400000) {
        int64_t period = now - burstStart;
        // Tolerate a missed epoch. An unrelated reply or a receiver restart
        // must not arm an indefinitely repeating timer.
        int64_t error = period - (period > 1500000 ? 2000000 : 1000000);
        if (burstStart >= 0 && error >= -120000 && error <= 120000) {
            if (expected) {
                ++predictions;
                if (now < expected - lead || now >= expected + late) ++misses;
            }
            lastError = (int32_t)error;
            // Leave room for FIFO batching and scheduler latency. A late
            // batch can be followed by an equally early return to phase.
            int32_t margin = (lastError < 0 ? -lastError : lastError) + 20000;
            if (margin > lead) {
                lead = margin > MAX_LEAD ? MAX_LEAD : margin;
                steady = 0;
            } else if (lead == MIN_LEAD || margin > lead - 5000 || period > 1500000) {
                steady = 0;
            } else if (++steady >= 60) {
                lead -= 5000;
                if (lead < MIN_LEAD) lead = MIN_LEAD;
                steady = 0;
            }
            late = lead > 60000 ? lead : 60000;
            expected = now + 1000000;
        } else {
            if (burstStart >= 0) ++resyncs;
            expected = 0;
            steady = 0;
        }
        burstStart = now;
    }
    previousBatch = now;
}
#endif

bool IRAM_ATTR rxActive() {
    return !(GPIO.in1.val & (1UL << (BOARD_GPS_RXD - 32))) ||
           UART2.status.rxfifo_cnt || UART2.fsm_status.st_urx_out;
}
void IRAM_ATTR holdLocked() {
    if (!held) { held = true; ++starts; }
    lastActivity = esp_timer_get_time();
}
bool IRAM_ATTR skipSleep() { return !gps_rx_guard::beforeSleep(); }

}

void gps_rx_guard::begin() {
    esp_err_t err = ready ? ESP_OK : esp_pm_register_skip_light_sleep_callback(skipSleep);
    if (err == ESP_OK) err = gpio_wakeup_enable((gpio_num_t)BOARD_GPS_RXD, GPIO_INTR_LOW_LEVEL);
    if (err == ESP_OK) err = esp_sleep_enable_gpio_wakeup();
    if (err != ESP_OK) {
        // Setup runs under the existing boot guard; retain a permanent hold
        // before PM can enable sleep if this receive guard cannot be installed.
        power_mgmt::busyAcquire();
        diag::log("gps RX guard: setup FAILED %s; sleep held off", esp_err_to_name(err));
        return;
    }
#ifdef OTP_GPS_PREWAKE
    portENTER_CRITICAL(&mux);
    previousBatch = burstStart = -1;
    expected = 0;
    lead = MIN_LEAD;
    late = 60000;
    steady = misses = predictions = resyncs = 0;
    lastError = 0;
    portEXIT_CRITICAL(&mux);
    diag::log("gps RX guard: adaptive prewake 40-120ms before learned 1Hz burst");
#endif
    ready = true;
    diag::log("gps RX guard: GPIO%d low-level wake; hold through RX + %lums quiet; UART2 XTAL required", BOARD_GPS_RXD, (unsigned long)(QUIET_US / 1000));
}

bool IRAM_ATTR gps_rx_guard::beforeSleep() {
    if (!ready) return true;
    portENTER_CRITICAL(&mux);
    if (rxActive()) holdLocked();
    bool active = held;
#ifdef OTP_GPS_PREWAKE
    if (expected) {
        int64_t now = esp_timer_get_time();
        active |= now >= expected - lead && now < expected + late;
    }
#endif
    if (active) ++deferred;
    portEXIT_CRITICAL(&mux);
    return !active;
}
void IRAM_ATTR gps_rx_guard::afterSleep() {
    if (!ready) return;
    portENTER_CRITICAL(&mux);
    // Only update internal state here. Do not acquire an ESP PM lock from
    // this callback: IDF already holds its switch lock. The registered skip
    // callback suppresses the next idle sleep until the GPS task sees quiet.
    // GPIO wake may have gone high by the time sleep returns. Retain the
    // wake cause as well as the FIFO/FSM state to catch that first byte.
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO || rxActive()) holdLocked();
    portEXIT_CRITICAL(&mux);
}
void gps_rx_guard::onReceive() {
#ifdef OTP_GPS_PREWAKE
    // Arduino has already moved bytes out of the FIFO. Keep the guard
    // through the handoff to the parser even if the UART now looks idle.
    portENTER_CRITICAL(&mux);
    holdLocked();
    noteBatch(lastActivity);
    portEXIT_CRITICAL(&mux);
#endif
}
void gps_rx_guard::widenLead() {
#ifdef OTP_GPS_PREWAKE
    portENTER_CRITICAL(&mux);
    lead = lead > MAX_LEAD - 20000 ? MAX_LEAD : lead + 20000;
    late = lead > 60000 ? lead : 60000;
    steady = 0;
    portEXIT_CRITICAL(&mux);
#endif
}
void gps_rx_guard::tick(bool receivedBytes) {
    if (!ready) return;
    portENTER_CRITICAL(&mux);
    if (receivedBytes || rxActive()) holdLocked();
    else if (held && esp_timer_get_time() - lastActivity >= QUIET_US) {
        held = false; ++releases;
    }
    portEXIT_CRITICAL(&mux);
}
uint32_t gps_rx_guard::waitMs() {
    portENTER_CRITICAL(&mux);
    uint32_t ms = held ? QUIET_US / 1000 : 1000;
#ifdef OTP_GPS_PREWAKE
    if (expected) {
        int64_t now = esp_timer_get_time();
        int64_t left = expected - lead - now;
        if (left <= 0) left = expected + late - now;
        if (left > 0 && left < ms * 1000LL) ms = (left + 999) / 1000;
    }
#endif
    portEXIT_CRITICAL(&mux);
    return ms;
}
void gps_rx_guard::report() {
    portENTER_CRITICAL(&mux);
    bool isHeld = held; uint32_t a = starts, d = deferred, r = releases;
#ifdef OTP_GPS_PREWAKE
    int32_t early = lead, err = lastError;
    uint32_t n = predictions, outside = misses, resets = resyncs;
    bool armed = expected && esp_timer_get_time() < expected + late;
#endif
    portEXIT_CRITICAL(&mux);
#ifdef OTP_GPS_PREWAKE
    diag::log("gps prewake: armed=%d lead_us=%ld last_jitter_us=%ld predicted=%lu outside=%lu resync=%lu",
              armed, (long)early, (long)err, (unsigned long)n, (unsigned long)outside, (unsigned long)resets);
#endif
    diag::log("gps RX guard: ready=%d held=%d bursts=%lu deferred=%lu releases=%lu fifo=%u rx_fsm=%u",
              ready, isHeld, (unsigned long)a, (unsigned long)d, (unsigned long)r,
              UART2.status.rxfifo_cnt, UART2.fsm_status.st_urx_out);
}
#else
void gps_rx_guard::begin() {}
void gps_rx_guard::onReceive() {}
void gps_rx_guard::widenLead() {}
void gps_rx_guard::tick(bool) {}
bool gps_rx_guard::beforeSleep() { return true; }
void gps_rx_guard::afterSleep() {}
void gps_rx_guard::report() {}
uint32_t gps_rx_guard::waitMs() { return 50; }
#endif
