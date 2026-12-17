#!/usr/bin/env python3
"""Host checks for tools/epd_row_skip_patch.py.

Applies the patch to the pinned EPD_Painter source when a libdeps copy is present, and runs the
snippets it inserts in a simulated pass, a fake clock and pins standing in for the panel: which
rows are sent and which stepped past, and that a pass with skipping lasts as long as one
without, so every dose is unchanged.

    python3 tools/test_epd_row_skip.py
"""
import importlib.util
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('epd_row_skip_patch',
                                              ROOT / 'tools/epd_row_skip_patch.py')
patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patch)

# The patch against the pinned dependency, if a build has fetched it
checked = False
for env in ('t5s3-painter', 't5s3-painter-ble-xtal', 't5s3-painter-gps-wake'):
    for base in (ROOT, ROOT.parents[2] if ROOT.parent.name == 'worktrees' else ROOT):
        src = base / '.pio/libdeps' / env / 'EPD Painter/src'
        h, cpp = src / 'EPD_Painter.h', src / 'EPD_Painter.cpp'
        if not h.exists():
            continue
        header, source = h.read_text(), cpp.read_text()
        if patch.MARKER in header:
            # Already patched by a build: idempotent
            assert patch.patched(header, source) == (header, source)
        else:
            new_h, new_cpp = patch.patched(header, source)
            assert patch.patched(new_h, new_cpp) == (new_h, new_cpp), 'not idempotent'
            assert new_cpp.count('otp_skipped++') == 1
        checked = True
        break
    if checked:
        break
print('Row skip patch applies to the pinned EPD_Painter' if checked
      else 'No EPD_Painter libdeps here; patch application not checked')

# A changed dependency is refused, not half patched
try:
    patch.patched('nothing', 'here')
except ValueError:
    pass
else:
    raise AssertionError('Patch applied to an unknown dependency')

SIM = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

static int64_t now_us = 0;
static unsigned reads = 0;
static int64_t esp_timer_get_time() { ++reads; return now_us; }
static void epd_wait_until_us(int64_t t) { if (t > now_us) now_us = t; }
static void epd_hold_ns(int) {}
#define EPD_DELAY_US(us) (now_us += (us))
struct Pin { int edges = 0; void set(bool) { edges++; } };
struct { struct { int lcd_start = 0; } lcd_user; } LCD_CAM;
struct { bool skip_float_rows; int height; int le_hold_ns = 0; } _config;
static Pin le, ckv;
static Pin *_pin_le = &le, *_pin_ckv = &ckv;
static bool _grey16 = false, _profile = false;
static int _prof_merged = 0;
static uint8_t bitmask[64], bitmask_light[64];
static int dec_nsweeps[64];
static std::vector<int> sent, skipped;

// A sent row: build and clock it, longer with ink than without
static void sendRow(int row) { sent.push_back(row); now_us += dec_nsweeps[row] ? 30 : 9; }

static int64_t run_pass(bool skip) {
  sent.clear();
  skipped.clear();
  _config.skip_float_rows = skip;
  const uint8_t pass = 0;
  const int64_t pass_t0 = esp_timer_get_time();
''' + patch.PASS + r'''
  for (int row = 0; row < _config.height; row++) {
''' + patch.ROW + r'''
    _prof_merged += pass == 0 && (bitmask[row] & bitmask_light[row]);
    sendRow(row);
''' + patch.SENT + r'''
  }
''' + patch.PAD + r'''
  return esp_timer_get_time() - pass_t0;
}

int main() {
  _config.height = 64;
  // Ink on rows 10-13 and 40; everything else floats
  for (int r = 10; r <= 13; r++) dec_nsweeps[r] = 2;
  dec_nsweeps[40] = 1;

  const int64_t full = run_pass(false);
  assert(reads == 2); // pass start/end only
  assert((int)sent.size() == 64);

  const int64_t with_skip = run_pass(true);
  // Row 0 always; the ink rows; the first float row after ink, which clocks floats in
  const std::vector<int> expect = {0, 10, 11, 12, 13, 14, 40, 41};
  assert(sent == expect);
  // The pass lasts what it did, to within one short skip pulse per skipped row
  const int64_t diff = with_skip > full ? with_skip - full : full - with_skip;
  printf("full pass %lld us, with skipping %lld us\n", (long long)full, (long long)with_skip);
  assert(diff <= 2);

  // Nothing to skip: unchanged
  for (int r = 0; r < 64; r++) dec_nsweeps[r] = 1;
  assert(run_pass(true) == run_pass(false));
  return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / 'sim.cpp'
    exe = Path(tmp) / 'sim'
    src.write_text(SIM)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Werror', '-Wno-unused-variable',
                    str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('Row skip: sent rows and pass length checks passed')
sys.exit(0)
