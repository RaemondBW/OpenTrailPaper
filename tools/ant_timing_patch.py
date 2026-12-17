"""Compile private copies of the two scheduler sources. Never edit the sibling library."""
from pathlib import Path


def patched(name, text):
    if name == "ant_mac.c":
        # A miss advances next_slot but leaves slot_done false. The next
        # deadline then points at the *close* of the following window.
        old = "c->next_slot += c->period;\n                c->window *= 2;"
        new = """c->next_slot += c->period;
                c->slot_done = true;  /* wait for the next opening after a miss */
                c->window *= 2;"""
    elif name == "ant_node.c":
        # Coexist slave channels have short periods and kick() wakes on
        # control changes. Keep the original cap for TX and active searches.
        old = "if (ms > NODE_MAX_WAIT_MS) ms = NODE_MAX_WAIT_MS;"
        new = """uint32_t cap = n->cfg.coexist && !n->phy.rx_on ? 300u : NODE_MAX_WAIT_MS;
            if (ms > cap) ms = cap;"""
    else:
        raise ValueError(name)
    if new in text:
        return text
    if text.count(old) != 1:
        raise RuntimeError(f"Review esp32-ant scheduling changes in {name}")
    return text.replace(old, new)


def build_copy(env, node):
    src = Path(node.srcnode().get_abspath())
    output = Path(env.subst("$BUILD_DIR")) / "ant-timing" / src.name
    output.parent.mkdir(parents=True, exist_ok=True)
    code = patched(src.name, src.read_text())
    if not output.exists() or output.read_text() != code:
        output.write_text(code)
    return env.File(str(output))


if "Import" in globals():
    Import("env")
    env.AddBuildMiddleware(build_copy, "*/ant/src/ant_mac.c")
    env.AddBuildMiddleware(build_copy, "*/ant/radio/ant_node.c")
