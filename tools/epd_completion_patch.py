"""Add completion signals and guard actual panel work in pinned EPD Painter.

Runs after the idle and row patches. Only the private PlatformIO copy changes.
The UI is the sole submitting task. Driver and scan workers share the rails.
"""
from pathlib import Path
import re

GUARD = '''  class PanelPowerGuard {
  public:
    static bool begin(EPD_Painter& d) {
      if (owner) return owner == &d;
      power_mtx = xSemaphoreCreateMutex();
      changed = xSemaphoreCreateBinary();
      off = xSemaphoreCreateBinary();
      owner = &d;
      if (power_mtx && changed && off &&
          xTaskCreate(taskEntry, "panel_idle_off", 3072, nullptr, 1, nullptr) == pdPASS)
        return true;
      if (power_mtx) vSemaphoreDelete(power_mtx);
      if (changed) vSemaphoreDelete(changed);
      if (off) vSemaphoreDelete(off);
      owner = nullptr;
      return false;
    }

    explicit PanelPowerGuard(EPD_Painter& d) : held(otpPanelBegin()) {
      xSemaphoreTake(power_mtx, portMAX_DELAY);
      ++users;
      if (!powered.exchange(true)) d.powerOn();
      xSemaphoreGive(power_mtx);
    }

    ~PanelPowerGuard() {
      xSemaphoreTake(power_mtx, portMAX_DELAY);
      if (--users == 0) {
        // No deadline while drawing. Every drive, including nested clears,
        // gets the full idle interval after its final neutral latch.
        released = xTaskGetTickCount();
        xSemaphoreGive(changed);
      }
      xSemaphoreGive(power_mtx);
      otpPanelEnd(held);
    }

    static bool waitOff(TickType_t timeout) {
      const TickType_t start = xTaskGetTickCount();
      while (powered.load()) {
        const TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= timeout) return false;
        xSemaphoreTake(off, timeout - elapsed);
      }
      return true;
    }

  private:
    const bool held;
    static inline EPD_Painter* owner = nullptr;
    static inline SemaphoreHandle_t power_mtx = nullptr, changed = nullptr, off = nullptr;
    static inline std::atomic<bool> powered{false};
    static inline unsigned users = 0;
    static inline TickType_t released = 0;

    static void taskEntry(void*) {
      TickType_t wait = portMAX_DELAY;
      for (;;) {
        xSemaphoreTake(changed, wait);
        wait = portMAX_DELAY;
        xSemaphoreTake(power_mtx, portMAX_DELAY);
        if (!users && powered.load() && owner->_idle_timeout_s > 0) {
          const TickType_t idle = pdMS_TO_TICKS(owner->_idle_timeout_s * 1000);
          const TickType_t age = xTaskGetTickCount() - released;
          if (age < idle) wait = idle - age;
          else {
            const bool locked = otpPanelBegin();
            owner->powerOff();
            otpPanelEnd(locked);
            powered.store(false);
            xSemaphoreGive(off);
          }
        }
        xSemaphoreGive(power_mtx);
      }
    }
  };
'''

IDLE = '''  bool paintIdle() const { return paintStage.load() == 0 && !_driving.load(); }
  bool waitRailsOff(TickType_t ticks) { return PanelPowerGuard::waitOff(ticks); }
  bool waitPaintIdle(TickType_t ticks) {
    const TickType_t start = xTaskGetTickCount();
    while (!paintIdle()) {
      const TickType_t elapsed = xTaskGetTickCount() - start;
      if (elapsed >= ticks) return false;
      xSemaphoreTake(_stage_changed, ticks - elapsed);
    }
    return true;
  }
'''


def replace(text, old, new, count=1):
    if text.count(old) != count:
        raise ValueError(f'Painter completion patch needs review near {old[:50]!r}')
    return text.replace(old, new)


def patched(header, source):
    if 'otpPanelBegin' in header or '_stage_changed' in source:
        if (GUARD not in header or IDLE not in header or
                source.count('xSemaphoreGive(_stage_changed)') != 2 or
                source.count('xSemaphoreTake(_stage_changed, portMAX_DELAY)') != 4):
            raise ValueError('Incomplete Painter completion patch')
        return header, source
    if ('if (state == 0) owner->powerOff();' not in header or
            source.count('xSemaphoreGive(_paint_work_sem)') != 6):
        raise ValueError('Expected the pinned idle-patched Painter')
    start = header.index('  class PanelPowerGuard {')
    end = header.index('\n  };\n};', start) + len('\n  };\n')
    header = header[:start] + GUARD + header[end:]
    header = replace(header, 'class EPD_Painter {',
                     'extern bool otpPanelBegin();\nextern void otpPanelEnd(bool);\n\nclass EPD_Painter {')
    header = replace(header, '  bool paintIdle() const { return paintStage.load() == 0; }\n', IDLE)
    header = replace(header, '  SemaphoreHandle_t _paint_work_sem = nullptr;',
                     '  SemaphoreHandle_t _paint_work_sem = nullptr, _stage_changed = nullptr;\n'
                     '  std::atomic<bool> _driving{false};')
    source = replace(source, '  _paint_work_sem = xSemaphoreCreateBinary();',
                     '  _paint_work_sem = xSemaphoreCreateBinary();\n'
                     '  _stage_changed = xSemaphoreCreateBinary();')
    source = replace(source, '|| !_paint_work_sem)', ' || !_paint_work_sem || !_stage_changed || !PanelPowerGuard::begin(*this))')
    for indent in ('    ', '  '):
        old = '\n' + indent + 'if (_paint_work_sem) vSemaphoreDelete(_paint_work_sem);'
        source = replace(source, old, old + '\n' + indent +
                         'if (_stage_changed) vSemaphoreDelete(_stage_changed);')
    source = replace(source, '= _paint_work_sem = nullptr;', '= _paint_work_sem = _stage_changed = nullptr;', 2)
    source, n = re.subn(r'while\s*\(paintStage\s*==\s*([12])\)\s*\{\s*vTaskDelay\(1\);\s*\}',
                        r'while (paintStage == \1) xSemaphoreTake(_stage_changed, portMAX_DELAY);', source)
    if n != 4:
        raise ValueError('Painter stage wait count changed')
    source = replace(source, 'while (!paintIdle()) EPD_DELAY_MS(2);',
                     'waitPaintIdle(portMAX_DELAY);', 3)
    # Publish the decrement before unlocking the buffer. A new submission
    # must never be decremented on behalf of the previous one.
    source = replace(source, '    xSemaphoreGive(_paint_buffer_sem);\n\n    paintStage-=1;',
                     '    _driving.store(true);\n    paintStage-=1;\n'
                     '    xSemaphoreGive(_paint_buffer_sem);\n    xSemaphoreGive(_stage_changed);')
    source = replace(source, '    if (paintStage==0){\n      xSemaphoreGive(_paint_active_sem);',
                     '    _driving.store(false);\n    if (paintStage==0){\n'
                     '      xSemaphoreGive(_paint_active_sem);\n      xSemaphoreGive(_stage_changed);')
    return header, source


def apply(env):
    from platformio.package.lockfile import LockFile
    root = Path(env.subst('$PROJECT_DIR')).resolve()
    directory = Path(env.subst('$PROJECT_LIBDEPS_DIR')) / env.subst('$PIOENV') / 'EPD Painter' / 'src'
    if root not in directory.resolve().parents:
        raise ValueError('Display patch requires private project libdeps')
    h, cpp = directory / 'EPD_Painter.h', directory / 'EPD_Painter.cpp'
    with LockFile(str(directory / '.otp-completion-patch')):
        old = h.read_text(), cpp.read_text()
        new = patched(*old)
        if old != new:
            h.write_text(new[0])
            cpp.write_text(new[1])


try:
    Import('env')
except NameError:
    pass
else:
    apply(env)
