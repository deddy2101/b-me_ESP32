"""Client della console: un thread legge le righe e le passa agli ascoltatori, i comandi sono righe di testo.

Il firmware manda lo stato da solo dopo "api on"; il client lo riaccende quando la scheda si riavvia
(riga di benvenuto) o quando lo stato non arriva più da un po' (porta riaperta, slcan, ecc.).
"""

import logging
import threading
import time
from collections.abc import Callable
from dataclasses import dataclass

from .proto import Item, Json, LineSplitter, Text, parse_line
from .transport import Transport

log = logging.getLogger(__name__)


@dataclass
class LinkEvent:
    up: bool          # arriva lo stato dalla scheda
    reason: str = ""


@dataclass
class Sent:
    command: str      # comando spedito (per la console della GUI)


@dataclass
class SendError:
    command: str
    error: str


Event = Item | LinkEvent | Sent | SendError
Listener = Callable[[Event], None]


class Client:
    STALE_S = 2.5       # senza stato per tanto: collegamento perso, si riprova "api on"
    RETRY_S = 2.0

    def __init__(self, transport: Transport, period_ms: int = 250) -> None:
        self.transport = transport
        self.period_ms = period_ms
        self._listeners: list[Listener] = []
        self._splitter = LineSplitter()
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._write_lock = threading.Lock()
        self._last_state = 0.0
        self._last_retry = 0.0
        self._link_up = False
        self.api_wanted = True

    # ------------------------------------------------------------ ascoltatori

    def add_listener(self, fn: Listener) -> None:
        self._listeners.append(fn)

    def remove_listener(self, fn: Listener) -> None:
        if fn in self._listeners:
            self._listeners.remove(fn)

    def _emit(self, ev: Event) -> None:
        for fn in list(self._listeners):
            try:
                fn(ev)
            except Exception:
                log.exception("ascoltatore")

    # ------------------------------------------------------------ comandi

    def send(self, command: str, *, quiet: bool = False) -> bool:
        """Manda una riga di comando. Non blocca: l'effetto si vede dallo stato che torna."""
        command = command.strip()
        if not command:
            return False
        try:
            with self._write_lock:
                self.transport.write((command + "\r\n").encode())
        except Exception as e:
            self._emit(SendError(command, str(e)))
            return False
        if not quiet:
            self._emit(Sent(command))
        return True

    def enable_api(self) -> None:
        self.api_wanted = True
        self._last_retry = time.monotonic()
        self.send(f"api on {self.period_ms}", quiet=True)

    def set_period(self, period_ms: int) -> None:
        self.period_ms = period_ms
        self.enable_api()

    # ------------------------------------------------------------ lettura

    @property
    def link_up(self) -> bool:
        return self._link_up

    def _set_link(self, up: bool, reason: str = "") -> None:
        if up != self._link_up:
            self._link_up = up
            self._emit(LinkEvent(up, reason))

    def _handle_line(self, line: str) -> None:
        for item in parse_line(line):
            if isinstance(item, Json) and item.type == "st":
                self._last_state = time.monotonic()
                self._set_link(True)
            elif isinstance(item, Text) and item.is_boot:
                # la scheda si è riavviata: il cruscotto va riacceso
                self._set_link(False, "riavvio della scheda")
                if self.api_wanted:
                    self.enable_api()
            self._emit(item)

    def poll(self, timeout: float = 0.05) -> None:
        data = self.transport.read(timeout)
        if data:
            for line in self._splitter.feed(data):
                self._handle_line(line)
        now = time.monotonic()
        if self._link_up and now - self._last_state > self.STALE_S:
            self._set_link(False, "nessuno stato dalla scheda")
        if self.api_wanted and not self._link_up and now - self._last_retry > self.RETRY_S and self._thread:
            self.enable_api()

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                self.poll(0.05)
            except Exception:
                log.exception("lettura")
                time.sleep(0.2)

    def start(self) -> "Client":
        self._thread = threading.Thread(target=self._run, name="bme-reader", daemon=True)
        self._thread.start()
        if self.api_wanted:
            self.enable_api()
        return self

    def close(self, *, api_off: bool = True) -> None:
        if api_off:
            try:
                with self._write_lock:
                    self.transport.write(b"api off\r\n")
            except Exception:
                pass
        self._stop.set()
        if self._thread:
            self._thread.join(1.0)
        self.transport.close()
