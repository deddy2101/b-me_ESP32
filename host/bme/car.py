"""Segnali dell'auto (frecce, luci, tergi, porte...) letti dai frame del B-CAN della Panda 319.

Senza Qt: la GUI chiede a CarDecoder lo stato di ogni segnale. La tabella SIGNALS è l'unico
posto dove stanno ID, byte e bit: quando lo sniff guidato conferma un segnale, si mette
confirmed=True (e si corregge la riga se serve). Le righe con can_id=None sono da mappare.

Ipotesi dalla prima cattura del 2026-11-26 (senza mark delle azioni): vedi docs/cruscotto.md.
"""

from dataclasses import dataclass

from .proto import Frame

BLINK_HOLD_S = 1.0  # una freccia è "accesa" se il bit ha cambiato stato nell'ultimo secondo


@dataclass(frozen=True)
class Signal:
    key: str
    group: str
    label: str
    can_id: int | None = None   # ID a 29 bit; None = non ancora mappato
    byte: int = 0
    mask: int = 0
    kind: str = "bit"           # bit | blink | raw | scale
    scale: float = 1.0
    offset: float = 0.0
    unit: str = ""
    confirmed: bool = False
    note: str = ""


BODY = 0x02214000
SIGNALS: list[Signal] = [
    # frecce: il bit lampeggia ogni 0,34 s (confermato 2026-11-26 sulla Panda)
    Signal("turn_left", "Frecce", "Freccia sinistra", BODY, 2, 0x40, "blink", confirmed=True),
    Signal("turn_right", "Frecce", "Freccia destra", BODY, 2, 0x20, "blink", confirmed=True),
    # quattro frecce = byte2 0x60, cioè sinistra + destra insieme: si accendono entrambe le spie sopra
    # luci
    Signal("low_beam", "Luci", "Anabbaglianti", BODY, 1, 0x08, confirmed=True),
    Signal("high_beam", "Luci", "Abbaglianti / lampo", BODY, 1, 0x10, confirmed=True),
    Signal("position", "Luci", "Posizione", note="sempre accese (DRL), nessun bit dedicato"),
    Signal("fog", "Luci", "Fendinebbia", BODY, 1, 0x04, confirmed=True),
    # tergi
    # tergi: provato colpo singolo e continuo, nessun cambio sul B-CAN. Il body comanda il motorino
    # dal segnale analogico del devioguida (pin 7) senza annunciarlo sul bus.
    Signal("wiper", "Tergi", "Tergicristallo", note="non sul B-CAN (comando diretto devioguida)"),
    Signal("wiper_rear", "Tergi", "Tergilunotto", note="da mappare"),
    # porte e finestrini
    Signal("door_dr", "Porte", "Porta guidatore", 0x06214000, 1, 0x04, confirmed=True),
    Signal("door_ps", "Porte", "Porta passeggero", 0x06214000, 1, 0x08, confirmed=True),
    Signal("door_rl", "Porte", "Posteriore sinistra", 0x06214000, 1, 0x10, confirmed=True),
    Signal("door_rr", "Porte", "Posteriore destra", 0x06214000, 1, 0x20, confirmed=True),
    Signal("tailgate", "Porte", "Portellone", 0x06214000, 1, 0x40, confirmed=True),
    # chiusura centralizzata: impulsi momentanei (lampeggiano alla pressione del telecomando)
    Signal("lock", "Porte", "Chiusura (telecomando)", 0x02294000, 5, 0x80, "blink", confirmed=True),
    Signal("unlock", "Porte", "Apertura (telecomando)", 0x02294000, 5, 0x08, "blink", confirmed=True),
    Signal("win_dr", "Finestrini", "Alzacristallo guidatore", note="non sul B-CAN (comando diretto)"),
    Signal("win_ps", "Finestrini", "Alzacristallo passeggero", note="non sul B-CAN?"),
    Signal("rear_defrost", "Finestrini", "Lunotto termico", BODY, 2, 0x18, confirmed=True),
    # altro
    Signal("handbrake", "Altro", "Freno a mano", 0x06214000, 0, 0x20, confirmed=True),
    Signal("brake", "Altro", "Freno (pedale)", note="non chiaro sul B-CAN (probabile C-CAN motore)"),
    Signal("reverse", "Altro", "Retromarcia", note="non sul B-CAN (probabile C-CAN motore)"),
    Signal("horn", "Altro", "Clacson", note="non sul B-CAN (collegamento diretto)"),
    Signal("battery", "Misure", "Batteria", 0x063D4000, 1, 0xFF, "scale", 0.16, 0.0, "V",
           confirmed=True, note="0,16 V per unità (verificato ~14,2 V a motore acceso)"),
    Signal("fuel_temp", "Misure", "0621 byte 5 (lento)", 0x06214000, 5, 0xFF, "raw",
           note="scende piano: temperatura o carburante?"),
]

GROUPS = ["Frecce", "Luci", "Tergi", "Porte", "Finestrini", "Altro", "Misure"]


@dataclass
class SignalValue:
    signal: Signal
    seen: bool = False          # il frame è arrivato almeno una volta
    on: bool = False            # per bit e blink
    value: float | None = None  # per raw e scale

    @property
    def text(self) -> str:
        s = self.signal
        if s.can_id is None:
            return "da mappare"
        if not self.seen:
            return "nessun dato"
        if s.kind in ("bit", "blink"):
            return "ACCESO" if self.on else "spento"
        if s.kind == "scale" and self.value is not None:
            return f"{self.value:.1f} {s.unit}".strip()
        return f"{int(self.value):d} (0x{int(self.value):02X})" if self.value is not None else "—"


class CarDecoder:
    """Tiene l'ultimo valore dei frame interessanti e i cambi dei bit che lampeggiano."""

    def __init__(self, signals: list[Signal] | None = None) -> None:
        self.signals = signals if signals is not None else SIGNALS
        self.ids = {s.can_id for s in self.signals if s.can_id is not None}
        self.reset()

    def reset(self) -> None:
        self.data: dict[int, bytes] = {}
        self.last_ts = 0.0
        self.toggle_ts: dict[str, float] = {}

    def apply(self, f: Frame) -> None:
        if not f.ext or f.id not in self.ids:
            return
        prev = self.data.get(f.id)
        self.last_ts = max(self.last_ts, f.ts)
        if prev is not None:
            for s in self.signals:
                if s.kind == "blink" and s.can_id == f.id and s.byte < len(f.data) and s.byte < len(prev):
                    if (prev[s.byte] ^ f.data[s.byte]) & s.mask:
                        self.toggle_ts[s.key] = f.ts
        self.data[f.id] = f.data

    def value(self, s: Signal) -> SignalValue:
        v = SignalValue(s)
        if s.can_id is None:
            return v
        d = self.data.get(s.can_id)
        if d is None or s.byte >= len(d):
            return v
        v.seen = True
        raw = d[s.byte] & s.mask
        if s.kind == "bit":
            v.on = raw != 0
        elif s.kind == "blink":
            v.on = self.last_ts - self.toggle_ts.get(s.key, -1e9) <= BLINK_HOLD_S
        else:
            v.value = raw * s.scale + s.offset if s.kind == "scale" else raw
        return v

    def values(self) -> list[SignalValue]:
        return [self.value(s) for s in self.signals]
