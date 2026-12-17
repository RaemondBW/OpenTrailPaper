#pragma once

#ifndef ARDUINO
// The standalone route and art tests have no scheduler or consumers.
namespace events {
struct Signal { void post() const {} };
inline Signal& sensors() { static Signal s; return s; }
inline Signal& server() { static Signal s; return s; }
inline Signal& ui() { static Signal s; return s; }
inline Signal& link() { static Signal s; return s; }
}
#else
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

// Single consumer per signal. Producers publish the work first. A token
// arriving between the last check and the wait survives, and bursts coalesce.
// Task context only (including NimBLE host callbacks). Don't borrow the task
// notification slot used by peripheral drivers.
namespace events {
struct Signal {
    SemaphoreHandle_t sem = xSemaphoreCreateBinary();
    void post() const { if (sem) xSemaphoreGive(sem); }
    std::atomic<uint32_t> wakes{0}, timeouts{0};
    void wait(TickType_t ticks) {
        if (sem) {
            if (xSemaphoreTake(sem, ticks)) ++wakes;
            else if (ticks) ++timeouts;
        } else if (ticks) vTaskDelay(ticks > pdMS_TO_TICKS(100) ? pdMS_TO_TICKS(100) : ticks);
    }
};
inline Signal& link() { static Signal s; return s; }
inline Signal& server() { static Signal s; return s; }
inline Signal& ack() { static Signal s; return s; }
inline Signal& sensors() { static Signal s; return s; }
inline Signal& recorder() { static Signal s; return s; }
inline Signal& ui() { static Signal s; return s; }

struct PostOnExit {
    Signal& signal;
    ~PostOnExit() { signal.post(); }
};

inline void limitWait(uint32_t& ms, uint32_t age, uint32_t period) {
    const uint32_t left = age < period ? period - age : 0;
    if (left < ms) ms = left;
}
} // namespace events
#endif
