"""Trasporti a byte: la seriale della DevKit, il dispositivo simulato (bme.sim) o nessuno.

Il reset della DevKit: il CP2102 porta DTR/RTS sul circuito di auto-reset (EN e IO0). Su Linux il
kernel li alza all'apertura e li abbassa alla chiusura (HUPCL), e quel cambio resetta l'ESP32 e fa
cadere il Bluetooth. Qui la porta si apre con DTR e RTS alti (nessuno dei due transistor conduce)
e si toglie HUPCL, così aprire e chiudere il cruscotto non riavvia la scheda.
"""

import logging
import sys
import time
from dataclasses import dataclass
from typing import Protocol

log = logging.getLogger(__name__)

BAUD = 921600
# chip USB-seriale delle schede ESP32 più comuni
USB_SERIAL_CHIPS = {(0x10C4, 0xEA60): "CP210x", (0x1A86, 0x7523): "CH340", (0x1A86, 0x55D4): "CH9102",
                    (0x0403, 0x6001): "FT232", (0x303A, 0x1001): "ESP32 USB"}


class Transport(Protocol):
    def write(self, data: bytes) -> None: ...

    def read(self, timeout: float) -> bytes:
        """Byte disponibili, attendendo al massimo `timeout` secondi; b"" se nulla."""
        ...

    def close(self) -> None: ...


def _no_hupcl(ser) -> None:
    if sys.platform.startswith(("linux", "darwin")):
        try:
            import termios

            attrs = termios.tcgetattr(ser.fd)
            attrs[2] &= ~termios.HUPCL
            termios.tcsetattr(ser.fd, termios.TCSANOW, attrs)
        except Exception as e:  # non è grave: al massimo la chiusura resetta la scheda
            log.debug("HUPCL non tolto: %s", e)


def open_serial(port: str, baud: int = BAUD, timeout: float = 0.1):
    import serial

    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = timeout
    ser.dtr = True  # alti tutti e due: né EN né IO0 vengono tirati giù
    ser.rts = True
    ser.open()
    _no_hupcl(ser)
    return ser


class SerialTransport:
    """Porta della DevKit. Se sparisce (cavo staccato, flash da PlatformIO) la si riapre da sola."""

    REOPEN_EVERY_S = 1.0

    def __init__(self, port: str, baud: int = BAUD) -> None:
        self.port = port
        self.baud = baud
        self._serial = open_serial(port, baud)
        self._next_try = 0.0

    @property
    def port_open(self) -> bool:
        return self._serial is not None

    def _lost(self, ser, error: Exception) -> None:
        if self._serial is not ser:
            return
        log.warning("porta %s persa (%s): la riapro appena torna", self.port, error)
        self._serial = None
        try:
            ser.close()
        except Exception:
            pass
        self._next_try = time.monotonic() + self.REOPEN_EVERY_S

    def _reopen(self, timeout: float) -> bool:
        if time.monotonic() < self._next_try:
            time.sleep(timeout)
            return False
        try:
            self._serial = open_serial(self.port, self.baud)
        except Exception:
            self._next_try = time.monotonic() + self.REOPEN_EVERY_S
            time.sleep(timeout)
            return False
        log.warning("porta %s di nuovo aperta", self.port)
        return True

    def write(self, data: bytes) -> None:
        ser = self._serial
        if ser is None:
            raise ConnectionError(f"scheda scollegata ({self.port})")
        try:
            ser.write(data)
        except Exception as e:
            self._lost(ser, e)
            raise ConnectionError(f"scheda scollegata ({self.port})") from None

    def read(self, timeout: float) -> bytes:
        if self._serial is None and not self._reopen(timeout):
            return b""
        ser = self._serial
        try:
            ser.timeout = timeout
            first = ser.read(1)
            if not first:
                return b""
            return first + ser.read(ser.in_waiting)
        except Exception as e:
            self._lost(ser, e)
            return b""

    def reset_board(self) -> None:
        """Reset hardware come il pulsante EN: RTS attivo con DTR inattivo tiene EN basso (come esptool)."""
        ser = self._serial
        if ser is None:
            raise ConnectionError("scheda scollegata")
        ser.dtr = False
        ser.rts = True   # EN basso
        time.sleep(0.1)
        ser.rts = False  # EN alto, IO0 alto: avvio normale
        time.sleep(0.05)
        ser.dtr = True   # prima DTR (IO0 basso per un attimo: dopo l'avvio non conta), poi RTS
        ser.rts = True   # di nuovo tutti e due alti: nessun reset

    def close(self) -> None:
        if self._serial is not None:
            try:
                self._serial.close()
            finally:
                self._serial = None


class DisconnectedTransport:
    """Nessuna scheda: la GUI parte lo stesso e i comandi falliscono con un messaggio chiaro."""

    port = None

    def write(self, data: bytes) -> None:
        raise ConnectionError("nessuna scheda collegata")

    def read(self, timeout: float) -> bytes:
        time.sleep(timeout)
        return b""

    def close(self) -> None:
        pass


@dataclass
class PortInfo:
    device: str
    description: str
    vid: int | None
    pid: int | None
    chip: str | None  # CP210x, CH340... se è un adattatore tipico delle schede ESP32

    @property
    def label(self) -> str:
        extra = f"  ({self.chip})" if self.chip else ""
        return f"{self.device} — {self.description}{extra}"


def list_ports() -> list[PortInfo]:
    """Porte seriali, prima quelle con un chip USB-seriale da scheda ESP32."""
    from serial.tools import list_ports as lp

    ports = []
    for p in lp.comports():
        chip = USB_SERIAL_CHIPS.get((p.vid, p.pid)) if p.vid is not None else None
        desc = p.product or (p.description if p.description and p.description != "n/a" else p.name)
        ports.append(PortInfo(p.device, desc, p.vid, p.pid, chip))
    return sorted(ports, key=lambda x: (x.chip is None, x.device))


def find_port() -> str | None:
    ports = [p for p in list_ports() if p.chip]
    return ports[0].device if ports else None
