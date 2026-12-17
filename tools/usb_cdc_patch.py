"""Bound Arduino 2.0.14's CDC transmit spin in this build only.

The S3 can retain DTR while the host or the USB PHY is gone. The original
timeout only covers taking tx_lock. Once held, an undrained FIFO can keep
a CPU busy forever, even after the port has vanished from the host.
"""
from pathlib import Path


def patch(source):
    old = """        if(!space){
            tud_cdc_n_write_flush(itf);
            continue;
        }"""
    new = """        if(!space){
            tud_cdc_n_write_flush(itf);
            // A stalled host should cost at most a short write. Never
            // block an interrupt or delay with the scheduler suspended.
            if(xPortInIsrContext() || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING ||
               (TickType_t)(xTaskGetTickCount() - last_progress) >= pdMS_TO_TICKS(25)){
                size = so_far;
                break;
            }
            vTaskDelay(1);
            continue;
        }"""
    start = "    size_t to_send = size, so_far = 0;"
    progress = "            so_far += sent;"
    for marker in (old, start, progress):
        if source.count(marker) != 1:
            raise RuntimeError("Arduino USBCDC::write changed, review stall handling")
    return (source.replace(old, new)
            .replace(start, start + "\n    TickType_t last_progress = xPortInIsrContext() ? 0 : xTaskGetTickCount();")
            .replace(progress, progress + "\n            if(!xPortInIsrContext()) last_progress = xTaskGetTickCount();"))


def bounded_cdc(env, node):
    source = Path(node.srcnode().get_abspath())
    path = Path(env.subst("$BUILD_DIR")) / "cdc" / source.name
    path.parent.mkdir(parents=True, exist_ok=True)
    code = patch(source.read_text())
    if not path.exists() or path.read_text() != code:
        path.write_text(code)
    return env.File(str(path))


if "Import" in globals():
    Import("env")
    env.AddBuildMiddleware(bounded_cdc, "*/cores/esp32/USBCDC.cpp")
