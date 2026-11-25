"""Avvio della GUI: `bme gui [--port P] [--theme auto|light|dark]`, `bme --sim gui` senza scheda."""

import os
import sys
from pathlib import Path

from PySide6.QtCore import QTimer
from PySide6.QtWidgets import QApplication

from ..client import Client
from ..sim import SimTransport
from ..state import DeviceState
from ..transport import DisconnectedTransport, SerialTransport, find_port
from . import theme
from .backend import Backend
from .window import MainWindow

APP_NAME = "b&me"


def initial_connection(args):
    """Trasporto e nome della connessione iniziale. Senza scheda si parte scollegati (si sceglie dalla GUI)."""
    if args.sim:
        return SimTransport(speed=args.sim_speed), "simulatore", None
    port = args.port or find_port()
    if not port:
        return DisconnectedTransport(), None, None
    try:
        return SerialTransport(port), port, None
    except Exception as e:  # porta occupata (pio monitor aperto?) o sparita
        return DisconnectedTransport(), None, f"impossibile aprire {port}: {e}"


def run(args) -> int:
    # Su GNOME il plugin di tema GTK di Qt 6 legge una chiave di gsettings ("antialiasing") che nelle
    # versioni recenti non c'è più e chiude il programma (GLib-GIO-ERROR). Il tema lo fa theme.py.
    if sys.platform.startswith("linux"):
        os.environ.setdefault("QT_QPA_PLATFORMTHEME", "generic")
    transport, connection, error = initial_connection(args)
    app = QApplication.instance() or QApplication(sys.argv[:1])
    app.setApplicationName(APP_NAME)
    app.setStyle("Fusion")
    forced = {"light": False, "dark": True}.get(getattr(args, "theme", "auto"))
    theme.apply(app, forced)

    backend = Backend(Client(transport), connection)
    window = MainWindow(backend, DeviceState())
    backend.client.start()
    if error:
        window.notify(error)

    if forced is None:
        def follow_system(*_):
            theme.apply(app, None)
            window.retheme()

        try:
            app.styleHints().colorSchemeChanged.connect(follow_system)
        except AttributeError:  # Qt < 6.5
            pass

    window.show()
    shots = getattr(args, "screenshot_dir", None)
    if shots:  # solo per sviluppo: un'immagine per pagina, poi chiude
        QTimer.singleShot(2500, lambda: _screenshots(window, Path(shots), app))
    return app.exec()


def _screenshots(window: MainWindow, out: Path, app: QApplication) -> None:
    out.mkdir(parents=True, exist_ok=True)
    for i in range(window.tabs.count()):
        window.tabs.setCurrentIndex(i)
        for _ in range(30):
            app.processEvents()
        window.refresh_all()
        window.traffic.refresh(force=True)
        for _ in range(10):
            app.processEvents()
        name = window.tabs.tabText(i).lower().replace(" ", "-").replace("&", "e")
        window.grab().save(str(out / f"{i}-{name}.png"))
    window.close()
