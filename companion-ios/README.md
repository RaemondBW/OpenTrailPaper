# OpenTrailPaper — iOS Companion App

SwiftUI app that pairs with the OpenTrailPaper device over BLE to control
settings and push routes.

## What it does

- **Ride** — live device status over BLE: connection, speed, battery, heart
  rate, power, GPS lock, and active-route distance remaining.
- **Route** — search a destination with Apple Maps, build a route, preview
  it on the map, and send it to the head unit. The route is exported as GPX
  and streamed over BLE; the device saves it to `/routes` (and rides it
  even without an SD card).
- **The map style** — areas you've downloaded are drawn the way the head unit
  will draw them: black ink on paper, roads by class, water as a dot screen
  and parks as a diagonal hatch (the screentones in `src/map_view.cpp`).
  Areas the device also has get a green check. Everywhere else is plain Apple
  Maps, so the edge of your offline coverage is visible at a glance. Both the
  Route and Maps screens use it; the geometry is decoded from the same `.ebm`
  tiles that get streamed to the device (`EBMDecoder.swift`).
- **Settings** — edit FTP and timezone, push them to the device (saved in
  the device's flash, persist across reboots).

## Build & run

Requires Xcode 16+ and [XcodeGen](https://github.com/yonaskolb/XcodeGen)
(`brew install xcodegen`).

```sh
cd companion-ios
xcodegen generate          # produces OpenTrailPaper.xcodeproj
open OpenTrailPaper.xcodeproj
```

Set your development team in the target's Signing settings, then run on an
iPhone (BLE needs a real device; the simulator has no Bluetooth). The app
auto-scans for the device by its GATT service UUID on launch.

## Ride GPS in the background

In the app, grant Bluetooth and Location, then enable **Settings → Permissions
→ Ride GPS in the background**. In iPhone Settings, allow **Always** and
enable **Precise Location** for OpenTrailPaper. Leave the app in the
background when you lock the phone. Force-quitting can prevent Bluetooth
delivery until you reopen it.

The switch defaults to off. A fresh ride status from the connected, authenticated
head unit starts backup GPS when recording without a fix. Background sharing ends
when recording ends, the link drops, ride status goes quiet for 20 seconds,
or the receiver has held a fix for 8 seconds. A reported auto-pause of 2 minutes
also stops assistance. A fresh status can request it again on resume or loss of
fix. With the app open, a coarse location can still help the receiver warm up
before recording.

To check on a real iPhone, lock it **before** starting a recording on a
connected head unit that lacks a fix. Keep the phone where it can get a fix.
Look for `rec: position source -> PHONE` in the head unit log, then a return
to device GPS when the receiver locks. Verify the phone stops sharing after
lock or ride end. Repeat with the switch off to check the idle case.
The recorder accepts phone positions less than 10 seconds old with accuracy
of 50 metres or better. Sensor samples can be recorded without a position.

## BLE protocol (matches `src/ble_server.cpp`)

Service `B1C50000-9E0F-4B7A-9C6D-1F2E3A4B5C6D`:

| Characteristic | UUID suffix | Access | Payload |
|----------------|-------------|--------|---------|
| Settings | `…0001` | read/write | `int16 ftpW, int16 tzMin` (LE) |
| Status   | `…0002` | notify | `u8 flags, u8 batt, u8 sats, u8 hr, u16 power, u16 speed×10, u16 remainKm×10` |
| Route    | `…0003` | write | framed: `0x01`+name, `0x02`+gpx chunks, `0x03` end |

## Long transfers in the background

Ride and log downloads, firmware updates, map tiles, route sends and uploads to
Strava / Intervals.icu / RideWithGPS all report into `TransferCenter.swift`,
which shows a Live Activity (Lock Screen + Dynamic Island) for anything that
runs longer than a moment and holds background time while it runs. The
activity is drawn by the `TransferWidget` extension; the state type it shares
with the app lives in `Shared/`. BLE transfers keep going with the phone locked
through the `bluetooth-central` background mode, and the central opts into
state restoration so iOS can relaunch the app for the head unit.

Launch with `-demo-transfer` to run a fake 40-second download and see the
activity in the simulator.

## Notes / limitations

- Apple offers true cycling directions only in select regions; elsewhere
  the route falls back to walking geometry (closest to bike-friendly).
  There's a single `transportType` line in `RouteView.swift` to change, and
  a natural seam to drop in a dedicated bike router later.
- Route upload is paced (~12 ms/packet) for reliability over BLE; a long
  cross-town route of a few thousand points takes a couple of seconds.

Music controls and now-playing metadata use the iPhone's Apple Media Service
(AMS) directly over the head unit's BLE link. The companion app does not request
Apple Music library access, send Apple Music metadata/artwork, or relay music
commands. The head unit's music page still supports AMS playback controls.

## Radar tiles

Pair a BLE Varia in Sensors, then add Radar in the dashboard editor. Other fields
automatically fit around it; adjust height on the radar row. Requires the matching
head-unit firmware;
see [Varia setup and compatibility](../docs/varia-radar.md).
