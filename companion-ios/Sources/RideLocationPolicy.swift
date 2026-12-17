import Foundation

/// Only fresh status from the current BLE session can request ride GPS.
/// No persisted ride flag or timer can start another ride in the background.
struct RideLocationPolicy {
    enum Mode: Equatable { case off, seed, ride }
    static let timeout: TimeInterval = 20
    private var lastReport: TimeInterval?
    private var recording = false
    private var fixedSince: TimeInterval?
    private var pausedSince: TimeInterval?

    mutating func report(at now: TimeInterval, recording: Bool, fix: Bool, paused: Bool) {
        let fresh = isFresh(now)
        // A receiver already locked at connection or ride start needs no help.
        // Allow eight seconds of overlap when the receiver acquires a fix.
        if !fix {
            fixedSince = nil
        } else if !fresh || self.recording != recording {
            fixedSince = now - 8
        } else if fixedSince == nil {
            fixedSince = now
        }
        if recording && paused {
            if pausedSince == nil { pausedSince = now }
        } else {
            pausedSince = nil
        }
        self.recording = recording
        lastReport = now
    }

    private func isFresh(_ now: TimeInterval) -> Bool {
        guard let lastReport else { return false }
        return now >= lastReport && now - lastReport < Self.timeout
    }

    func nextCheck(at now: TimeInterval) -> TimeInterval {
        guard let lastReport else { return 0 }
        var deadline = lastReport + Self.timeout
        if let fixedSince { deadline = min(deadline, fixedSince + 8) }
        if let pausedSince { deadline = min(deadline, pausedSince + 120) }
        return max(0, min(Self.timeout, deadline - now))
    }

    func mode(at now: TimeInterval, foreground: Bool, backgroundAllowed: Bool) -> Mode {
        guard isFresh(now) else { return .off }
        if let fixedSince, now - fixedSince >= 8 { return .off }
        if !recording { return foreground ? .seed : .off }
        if let pausedSince, now - pausedSince >= 120 { return .off }
        return foreground || backgroundAllowed ? .ride : .off
    }

    // A cached location is not a fresh track point even if it just arrived.
    static func usable(age: TimeInterval, accuracy: Double, mode: Mode) -> Bool {
        mode != .off && age >= -2 && age < 10 && accuracy > 0
    }
}
