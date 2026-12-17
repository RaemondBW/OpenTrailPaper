"""Idle work should stop without losing the first event after a long wait."""
import re
import time

import pytest

from conftest import paired_phone
from otpsim import LinkClient, pb


def counters(device):
    lines = "\n".join(device.console("pm"))
    waits = {name: int(count) for name, count in
             re.findall(r"\[wait\] (\w+) events=\d+ timeouts=(\d+)", lines)}
    return waits


@pytest.mark.parametrize("device", [["--gps-baud", "115200", "--speed", "4"]], indirect=True)
def test_idle_waits_and_first_phone_request(device):
    device.gps(45.7054, -121.5215, sats=9)
    device.wait_status(lambda s: s["ride"]["gps_fix"])
    for screen in ("dash", "settings", "map"):
        device.console("screen " + screen)
        time.sleep(1)
        waits = counters(device)
        time.sleep(2)
        end = counters(device)
        for task in ("link", "recorder"):
            assert end[task] == waits[task], task
    phone = paired_phone(device)
    try:
        link = LinkClient(phone).hello()
        link.tell(show_page=pb.ShowPage(page=0))
        device.wait_status(lambda s: s["screen"] == "dash" and s["page"] == 0)
    finally:
        phone.disconnect()
