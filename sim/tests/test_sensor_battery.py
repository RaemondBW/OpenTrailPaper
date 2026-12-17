"""Exercise Battery Service through the same GATT path as a real cycling sensor."""
from sensorkit import add_and_pair, eventually, glass, links, set_dash, settle, state
from conftest import TIME_SCALE


def test_power_battery_warns_and_clears_on_the_dashboard(device, link, tmp_path):
    seq = device.log_seq()
    addr = add_and_pair(device, link, "power", watts=170, battery=75)
    def level():
        return links(device)["Power"]["battery_pct"]
    def warning(name):
        return glass(device, tmp_path, name).ink(472, 95, 504, 112)
    eventually(level, lambda n: n == 75, "initial battery read")
    eventually(lambda: state(device), lambda s: s["power_w"] == 170, "no power stream")
    settle(device)
    assert warning("normal") == 0
    bar = glass(device, tmp_path, "normal").region(120, 0, 390, 60)
    device.sensor("power", addr=addr, battery=20)
    eventually(level, lambda n: n == 20, "no notification")
    eventually(lambda: warning("low"), lambda ink: ink > 0.28, "no low warning")
    assert glass(device, tmp_path, "low").region(120, 0, 390, 60) == bar
    device.sensor("power", addr=addr, battery=20)
    device.sensor("power", addr=addr, battery=5)
    eventually(level, lambda n: n == 5, "no critical notification")
    eventually(lambda: warning("critical"), lambda ink: ink > .75, "no solid battery icon")
    device.sensor("power", addr=addr, battery=255)
    device.sensor("power", addr=addr, battery=0)
    eventually(level, lambda n: n == 0, "empty battery mistaken for unavailable")
    device.sensor("power", addr=addr, battery=84)
    eventually(level, lambda n: n == 84, "recharging")
    eventually(lambda: warning("charged"), lambda ink: ink < 0.2, "warning remained")
    events = [line for line in device.log(seq) if "sensor battery level: Power" in line]
    assert len(events) == 5, events
    # Older phone apps plot any line containing this substring as a gauge sample.
    assert all("battery:" not in line for line in events)
    assert "75%" in events[0] and "20% LOW" in events[1] and "5% CRITICAL" in events[2]
    assert "0% CRITICAL" in events[3] and "84%" in events[4]


def test_battery_follows_physical_sensor_and_does_not_leak_across_reconnect(device, link, tmp_path):
    seq = device.log_seq()
    a = add_and_pair(device, link, "hr", bpm=121, battery=14)
    eventually(lambda: links(device)["HR"]["battery_pct"], lambda n: n == 14, "missing HR level")
    add_and_pair(device, link, "power", watts=120, battery=3)
    eventually(lambda: links(device)["Power"]["battery_pct"], lambda n: n == 3, "missing pedal level")
    assert state(device)["hr_connected"]
    settle(device)
    frame = glass(device, tmp_path, "multiple")
    assert frame.ink(472, 95, 504, 112) > .75
    assert frame.ink(120, 4, 385, 34) < .2
    device.console("screen menu")
    device.tap(270, 64 + 2 * 148 + 74)
    device.wait_status(lambda s: s["ble"]["scanning"], timeout=8 * TIME_SCALE)
    eventually(lambda: glass(device, tmp_path, "paired").ink(40, 230, 500, 340),
               lambda ink: ink > 0.5, "no connected row")
    device.remove_sensor(a)
    eventually(lambda: links(device)["HR"]["battery_pct"], lambda n: n == -1, "stale battery")
    device.sensor("hr", addr=a, bpm=123)
    eventually(lambda: state(device)["hr_bpm"], lambda n: n == 123, "HR without Battery Service")
    assert links(device)["HR"]["battery_pct"] == -1
    assert links(device)["Power"]["battery_pct"] == 3
    device.wait_log("sensor battery level: HR unavailable", since=seq)
    assert any("HR last reported 14%" in line for line in device.log(seq))


def test_read_only_battery_does_not_poll_continuously(device, link):
    addr = add_and_pair(device, link, "power", watts=170, battery=50, battery_notify=False)
    def level():
        return links(device)["Power"]["battery_pct"]
    eventually(level, lambda n: n == 50, "initial read")
    device.sensor("power", addr=addr, battery=11)
    now = device.status()["uptime_ms"]
    device.set_speed(30)
    device.wait_status(lambda s: s["uptime_ms"] - now > 600000, timeout=50 * TIME_SCALE)
    assert level() == 50
    eventually(level, lambda n: n == 11, "read-only service never refreshed", 35)


def test_invalid_battery_reading_does_not_disable_cadence_or_trigger_a_warning(device, link):
    addr = add_and_pair(device, link, "cadence", cadence=80, battery=101)
    eventually(lambda: state(device)["cadence_rpm"], lambda n: n in range(78, 83), "no cadence")
    assert links(device)["Cadence"]["battery_pct"] == -1
    device.sensor("cadence", addr=addr, battery=100)
    eventually(lambda: links(device)["Cadence"]["battery_pct"], lambda n: n == 100, "valid update ignored")


def test_menu_tile_tracks_connected_batteries_without_opening_the_list(device, link, tmp_path):
    add_and_pair(device, link, "hr", bpm=121, battery=87)
    addr = add_and_pair(device, link, "power", watts=180, cadence=82, battery=12)
    eventually(lambda: state(device), lambda s: s["cadence_rpm"] > 0, "no crank data")
    device.console("screen menu")

    # The third line is below the chevron. Pedal cadence is not a third battery.
    def tile(name):
        return glass(device, tmp_path, name)
    low = eventually(lambda: tile("menu_low"), lambda g: g.ink(155, 464, 228, 488) > .5,
                     "low power battery was not highlighted")
    assert low.ink(40, 464, 107, 488) > .08
    assert low.ink(260, 464, 500, 488) == 0
    device.sensor("power", addr=addr, battery=82)
    eventually(lambda: tile("menu_healthy"), lambda g: .08 < g.ink(155, 464, 228, 488) < .48,
               "healthy reading did not replace the warning")
    device.remove_sensor(addr)
    single = eventually(lambda: tile("menu_single"), lambda g: g.ink(135, 464, 400, 488) == 0,
                        "disconnected battery remained on tile")
    assert single.ink(40, 464, 107, 488) > .08


def test_sensors_dashboard_updates_on_battery_alone_and_mirrors_to_phone(device, link, tmp_path):
    # A static page exercises unchangedPage, including a healthy-to-healthy
    # update that doesn't affect the status bar. No new BLE scans are needed.
    assert "sensors" in set_dash(link, "sensors medium\nbattery medium\n")
    add_and_pair(device, link, "hr", bpm=130)
    power = add_and_pair(device, link, "power", watts=220, cadence=82, battery=87)

    def expect_levels(*values):
        link.wait_push("live", lambda f: f.ride.sensor_batteries == bytes(values),
                       timeout=12 * TIME_SCALE)

    def tile(name):
        return glass(device, tmp_path, name).region(280, 140, 500, 480)
    expect_levels(255, 87, 254, 254, 254)
    settle(device)
    initial = tile("healthy")
    device.sensor("power", addr=power, battery=51)
    expect_levels(255, 51, 254, 254, 254)
    eventually(lambda: tile("changed"), lambda b: b != initial, "healthy sensor tile stayed cached")
    device.sensor("power", addr=power, battery=0)
    expect_levels(255, 0, 254, 254, 254)
    def corner(name):
        return glass(device, tmp_path, name).ink(472, 85, 504, 102)
    eventually(lambda: corner("empty"), lambda ink: ink > .75, "no empty warning")
    device.remove_sensor(power)
    expect_levels(255, 254, 254, 254, 254)
    eventually(lambda: corner("gone"), lambda ink: ink == 0, "stale low warning")


def test_cadence_icon_tracks_the_source_and_stays_off_unrelated_tiles(device, link, tmp_path):
    set_dash(link, "power3s hero\nhr medium half\ncadence medium half\nspeed medium half\nbattery medium half\n")
    add_and_pair(device, link, "hr", bpm=140, battery=90)
    pedals = add_and_pair(device, link, "power", watts=220, cadence=85, battery=12)
    link.wait_push("live", lambda f: f.ride.cadence_from_power, timeout=12 * TIME_SCALE)
    def icons(name):
        g = glass(device, tmp_path, name)
        return tuple(g.ink(x, y, x + 32, y + 17) > .3 for x, y in
                     [(472, 95), (220, 596), (472, 596), (220, 789), (472, 789)])
    eventually(lambda: icons("pedals"), lambda bits: bits == (True, False, True, False, False),
               "pedal battery should mark watts and cadence only")
    device.sensor("power", addr=pedals, crank=False)
    add_and_pair(device, link, "cadence", cadence=74, battery=80)
    link.wait_push("live", lambda f: not f.ride.cadence_from_power and f.ride.cadence_rpm in range(72,77),
                   timeout=12 * TIME_SCALE)
    eventually(lambda: icons("separate"), lambda bits: bits == (True, False, False, False, False),
               "healthy cadence sensor inherited pedal warning")
