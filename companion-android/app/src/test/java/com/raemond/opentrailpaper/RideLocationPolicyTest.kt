package com.raemond.opentrailpaper

import com.raemond.opentrailpaper.ble.RideLocationPolicy
import com.raemond.opentrailpaper.ble.RideLocationPolicy.Mode
import org.junit.Assert.*
import org.junit.Test

class RideLocationPolicyTest {
    private val policy = RideLocationPolicy()
    private fun locked(at: Long) = policy.mode(at, visible = false, backgroundReady = true)

    @Test fun onlyFreshRecordingCanStartLockedGps() {
        assertEquals(Mode.OFF, locked(0))
        policy.report(0, false, false, false)
        assertEquals(Mode.SEED, policy.mode(0, true, false))
        assertEquals(Mode.OFF, locked(0))
        policy.report(1_000, true, false, false)
        assertEquals(Mode.OFF, policy.mode(1_000, false, false))
        assertEquals(Mode.RIDE, locked(1_000))
        assertEquals(Mode.RIDE, locked(20_999))
        assertEquals(Mode.OFF, locked(21_000))
        assertFalse(policy.keepService(21_000, false))
        assertNull(policy.nextCheck(21_000))
    }

    @Test fun stableFixThenLoss() {
        policy.report(0, true, true, false)
        assertEquals(Mode.OFF, locked(0))
        policy.report(1_000, true, false, false)
        assertEquals(Mode.RIDE, locked(1_000))
        policy.report(2_000, true, true, false)
        assertEquals(8_000L, policy.nextCheck(2_000))
        assertEquals(Mode.RIDE, locked(9_999))
        assertEquals(Mode.OFF, locked(10_000))
        assertTrue(policy.keepService(10_000, false))
        policy.report(11_000, true, false, false)
        assertEquals(Mode.RIDE, locked(11_000))
        policy.report(12_000, false, false, false)
        assertEquals(Mode.OFF, locked(12_000))
        assertFalse(policy.keepService(12_000, false))
    }

    @Test fun pauseResumeAndStaleLink() {
        for (t in 0L..120_000L step 1_000L) {
            policy.report(t, true, false, true)
            assertEquals(if (t < 120_000) Mode.RIDE else Mode.OFF, locked(t))
        }
        policy.report(121_000, true, false, false)
        assertEquals(Mode.RIDE, locked(121_000))
        policy.report(145_000, true, true, false)
        assertEquals(Mode.OFF, locked(145_000))
    }

    @Test fun idleStandbyExpiresEvenWithContinuousStatus() {
        policy.report(0, false, false, false)
        policy.pocket(0)
        for (t in 1_000L..900_000L step 1_000L) {
            policy.report(t, false, false, false)
            assertEquals(t < 900_000, policy.keepService(t, false))
            assertEquals(Mode.OFF, locked(t))
        }
    }

    @Test fun rejectCachedAndInvalidFixes() {
        assertTrue(RideLocationPolicy.usable(1, 5f))
        assertFalse(RideLocationPolicy.usable(10_000_000_000L, 5f))
        assertFalse(RideLocationPolicy.usable(-1, 5f))
        assertFalse(RideLocationPolicy.usable(1, Float.NaN))
        assertFalse(RideLocationPolicy.usable(1, 0f))
    }
}
