"""Riga di comando: `bme gui`, `bme status`, `bme send <comando>`, `bme monitor`, `bme ports`.

    bme gui                    cruscotto (cerca la scheda da solo; --port per sceglierla)
    bme --sim gui              cruscotto col simulatore, senza scheda
    bme status                 un'istantanea dello stato
    bme send "codec spk on -10"  manda un comando e mostra le risposte
    bme monitor                tutte le righe della console, con lo stato in breve
"""

import argparse
import json
import sys
import time

from . import __version__
from .client import Client, LinkEvent, SendError
from .proto import Frame, Json, Text
from .state import PLAY_NAMES, DeviceState, fmt_time, fmt_uptime


def make_transport(args):
    if args.sim:
        from .sim import SimTransport

        return SimTransport(args.sim_speed)
    from .transport import SerialTransport, find_port

    port = args.port or find_port()
    if not port:
        raise SystemExit("nessuna scheda trovata: collegala o indica --port (bme ports per l'elenco)")
    return SerialTransport(port)


def wait_state(client: Client, state: DeviceState, timeout: float = 4.0) -> bool:
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if state.has_state:
            return True
        time.sleep(0.05)
    return False


def summary(state: DeviceState) -> str:
    st, bt, au, cd, can, emu = state.st, state.bt, state.au, state.cd, state.can, state.emu
    h = state.hello
    lines = [f"scheda   fw {h.get('fw', '?')} · IDF {h.get('idf', '?')} · acceso da {fmt_uptime(st.get('up', 0))}"
             f" · heap {st.get('heap', 0) // 1024} kB (min {st.get('heap_min', 0) // 1024}) · ultimo reset: {h.get('reset', '?')}"]
    if bt.get("conn"):
        lines.append(f"bt       {bt.get('peer') or 'telefono'} ({bt.get('mac')}) · {PLAY_NAMES.get(bt.get('play'), '?')}"
                     f" · {fmt_time(state.position_ms())}/{fmt_time(bt.get('dur'))} · volume {bt.get('vol')}/127")
        lines.append(f"brano    {bt.get('artist')} — {bt.get('title')} ({bt.get('album')})")
    else:
        lines.append(f"bt       nessun telefono{' (visibile)' if bt.get('disc') else ''} · {bt.get('bonded', 0)} accoppiati")
    l, r = state.peaks_dbfs()
    src = "tono" if au.get("tone") else "musica" if au.get("playing") else "silenzio"
    lines.append(f"audio    {au.get('rate')} Hz · {src} · picchi L {l:.0f} R {r:.0f} dBFS · buffer {au.get('buf', 0)}/{au.get('buf_size', 0)}"
                 f" · persi {au.get('over', 0)} · vuoti {au.get('under', 0)}{' · MUTO' if au.get('mute') else ''}")
    if cd.get("ok"):
        lines.append(f"codec    linea {'on' if cd.get('line_on') else 'off'} {cd.get('line')} dB · cassa "
                     f"{'on' if cd.get('spk') else 'off'} {cd.get('spk_db')} dB · DAC {cd.get('dac')} dB"
                     f"{' MUTO' if cd.get('dac_mute') else ''} · microfono {'on' if cd.get('mic') else 'off'}")
    else:
        lines.append("codec    WM8960 non trovato")
    lines.append(f"can      {'B-CAN' if can.get('bus') == 'b' else 'C-CAN'} {can.get('br')} bit/s · "
                 f"{'listen-only' if can.get('lo') else 'NORMALE'} · {can.get('state')} · rx {can.get('rx')} · "
                 f"errori {can.get('berr')} · TEC {can.get('tec')} REC {can.get('rec')} · ERR_N {can.get('err_n')}")
    lines.append(f"emu      {emu.get('mode')}{' (trasmette)' if emu.get('tx') else ''} · bus "
                 f"{'sveglio' if emu.get('awake') else 'addormentato'}")
    return "\n".join(lines)


def cmd_status(args) -> int:
    state = DeviceState()
    client = Client(make_transport(args))
    client.add_listener(state.apply)
    client.start()
    ok = wait_state(client, state)
    if not ok:
        print("la scheda non risponde (firmware senza 'api'? console in slcan?)", file=sys.stderr)
        client.close()
        return 1
    print(json.dumps(state.st, indent=2, ensure_ascii=False) if args.json else summary(state))
    client.close()
    return 0


def cmd_send(args) -> int:
    client = Client(make_transport(args))
    client.api_wanted = False
    client.add_listener(lambda ev: isinstance(ev, Text) and print(ev.text))
    client.add_listener(lambda ev: isinstance(ev, SendError) and print(f"errore: {ev.error}", file=sys.stderr))
    client.start()
    time.sleep(0.2)
    client.send(" ".join(args.command))
    time.sleep(args.wait)
    client.close(api_off=False)
    return 0


def cmd_monitor(args) -> int:
    state = DeviceState()
    client = Client(make_transport(args))
    client.api_wanted = not args.raw

    def show(ev):
        state.apply(ev)
        if isinstance(ev, Text):
            print(ev.text)
        elif isinstance(ev, Frame):
            print(ev.candump())
        elif isinstance(ev, LinkEvent):
            print(f"--- collegamento {'attivo' if ev.up else 'perso'} {ev.reason}")
        elif isinstance(ev, Json) and ev.type == "st" and args.state:
            print("--- " + summary(state).replace("\n", "\n--- "))

    client.add_listener(show)
    client.start()
    try:
        while True:
            line = sys.stdin.readline() if args.interactive else None
            if line:
                client.send(line)
            elif not args.interactive:
                time.sleep(0.5)
    except KeyboardInterrupt:
        pass
    client.close(api_off=not args.raw)
    return 0


def cmd_ports(args) -> int:
    from .transport import list_ports

    for p in list_ports():
        print(p.label)
    return 0


def cmd_gui(args) -> int:
    from .gui.app import run

    return run(args)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="bme", description="b&me ESP32: cruscotto e controllo da riga di comando")
    ap.add_argument("--version", action="version", version=f"bme {__version__}")
    ap.add_argument("--port", help="porta seriale (default: la prima scheda ESP32 trovata)")
    ap.add_argument("--sim", action="store_true", help="scheda simulata, senza hardware")
    ap.add_argument("--sim-speed", type=float, default=1.0, help=argparse.SUPPRESS)
    sub = ap.add_subparsers(dest="cmd")

    g = sub.add_parser("gui", help="cruscotto")
    g.add_argument("--theme", choices=["auto", "light", "dark"], default="auto")
    g.add_argument("--screenshot-dir", help=argparse.SUPPRESS)

    s = sub.add_parser("status", help="stato della scheda")
    s.add_argument("--json", action="store_true", help="stato completo in JSON")

    se = sub.add_parser("send", help="manda un comando della console")
    se.add_argument("command", nargs="+")
    se.add_argument("--wait", type=float, default=1.0, help="secondi di attesa delle risposte")

    m = sub.add_parser("monitor", help="console con lo stato")
    m.add_argument("--state", action="store_true", help="stampa anche lo stato a ogni aggiornamento")
    m.add_argument("--raw", action="store_true", help="non accendere il cruscotto (solo testo)")
    m.add_argument("-i", "--interactive", action="store_true", help="manda le righe scritte sul terminale")

    sub.add_parser("ports", help="porte seriali")

    args = ap.parse_args(argv)
    handlers = {"gui": cmd_gui, "status": cmd_status, "send": cmd_send, "monitor": cmd_monitor, "ports": cmd_ports}
    if not args.cmd:
        args.cmd = "gui"
        args.theme = "auto"
        args.screenshot_dir = None
    return handlers[args.cmd](args)


if __name__ == "__main__":
    raise SystemExit(main())
