package com.raemond.opentrailpaper.ble

/** One authenticated connection. All times use elapsedRealtime, including sleep. */
internal class RideLocationPolicy {
    enum class Mode { OFF, SEED, RIDE }
    private var lastReport: Long? = null
    private var fixedSince: Long? = null
    private var pausedSince: Long? = null
    private var recording = false
    private var readyUntil: Long? = null

    fun fresh(now: Long) = lastReport?.let { now - it in 0L until 20_000L } == true

    fun report(now: Long, recording: Boolean, fix: Boolean, paused: Boolean) {
        // An already locked receiver needs no overlap on connection or ride start.
        fixedSince = when {
            !fix -> null
            !fresh(now) || this.recording != recording -> now - 8_000
            else -> fixedSince ?: now
        }
        pausedSince = if (recording && paused) pausedSince ?: now else null
        if (recording || this.recording || !fresh(now)) readyUntil = null
        this.recording = recording
        lastReport = now
    }

    // The visible app may prepare the service before the rider pockets the
    // phone. Don't keep an idle service alive all day waiting for a ride.
    fun pocket(now: Long) {
        readyUntil = if (fresh(now) && !recording) now + 900_000 else null
    }

    fun keepService(now: Long, visible: Boolean) =
        fresh(now) && (visible || recording || (readyUntil ?: 0L) > now)

    fun mode(now: Long, visible: Boolean, backgroundReady: Boolean): Mode {
        if (!fresh(now) || fixedSince?.let { now - it >= 8_000 } == true) return Mode.OFF
        if (!recording) return if (visible) Mode.SEED else Mode.OFF
        if (pausedSince?.let { now - it >= 120_000 } == true) return Mode.OFF
        return if (visible || backgroundReady) Mode.RIDE else Mode.OFF
    }

    fun nextCheck(now: Long): Long? {
        if (!fresh(now)) return null
        var deadline = lastReport!! + 20_000
        fun check(t: Long) { if (t > now && t < deadline) deadline = t }
        fixedSince?.let { check(it + 8_000) }
        pausedSince?.let { check(it + 120_000) }
        readyUntil?.let { check(it) }
        return deadline - now
    }

    companion object {
        fun usable(ageNanos: Long, accuracy: Float) =
            ageNanos in 0L until 10_000_000_000L && accuracy.isFinite() && accuracy > 0f
    }
}
