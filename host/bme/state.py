"""Stato della scheda ricostruito dalle righe del firmware (modello per GUI e CLI, senza Qt).

Si aggiorna solo da quello che arriva ("ottimismo zero"): un comando cambia lo stato quando
lo stato successivo lo conferma.
"""

import math
import time
from collections import deque
from dataclasses import dataclass, field

from .car import CarDecoder
from .proto import Frame, Json, Text

PLAY_NAMES = {0: "fermo", 1: "in riproduzione", 2: "in pausa", 3: "avanti veloce", 4: "indietro veloce", 255: "errore"}
BOOST_GAINS = ["1,00×", "1,27×", "1,40×", "1,52×", "1,67×", "1,80×"]
MIC_BOOSTS = [0, 13, 20, 29]


def dbfs(peak: int) -> float:
    """Picco 0..32767 in dBFS (-inf per il silenzio, limitato a -90)."""
    if peak <= 0:
        return -90.0
    return max(-90.0, 20 * math.log10(peak / 32767))


@dataclass
class IdStats:
    """Un ID visto sul bus, ricostruito dal log dei frame."""
    id: int
    ext: bool
    count: int = 0
    data: bytes = b""
    rtr: bool = False
    first_ts: float = 0.0
    last_ts: float = 0.0
    changes: int = 0
    changed_mask: int = 0                       # byte cambiati almeno una volta
    last_change_ts: list[float] = field(default_factory=lambda: [0.0] * 8)  # per evidenziare i byte appena cambiati
    host_last: float = 0.0                      # time.monotonic() dell'ultimo frame

    @property
    def period_ms(self) -> float:
        if self.count < 2:
            return 0.0
        return (self.last_ts - self.first_ts) * 1000 / (self.count - 1)

    @property
    def id_text(self) -> str:
        return f"{self.id:08X}" if self.ext else f"{self.id:03X}"

    def update(self, f: Frame) -> bool:
        changed = self.count == 0 or f.data != self.data or f.rtr != self.rtr
        if self.count == 0:
            self.first_ts = f.ts
        elif changed:
            self.changes += 1
            for i in range(8):
                a = self.data[i] if i < len(self.data) else None
                b = f.data[i] if i < len(f.data) else None
                if a != b:
                    self.changed_mask |= 1 << i
                    self.last_change_ts[i] = f.ts
        self.count += 1
        self.last_ts = f.ts
        self.data = f.data
        self.rtr = f.rtr
        self.host_last = time.monotonic()
        return changed


class DeviceState:
    MAX_FRAMES = 20000
    MAX_TEXT = 5000

    def __init__(self) -> None:
        self.reset()

    def reset(self) -> None:
        self.hello: dict = {}
        self.st: dict = {}
        self.regs: list[int] | None = None
        self.fw_ids: list[list] = []        # tabella del firmware ("ids json")
        self._fw_ids_parts: dict[int, list] = {}
        self.fw_ids_full = 0
        self.ids: dict[tuple[int, bool], IdStats] = {}
        self.frames: deque[Frame] = deque(maxlen=self.MAX_FRAMES)
        self.frames_total = 0
        self.text: deque[str] = deque(maxlen=self.MAX_TEXT)
        self.link_up = False
        self.boots = 0
        self._st_host = 0.0                 # time.monotonic() dell'ultimo stato
        self._prev: dict | None = None      # stato precedente, per le velocità
        self.rates = {"can_fps": 0.0, "audio_kbs": 0.0}
        self.car = CarDecoder()

    # ------------------------------------------------------------ ingresso

    def apply(self, item) -> None:
        if isinstance(item, Json):
            t = item.type
            if t == "st":
                self._apply_state(item.data)
            elif t == "hello":
                self.hello = item.data
            elif t == "regs":
                self.regs = list(item.data.get("v", []))
            elif t == "ids":
                self._apply_ids(item.data)
        elif isinstance(item, Frame):
            self.frames.append(item)
            self.frames_total += 1
            key = (item.id, item.ext)
            e = self.ids.get(key)
            if e is None:
                e = self.ids[key] = IdStats(item.id, item.ext)
            e.update(item)
            self.car.apply(item)
        elif isinstance(item, Text):
            self.text.append(item.text)
            if item.is_boot:
                self.boots += 1

    def _apply_state(self, st: dict) -> None:
        now = time.monotonic()
        prev = self.st
        if prev and st.get("up", 0) > prev.get("up", 0):
            dt = (st["up"] - prev["up"]) / 1000
            if dt > 0:
                drx = st.get("can", {}).get("rx", 0) - prev.get("can", {}).get("rx", 0)
                dpush = st.get("au", {}).get("pushed", 0) - prev.get("au", {}).get("pushed", 0)
                # media mobile leggera: i numeri non ballano
                self.rates["can_fps"] = 0.6 * self.rates["can_fps"] + 0.4 * max(0, drx) / dt
                self.rates["audio_kbs"] = 0.6 * self.rates["audio_kbs"] + 0.4 * max(0, dpush) / dt / 1024
        self.st = st
        self._st_host = now

    def _apply_ids(self, d: dict) -> None:
        part, parts = d.get("part", 0), d.get("parts", 1)
        if part == 0:
            self._fw_ids_parts = {}
        self._fw_ids_parts[part] = d.get("l", [])
        self.fw_ids_full = d.get("full", 0)
        if len(self._fw_ids_parts) == parts:
            rows = []
            for i in range(parts):
                rows += self._fw_ids_parts.get(i, [])
            self.fw_ids = sorted(rows, key=lambda r: r[0])

    def clear_can(self) -> None:
        self.ids.clear()
        self.car.reset()
        self.frames.clear()
        self.frames_total = 0

    # ------------------------------------------------------------ lettura comoda

    def section(self, name: str) -> dict:
        return self.st.get(name, {}) if self.st else {}

    @property
    def bt(self) -> dict:
        return self.section("bt")

    @property
    def au(self) -> dict:
        return self.section("au")

    @property
    def cd(self) -> dict:
        return self.section("cd")

    @property
    def hf(self) -> dict:
        return self.section("hf")

    @property
    def can(self) -> dict:
        return self.section("can")

    @property
    def emu(self) -> dict:
        return self.section("emu")

    @property
    def has_state(self) -> bool:
        return bool(self.st)

    def position_ms(self) -> int | None:
        """Posizione nel brano, interpolata tra due stati se sta suonando."""
        bt = self.bt
        pos = bt.get("pos", -1)
        if pos is None or pos < 0:
            return None
        if bt.get("play") == 1 and self._st_host:
            pos += int((time.monotonic() - self._st_host) * 1000)
        dur = bt.get("dur", -1)
        if dur and dur > 0:
            pos = min(pos, dur)
        return pos

    def peaks_dbfs(self) -> tuple[float, float]:
        au = self.au
        return dbfs(au.get("peak_l", 0)), dbfs(au.get("peak_r", 0))

    def bitrates(self) -> list[int]:
        return sorted(self.hello.get("bitrates", [33333, 50000, 83333, 100000, 125000, 250000, 500000, 800000, 1000000]))


def fmt_time(ms: int | None) -> str:
    if ms is None or ms < 0:
        return "--:--"
    s = ms // 1000
    return f"{s // 60}:{s % 60:02d}"


def fmt_uptime(ms: int) -> str:
    s = ms // 1000
    h, rem = divmod(s, 3600)
    m, s = divmod(rem, 60)
    return f"{h}h {m:02d}m {s:02d}s" if h else f"{m}m {s:02d}s"


def fmt_bitrate(br: int) -> str:
    if br >= 1_000_000:
        return f"{br / 1e6:g}M"
    if br % 1000 == 0:
        return f"{br // 1000}k"
    return f"{br / 1000:.1f}k"
