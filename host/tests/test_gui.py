import pytest

pytest.importorskip("PySide6")

from PySide6.QtWidgets import QApplication  # noqa: E402

from bme.client import Client  # noqa: E402
from bme.gui import theme  # noqa: E402
from bme.gui.backend import Backend  # noqa: E402
from bme.gui.window import MainWindow  # noqa: E402
from bme.sim import SimTransport  # noqa: E402


@pytest.fixture(scope="module")
def app():
    a = QApplication.instance() or QApplication([])
    a.setStyle("Fusion")
    theme.apply(a, False)
    return a


def pump(app, win, cond, timeout=4.0):
    import time

    end = time.monotonic() + timeout
    while time.monotonic() < end:
        app.processEvents()
        if cond():
            return True
        time.sleep(0.02)
    return False


def test_window_follows_state(app, tmp_path):
    backend = Backend(Client(SimTransport(), period_ms=100), "simulatore")
    win = MainWindow(backend)
    backend.client.start()
    win.show()
    try:
        assert pump(app, win, lambda: win.state.has_state)
        # interruttore cassa: manda il comando, lo stato lo conferma, l'interruttore lo segue
        win.audio.spk.setChecked(True)
        assert pump(app, win, lambda: win.state.cd.get("spk") is True)
        assert win.overview.q_spk.isChecked()
        # tutte le pagine si disegnano
        for i in range(win.tabs.count()):
            win.tabs.setCurrentIndex(i)
            app.processEvents()
            assert not win.grab().isNull()
        # log CAN salvato in formato candump
        assert pump(app, win, lambda: len(win.state.frames) > 5)
        out = tmp_path / "can.log"
        win.traffic.save_to(str(out))
        first = out.read_text().splitlines()[0]
        assert " can0 " in first and "#" in first
    finally:
        win.close()


def test_phone_page_call(app):
    backend = Backend(Client(SimTransport(), period_ms=100), "simulatore")
    win = MainWindow(backend)
    backend.client.start()
    win.show()
    try:
        assert pump(app, win, lambda: win.state.has_state)
        page = win.phone
        assert not page.b_answer.isEnabled()
        # chiamata in arrivo (comando solo del simulatore): si risponde dal pulsante
        win.send("call ring +391234")
        assert pump(app, win, lambda: win.state.hf.get("call") == 1)
        assert page.b_answer.isEnabled() and page.b_hangup.text() == "Rifiuta"
        assert "+391234" in page.number.text()
        page.b_answer.click()
        assert pump(app, win, lambda: win.state.hf.get("call") == 4)
        assert page.b_hangup.text() == "Chiudi" and page.duration.text()
        page.b_hangup.click()
        assert pump(app, win, lambda: win.state.hf.get("call") == 0)
        # composizione: composto -> squilla -> in corso
        page.dial.setText("+39 333 000")
        page.b_dial.click()
        assert pump(app, win, lambda: win.state.hf.get("num") == "+39333000")
        assert pump(app, win, lambda: win.state.hf.get("call") == 4, timeout=8)
    finally:
        win.close()
