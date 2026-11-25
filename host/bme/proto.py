"""Righe della console del firmware: JSON del cruscotto, frame CAN (formato candump -l) e testo.

    @{"t":"st",...}                          -> Json
    (1234.567890) can0 0A394021#0102030405   -> Frame
    # testo, [bt] testo, I (123) tag: log    -> Text

Una riga JSON può arrivare attaccata a un pezzo di log ESP_LOG scritto a metà: si cerca "@{"
ovunque nella riga e quello che c'è prima resta testo.
"""

import json
import re
from dataclasses import dataclass, field

CANDUMP = re.compile(r"^\((\d+)\.(\d{6})\) can0 ([0-9A-Fa-f]{3}|[0-9A-Fa-f]{8})#(R|[0-9A-Fa-f]*)\s*$")
BOOT_BANNER = "b&me ESP32"  # riga di benvenuto del firmware dopo ogni avvio


@dataclass
class Json:
    data: dict

    @property
    def type(self) -> str:
        return self.data.get("t", "")


@dataclass
class Frame:
    ts: float          # secondi dall'avvio della scheda
    id: int
    ext: bool
    rtr: bool
    data: bytes = field(default=b"")

    @property
    def id_text(self) -> str:
        return f"{self.id:08X}" if self.ext else f"{self.id:03X}"

    def candump(self) -> str:
        payload = "R" if self.rtr else self.data.hex().upper()
        sec = int(self.ts)
        usec = int(round((self.ts - sec) * 1_000_000))
        return f"({sec}.{usec:06d}) can0 {self.id_text}#{payload}"


@dataclass
class Text:
    text: str

    @property
    def is_boot(self) -> bool:
        return BOOT_BANNER in self.text and "help" in self.text


Item = Json | Frame | Text


def parse_frame(line: str) -> Frame | None:
    m = CANDUMP.match(line)
    if not m:
        return None
    sec, usec, ident, payload = m.groups()
    rtr = payload == "R"
    if not rtr and len(payload) % 2:
        return None
    data = b"" if rtr else bytes.fromhex(payload)
    if len(data) > 8:
        return None
    return Frame(int(sec) + int(usec) / 1e6, int(ident, 16), len(ident) == 8, rtr, data)


def parse_line(line: str) -> list[Item]:
    line = line.rstrip("\r\n")
    i = line.find("@{")
    if i >= 0:
        try:
            data = json.loads(line[i + 1:])
        except ValueError:
            return [Text(line)] if line.strip() else []
        if isinstance(data, dict):
            out: list[Item] = []
            if line[:i].strip():
                out.append(Text(line[:i]))
            out.append(Json(data))
            return out
    frame = parse_frame(line)
    if frame:
        return [frame]
    if not line.strip():
        return []
    return [Text(line)]


class LineSplitter:
    """Accumula byte e restituisce le righe complete (decodificate in UTF-8 senza errori)."""

    MAX_LINE = 16384

    def __init__(self) -> None:
        self._buf = bytearray()

    def feed(self, data: bytes) -> list[str]:
        self._buf += data
        lines = []
        while True:
            i = self._buf.find(b"\n")
            if i < 0:
                break
            raw = bytes(self._buf[:i])
            del self._buf[: i + 1]
            lines.append(raw.decode("utf-8", errors="replace"))
        if len(self._buf) > self.MAX_LINE:  # rumore senza a capo (bootloader a 115200)
            lines.append(bytes(self._buf).decode("utf-8", errors="replace"))
            self._buf.clear()
        return lines

    def pending(self) -> str:
        return self._buf.decode("utf-8", errors="replace")
