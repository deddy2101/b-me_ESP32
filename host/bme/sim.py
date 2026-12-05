"""Scheda simulata: risponde agli stessi comandi del firmware e manda stato e traffico CAN finto.

Serve a sviluppare e provare la GUI senza hardware (`bme --sim gui`). Non è un modello fedele del
bus: gli ID sono quelli del body computer e della radio di bme_ids.h, con dati inventati.
"""

import json
import math
import random
import threading
import time

TRACKS = [
    ("Moon (And It Went Like)", "Kid Francescoli, Julia Minkin", "Play Me Again", 390_639),
    ("Time to Pretend", "MGMT", "Oracular Spectacular", 261_000),
    ("Il cielo in una stanza", "Gino Paoli", "Gino Paoli", 172_000),
]
BITRATES = [50000, 125000, 500000, 100000, 250000, 83333, 33333, 800000, 1000000]
# (id, periodo s, generatore dei dati)
TRAFFIC = [
    (0x0E094000, 1.0, lambda t, n: bytes([0x1E, 0, 0, 0])),
    (0x06354000, 0.1, lambda t, n: bytes([0x80 if int(t) % 7 == 0 else 0, 0])),
    (0x06314005, 0.5, lambda t, n: bytes([0x10 if int(t / 10) % 2 else 0, 0, 0, 0, 0, 0, 0, 0])),
    (0x0A194000, 0.2, lambda t, n: bytes([n & 0xFF, (n >> 8) & 0xFF, 0x12, 0x34])),
    (0x02214000, 0.1, lambda t, n: _body(t)),
    (0x063D4000, 0.5, lambda t, n: bytes([0x5D, 0x58 + int(t * 3) % 2, 0x00, 0x50])),
    (0x06214000, 1.0, lambda t, n: bytes([0x08, 0, 0x40, 0, 0, 0x4C, 0x0B, 0])),
]


def _body(t: float) -> bytes:
    """Frame del body come sulla Panda (02214000): ogni 30 s freccia, lampo e tergi."""
    c = t % 30
    b1, b2 = 0x28, 0x18
    if 5 <= c < 12 and int(t / 0.34) % 2:
        b2 |= 0x20                      # freccia
    if 15 <= c < 15.5:
        b1 |= 0x10                      # lampo
    if 20 <= c < 20.4:
        b1 |= 0x02                      # leva destra
    return bytes([0, b1, b2, 0, 0, 0])


class SimDevice:
    def __init__(self, speed: float = 1.0) -> None:
        self.speed = speed
        self.t0 = time.monotonic()
        self.api = False
        self.period = 0.25
        self.out = bytearray()
        self.lock = threading.Lock()
        self.next_state = 0.0
        self.next_frame = {i: 0.0 for i, *_ in TRAFFIC}
        self.frame_n = 0
        self.regs = [0x97, 0x97, 0x179, 0x1F9, 0x5, 0, 0, 2, 0x1C0, 0x40, 0xFF, 0x1FF, 0, 0, 0, 0, 0, 0x7B,
                     0x100, 0x32, 0, 0xC3, 0xC3, 0x1C0, 0, 0xC0, 0x1E1, 0, 0, 0, 0, 0, 0x100, 0x100, 0x150, 0,
                     0, 0x150, 0, 0, 0xEF, 0x1EF, 0x40, 0, 0, 0x50, 0x50, 0xC, 2, 0x37, 0, 0x80, 0x37, 6, 0xC2,
                     0x26]
        self.track = 0
        self.pos = 34_000.0
        self.play = 1
        self.connected = True
        self.bt_vol = 100
        self.discoverable = False
        self.swvol = False
        self.tone = (0, -12, 3)
        self.mute = False
        self.codec = {"ok": True, "rate": 44100, "line": 0, "line_on": True, "spk": False, "spk_db": -10, "dc": 0,
                      "ac": 0, "dac": 0, "dac_mute": False, "mic": False, "boost": 0, "pga": 0, "i2c_err": 0}
        self.can = {"run": True, "bus": "b", "br": 50000, "lo": True, "rx": 0, "miss": 0, "ovr": 0, "berr": 0,
                    "txf": 0, "tec": 0, "rec": 0, "state": "running", "err_n": 1, "tja": True, "log": "all",
                    "filter": None, "autostart": True, "slcan_tx": False}
        self.emu = {"mode": "off", "tx": False, "awake": True, "tx_ok": 0, "tx_fail": 0, "st_req": 0, "st_rep": 0,
                    "px_req": 0, "px_rep": 0, "proxi": None, "radio": 0, "buttons": 0, "log": False}
        self.hf = {"conn": True, "call": 0, "sco": 0, "num": "", "held": False, "wait": False, "sig": 4, "batt": 3,
                   "vol": 10, "inband": True, "vr": False, "rx": 0, "tx": 0, "mic_short": 0, "mic_drop": 0,
                   "boost": 20, "pga": 0}
        self.call_next: tuple[float, int] | None = None  # (quando, stato): composto -> squilla -> in corso
        self.pushed = 0
        self.under = 0
        self.ids: dict[int, tuple[bytes, int]] = {}
        self.last_tick = time.monotonic()
        self._boot()

    # ------------------------------------------------------------ uscita

    def now(self) -> float:
        return (time.monotonic() - self.t0) * self.speed

    def emit(self, text: str) -> None:
        with self.lock:
            self.out += text.encode()

    def line(self, text: str) -> None:
        self.emit(text + "\n")

    def json(self, obj: dict) -> None:
        self.line("@" + json.dumps(obj, ensure_ascii=False, separators=(",", ":")))

    def _boot(self) -> None:
        self.line("I (555) audio: I2S master BCK=18 WS=19 DOUT=23, 44100 Hz")
        self.line("I (877) wm8960: pronto: 44100 Hz, uscita di linea 0 dB")
        self.line("")
        self.line("# b&me ESP32 — sniffer CAN Panda 319. 'help' per i comandi.")
        self.line("# simulatore: nessuna scheda vera")

    # ------------------------------------------------------------ stato

    def hello(self) -> dict:
        return {"t": "hello", "fw": "sim", "idf": "5.5.0", "built": "simulatore", "chip_rev": 300, "cores": 2,
                "bt_mac": "24:0A:C4:00:00:01", "reset": "accensione", "period": int(self.period * 1000),
                "pins": {"bcan_tx": 27, "bcan_rx": 35, "bcan_en": 32, "bcan_stb": 33, "bcan_err": 34, "ccan_tx": 16,
                         "ccan_rx": 17, "i2s_bck": 18, "i2s_ws": 19, "i2s_dout": 23, "i2s_din": 4, "i2c_sda": 21,
                         "i2c_scl": 22, "led": 2},
                "bitrates": BITRATES}

    def state(self) -> dict:
        title, artist, album, dur = TRACKS[self.track]
        hz, tdb, tch = self.tone
        playing = self.connected and self.play == 1 and not hz
        level = 0
        if hz:
            level = int(32767 * 10 ** (tdb / 20))
        elif playing:
            level = int(9000 + 8000 * abs(math.sin(self.now() * 3)) + random.randint(0, 3000))
        if self.mute:
            level = 0
        pl = level if (not hz or tch & 1) else 0
        pr = level if (not hz or tch & 2) else 0
        return {
            "t": "st", "up": int(self.now() * 1000), "heap": 59884 - random.randint(0, 300), "heap_min": 54148,
            "bt": {"conn": self.connected, "strm": playing, "avrc": self.connected,
                   "peer": "iPhone simulato" if self.connected else "",
                   "mac": "34:10:BE:00:00:01" if self.connected else "00:00:00:00:00:00", "play": self.play,
                   "title": title if self.connected else "", "artist": artist if self.connected else "",
                   "album": album if self.connected else "", "dur": dur if self.connected else -1,
                   "pos": int(self.pos) if self.connected else -1, "rate": 44100 if self.connected else 0,
                   "vol": self.bt_vol, "vol_sync": self.connected, "disc": self.discoverable and not self.connected,
                   "bonded": 1, "pin": -1, "pin_wait": False},
            "hf": self._hf_state(),
            "au": {"rate": 44100, "pushed": self.pushed, "over": 0, "under": self.under,
                   "buf": random.randint(7000, 16000) if playing else 0, "buf_size": 24576, "playing": playing,
                   "peak_l": pl, "peak_r": pr, "tone": hz, "tone_db": tdb, "tone_ch": tch, "mute": self.mute,
                   "swvol": self.swvol, "mic_peak": 0, "rec": False, "rec_play": False,
                   "rec_len": 0, "rec_cap": 0, "rec_rate": 8820},
            "cd": dict(self.codec),
            "can": dict(self.can),
            "emu": dict(self.emu),
        }

    # ------------------------------------------------------------ comandi

    def command(self, line: str) -> None:
        a = line.split()
        if not a:
            return
        if not self.api:
            self.line(line)  # eco come il firmware senza cruscotto
        cmd, args = a[0], a[1:]
        handler = getattr(self, f"cmd_{cmd}", None)
        if handler is None:
            self.line("# comando sconosciuto, 'help' per l'elenco")
            return
        try:
            handler(args)
        except (ValueError, IndexError):
            self.line("# argomenti non validi")

    def cmd_help(self, args):
        self.line("# (simulatore) stessi comandi del firmware: vedi docs/cruscotto.md")

    def cmd_api(self, args):
        if args and args[0] == "on":
            self.api = True
            if len(args) > 1:
                self.period = max(0.05, min(5.0, int(args[1]) / 1000))
            self.json(self.hello())
            self.json(self.state())
        elif args and args[0] == "off":
            self.api = False
        elif args and args[0] == "hello":
            self.json(self.hello())
        elif args and args[0] == "state":
            self.json(self.state())

    def cmd_status(self, args):
        c = self.can
        self.line(f"# CAN {c['state']}: {'B-CAN' if c['bus'] == 'b' else 'C-CAN'} {c['br']} bit/s, rx {c['rx']}")

    def cmd_reboot(self, args):
        self.__init__(self.speed)

    def cmd_bt(self, args):
        if not args:
            self.line(f"[bt] {'iPhone simulato' if self.connected else 'nessun telefono collegato'}")
            return
        a = args[0]
        if a in ("play", "pause", "toggle", "stop", "next", "prev", "volup", "voldown", "ff", "rew", "hold",
                 "release") and not self.connected:
            self.line("[bt] comando non inviato: telefono non collegato")
            return
        if a == "play":
            self.play = 1
        elif a == "pause":
            self.play = 2
        elif a == "toggle":
            self.play = 2 if self.play == 1 else 1
        elif a == "stop":
            self.play = 0
            self.pos = 0
        elif a == "next":
            self.track = (self.track + 1) % len(TRACKS)
            self.pos = 0
            self.line("[bt] --- brano nuovo")
        elif a == "prev":
            if self.pos > 3000:
                self.pos = 0
            else:
                self.track = (self.track - 1) % len(TRACKS)
                self.pos = 0
        elif a in ("ff", "rew"):
            self.pos = max(0, self.pos + (10_000 if a == "ff" else -10_000))
        elif a == "hold":
            self.play = 3 if args[1] == "ff" else 4
        elif a == "release":
            self.play = 1
        elif a == "volup":
            self.bt_vol = min(127, self.bt_vol + 8)
        elif a == "voldown":
            self.bt_vol = max(0, self.bt_vol - 8)
        elif a == "vol":
            self.bt_vol = max(0, min(127, int(args[1])))
        elif a == "disconnect":
            self.connected = False
            self.line("[bt] disconnesso")
        elif a == "connect":
            self.connected = True
            self.line("[bt] connesso a 34:10:BE:00:00:01")
        elif a == "discover":
            self.discoverable = args[1] == "on"
        elif a == "swvol":
            self.swvol = args[1] == "on"
        elif a == "forget":
            self.line("[bt] accoppiamenti cancellati")

    # ------------------------------------------------------------ vivavoce

    def _hf_state(self) -> dict:
        h = self.hf
        if self.call_next and self.now() >= self.call_next[0]:
            state = self.call_next[1]
            h["call"] = state
            self.call_next = (self.now() + 3, 4) if state == 3 else None
            self.line(f"[hfp] chiamata: {['nessuna', 'in arrivo', 'composto', 'squilla', 'in corso'][state]}")
        if h["sco"]:
            n = int(self.period * (32000 if h["sco"] == 2 else 16000))
            h["rx"] += n
            h["tx"] += n
        h["conn"] = self.connected
        return dict(h)

    def _call_end(self) -> None:
        self.hf.update(call=0, sco=0, num="", vr=False)
        self.call_next = None
        self.line("[hfp] chiamata: nessuna")

    def cmd_call(self, args):
        h = self.hf
        if not args:
            self.line(f"[call] chiamata {h['call']}, numero {h['num'] or '-'}")
            return
        a = args[0]
        if not self.connected:
            self.line("[call] comando non inviato: vivavoce non collegato")
            return
        if a == "ring":  # solo simulatore: chiamata in arrivo
            self.hf.update(call=1, sco=2, num=args[1] if len(args) > 1 else "+390000000000", rx=0, tx=0)
            self.line(f"[hfp] chiamata: in arrivo {self.hf['num']}")
        elif a == "answer" and h["call"] == 1:
            h["call"] = 4
            self.line("[hfp] chiamata: in corso")
        elif a == "hangup" and h["call"]:
            self._call_end()
        elif a in ("dial", "redial") and not h["call"]:
            self.hf.update(call=2, sco=2, num=args[1] if a == "dial" else "+390000000001", rx=0, tx=0)
            self.call_next = (self.now() + 1.5, 3)
            self.line("[hfp] chiamata: composto")
        elif a == "siri":
            h["vr"] = args[1] == "on"
            h["sco"] = 2 if h["vr"] else (h["sco"] if h["call"] else 0)
        elif a == "audio":
            if h["call"] or h["vr"]:
                h["sco"] = 2 if args[1] in ("car", "on") else 0
        elif a == "mic":
            h["boost"], h["pga"] = int(args[1]), int(args[2])
        elif a == "vol":
            h["vol"] = max(0, min(15, int(args[1])))

    def cmd_audio(self, args):
        if args and args[0] == "tone":
            if args[1] == "off" or int(args[1]) <= 0:
                self.tone = (0, -12, 3)
            else:
                ch = {"l": 1, "r": 2}.get(args[3] if len(args) > 3 else "lr", 3)
                self.tone = (int(args[1]), min(0, int(args[2])) if len(args) > 2 else -12, ch)
        elif args and args[0] == "mute":
            self.mute = args[1] == "on"
        self.line(f"# audio: tono {self.tone[0]} Hz, muto {self.mute}")

    def cmd_codec(self, args):
        c = self.codec
        if not args:
            pass
        elif args[0] == "vol":
            c["line"] = max(-74, min(6, int(args[1])))
        elif args[0] == "line":
            c["line_on"] = args[1] == "on"
        elif args[0] == "spk":
            c["spk"] = args[1] == "on"
            if len(args) > 2:
                c["spk_db"] = max(-74, min(6, int(args[2])))
        elif args[0] == "boost":
            c["dc"], c["ac"] = max(0, min(5, int(args[1]))), max(0, min(5, int(args[2])))
        elif args[0] == "dac":
            c["dac"] = max(-127, min(0, int(args[1])))
        elif args[0] == "dacmute":
            c["dac_mute"] = args[1] == "on"
        elif args[0] == "mic":
            c["mic"] = args[1] == "on"
            c["boost"] = int(args[2]) if len(args) > 2 else 20
            c["pga"] = int(args[3]) if len(args) > 3 else 0
        elif args[0] == "reg":
            r = int(args[1], 16)
            if len(args) > 2:
                self.regs[r] = int(args[2], 16) & 0x1FF
            self.line(f"# R{r} (0x{r:02X}) = 0x{self.regs[r]:03X}")
            if self.api:
                self.json({"t": "regs", "v": self.regs})
            return
        elif args[0] == "regs":
            self.json({"t": "regs", "v": self.regs})
            return
        elif args[0] == "reset":
            self.line("# WM8960 reinizializzato: ESP_OK")
            return
        self.line(f"# WM8960: linea {c['line']} dB, cassa {'on' if c['spk'] else 'off'} ({c['spk_db']} dB)")

    def _restart_can(self):
        self.can["run"] = True
        self.can["state"] = "running"
        self.can["tja"] = self.can["bus"] == "b"

    def cmd_bus(self, args):
        self.can["bus"] = args[0][0]
        if self.can["bus"] == "c" and self.can["br"] == 50000:
            self.can["br"] = 500000
        elif self.can["bus"] == "b" and self.can["br"] == 500000:
            self.can["br"] = 50000
        self.ids.clear()
        self._restart_can()

    def cmd_bitrate(self, args):
        v = args[0].lower().replace("k", "000").replace("m", "000000")
        br = int(float(v))
        if br in (83300, 83330):
            br = 83333
        if br in (33300, 33330):
            br = 33333
        if br not in BITRATES:
            self.line("# bitrate non supportato")
            return
        self.can["br"] = br
        self._restart_can()

    def cmd_start(self, args):
        self._restart_can()

    def cmd_stop(self, args):
        self.can["run"] = False
        self.can["state"] = "stopped"
        self.can["tja"] = False
        self.line("# CAN fermo")

    def cmd_listen(self, args):
        self.can["lo"] = True
        self._restart_can()

    def cmd_normal(self, args):
        self.line("# ATTENZIONE: in modo normale l'ESP32 partecipa al bus (ACK, error frame)")
        self.can["lo"] = False
        self._restart_can()

    def cmd_log(self, args):
        if args[0] in ("all", "changes", "off"):
            self.can["log"] = args[0]

    def cmd_filter(self, args):
        if args[0] == "off":
            self.can["filter"] = None
        else:
            self.can["filter"] = [int(args[0], 16), int(args[1], 16) if len(args) > 1 else 0x1FFFFFFF]

    def cmd_autostart(self, args):
        self.can["autostart"] = args[0] == "on"

    def cmd_auto(self, args):
        self.line("# autobaud su B-CAN, 700 ms per bitrate, solo ascolto...")
        for br in sorted(BITRATES):
            ok = br == 50000
            self.line(f"#  {br:7d} bit/s: {120 if ok else 0:5d} frame, {0 if ok else 37:5d} errori")
        self.line("# bitrate trovato: 50000 bit/s (salvato)")
        self.can["br"] = 50000

    def cmd_ids(self, args):
        if args and args[0] == "clear":
            self.ids.clear()
        elif args and args[0] == "json":
            rows = [[i, 1, 0, len(d), d.hex().upper(), 0, n, 0, 100, 10] for i, (d, n) in sorted(self.ids.items())]
            parts = max(1, (len(rows) + 11) // 12)
            for p in range(parts):
                self.json({"t": "ids", "part": p, "parts": parts, "total": len(rows), "full": 0,
                           "l": rows[p * 12:(p + 1) * 12]})

    def cmd_mark(self, args):
        self.line(f"# MARK 1 ({self.now():.6f}) {' '.join(args)}")

    def cmd_send(self, args):
        if self.can["lo"]:
            self.line("# in listen-only non si trasmette: prima 'normal'")
        else:
            self.line("# inviato")

    def cmd_emu(self, args):
        if not args:
            return
        if args[0] in ("off", "dry", "on"):
            self.emu["mode"] = args[0]
            self.emu["tx"] = args[0] == "on" and not self.can["lo"]
        elif args[0] == "log":
            self.emu["log"] = args[1] == "on"
        elif args[0] in ("text", "menu"):
            if self.emu["mode"] == "off":
                self.line("# emulatore spento: prima 'emu dry' o 'emu on'")
            else:
                self.line(f"# quadro: '{' '.join(args[1:])[:16]}'")
        elif args[0] == "clear":
            self.line("# quadro cancellato")

    # ------------------------------------------------------------ tempo

    def tick(self) -> None:
        now_h = time.monotonic()
        dt = (now_h - self.last_tick) * self.speed
        self.last_tick = now_h
        t = self.now()
        if self.connected and self.play == 1 and not self.tone[0]:
            self.pos += dt * 1000
            self.pushed += int(dt * 44100 * 4 * 0.98)
            if self.pos >= TRACKS[self.track][3]:
                self.track = (self.track + 1) % len(TRACKS)
                self.pos = 0
        elif self.connected and self.play in (3, 4):
            self.pos = max(0, self.pos + dt * (4000 if self.play == 3 else -4000))
        if self.emu["mode"] != "off":
            self.emu["st_req"] = int(t)
            self.emu["st_rep"] = int(t)
        if self.can["run"] and self.can["bus"] == "b" and self.can["br"] == 50000:
            for ident, period, gen in TRAFFIC:
                if t >= self.next_frame[ident]:
                    self.next_frame[ident] = t + period * random.uniform(0.95, 1.05)
                    self.frame_n += 1
                    data = gen(t, self.frame_n)
                    prev = self.ids.get(ident)
                    self.ids[ident] = (data, (prev[1] if prev else 0) + 1)
                    self.can["rx"] += 1
                    lg = self.can["log"]
                    if lg == "off" or (lg == "changes" and prev and prev[0] == data):
                        continue
                    flt = self.can["filter"]
                    if flt and (ident & flt[1]) != (flt[0] & flt[1]):
                        continue
                    self.line(f"({t:.6f}) can0 {ident:08X}#{data.hex().upper()}")
        if self.api and t >= self.next_state:
            self.next_state = t + self.period * self.speed
            self.json(self.state())


class SimTransport:
    """Trasporto verso SimDevice: write() esegue i comandi, read() fa avanzare il tempo."""

    port = "simulatore"

    def __init__(self, speed: float = 1.0) -> None:
        self.dev = SimDevice(speed)
        self._buf = b""
        self._closed = False

    def write(self, data: bytes) -> None:
        if self._closed:
            raise ConnectionError("simulatore chiuso")
        self._buf += data
        while b"\n" in self._buf or b"\r" in self._buf:
            idx = min(i for i in (self._buf.find(b"\n"), self._buf.find(b"\r")) if i >= 0)
            line, self._buf = self._buf[:idx], self._buf[idx + 1:]
            text = line.decode(errors="replace").strip()
            if text:
                self.dev.command(text)

    def read(self, timeout: float) -> bytes:
        end = time.monotonic() + timeout
        while True:
            self.dev.tick()
            with self.dev.lock:
                if self.dev.out:
                    out = bytes(self.dev.out)
                    self.dev.out.clear()
                    return out
            if time.monotonic() >= end:
                return b""
            time.sleep(min(0.01, max(0.0, end - time.monotonic())))

    def reset_board(self) -> None:
        self.dev.cmd_reboot([])

    def close(self) -> None:
        self._closed = True
