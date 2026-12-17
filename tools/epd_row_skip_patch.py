"""Step past the panel rows a pass has nothing to drive, instead of clocking floats into them.

EPD_Painter clocks every gate row on every pass, the ones with no ink zeroed and sent like any
other: each holds its gate open for a full row slot. Pixels that are not changing sit through
every one of those slots on every pass of every update, and scanning still pixels is the
mechanism investigations/display-ghosting.md (4a) found behind white slowly greying. Rows whose
only content is floats are skipped instead: once the source drivers hold a row of floats, the
gate is stepped on with a short CKV pulse and no transfer, which is how epdiy skipped rows.

The dose a row gets is the time from its latch to its next one, the pass duration, and the
4-level trains are calibrated against a row loop that clocks every row. So the pass is padded by
what the skipped rows would have taken, at the measured time of a sent float row, and its
length, and every dose, stay as before. 16-grey passes are padded to a constant period already.

Off unless EPD_Painter::setSkipFloatRows(true); same mechanism as tools/epd_idle_patch.py: only
this env's private libdeps copy is changed, and applying it twice is harmless.
"""
from pathlib import Path

MARKER = '// OpenTrailPaper: skip float rows'

FIELD_ANCHOR = '      int pass_gap_us_high   = 8000;\n'
FIELD = '      bool skip_float_rows = false;  ' + MARKER + '\n'

SETTER_ANCHOR = '  bool paintIdle() const { return paintStage.load() == 0; }\n'
SETTER = ('  void setSkipFloatRows(bool on) { _config.skip_float_rows = on; }  ' + MARKER + '\n'
          '  bool skipFloatRows() const { return _config.skip_float_rows; }\n')

PASS_ANCHOR = '      const int64_t pass_t0 = esp_timer_get_time();\n'
PASS = ('      ' + MARKER + ': whether the source drivers hold floats, and what was sent and\n'
        '      // skipped, to pad the pass to the length of one that sent every row\n'
        '      bool otp_floats = false;\n'
        '      int otp_skipped = 0, otp_float_rows = 0, otp_rows = 0;\n'
        '      int64_t otp_skip_us = 0, otp_float_us = 0, otp_row_us = 0;\n')

ROW_ANCHOR = ('        if (_profile && pass == 0 && (bitmask[row] & bitmask_light[row])) '
              '_prof_merged++;\n')
ROW = ('        ' + MARKER + ': a row of floats after one, the gate stepped on alone\n'
       '        if (_config.skip_float_rows && row != 0 && otp_floats && dec_nsweeps[row] == 0) {\n'
       '          const int64_t otp_t0 = esp_timer_get_time();\n'
       '          while (LCD_CAM.lcd_user.lcd_start) {}\n'
       '          _pin_le->set(true);\n'
       '          if (_grey16) epd_hold_ns(_config.le_hold_ns);\n'
       '          _pin_le->set(false);\n'
       '          _pin_ckv->set(false);\n'
       '          EPD_DELAY_US(1);\n'
       '          _pin_ckv->set(true);\n'
       '          otp_skipped++;\n'
       '          otp_skip_us += esp_timer_get_time() - otp_t0;\n'
       '          continue;\n'
       '        }\n'
       '        const int64_t otp_row_t0 = _config.skip_float_rows ? esp_timer_get_time() : 0;\n')

SENT_ANCHOR = '        sendRow(row == 0, false, false);\n'
SENT = ('        if (_config.skip_float_rows) {  ' + MARKER + '\n'
        '          const int64_t otp_us = esp_timer_get_time() - otp_row_t0;\n'
        '          otp_floats = dec_nsweeps[row] == 0;\n'
        '          otp_rows++;\n'
        '          otp_row_us += otp_us;\n'
        '          if (otp_floats) {\n'
        '            otp_float_rows++;\n'
        '            otp_float_us += otp_us;\n'
        '          }\n'
        '        }\n')

PAD_ANCHOR = '      if (_profile) _prof_rowloop_us += esp_timer_get_time() - pass_t0;\n'
PAD = ('      ' + MARKER + ': the skipped rows\' time, so the pass, and every dose, is as\n'
       '      // long as one that sent them; 16-grey pads to a constant period itself\n'
       '      if (!_grey16 && otp_skipped > 0 && otp_rows > 0) {\n'
       '        const int64_t per_row = otp_float_rows > 0 ? otp_float_us / otp_float_rows\n'
       '                                                   : otp_row_us / otp_rows;\n'
       '        const int64_t pad = per_row * otp_skipped - otp_skip_us;\n'
       '        if (pad > 0) epd_wait_until_us(esp_timer_get_time() + pad);\n'
       '      }\n')


def _insert(text, anchor, insertion, before):
    if text.count(anchor) != 1:
        raise ValueError('Display dependency changed: row skip patch needs review')
    return text.replace(anchor, insertion + anchor if before else anchor + insertion)


def patched(header, source):
    """Return the patched header and source; unchanged if already patched."""
    if MARKER in header or MARKER in source:
        if (header.count(MARKER) != 2 or source.count(MARKER) != 4
                or 'otp_skipped++' not in source):
            raise ValueError('Incomplete row skip patch; restore the pinned dependency')
        # Upgrade the original always-timed instrumentation in existing libdeps.
        source = source.replace('const int64_t otp_row_t0 = esp_timer_get_time();',
                                'const int64_t otp_row_t0 = _config.skip_float_rows ? esp_timer_get_time() : 0;')
        source = source.replace('        {  ' + MARKER, '        if (_config.skip_float_rows) {  ' + MARKER)
        if SENT not in source or ROW not in source:
            raise ValueError('Unexpected row timing patch')
        return header, source
    header = _insert(header, FIELD_ANCHOR, FIELD, before=False)
    header = _insert(header, SETTER_ANCHOR, SETTER, before=False)
    source = _insert(source, PASS_ANCHOR, PASS, before=False)
    source = _insert(source, ROW_ANCHOR, ROW, before=True)
    source = _insert(source, SENT_ANCHOR, SENT, before=False)
    source = _insert(source, PAD_ANCHOR, PAD, before=True)
    return header, source


def apply(env):
    from platformio.package.lockfile import LockFile
    root = Path(env.subst('$PROJECT_DIR')).resolve()
    directory = Path(env.subst('$PROJECT_LIBDEPS_DIR')) / env.subst('$PIOENV') / 'EPD Painter' / 'src'
    if root not in directory.resolve().parents:
        raise ValueError('Display patch requires libdeps inside this project')
    h, cpp = directory / 'EPD_Painter.h', directory / 'EPD_Painter.cpp'
    with LockFile(str(directory / '.otp-row-skip-patch')):
        old_h, old_cpp = h.read_text(), cpp.read_text()
        new_h, new_cpp = patched(old_h, old_cpp)
        if new_h != old_h:
            h.write_text(new_h)
        if new_cpp != old_cpp:
            cpp.write_text(new_cpp)
    print('EPD row skip patch verified')


try:
    Import('env')
except NameError:
    pass  # host tests import patched() without SCons
else:
    apply(env)  # noqa: F821
