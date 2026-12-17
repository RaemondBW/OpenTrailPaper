#include "sensor_discovery.h"
#include <cassert>
#include <cstdio>

static void ride(uint32_t start) {
    constexpr uint32_t strap = 1, pedals = 2, radar = 8;
    SensorDiscovery discovery;
    SensorDiscovery::Input s{};
    s.paired = strap | pedals | radar;
    s.connected = strap;
    s.recording = true;
    auto scan = [&](uint32_t elapsed) {
        s.now = start + elapsed;
        return discovery.update(s);
    };
    assert(scan(0) && scan(59000) && scan(60000));
    assert(!scan(65000) && scan(90000));
    assert(!scan(300000));
    // A long wait to start rolling must not exhaust the pedal wake window.
    s.moving = true;
    assert(scan(420000));
    assert(scan(470000));
    s.connected |= pedals;
    assert(scan(510000));
    s.recentActivity = true;
    assert(!scan(720000) && !scan(1800000)); // continuous ride, unused radar
    s.recentActivity = false;
    s.moving = false;
    assert(!scan(1810000));
    s.moving = true;
    assert(!scan(1850000)); // no rearming at traffic lights
    s.connected = strap;
    assert(scan(1851000)); // actual lost link
    s.connected |= pedals;
    assert(!scan(1852000)); // no new radar search
    s.moving = false;
    s.navigating = true;
    s.longPause = true;
    s.connected = 0;
    assert(!scan(2000000) && !scan(5200000)); // parked even under navigation
    s.moving = true;
    assert(scan(5200100)); // can find a ride sensor before GPS returns
    s.connected = strap | pedals;
    assert(!scan(5200200)); // absent radar does not prolong the probe
    s.connected = 0;
    s.longPause = false;
    assert(scan(5201000));
    s.connected = strap;
    assert(scan(5202000));
    s.connected |= pedals;
    assert(!scan(5203000));
    // Without auto-pause, movement after a long stop also grants a retry.
    s.moving = false;
    s.connected = strap;
    assert(scan(5300000));
    assert(!scan(5800000));
    s.moving = true;
    assert(scan(5801000) && !scan(6200000));
    s.manual = true;
    assert(scan(6500000));
    s.held = true;
    assert(!scan(6500001));
    s.manual = s.held = false;
    s.recording = s.navigating = false;
    assert(!scan(6600000));
    s.recording = true;
    assert(scan(6700000)); // a different bike can have a different set
    s.connected = s.paired;
    assert(!scan(6700100));
}

static void delayedStart() {
    SensorDiscovery discovery;
    SensorDiscovery::Input s{};
    s.recording = true;
    s.paired = 3;
    s.connected = 1;
    assert(discovery.update(s));
    s.now = 180000;
    s.longPause = true;
    assert(!discovery.update(s));
    s.moving = true;
    assert(discovery.update(s)); // motion before a fix or auto-resume
    s.now += 30000;
    assert(!discovery.update(s));
    s.moving = false;
    assert(!discovery.update(s));
    s.moving = true;
    assert(!discovery.update(s)); // repeated vibration cannot hold the radio
    s.now += 120000;
    assert(!discovery.update(s)); // still moving, no new edge
    s.now += 250;
    s.longPause = false;
    assert(discovery.update(s));
    s.now += 10000;
    s.connected = 0;
    assert(discovery.update(s));
    s.now += 1000;
    s.connected = 1;
    assert(discovery.update(s)); // keep looking for the late starter
    s.now += 299000;
    assert(!discovery.update(s));
}

int main() {
    delayedStart();
    ride(100000);
    ride(UINT32_MAX - 449999);
    SensorDiscovery discovery;
    SensorDiscovery::Input s{};
    s.paired = 1;
    assert(discovery.update(s));
    s.now = 90000;
    assert(!discovery.update(s));
    s.recentActivity = true;
    assert(discovery.update(s));
    s.recentActivity = false;
    s.pairRequest = true;
    assert(discovery.update(s));
    s.pairRequest = false;
    s.now += 30000;
    assert(!discovery.update(s));
    s.paired = 0;
    s.manual = true;
    assert(discovery.update(s));
    s.manual = false;
    s.navigating = true;
    s.paired = 1;
    assert(discovery.update(s));
    s.now += 300000;
    assert(!discovery.update(s));
    puts("Sensor discovery startup, slow pedals, expiry, loss, cafe, manual, bike change and wrap passed");
}
