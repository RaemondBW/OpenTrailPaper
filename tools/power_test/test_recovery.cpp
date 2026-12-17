#include "sleep_recovery.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

// Consecutive windows from the ride. The window immediately after the
// fallback included 18 successful sleeps before PM applied the request.
static void rideReplay() {
    struct Window { unsigned ms, gga, rmc, missedGga, good, bad, calls; bool held; };
    const Window ride[] = {
        {15003, 15, 14, 0, 95, 0,  79, false},
        {15907, 12, 16, 3, 94, 3, 173, true},
        {15056, 15, 15, 0, 96, 0,  18, true},
        {15030, 15, 15, 0, 96, 0,   0, true},
        {15004, 16, 15, 0,101, 0,   0, true},
        {15049, 14, 15, 0, 91, 0,   0, true},
        {15882, 16, 16, 0,108, 0,   0, false},
    };
    GpsSleepRecovery gps;
    GpsSentenceAudit::Counts cur;
    for (auto w : ride) {
        auto prev = cur;
        cur.gga += w.gga;
        cur.rmc += w.rmc;
        cur.missingGga += w.missedGga;
        gps.observe(cur, prev, w.ms, w.calls != 0, w.good, w.bad, false);
        assert(gps.held() == w.held);
    }
}

static void gpsRecovery() {
    GpsSleepRecovery gps;
    GpsSentenceAudit::Counts cur;
    auto sample = [&](bool slept, unsigned lost = 0, unsigned bad = 0, bool uart = false,
                      unsigned duration = 15001, bool truncated = false) {
        auto prev = cur;
        cur.gga += 15 - lost;
        cur.rmc += 15;
        cur.missingGga += lost;
        cur.truncated += truncated;
        gps.observe(cur, prev, duration, slept, 30 - lost, bad, uart);
    };
    sample(true);
    sample(false, 3, 3); // no sleep in this interval
    sample(true, 1, 1);
    assert(!gps.held());
    sample(true, 3, 3); // 13:03:02 ride failure
    assert(gps.held() && gps.required() == 4);
    for (unsigned i = 0; i < 6; ++i) {
        for (unsigned j = 0; j < 3; ++j) sample(false);
        switch (i) {
            case 0: sample(false, 1); break;
            case 1: sample(false, 0, 1); break;
            case 2: sample(false, 0, 0, true); break;
            case 3: sample(false, 0, 0, false, 25000); break;
            case 4: sample(false, 0, 0, false, 15001, true); break;
            default: sample(true); break;
        }
        assert(gps.held());
    }
    auto recover = [&]() {
        for (unsigned i = 0; i < gps.required(); ++i) {
            assert(gps.held());
            sample(false);
        }
        assert(!gps.held());
    };
    recover();
    for (unsigned n : {8u, 16u, 16u}) {
        sample(true, 2);
        assert(gps.held() && gps.required() == n);
        recover();
    }
    for (unsigned i = 0; i < 20; ++i) sample(true);
    sample(true, 0, 40);
    assert(gps.held() && gps.required() == 4);
    for (unsigned i = 0; i < 24; ++i) gps.observe(cur, cur, 15001, false, 0, 0, false);
    assert(gps.held()); // silence cannot count as stable reception
}

static void phoneRecovery(uint32_t now) {
    PhoneSleepRecovery p(true);
    uint32_t calls = UINT32_MAX;
    auto drop = [&](uint32_t delta, bool slept = true, bool timeout = true) {
        now += delta;
        p.admit(calls);
        if (slept) ++calls;
        p.disconnect(now, calls, timeout);
    };
    drop(0);
    drop(2000);
    drop(2828000); // 11:45:46, 11:45:48, 12:32:56
    assert(p.allowed() && p.strikes() == 1);
    drop(300000);
    assert(p.strikes() == 1);
    drop(1000, false);
    drop(1000, true, false);
    p.disconnect(now, ++calls, true); // no admitted link
    assert(p.strikes() == 1);
    drop(1000);
    drop(1000);
    assert(!p.allowed() && p.cooldownMs() == 120000);
    p.admit(calls);
    assert(!p.service(now, calls, true));
    assert(!p.service(now += 119999, calls, true));
    assert(!p.service(++now, calls, false)); // transfer
    assert(!p.service(now += 120000, calls, true));
    p.disconnect(now += 119999, calls, true);
    for (unsigned n : {120000u, 240000u, 480000u, 960000u, 960000u}) {
        p.admit(calls);
        assert(!p.allowed() && p.cooldownMs() == n);
        assert(!p.service(now, calls, true));
        assert(!p.service(now += n - 1, calls, true));
        assert(p.service(++now, calls, true) && p.allowed());
        if (n == 120000) {
            p.disconnect(++now, calls, true);
            assert(p.allowed()); // no sleep since rearm
            p.admit(calls);
        }
        p.disconnect(++now, ++calls, true);
        assert(!p.allowed()); // first failure during trial
    }
    p.admit(calls);
    assert(!p.service(now, calls, true));
    assert(p.service(now += p.cooldownMs(), calls, true));
    p.service(++now, calls, true);
    p.service(now += 300000, ++calls, true);
    p.disconnect(++now, calls, true);
    assert(p.allowed() && p.strikes() == 1 && p.cooldownMs() == 120000);
    p.configure(false, calls);
    p.admit(calls);
    p.service(++now, calls, true);
    p.service(now += 2000000, ++calls, true);
    assert(!p.allowed());
    p.configure(true, calls);
    p.disconnect(now, calls, true);
    assert(p.allowed() && p.strikes() == 0);
}

int main() {
    rideReplay();
    gpsRecovery();
    phoneRecovery(0);
    phoneRecovery(UINT32_MAX - 3130000);
    puts("GPS and phone sleep recovery, backoff, expiry, manual override and wrap passed");
}
