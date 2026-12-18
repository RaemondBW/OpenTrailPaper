#!/usr/bin/env python3
"""Exercise the production gap controller and the patched esp32-ant virtual radio."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from ant_timing_patch import patched

lib = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT.parent / 'esp32-ant'
with tempfile.TemporaryDirectory() as temp:
    dest = Path(temp)
    shutil.copytree(lib / 'components/ant', dest / 'components/ant')
    shutil.copytree(lib / 'test/host', dest / 'test/host',
                    ignore=shutil.ignore_patterns('ant_tests*'))
    for file in ('src/ant_mac.c', 'radio/ant_node.c'):
        src = dest / 'components/ant' / file
        result = patched(src.name, src.read_text())
        assert patched(src.name, result) == result
        src.write_text(result)
    subprocess.run(['make', '-C', str(dest / 'test/host'), 'test'], check=True)
    source = (ROOT / 'src/ant_sensors.cpp').read_text()
    knobs = source[source.index('static uint8_t s_fmt ='):source.index('void setProximity(')]
    (dest / 'knobs.inc').write_text(knobs)
    start = source.index('static esp_pm_lock_handle_t windowLock')
    (dest / 'controller.inc').write_text(source[start:source.index('void setRadio(bool on)', start)])
    binary = dest / 'test-windows'
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-g',
                    '-fsanitize=address,undefined', '-I', str(ROOT / 'src'), '-I', temp,
                    '-I', str(dest / 'components/ant/include'),
                    str(ROOT / 'tools/power_test/test_ant_windows.cpp'), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
