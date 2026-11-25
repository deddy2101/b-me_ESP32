import time

from bme.client import Client, LinkEvent
from bme.proto import Frame, Json
from bme.sim import SimTransport
from bme.state import DeviceState


def run_until(client, cond, timeout=3.0):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        client.poll(0.02)
        if cond():
            return True
    return False


def make():
    state = DeviceState()
    events = []
    c = Client(SimTransport(speed=1.0), period_ms=100)
    c.add_listener(state.apply)
    c.add_listener(events.append)
    c.enable_api()
    return c, state, events


def test_link_and_state():
    c, state, events = make()
    assert run_until(c, lambda: state.has_state and state.hello)
    assert any(isinstance(e, LinkEvent) and e.up for e in events)
    assert state.bt["conn"] and state.cd["ok"]


def test_commands_confirmed_by_state():
    c, state, _ = make()
    run_until(c, lambda: state.has_state)
    c.send("codec spk on -20")
    assert run_until(c, lambda: state.cd.get("spk") and state.cd.get("spk_db") == -20)
    c.send("audio tone 440 -6 l")
    assert run_until(c, lambda: state.au.get("tone") == 440 and state.au.get("tone_ch") == 1)
    c.send("bt pause")
    assert run_until(c, lambda: state.bt.get("play") == 2)
    c.send("listen")
    c.send("normal")
    assert run_until(c, lambda: state.can.get("lo") is False)


def test_can_frames_and_filter():
    c, state, events = make()
    assert run_until(c, lambda: len(state.ids) >= 3)
    c.send("filter 06354000 1FFFFFFF")
    run_until(c, lambda: state.can.get("filter") is not None)
    state.clear_can()
    run_until(c, lambda: False, timeout=0.6)
    assert set(state.ids) <= {(0x06354000, True)}


def test_regs_and_reboot_reenables_api():
    c, state, _ = make()
    run_until(c, lambda: state.has_state)
    c.send("codec reg 28 1F0")
    assert run_until(c, lambda: state.regs is not None and state.regs[0x28] == 0x1F0)
    c.send("reboot")
    # dopo il riavvio la scheda tace finché il client non rimanda "api on" (lo fa da solo vedendo il benvenuto)
    up0 = state.st["up"]
    assert run_until(c, lambda: state.st["up"] < up0 + 5000 and state.boots >= 2 and c.link_up, timeout=4)
