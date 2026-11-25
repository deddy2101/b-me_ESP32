"""Ponte Client -> Qt: le righe arrivano nel thread lettore e diventano un segnale nel thread GUI."""

from PySide6.QtCore import QObject, Signal

from ..client import Client
from ..transport import Transport


class Backend(QObject):
    event = Signal(object)  # bme.client.Event, consegnato nel thread GUI (connessione accodata)

    def __init__(self, client: Client, connection: str | None, parent: QObject | None = None) -> None:
        super().__init__(parent)
        self.client = client
        self.connection = connection  # nome della porta o "simulatore"; None = scollegato
        client.add_listener(self.event.emit)

    def send(self, command: str) -> bool:
        """I comandi sono righe brevi: si scrivono subito, l'effetto torna con lo stato."""
        return self.client.send(command)

    def replace(self, transport: Transport, connection: str | None, period_ms: int | None = None) -> None:
        """Cambia porta: chiude il client vecchio e ne avvia uno nuovo con gli stessi ascoltatori."""
        old = self.client
        old.remove_listener(self.event.emit)
        old.close()
        self.client = Client(transport, period_ms or old.period_ms)
        self.client.add_listener(self.event.emit)
        self.connection = connection
        self.client.start()

    def reset_board(self) -> None:
        reset = getattr(self.client.transport, "reset_board", None)
        if reset is None:
            raise ConnectionError("reset non disponibile su questa connessione")
        reset()

    def close(self) -> None:
        self.client.remove_listener(self.event.emit)
        self.client.close()
