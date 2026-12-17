import XCTest
@testable import OpenTrailPaper

final class RideLocationPolicyTests: XCTestCase {
    func testOnlyFreshDeviceRequestsStartBackgroundGPS() {
        var p = RideLocationPolicy()
        XCTAssertEqual(p.mode(at: 0, foreground: false, backgroundAllowed: true), .off)
        p.report(at: 1, recording: false, fix: false, paused: false)
        XCTAssertEqual(p.mode(at: 1, foreground: true, backgroundAllowed: false), .seed)
        XCTAssertEqual(p.mode(at: 1, foreground: false, backgroundAllowed: true), .off)
        p.report(at: 2, recording: true, fix: false, paused: false)
        XCTAssertEqual(p.mode(at: 2, foreground: false, backgroundAllowed: false), .off)
        XCTAssertEqual(p.mode(at: 2, foreground: true, backgroundAllowed: false), .ride)
        XCTAssertEqual(p.mode(at: 2, foreground: false, backgroundAllowed: true), .ride)
        p.report(at: 15, recording: true, fix: false, paused: false)
        XCTAssertEqual(p.nextCheck(at: 22), 13)
        XCTAssertEqual(p.mode(at: 35, foreground: false, backgroundAllowed: true), .off)
        p.report(at: 40, recording: true, fix: false, paused: false)
        XCTAssertEqual(p.mode(at: 40, foreground: false, backgroundAllowed: true), .ride)
        p.report(at: 41, recording: false, fix: false, paused: false)
        XCTAssertEqual(p.mode(at: 41, foreground: false, backgroundAllowed: true), .off)
    }

    func testStableFixAndDropout() {
        var p = RideLocationPolicy()
        func report(_ t: Double, _ fix: Bool) -> RideLocationPolicy.Mode {
            p.report(at: t, recording: true, fix: fix, paused: false)
            return p.mode(at: t, foreground: false, backgroundAllowed: true)
        }
        XCTAssertEqual(report(0, true), .off)
        XCTAssertEqual(report(1, false), .ride)
        XCTAssertEqual(report(2, true), .ride)
        XCTAssertEqual(report(8, false), .ride)
        XCTAssertEqual(report(9, true), .ride)
        XCTAssertEqual(report(16, true), .ride)
        XCTAssertEqual(p.nextCheck(at: 16), 1)
        XCTAssertEqual(report(17, true), .off)
        XCTAssertEqual(report(20, false), .ride)
        p = RideLocationPolicy() // link down
        XCTAssertEqual(p.mode(at: 21, foreground: false, backgroundAllowed: true), .off)
    }

    func testCafeAndResume() {
        var p = RideLocationPolicy()
        for t in 0...120 {
            p.report(at: Double(t), recording: true, fix: false, paused: true)
            XCTAssertEqual(p.mode(at: Double(t), foreground: false, backgroundAllowed: true),
                           t < 120 ? .ride : .off)
        }
        p.report(at: 124, recording: true, fix: false, paused: false)
        XCTAssertEqual(p.mode(at: 124, foreground: false, backgroundAllowed: true), .ride)
    }

    func testRejectCachedInvalidAndUnrequestedLocations() {
        XCTAssertFalse(RideLocationPolicy.usable(age: 10, accuracy: 5, mode: .ride))
        XCTAssertFalse(RideLocationPolicy.usable(age: 0, accuracy: -1, mode: .ride))
        XCTAssertFalse(RideLocationPolicy.usable(age: 0, accuracy: 5, mode: .off))
        XCTAssertTrue(RideLocationPolicy.usable(age: 0, accuracy: 5, mode: .ride))
    }
}
