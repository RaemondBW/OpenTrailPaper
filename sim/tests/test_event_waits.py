"""Idle work should stop without losing the first event after a long wait."""
import re
import time

import pytest

from conftest import paired_phone
from otpsim import LinkClient, pb


def counters(device):
    lines = "\n".join(device.console("pm"))
    render = re.search(r"rendered=(\d+) skipped=(\d+)", lines)
    assert render, lines
    waits = {name: int(count) for name, count in
             re.findall(r"\[wait\] (\w+) events=\d+ timeouts=(\d+)", lines)}
    return int(render[1]), int(render[2]), waits


@pytest.mark.parametrize("device", [["--gps-baud", "115200", "--speed", "4"]], indirect=True)
def test_idle_waits_and_first_phone_request(device):
    device.gps(45.7054, -121.5215, sats=9)
    device.wait_status(lambda s: s["ride"]["gps_fix"])
    for screen in ("dash", "settings", "map"):
        device.console("screen " + screen)
        time.sleep(1)
        draws, skipped, waits = counters(device)
        time.sleep(2)
        after, saved, end = counters(device)
        assert saved - skipped >= 3, screen
        assert after - draws <= 2, screen  # minute rollover
        for task in ("link", "recorder"):
            assert end[task] == waits[task], task
    phone = paired_phone(device)
    try:
        link = LinkClient(phone).hello()
        link.tell(show_page=pb.ShowPage(page=0))
        device.wait_status(lambda s: s["screen"] == "dash" and s["page"] == 0)
    finally:
        phone.disconnect()


def test_gps_dot_jitter_preserves_raw_count(device):
    device.gps(45.7054, -121.5215, sats=9)
    device.wait_status(lambda s: s["ride"]["gps_fix"])
    time.sleep(2)
    start = counters(device)
    for count in [8, 9, 8, 9]:
        device.gps(45.7054, -121.5215, sats=count)
        device.wait_status(lambda s: s["ride"]["sats"] == count)
        time.sleep(1.05)
    draws, skipped, _ = counters(device)
    assert draws - start[0] <= 1  # allow clock rollover
    assert skipped - start[1] >= 3
