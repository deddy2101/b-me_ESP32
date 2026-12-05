"""Finestra principale del cruscotto: barra laterale con le pagine, stato dalla scheda, comandi testuali.

Regole (come dummyEarPods):
- i widget leggono solo da DeviceState, aggiornato nel thread GUI dal segnale del Backend;
- un comando non cambia la vista: la cambia lo stato successivo che lo conferma;
- gli aggiornamenti da programma non devono rimandare comandi (Switch.set_state, segnali bloccati);
- niente trasmissioni sul CAN senza una conferma esplicita (dialogo) dell'utente.
"""

import time
from collections import deque
from pathlib import Path

from PySide6.QtCore import QSize, Qt, QTimer, Signal
from PySide6.QtGui import QColor, QFont, QKeySequence, QShortcut, QTextCursor
from PySide6.QtWidgets import (QAbstractItemView, QApplication, QComboBox, QFileDialog, QFrame, QGridLayout,
                               QHBoxLayout, QHeaderView, QLabel, QLineEdit, QListWidget, QListWidgetItem,
                               QMainWindow, QMessageBox, QPlainTextEdit, QProgressBar, QPushButton, QScrollArea,
                               QSizePolicy, QSlider, QSpinBox, QStackedWidget, QTableWidget, QTableWidgetItem,
                               QToolButton, QVBoxLayout, QWidget)

from .. import transport as tr
from ..car import GROUPS
from ..client import LinkEvent, Sent, SendError
from ..proto import Frame, Json, Text
from ..state import BOOST_GAINS, MIC_BOOSTS, PLAY_NAMES, DeviceState, fmt_bitrate, fmt_time, fmt_uptime
from . import theme, wm8960_regs
from .backend import Backend
from .widgets import LevelMeter, Led, Segmented, StatTile, Switch, card, icon, label

# ---------------------------------------------------------------- utilità di layout


def row(*widgets, stretch_last: bool = False, spacing: int = 8) -> QHBoxLayout:
    lay = QHBoxLayout()
    lay.setSpacing(spacing)
    lay.setContentsMargins(0, 0, 0, 0)
    for w in widgets:
        if w is None:
            lay.addStretch(1)
        elif isinstance(w, int):
            lay.addSpacing(w)
        elif hasattr(w, "addWidget") and not isinstance(w, QWidget):
            lay.addLayout(w)
        else:
            lay.addWidget(w)
    if stretch_last:
        lay.addStretch(1)
    return lay


def page_layout(widget: QWidget) -> QVBoxLayout:
    widget.setObjectName("page")
    lay = QVBoxLayout(widget)
    lay.setContentsMargins(24, 8, 24, 24)
    lay.setSpacing(14)
    return lay


def form_row(text: str, *widgets, hint: str = "") -> QVBoxLayout | QHBoxLayout:
    lbl = label(text)
    lbl.setFixedWidth(118)
    lay = row(lbl, *widgets, stretch_last=True)
    if not hint:
        return lay
    box = QVBoxLayout()
    box.setSpacing(2)
    box.addLayout(lay)
    h = label(hint, "hint", wrap=True)
    h.setContentsMargins(126, 0, 0, 0)
    box.addWidget(h)
    return box


def confirm(parent: QWidget, title: str, text: str, ok: str = "Procedi") -> bool:
    box = QMessageBox(parent)
    box.setIcon(QMessageBox.Icon.Warning)
    box.setWindowTitle(title)
    box.setText(text)
    yes = box.addButton(ok, QMessageBox.ButtonRole.AcceptRole)
    box.addButton("Annulla", QMessageBox.ButtonRole.RejectRole)
    box.exec()
    return box.clickedButton() is yes


class ValueSlider(QWidget):
    """Slider con valore scritto accanto. Manda `committed` mentre si trascina (ogni 150 ms) e al rilascio;
    lo stato in arrivo dalla scheda non lo sposta mentre l'utente lo tiene o subito dopo."""

    committed = Signal(int)

    def __init__(self, lo: int, hi: int, fmt=lambda v: str(v), step: int = 1) -> None:
        super().__init__()
        self._fmt = fmt
        self.slider = QSlider(Qt.Orientation.Horizontal)
        self.slider.setRange(lo, hi)
        self.slider.setSingleStep(step)
        self.slider.setPageStep(max(step, (hi - lo) // 10))
        self.slider.setMinimumWidth(140)
        self.value_label = label("", "mono")
        self.value_label.setMinimumWidth(78)
        lay = row(self.slider, self.value_label)
        self.setLayout(lay)
        self._last_commit = 0.0
        self._sent: int | None = None
        self._timer = QTimer(self, singleShot=True, interval=150)
        self._timer.timeout.connect(self._commit)
        self.slider.valueChanged.connect(self._changed)
        self.slider.sliderReleased.connect(self._commit)
        self._update_label(self.slider.value())

    def _update_label(self, v: int) -> None:
        self.value_label.setText(self._fmt(v))

    def _changed(self, v: int) -> None:
        self._update_label(v)
        if not self._timer.isActive():
            self._timer.start()

    def _commit(self) -> None:
        self._timer.stop()
        v = self.slider.value()
        if v != self._sent:
            self._sent = v
            self._last_commit = time.monotonic()
            self.committed.emit(v)

    def set_confirmed(self, v: int) -> None:
        if self.slider.isSliderDown() or self._timer.isActive() or time.monotonic() - self._last_commit < 0.8:
            return
        self._sent = v
        if self.slider.value() != v:
            self.slider.blockSignals(True)
            self.slider.setValue(v)
            self.slider.blockSignals(False)
        self._update_label(v)

    def value(self) -> int:
        return self.slider.value()


def set_combo(combo: QComboBox, data) -> None:
    i = combo.findData(data)
    if i >= 0 and combo.currentIndex() != i and not combo.view().isVisible():
        combo.blockSignals(True)
        combo.setCurrentIndex(i)
        combo.blockSignals(False)


def db(v: int) -> str:
    return f"{v:+d} dB" if v else "0 dB"


# ---------------------------------------------------------------- Panoramica


class OverviewPage(QWidget):
    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        lay = page_layout(self)

        # connessione
        c, cl = card("Connessione")
        self.ports = QComboBox()
        self.ports.setMinimumWidth(320)
        self.refresh_ports = QPushButton("Aggiorna")
        self.connect_btn = QPushButton("Collega")
        self.connect_btn.setObjectName("primary")
        self.sim_btn = QPushButton("Simulatore")
        self.reset_btn = QPushButton("Reset scheda")
        self.reset_btn.setToolTip("Reset hardware (pin EN) attraverso DTR/RTS, come il pulsante sulla DevKit")
        cl.addLayout(row(self.ports, self.refresh_ports, self.connect_btn, self.sim_btn, None, self.reset_btn))
        self.link = Led("scollegato")
        self.info = label("", "hint", wrap=True)
        cl.addLayout(row(self.link, 16, self.info, stretch_last=True))
        self.period = QComboBox()
        for ms in (100, 250, 500, 1000):
            self.period.addItem(f"ogni {ms} ms", ms)
        set_combo(self.period, 250)
        cl.addLayout(form_row("Aggiornamento stato", self.period, hint="più spesso = misuratori più fluidi"))
        lay.addWidget(c)
        self.refresh_ports.clicked.connect(self.load_ports)
        self.connect_btn.clicked.connect(self._connect)
        self.sim_btn.clicked.connect(lambda: win.connect_to(None))
        self.reset_btn.clicked.connect(self._reset)
        self.period.currentIndexChanged.connect(lambda: win.backend.client.set_period(self.period.currentData()))

        # riquadri
        grid = QGridLayout()
        grid.setSpacing(12)
        self.tiles = {k: StatTile(t) for k, t in (("bt", "Bluetooth"), ("audio", "Audio verso il codec"),
                                                  ("codec", "Codec WM8960"), ("can", "CAN"),
                                                  ("emu", "Emulatore Blue&Me"), ("sys", "Scheda"))}
        for i, t in enumerate(self.tiles.values()):
            grid.addWidget(t, i // 3, i % 3)
        lay.addLayout(grid)

        # azioni rapide
        q, ql = card("Azioni rapide")
        self.q_play = QPushButton("Play / pausa")
        self.q_spk = Switch("Cassa (amplificatore classe D)")
        self.q_tone = Switch("Tono 1 kHz −12 dBFS")
        self.q_mute = Switch("Muto")
        ql.addLayout(row(self.q_play, 16, self.q_spk, 16, self.q_tone, 16, self.q_mute, stretch_last=True))
        lay.addWidget(q)
        lay.addStretch(1)
        self.q_play.clicked.connect(lambda: win.send("bt toggle"))
        self.q_spk.toggled.connect(lambda on: win.send(f"codec spk {'on' if on else 'off'}"))
        self.q_tone.toggled.connect(lambda on: win.send("audio tone 1000 -12 lr" if on else "audio tone off"))
        self.q_mute.toggled.connect(lambda on: win.send(f"audio mute {'on' if on else 'off'}"))
        self.load_ports()

    def load_ports(self) -> None:
        cur = self.ports.currentData()
        self.ports.clear()
        try:
            ports = tr.list_ports()
        except Exception:
            ports = []
        for p in ports:
            self.ports.addItem(p.label, p.device)
        if not ports:
            self.ports.addItem("nessuna porta seriale", None)
        if cur:
            set_combo(self.ports, cur)
        elif self.win.backend.connection:
            set_combo(self.ports, self.win.backend.connection)

    def _connect(self) -> None:
        dev = self.ports.currentData()
        if dev:
            self.win.connect_to(dev)

    def _reset(self) -> None:
        if confirm(self, "Reset della scheda", "Riavviare l'ESP32? Il telefono si scollega e si ricollega da solo.",
                   "Riavvia"):
            try:
                self.win.backend.reset_board()
            except Exception as e:
                self.win.notify(str(e))

    def refresh(self) -> None:
        s = self.win.state
        b = self.win.backend
        up = b.client.link_up
        if b.connection is None:
            self.link.set("faint", "scollegato")
        elif up:
            self.link.set("green", f"collegato a {b.connection}")
        else:
            self.link.set("amber", f"{b.connection}: in attesa dello stato…")
        h = s.hello
        if h:
            pins = h.get("pins", {})
            self.info.setText(f"fw {h.get('fw')} · ESP-IDF {h.get('idf')} · compilato {h.get('built')} · "
                              f"MAC BT {h.get('bt_mac')} · ultimo reset: {h.get('reset')} · "
                              f"I2S {pins.get('i2s_bck')}/{pins.get('i2s_ws')}/{pins.get('i2s_dout')} · "
                              f"I2C {pins.get('i2c_sda')}/{pins.get('i2c_scl')}")
        else:
            self.info.setText("")
        self.reset_btn.setEnabled(b.connection is not None)
        if not s.has_state:
            for t in self.tiles.values():
                t.set("—")
            return
        bt, au, cd, can, emu = s.bt, s.au, s.cd, s.can, s.emu
        if bt.get("conn"):
            self.tiles["bt"].set(PLAY_NAMES.get(bt.get("play"), "?").capitalize(),
                                 f"{bt.get('peer') or 'telefono'}\n{bt.get('artist')} — {bt.get('title')}")
        else:
            self.tiles["bt"].set("Nessun telefono", "visibile per l'accoppiamento" if bt.get("disc") else "non visibile")
        lpk, rpk = s.peaks_dbfs()
        src = "Tono" if au.get("tone") else "Musica" if au.get("playing") else "Silenzio"
        self.tiles["audio"].set(src, f"picchi L {lpk:.0f} / R {rpk:.0f} dBFS · {s.rates['audio_kbs']:.0f} kB/s"
                                     f"{' · MUTO' if au.get('mute') else ''}")
        if cd.get("ok"):
            self.tiles["codec"].set(f"{cd.get('rate', 0) / 1000:g} kHz",
                                    f"cassa {'ON' if cd.get('spk') else 'off'} {db(cd.get('spk_db', 0))} · linea "
                                    f"{'on' if cd.get('line_on') else 'OFF'} {db(cd.get('line', 0))}")
        else:
            self.tiles["codec"].set("Assente", "non risponde su I2C")
        self.tiles["can"].set(f"{'B' if can.get('bus') == 'b' else 'C'}-CAN {fmt_bitrate(can.get('br', 0))}",
                              f"{'listen-only' if can.get('lo') else 'NORMALE'} · {can.get('state')} · "
                              f"{s.rates['can_fps']:.0f} frame/s · errori {can.get('berr')}")
        self.tiles["emu"].set({"off": "Spento", "dry": "Prova", "on": "Acceso"}.get(emu.get("mode"), "?"),
                              ("TRASMETTE" if emu.get("tx") else "non trasmette") +
                              f" · bus {'sveglio' if emu.get('awake') else 'addormentato'}")
        self.tiles["sys"].set(fmt_uptime(s.st.get("up", 0)),
                              f"heap {s.st.get('heap', 0) // 1024} kB (minimo {s.st.get('heap_min', 0) // 1024} kB)")
        self.q_spk.set_state(bool(cd.get("spk")))
        self.q_tone.set_state(au.get("tone") == 1000)
        self.q_mute.set_state(bool(au.get("mute")))
        self.q_play.setEnabled(bool(bt.get("conn")))


# ---------------------------------------------------------------- Bluetooth


class HoldButton(QToolButton):
    """Pulsante che manda un comando alla pressione e uno al rilascio (avanti/indietro veloce)."""

    def __init__(self, kind: str, tip: str, on_down, on_up) -> None:
        super().__init__()
        self.setObjectName("transport")
        self.kind = kind
        self.setToolTip(tip)
        self.setIconSize(QSize(26, 26))
        self.setFixedSize(46, 46)
        self.pressed.connect(on_down)
        self.released.connect(on_up)
        self.retheme()

    def retheme(self) -> None:
        self.setIcon(icon(self.kind, theme.color("text"), 26))


class PlayerPage(QWidget):
    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        lay = page_layout(self)
        top = QHBoxLayout()
        top.setSpacing(14)

        # brano e trasporto
        c, cl = card()
        self.title = label("—", "trackTitle", wrap=True)
        self.artist = label("", "trackArtist", wrap=True)
        self.album = label("", "trackAlbum", wrap=True)
        cl.addWidget(self.title)
        cl.addWidget(self.artist)
        cl.addWidget(self.album)
        self.progress = QSlider(Qt.Orientation.Horizontal)
        self.progress.setObjectName("progress")
        self.progress.setEnabled(False)
        self.t_pos = label("--:--", "time")
        self.t_dur = label("--:--", "time")
        cl.addSpacing(6)
        cl.addWidget(self.progress)
        cl.addLayout(row(self.t_pos, None, self.t_dur))
        self.play_state = label("", "muted")
        cl.addWidget(self.play_state, alignment=Qt.AlignmentFlag.AlignHCenter)

        self.buttons: list[QToolButton] = []
        self.b_prev = self._button("prev", "Brano precedente (premuto due volte: inizio del brano)", "bt prev")
        self.b_rew = HoldButton("rew", "Indietro veloce: tieni premuto", lambda: win.send("bt hold rew"),
                                lambda: win.send("bt release rew"))
        self.b_play = self._button("play", "Play / pausa", "bt toggle", size=60, primary=True)
        self.b_ff = HoldButton("ffwd", "Avanti veloce: tieni premuto", lambda: win.send("bt hold ff"),
                               lambda: win.send("bt release ff"))
        self.b_next = self._button("next", "Brano successivo", "bt next")
        self.b_stop = self._button("stop", "Stop", "bt stop")
        self.buttons += [self.b_rew, self.b_ff]
        cl.addLayout(row(None, self.b_stop, self.b_prev, self.b_rew, self.b_play, self.b_ff, self.b_next, None,
                         spacing=10))
        cl.addSpacing(6)
        self.vol_down = self._button("vol_low", "Volume del telefono − (tasto AVRCP)", "bt voldown")
        self.vol_up = self._button("vol_high", "Volume del telefono + (tasto AVRCP)", "bt volup")
        self.volume = ValueSlider(0, 127, lambda v: f"{v}/127 ({v * 100 // 127}%)")
        self.volume.committed.connect(lambda v: win.send(f"bt vol {v}"))
        cl.addLayout(row(self.vol_down, self.volume, self.vol_up))
        self.vol_hint = label("", "hint", wrap=True)
        cl.addWidget(self.vol_hint)
        top.addWidget(c, 3)

        # collegamento
        k, kl = card("Telefono")
        self.peer = label("—", "bigValue")
        self.conn_info = label("", "hint", wrap=True)
        self.conn_info.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        kl.addWidget(self.peer)
        kl.addWidget(self.conn_info)
        self.b_disc = QPushButton("Scollega")
        self.b_conn = QPushButton("Ricollega l'ultimo")
        kl.addLayout(row(self.b_disc, self.b_conn, stretch_last=True))
        self.discover = Switch("Visibile per l'accoppiamento")
        self.swvol = Switch("Volume applicato ai campioni (ESP32)")
        self.swvol.setToolTip("Spento: l'ESP32 manda l'audio pieno e il volume lo fa la radio.\n"
                              "Acceso: il volume assoluto AVRCP scala i campioni prima del DAC.")
        kl.addWidget(self.discover)
        kl.addWidget(self.swvol)
        kl.addStretch(1)
        self.forget = QPushButton("Dimentica tutti gli accoppiamenti")
        self.forget.setObjectName("danger")
        kl.addWidget(self.forget)
        top.addWidget(k, 2)
        lay.addLayout(top)
        lay.addStretch(1)

        self.b_disc.clicked.connect(lambda: win.send("bt disconnect"))
        self.b_conn.clicked.connect(lambda: win.send("bt connect"))
        self.discover.toggled.connect(lambda on: win.send(f"bt discover {'on' if on else 'off'}"))
        self.swvol.toggled.connect(lambda on: win.send(f"bt swvol {'on' if on else 'off'}"))
        self.forget.clicked.connect(self._forget)

    def _button(self, kind: str, tip: str, cmd: str, size: int = 46, primary: bool = False) -> QToolButton:
        b = QToolButton()
        b.setObjectName("playButton" if primary else "transport")
        b.kind = kind
        b.primary = primary
        b.setToolTip(tip)
        b.setIconSize(QSize(int(size * 0.5), int(size * 0.5)))
        b.setFixedSize(size, size)
        b.clicked.connect(lambda: self.win.send(cmd))
        self.buttons.append(b)
        self._paint(b)
        return b

    def _paint(self, b: QToolButton) -> None:
        col = theme.color("on_accent") if getattr(b, "primary", False) else theme.color("text")
        b.setIcon(icon(b.kind, col, 26))

    def retheme(self) -> None:
        for b in self.buttons:
            if isinstance(b, HoldButton):
                b.retheme()
            else:
                self._paint(b)

    def _forget(self) -> None:
        if confirm(self, "Dimentica accoppiamenti", "Cancellare tutti i telefoni accoppiati? Andranno riaccoppiati.",
                   "Cancella"):
            self.win.send("bt forget")

    def refresh(self) -> None:
        s = self.win.state
        bt = s.bt
        conn = bool(bt.get("conn"))
        self.title.setText(bt.get("title") or ("—" if conn else "Nessun telefono collegato"))
        self.artist.setText(bt.get("artist", ""))
        self.album.setText(bt.get("album", ""))
        playing = bt.get("play") == 1
        self.b_play.kind = "pause" if playing else "play"
        self._paint(self.b_play)
        state = PLAY_NAMES.get(bt.get("play"), "?") if conn else ""
        if conn:
            state += f" · flusso A2DP {'attivo' if bt.get('strm') else 'sospeso'} · SBC {bt.get('rate', 0) / 1000:g} kHz"
        self.play_state.setText(state)
        for b in self.buttons:
            b.setEnabled(conn and bool(bt.get("avrc")))
        self.volume.set_confirmed(int(bt.get("vol", 0)))
        self.vol_hint.setText("Il telefono segue il volume assoluto: lo slider cambia anche il suo volume."
                              if bt.get("vol_sync") else
                              "Il telefono non usa il volume assoluto AVRCP: valgono solo i tasti − e +.")
        self.peer.setText(bt.get("peer") or ("telefono" if conn else "—"))
        if conn:
            self.conn_info.setText(f"MAC {bt.get('mac')}\nAVRCP {'collegato' if bt.get('avrc') else 'assente'} · "
                                   f"{bt.get('bonded', 0)} telefoni accoppiati")
        else:
            self.conn_info.setText(f"{bt.get('bonded', 0)} telefoni accoppiati · "
                                   f"{'visibile come «deddas Panda»' if bt.get('disc') else 'non visibile'}")
        self.b_disc.setEnabled(conn)
        self.b_conn.setEnabled(not conn and bt.get("bonded", 0) > 0)
        self.discover.set_state(bool(bt.get("disc")) or (conn and self.discover.isChecked()))
        self.swvol.set_state(bool(s.au.get("swvol")))
        self.tick()

    def tick(self) -> None:
        s = self.win.state
        pos = s.position_ms()
        dur = s.bt.get("dur", -1)
        self.t_pos.setText(fmt_time(pos))
        self.t_dur.setText(fmt_time(dur))
        if dur and dur > 0:
            self.progress.setRange(0, dur)
            self.progress.setValue(pos or 0)
        else:
            self.progress.setRange(0, 1)
            self.progress.setValue(0)


# ---------------------------------------------------------------- Telefono (vivavoce)

CALL_NAMES = {0: "Nessuna chiamata", 1: "Chiamata in arrivo", 2: "Sto chiamando…", 3: "Squilla…", 4: "In chiamata"}
SCO_NAMES = {0: "audio sul telefono", 1: "audio sull'auto · CVSD 8 kHz", 2: "audio sull'auto · mSBC 16 kHz (banda larga)"}


def level5(v) -> str:
    return "—" if v is None or v < 0 else "●" * v + "○" * (5 - v)


class PhonePage(QWidget):
    """Vivavoce HFP: chiamata in corso, risposta/chiusura, composizione, Siri, microfono in chiamata.
    Nessuno di questi comandi trasmette sul CAN: vanno al telefono via Bluetooth."""

    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        self._active_since: float | None = None
        lay = page_layout(self)
        top = QHBoxLayout()
        top.setSpacing(14)

        # chiamata
        c, cl = card()
        self.call_state = label("—", "trackTitle", wrap=True)
        self.number = label("", "trackArtist")
        self.number.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        self.duration = label("", "time")
        self.audio_info = label("", "muted")
        cl.addWidget(self.call_state)
        cl.addWidget(self.number)
        cl.addWidget(self.duration)
        cl.addWidget(self.audio_info)
        cl.addSpacing(6)
        self.b_answer = QPushButton("Rispondi")
        self.b_answer.setObjectName("primary")
        self.b_hangup = QPushButton("Chiudi")
        self.b_hangup.setObjectName("danger")
        cl.addLayout(row(self.b_answer, self.b_hangup, stretch_last=True))
        self.audio_where = Segmented([("car", "Audio sull'auto"), ("phone", "Audio sul telefono")])
        cl.addLayout(form_row("Dove", self.audio_where,
                              hint="Durante la chiamata: sull'auto passa da casse e microfono del WM8960."))
        cl.addSpacing(10)
        self.dial = QLineEdit()
        self.dial.setPlaceholderText("Numero da chiamare")
        self.b_dial = QPushButton("Chiama")
        self.b_redial = QPushButton("Richiama l'ultimo")
        cl.addLayout(row(self.dial, self.b_dial, self.b_redial))
        self.siri = Switch("Assistente vocale (Siri)")
        cl.addWidget(self.siri)
        cl.addStretch(1)
        top.addWidget(c, 3)

        # vivavoce e microfono
        right = QVBoxLayout()
        right.setSpacing(14)
        k, kl = card("Vivavoce (HFP)")
        self.link = label("—", "bigValue")
        self.link_info = label("", "hint", wrap=True)
        kl.addWidget(self.link)
        kl.addWidget(self.link_info)
        self.vol = ValueSlider(0, 15, lambda v: f"{v}/15")
        kl.addLayout(form_row("Volume", self.vol, hint="Volume della chiamata comunicato al telefono (+VGS)."))
        right.addWidget(k)

        m, ml = card("Microfono in chiamata")
        self.boost = QComboBox()
        for b in MIC_BOOSTS:
            self.boost.addItem(f"+{b} dB", b)
        self.pga = ValueSlider(-17, 30, db)
        ml.addLayout(form_row("Boost", self.boost))
        ml.addLayout(form_row("PGA", self.pga, hint="Si applica all'inizio di ogni chiamata (e subito, se ce n'è una)."))
        self.stats = label("", "hint", wrap=True)
        ml.addWidget(self.stats)
        right.addWidget(m)
        right.addStretch(1)
        top.addLayout(right, 2)
        lay.addLayout(top)
        lay.addStretch(1)

        self.b_answer.clicked.connect(lambda: win.send("call answer"))
        self.b_hangup.clicked.connect(lambda: win.send("call hangup"))
        self.audio_where.chosen.connect(lambda v: win.send(f"call audio {v}"))
        self.b_dial.clicked.connect(self._dial)
        self.dial.returnPressed.connect(self._dial)
        self.b_redial.clicked.connect(lambda: win.send("call redial"))
        self.siri.toggled.connect(lambda on: win.send(f"call siri {'on' if on else 'off'}"))
        self.vol.committed.connect(lambda v: win.send(f"call vol {v}"))
        self.boost.currentIndexChanged.connect(lambda _: self._mic())
        self.pga.committed.connect(lambda _: self._mic())

    def _dial(self) -> None:
        number = "".join(ch for ch in self.dial.text() if ch.isdigit() or ch in "+*#")
        if number:
            self.win.send(f"call dial {number}")

    def _mic(self) -> None:
        self.win.send(f"call mic {self.boost.currentData()} {self.pga.value()}")

    def refresh(self) -> None:
        hf = self.win.state.hf
        conn = bool(hf.get("conn"))
        call = int(hf.get("call", 0) or 0)
        sco = int(hf.get("sco", 0) or 0)
        if call == 4 and self._active_since is None:
            self._active_since = time.monotonic()
        elif call != 4:
            self._active_since = None
        self.call_state.setText(CALL_NAMES.get(call, "?") if conn else "Vivavoce non collegato")
        num = hf.get("num") or ("numero privato" if call else "")
        extra = []
        if hf.get("held"):
            extra.append("una in attesa")
        if hf.get("wait"):
            extra.append("seconda chiamata in arrivo")
        self.number.setText(num + (f" · {', '.join(extra)}" if extra else ""))
        self.audio_info.setText(SCO_NAMES.get(sco, "") if call or hf.get("vr") else "")
        self.b_answer.setEnabled(conn and call == 1)
        self.b_hangup.setEnabled(conn and call != 0)
        self.b_hangup.setText("Rifiuta" if call == 1 else "Chiudi")
        self.audio_where.set_value(("car" if sco else "phone") if call or hf.get("vr") else None)
        self.audio_where.setEnabled(conn and (call != 0 or bool(hf.get("vr"))))
        for w in (self.dial, self.b_dial, self.b_redial):
            w.setEnabled(conn and call == 0)
        self.siri.setEnabled(conn and call == 0)
        self.siri.set_state(bool(hf.get("vr")))

        self.link.setText("collegato" if conn else "—")
        self.link_info.setText(f"segnale {level5(hf.get('sig'))} · batteria {level5(hf.get('batt'))}\n"
                               f"suoneria {'dal telefono (in-band)' if hf.get('inband') else 'non mandata dal telefono'}"
                               if conn else "Il telefono deve accettare anche le chiamate (profilo vivavoce).")
        vol = hf.get("vol", -1)
        self.vol.setEnabled(conn)
        if vol is not None and vol >= 0:
            self.vol.set_confirmed(int(vol))
        set_combo(self.boost, hf.get("boost", 20))
        self.pga.set_confirmed(int(hf.get("pga", 0)))
        self.stats.setText(f"ricevuti {hf.get('rx', 0) / 1024:.0f} kB · mandati {hf.get('tx', 0) / 1024:.0f} kB · "
                           f"microfono vuoto {hf.get('mic_short', 0)} · scartati {hf.get('mic_drop', 0)}")
        self.tick()

    def tick(self) -> None:
        if self._active_since is None:
            self.duration.setText("")
            return
        s = int(time.monotonic() - self._active_since)
        self.duration.setText(f"{s // 60}:{s % 60:02d}")


# ---------------------------------------------------------------- Audio e codec


class AudioPage(QWidget):
    PRESETS = (100, 440, 1000, 3000, 10000)

    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        lay = page_layout(self)
        cols = QHBoxLayout()
        cols.setSpacing(14)
        left, right = QVBoxLayout(), QVBoxLayout()
        left.setSpacing(14)
        right.setSpacing(14)
        cols.addLayout(left, 1)
        cols.addLayout(right, 1)
        lay.addLayout(cols)

        # livelli
        c, cl = card("Segnale verso il DAC (I2S)")
        self.meter_l = LevelMeter("L")
        self.meter_r = LevelMeter("R")
        cl.addWidget(self.meter_l)
        cl.addWidget(self.meter_r)
        self.buffer = QProgressBar()
        self.buffer.setRange(0, 100)
        self.buffer.setFixedHeight(10)
        cl.addLayout(form_row("Buffer", self.buffer))
        self.audio_info = label("", "hint", wrap=True)
        cl.addWidget(self.audio_info)
        self.mute = Switch("Muto (silenzio al DAC, il buffer continua a scorrere)")
        cl.addWidget(self.mute)
        self.mute.toggled.connect(lambda on: win.send(f"audio mute {'on' if on else 'off'}"))
        left.addWidget(c)

        # tono
        t, tl = card("Tono di prova")
        self.tone_on = Switch("Tono al posto della musica")
        tl.addWidget(self.tone_on)
        self.freq = QSpinBox()
        self.freq.setRange(20, 20000)
        self.freq.setValue(1000)
        self.freq.setSuffix(" Hz")
        self.freq.setKeyboardTracking(False)
        presets = [QPushButton(f"{f // 1000}k" if f >= 1000 else str(f)) for f in self.PRESETS]
        for b, f in zip(presets, self.PRESETS):
            b.clicked.connect(lambda _=False, f=f: (self.freq.setValue(f), self._tone_changed()))
        tl.addLayout(form_row("Frequenza", self.freq, *presets))
        self.tone_db = ValueSlider(-60, 0, lambda v: f"{v} dBFS")
        self.tone_db.set_confirmed(-12)
        tl.addLayout(form_row("Livello", self.tone_db))
        self.tone_ch = Segmented([("l", "Sinistro"), ("r", "Destro"), ("lr", "Entrambi")])
        self.tone_ch.set_value("lr")
        tl.addLayout(form_row("Canali", self.tone_ch))
        tl.addWidget(label("Con la cassa su SL serve il canale sinistro (o entrambi). Il tono sostituisce la "
                           "musica del telefono finché è acceso.", "hint", wrap=True))
        self.tone_on.toggled.connect(lambda _: self._tone_changed())
        self.freq.valueChanged.connect(lambda _: self._tone_changed(only_if_on=True))
        self.tone_db.committed.connect(lambda _: self._tone_changed(only_if_on=True))
        self.tone_ch.chosen.connect(self._tone_channel)
        left.addWidget(t)

        # codec
        k, kl = card("Codec")
        self.codec_led = Led()
        self.codec_info = label("", "hint", wrap=True)
        kl.addLayout(row(self.codec_led, 12, self.codec_info, stretch_last=True))
        self.reinit = QPushButton("Reinizializza il codec")
        self.reinit.setToolTip("Reset del WM8960 e configurazione da capo, poi le impostazioni salvate")
        self.regs = QPushButton("Registri…")
        kl.addLayout(row(self.reinit, self.regs, stretch_last=True))
        self.reinit.clicked.connect(lambda: win.send("codec reset"))
        self.regs.clicked.connect(lambda: win.show_page(win.regs_page))
        left.addWidget(k)
        left.addStretch(1)

        # cassa
        s, sl = card("Cassa — amplificatore classe D (SL+/SL−, SR+/SR−)")
        self.spk = Switch("Amplificatore acceso")
        sl.addWidget(self.spk)
        self.spk_db = ValueSlider(-73, 6, db)
        sl.addLayout(form_row("Volume", self.spk_db))
        self.dc = QComboBox()
        self.ac = QComboBox()
        for i, g in enumerate(BOOST_GAINS):
            self.dc.addItem(g, i)
            self.ac.addItem(g, i)
        sl.addLayout(form_row("Guadagno DC", self.dc, hint="SPKVDD/AVDD: 3,3 V → 1,00×, 5 V → 1,52×"))
        sl.addLayout(form_row("Guadagno AC", self.ac, hint="alza il volume (attenzione al clipping)"))
        sl.addWidget(label("La cassa va tra SL+ e SL−, nessuno dei due a massa: l'uscita è a ponte. "
                           "Sulla breakout SparkFun la classe D è alimentata da SPKVDD.", "hint", wrap=True))
        self.spk.toggled.connect(lambda on: win.send(f"codec spk {'on' if on else 'off'} {self.spk_db.value()}"))
        self.spk_db.committed.connect(lambda v: win.send(f"codec spk {'on' if self.spk.isChecked() else 'off'} {v}"))
        self.dc.currentIndexChanged.connect(self._boost)
        self.ac.currentIndexChanged.connect(self._boost)
        right.addWidget(s)

        # linea
        ln, ll = card("Uscita di linea verso la radio (HPL/HPR)")
        self.line = Switch("Uscita accesa")
        ll.addWidget(self.line)
        self.line_db = ValueSlider(-73, 6, db)
        ll.addLayout(form_row("Volume", self.line_db, hint="0 dB ≈ 1 Vrms a fondo scala"))
        self.line.toggled.connect(lambda on: win.send(f"codec line {'on' if on else 'off'}"))
        self.line_db.committed.connect(lambda v: win.send(f"codec vol {v}"))
        right.addWidget(ln)

        # DAC
        d, dl = card("DAC")
        self.dac_db = ValueSlider(-60, 0, db)
        dl.addLayout(form_row("Volume digitale", self.dac_db))
        self.dac_mute = Switch("Muto del DAC (DACMU)")
        dl.addWidget(self.dac_mute)
        self.dac_db.committed.connect(lambda v: win.send(f"codec dac {v}"))
        self.dac_mute.toggled.connect(lambda on: win.send(f"codec dacmute {'on' if on else 'off'}"))
        right.addWidget(d)

        # microfono
        m, ml = card("Microfono (LINPUT1, per il vivavoce)")
        self.mic = Switch("Microfono acceso (MICBIAS, PGA, ADC)")
        ml.addWidget(self.mic)
        self.boost = QComboBox()
        for b in MIC_BOOSTS:
            self.boost.addItem(f"+{b} dB", b)
        self.pga = ValueSlider(-17, 30, db)
        ml.addLayout(form_row("Boost", self.boost))
        ml.addLayout(form_row("PGA", self.pga))
        self.mic.toggled.connect(lambda _: self._mic())
        self.boost.currentIndexChanged.connect(lambda _: self._mic(only_if_on=True))
        self.pga.committed.connect(lambda _: self._mic(only_if_on=True))
        right.addWidget(m)
        right.addStretch(1)

    def _tone_changed(self, only_if_on: bool = False) -> None:
        if only_if_on and not self.tone_on.isChecked():
            return
        if self.tone_on.isChecked():
            ch = self.tone_ch._value or "lr"
            self.win.send(f"audio tone {self.freq.value()} {self.tone_db.value()} {ch}")
        else:
            self.win.send("audio tone off")

    def _tone_channel(self, ch: str) -> None:
        self.tone_ch.set_value(ch)  # locale finché il tono è spento; poi lo conferma lo stato
        self._tone_changed(only_if_on=True)

    def _boost(self) -> None:
        self.win.send(f"codec boost {self.dc.currentData()} {self.ac.currentData()}")

    def _mic(self, only_if_on: bool = False) -> None:
        if only_if_on and not self.mic.isChecked():
            return
        on = self.mic.isChecked()
        self.win.send(f"codec mic {'on' if on else 'off'} {self.boost.currentData()} {self.pga.value()}")

    def refresh(self) -> None:
        s = self.win.state
        au, cd = s.au, s.cd
        lpk, rpk = s.peaks_dbfs()
        self.meter_l.set_level(lpk)
        self.meter_r.set_level(rpk)
        size = au.get("buf_size") or 1
        self.buffer.setValue(int(100 * au.get("buf", 0) / size))
        src = "tono di prova" if au.get("tone") else "musica dal telefono" if au.get("playing") else "silenzio"
        self.audio_info.setText(f"{au.get('rate', 0)} Hz · {src} · {s.rates['audio_kbs']:.0f} kB/s ricevuti · "
                                f"persi (buffer pieno) {au.get('over', 0)} · svuotamenti {au.get('under', 0)}")
        self.mute.set_state(bool(au.get("mute")))
        hz = au.get("tone", 0)
        self.tone_on.set_state(bool(hz))
        if hz:
            if not self.freq.hasFocus() and self.freq.value() != hz:
                self.freq.blockSignals(True)
                self.freq.setValue(hz)
                self.freq.blockSignals(False)
            self.tone_db.set_confirmed(au.get("tone_db", -12))
            self.tone_ch.set_value({1: "l", 2: "r", 3: "lr"}.get(au.get("tone_ch", 3), "lr"))

        ok = bool(cd.get("ok"))
        self.codec_led.set("green" if ok else "red", "WM8960 presente" if ok else "WM8960 non risponde")
        self.codec_info.setText(f"{cd.get('rate', 0)} Hz · errori I2C {cd.get('i2c_err', 0)}" if ok else
                                "Controlla SDA/SCL (21/22), 3V3 e GND della breakout")
        for w in (self.spk, self.spk_db, self.dc, self.ac, self.line, self.line_db, self.dac_db, self.dac_mute,
                  self.mic, self.boost, self.pga):
            w.setEnabled(ok)
        if not ok:
            return
        self.spk.set_state(bool(cd.get("spk")))
        self.spk_db.set_confirmed(cd.get("spk_db", 0))
        set_combo(self.dc, cd.get("dc", 0))
        set_combo(self.ac, cd.get("ac", 0))
        self.line.set_state(bool(cd.get("line_on")))
        self.line_db.set_confirmed(cd.get("line", 0))
        self.dac_db.set_confirmed(max(-60, cd.get("dac", 0)))
        self.dac_mute.set_state(bool(cd.get("dac_mute")))
        self.mic.set_state(bool(cd.get("mic")))
        if cd.get("mic"):
            set_combo(self.boost, cd.get("boost", 20))
            self.pga.set_confirmed(cd.get("pga", 0))


# ---------------------------------------------------------------- Registri WM8960


class RegistersPage(QWidget):
    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        lay = page_layout(self)
        lay.addWidget(label("Il WM8960 non si legge su I2C: questi sono i valori che il firmware ha scritto (la sua "
                            "copia). Una scrittura qui aggiorna chip e copia.", "hint", wrap=True))
        self.reload = QPushButton("Rileggi la copia")
        self.reload.setObjectName("primary")
        lay.addLayout(row(self.reload, stretch_last=True))
        self.table = QTableWidget(0, 4)
        self.table.setHorizontalHeaderLabels(["Reg", "Nome", "Valore", "Bit 8 … 0"])
        self.table.verticalHeader().setVisible(False)
        self.table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        self.table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.table.horizontalHeader().setSectionResizeMode(1, QHeaderView.ResizeMode.Stretch)
        self.table.setAlternatingRowColors(True)
        self.table.setMinimumHeight(360)
        lay.addWidget(self.table, 1)

        e, el = card("Modifica")
        self.sel = label("Seleziona un registro", "muted")
        el.addWidget(self.sel)
        self.bits: list[Switch] = []
        bits_row = QHBoxLayout()
        for b in range(8, -1, -1):
            sw = Switch(str(b))
            sw.toggled.connect(self._bits_changed)
            self.bits.append(sw)
            bits_row.addWidget(sw)
        bits_row.addStretch(1)
        el.addLayout(bits_row)
        self.bit_names = label("", "hint", wrap=True)
        el.addWidget(self.bit_names)
        self.value = QLineEdit()
        self.value.setObjectName("mono")
        self.value.setMaximumWidth(90)
        self.value.setPlaceholderText("hex")
        self.write = QPushButton("Scrivi")
        self.write.setObjectName("primary")
        el.addLayout(row(label("Valore"), self.value, self.write, stretch_last=True))
        lay.addWidget(e)

        self.reload.clicked.connect(lambda: win.send("codec regs"))
        self.table.itemSelectionChanged.connect(self._selected)
        self.write.clicked.connect(self._write)
        self.value.returnPressed.connect(self._write)
        self._shown: list[int] | None = None

    def current_reg(self) -> int | None:
        rows = self.table.selectionModel().selectedRows()
        if not rows:
            return None
        item = self.table.item(rows[0].row(), 0)
        return int(item.data(Qt.ItemDataRole.UserRole)) if item else None

    def _selected(self) -> None:
        r = self.current_reg()
        regs = self.win.state.regs
        if r is None or not regs:
            return
        v = regs[r]
        self.sel.setText(f"R{r} (0x{r:02X}) — {wm8960_regs.name(r)}")
        self.value.setText(f"{v:03X}")
        self._set_bits(v)
        names = wm8960_regs.BITS.get(r, {})
        self.bit_names.setText(" · ".join(f"{b}: {n}" for b, n in sorted(names.items(), reverse=True)))

    def _set_bits(self, v: int) -> None:
        for i, sw in enumerate(self.bits):
            sw.set_state(bool(v >> (8 - i) & 1))

    def _bits_changed(self) -> None:
        v = sum((1 << (8 - i)) for i, sw in enumerate(self.bits) if sw.isChecked())
        self.value.setText(f"{v:03X}")

    def _write(self) -> None:
        r = self.current_reg()
        if r is None:
            return
        try:
            v = int(self.value.text(), 16)
        except ValueError:
            self.win.notify("valore non valido: hex da 000 a 1FF")
            return
        if not 0 <= v <= 0x1FF:
            self.win.notify("valore a 9 bit: da 000 a 1FF")
            return
        self.win.send(f"codec reg {r:02X} {v:03X}")

    def refresh(self) -> None:
        regs = self.win.state.regs
        if regs is None or regs == self._shown:
            return
        self._shown = list(regs)
        sel = self.current_reg()
        self.table.setRowCount(len(regs))
        for r, v in enumerate(regs):
            vals = [f"{r:02X}", wm8960_regs.name(r), f"0x{v:03X}", f"{v:09b}"]
            for col, text in enumerate(vals):
                it = self.table.item(r, col)
                if it is None:
                    it = QTableWidgetItem()
                    self.table.setItem(r, col, it)
                it.setText(text)
                if col == 0:
                    it.setData(Qt.ItemDataRole.UserRole, r)
                if r not in wm8960_regs.NAMES:
                    it.setForeground(theme.color("faint"))
        self.table.resizeColumnToContents(0)
        self.table.resizeColumnToContents(2)
        self.table.resizeColumnToContents(3)
        if sel is not None:
            self._selected()

    def showEvent(self, event) -> None:
        super().showEvent(event)
        self.win.send("codec regs", quiet=True)


# ---------------------------------------------------------------- CAN


class CanPage(QWidget):
    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        lay = page_layout(self)
        cols = QHBoxLayout()
        cols.setSpacing(14)
        left, right = QVBoxLayout(), QVBoxLayout()
        left.setSpacing(14)
        right.setSpacing(14)
        cols.addLayout(left, 1)
        cols.addLayout(right, 1)
        lay.addLayout(cols)

        b, bl = card("Bus")
        self.bus = Segmented([("b", "B-CAN"), ("c", "C-CAN")])
        bl.addLayout(form_row("Bus", self.bus, hint="B-CAN: TJA1055, OBD 1/9 · C-CAN: SN65HVD230, OBD 6/14"))
        self.bitrate = QComboBox()
        bl.addLayout(form_row("Bitrate", self.bitrate))
        self.start = QPushButton("Avvia")
        self.stop = QPushButton("Ferma")
        bl.addLayout(form_row("Controller", self.start, self.stop))
        self.mode = Segmented([("listen", "Solo ascolto"), ("normal", "Normale")])
        bl.addLayout(form_row("Modo", self.mode, hint="normale = manda ACK ed error frame e può trasmettere"))
        self.autostart = Switch("Avvia il CAN all'accensione")
        bl.addWidget(self.autostart)
        self.auto_ms = QSpinBox()
        self.auto_ms.setRange(100, 5000)
        self.auto_ms.setValue(700)
        self.auto_ms.setSuffix(" ms")
        self.auto_btn = QPushButton("Trova il bitrate")
        bl.addLayout(form_row("Autobaud", self.auto_ms, self.auto_btn, hint="prova tutti i bitrate in solo ascolto"))
        left.addWidget(b)

        st, stl = card("Stato")
        self.ctrl = Led()
        self.tja = Led()
        self.errn = Led()
        stl.addLayout(row(self.ctrl, 18, self.tja, 18, self.errn, stretch_last=True))
        grid = QGridLayout()
        grid.setSpacing(10)
        self.tiles = {k: StatTile(t) for k, t in (("rx", "Ricevuti"), ("fps", "Frame/s"), ("berr", "Errori di bus"),
                                                  ("lost", "Persi"), ("tec", "TEC / REC"), ("txf", "TX falliti"))}
        for i, t in enumerate(self.tiles.values()):
            grid.addWidget(t, i // 3, i % 3)
        stl.addLayout(grid)
        left.addWidget(st)
        left.addStretch(1)

        lg, lgl = card("Log dei frame")
        self.log = Segmented([("all", "Tutti"), ("changes", "Se cambiano"), ("off", "Nessuno")])
        lgl.addLayout(form_row("Sulla seriale", self.log))
        self.f_id = QLineEdit()
        self.f_id.setObjectName("mono")
        self.f_id.setPlaceholderText("ID hex, es. 0A390000")
        self.f_mask = QLineEdit()
        self.f_mask.setObjectName("mono")
        self.f_mask.setPlaceholderText("maschera, es. 1FFF0000")
        self.f_apply = QPushButton("Applica")
        self.f_off = QPushButton("Togli")
        self.f_id.setMaximumWidth(130)
        self.f_mask.setMaximumWidth(130)
        lgl.addLayout(form_row("Filtro (ID, maschera)", self.f_id, self.f_mask))
        lgl.addLayout(form_row("", self.f_apply, self.f_off))
        self.f_state = label("", "hint")
        lgl.addWidget(self.f_state)
        self.mark = QLineEdit()
        self.mark.setPlaceholderText("es. premuto MEDIA")
        self.mark_btn = QPushButton("Segna")
        lgl.addLayout(form_row("Segnaposto", self.mark, self.mark_btn))
        right.addWidget(lg)

        tx, txl = card("Trasmissione")
        self.tx_warn = label("", "warn", wrap=True)
        txl.addWidget(self.tx_warn)
        self.tx_id = QLineEdit()
        self.tx_id.setObjectName("mono")
        self.tx_id.setPlaceholderText("3 cifre = standard, 8 = esteso")
        self.tx_data = QLineEdit()
        self.tx_data.setObjectName("mono")
        self.tx_data.setPlaceholderText("0..8 byte, es. 0011223344")
        self.tx_btn = QPushButton("Invia frame")
        self.tx_btn.setObjectName("danger")
        txl.addLayout(form_row("ID", self.tx_id))
        txl.addLayout(form_row("Dati", self.tx_data))
        txl.addLayout(form_row("", self.tx_btn))
        right.addWidget(tx)
        right.addStretch(1)

        self.bus.chosen.connect(lambda v: win.send(f"bus {v}"))
        self.bitrate.activated.connect(lambda _: win.send(f"bitrate {self.bitrate.currentData()}"))
        self.start.clicked.connect(lambda: win.send("start"))
        self.stop.clicked.connect(lambda: win.send("stop"))
        self.mode.chosen.connect(self._mode)
        self.autostart.toggled.connect(lambda on: win.send(f"autostart {'on' if on else 'off'}"))
        self.auto_btn.clicked.connect(lambda: win.send(f"auto {self.auto_ms.value()}"))
        self.log.chosen.connect(lambda v: win.send(f"log {v}"))
        self.f_apply.clicked.connect(self._filter)
        self.f_off.clicked.connect(lambda: win.send("filter off"))
        self.mark_btn.clicked.connect(self._mark)
        self.mark.returnPressed.connect(self._mark)
        self.tx_btn.clicked.connect(self._send)
        self._bitrates: list[int] = []

    def _mode(self, v: str) -> None:
        if v == "listen":
            self.win.send("listen")
        elif confirm(self, "Modo normale",
                     "In modo normale l'ESP32 partecipa al bus dell'auto: manda l'ACK, gli error frame e permette di "
                     "trasmettere.\n\nSul banco senza auto non c'è rischio; in auto fallo solo se sai cosa stai "
                     "facendo.", "Passa al modo normale"):
            self.win.send("normal")

    def _filter(self) -> None:
        fid = self.f_id.text().strip()
        mask = self.f_mask.text().strip()
        try:
            int(fid, 16)
            if mask:
                int(mask, 16)
        except ValueError:
            self.win.notify("filtro: ID e maschera in esadecimale")
            return
        self.win.send(f"filter {fid} {mask}".strip())

    def _mark(self) -> None:
        self.win.send(f"mark {self.mark.text().strip()}".strip())
        self.mark.clear()

    def _send(self) -> None:
        ident = self.tx_id.text().strip()
        data = self.tx_data.text().strip().replace(" ", "")
        try:
            v = int(ident, 16)
            if data:
                bytes.fromhex(data)
        except ValueError:
            self.win.notify("ID e dati in esadecimale")
            return
        if len(data) > 16 or len(data) % 2:
            self.win.notify("dati: da 0 a 8 byte")
            return
        ext = len(ident) > 3 or v > 0x7FF
        frame = f"{v:08X}#{data.upper()}" if ext else f"{v:03X}#{data.upper()}"
        if confirm(self, "Trasmissione sul CAN", f"Trasmettere il frame {frame} sul bus?", "Trasmetti"):
            self.win.send(f"send {ident} {data}".strip())

    def refresh(self) -> None:
        s = self.win.state
        can = s.can
        if not can:
            return
        br = s.bitrates()
        if br != self._bitrates:
            self._bitrates = br
            self.bitrate.clear()
            for b in br:
                self.bitrate.addItem(f"{fmt_bitrate(b)}bit/s", b)
        set_combo(self.bitrate, can.get("br"))
        self.bus.set_value(can.get("bus"))
        self.mode.set_value("listen" if can.get("lo") else "normal")
        self.log.set_value(can.get("log"))
        self.autostart.set_state(bool(can.get("autostart")))
        run = bool(can.get("run"))
        self.start.setEnabled(not run)
        self.stop.setEnabled(run)
        state = can.get("state", "stopped")
        self.ctrl.set({"running": "green", "bus-off": "red", "recovering": "amber"}.get(state, "faint"),
                      f"controller: {state}")
        if can.get("bus") == "b":
            self.tja.set("green" if can.get("tja") else "faint",
                         f"TJA1055 {'normale' if can.get('tja') else 'standby'}")
            e = can.get("err_n", -1)
            self.errn.set("faint" if e < 0 else "green" if e else "amber",
                          "ERR_N n/d" if e < 0 else "ERR_N: ok" if e else "ERR_N: guasto di linea segnalato")
            self.errn.setToolTip("Senza transceiver montato il pin è flottante e il valore non vuol dire niente")
        else:
            self.tja.set("faint", "SN65HVD230")
            self.errn.set("faint", "")
        self.tiles["rx"].set(f"{can.get('rx', 0):,}".replace(",", "."), f"{len(s.ids)} ID diversi nel log")
        self.tiles["fps"].set(f"{s.rates['can_fps']:.0f}", "")
        self.tiles["berr"].set(str(can.get("berr", 0)), "bitrate sbagliato o fili invertiti se crescono")
        self.tiles["lost"].set(str(can.get("miss", 0) + can.get("ovr", 0)),
                               f"coda {can.get('miss', 0)} · FIFO {can.get('ovr', 0)}")
        self.tiles["tec"].set(f"{can.get('tec', 0)} / {can.get('rec', 0)}", "")
        self.tiles["txf"].set(str(can.get("txf", 0)), "")
        flt = can.get("filter")
        self.f_state.setText(f"filtro attivo: ID {flt[0]:08X} maschera {flt[1]:08X}" if flt else "nessun filtro")
        normal = not can.get("lo") and run
        self.tx_btn.setEnabled(normal)
        self.tx_warn.setText("Modo NORMALE: l'ESP32 manda ACK ed error frame. Ogni invio chiede conferma."
                             if normal else "In solo ascolto non si trasmette niente: per inviare un frame passa "
                                            "prima al modo normale.")


# ---------------------------------------------------------------- Traffico CAN


class TrafficPage(QWidget):
    COLS = ["ID", "Conteggio", "Periodo", "Hz", "DLC"] + [f"B{i}" for i in range(8)] + ["Cambi", "Età"]
    HIGHLIGHT_S = 1.0

    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        lay = page_layout(self)
        self.pause = Switch("Pausa")
        self.source = Segmented([("host", "Dal log (PC)"), ("fw", "Tabella del firmware")])
        self.source.set_value("host")
        self.filter = QLineEdit()
        self.filter.setObjectName("mono")
        self.filter.setPlaceholderText("filtra ID (testo, es. 4021)")
        self.filter.setMaximumWidth(220)
        self.clear = QPushButton("Svuota")
        self.save = QPushButton("Salva log…")
        self.save.setToolTip("Formato candump -l: si riapre con canplayer, SavvyCAN, cantools")
        lay.addLayout(row(self.source, 12, self.filter, 12, self.pause, None, self.clear, self.save))
        self.table = QTableWidget(0, len(self.COLS))
        self.table.setHorizontalHeaderLabels(self.COLS)
        self.table.verticalHeader().setVisible(False)
        self.table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.table.setSortingEnabled(False)
        hh = self.table.horizontalHeader()
        hh.setSectionResizeMode(QHeaderView.ResizeMode.ResizeToContents)
        hh.setStretchLastSection(True)
        lay.addWidget(self.table, 3)
        self.info = label("", "hint")
        lay.addWidget(self.info)
        self.log = QPlainTextEdit()
        self.log.setReadOnly(True)
        self.log.setMaximumBlockCount(3000)
        self.log.setPlaceholderText("Frame ricevuti (formato candump)")
        lay.addWidget(self.log, 2)
        self._log_pos = 0
        self._rows: dict[tuple[int, bool], int] = {}

        self.source.chosen.connect(self._source)
        self.clear.clicked.connect(self._clear)
        self.save.clicked.connect(self._save)
        self.filter.textChanged.connect(lambda _: self._rebuild())

    def _source(self, v: str) -> None:
        self.source.set_value(v)
        if v == "fw":
            self.win.send("ids json", quiet=True)
        self._rebuild()

    def _clear(self) -> None:
        if self.source._value == "fw":
            self.win.send("ids clear")
        self.win.state.clear_can()
        self.log.clear()
        self._log_pos = 0
        self._rebuild()

    def _save(self) -> None:
        path, _ = QFileDialog.getSaveFileName(self, "Salva log CAN", str(Path.home() / "bme-can.log"),
                                              "candump (*.log);;Tutti i file (*)")
        if path:
            self.save_to(path)

    def save_to(self, path: str) -> None:
        with open(path, "w") as f:
            for fr in list(self.win.state.frames):
                f.write(fr.candump() + "\n")
        self.win.notify(f"salvati {len(self.win.state.frames)} frame in {path}")

    def _rebuild(self) -> None:
        self.table.setRowCount(0)
        self._rows.clear()
        self.refresh(force=True)

    def _rows_host(self):
        s = self.win.state
        now = time.monotonic()
        for key, e in sorted(s.ids.items()):
            hz = 1000 / e.period_ms if e.period_ms > 0 else 0
            fresh = [e.last_ts - e.last_change_ts[i] < self.HIGHLIGHT_S and e.changes > 0 and e.last_change_ts[i] > 0
                     and now - e.host_last < self.HIGHLIGHT_S for i in range(8)]
            yield key, e.id_text, e.count, e.period_ms, hz, ("R" if e.rtr else len(e.data)), e.data, e.changed_mask, \
                fresh, e.changes, now - e.host_last

    def _rows_fw(self):
        for r in self.win.state.fw_ids:
            ident, ext, rtr, ln, data, mask, count, changes, period, age = r
            hz = 1000 / period if period else 0
            yield (ident, bool(ext)), (f"{ident:08X}" if ext else f"{ident:03X}"), count, period, hz, \
                ("R" if rtr else ln), bytes.fromhex(data), mask, [False] * 8, changes, age / 1000

    def refresh(self, force: bool = False) -> None:
        if not self.isVisible() and not force:
            return
        s = self.win.state
        # log dei frame: solo le righe nuove
        if not self.pause.isChecked():
            total = s.frames_total
            new = min(total - self._log_pos, len(s.frames), 400)
            if new > 0:
                lines = [f.candump() for f in list(s.frames)[-new:]]
                self.log.appendPlainText("\n".join(lines))
            self._log_pos = total
        if self.pause.isChecked() and not force:
            return
        flt = self.filter.text().strip().upper()
        rows = list(self._rows_fw() if self.source._value == "fw" else self._rows_host())
        if flt:
            rows = [r for r in rows if flt in r[1]]
        if self.table.rowCount() != len(rows):
            self.table.setRowCount(len(rows))
        changed_bg = theme.color("changed")
        changed_fg = theme.color("changed_text")
        muted = theme.color("muted")
        normal = theme.color("text")
        for i, (key, idt, count, period, hz, dlc, data, mask, fresh, changes, age) in enumerate(rows):
            vals = [idt, str(count), f"{period:.0f} ms" if period else "—", f"{hz:.1f}" if hz else "—", str(dlc)]
            vals += [f"{data[b]:02X}" if b < len(data) else "" for b in range(8)]
            vals += [str(changes), f"{age:.1f} s"]
            for col, text in enumerate(vals):
                it = self.table.item(i, col)
                if it is None:
                    it = QTableWidgetItem()
                    it.setTextAlignment(Qt.AlignmentFlag.AlignCenter if col >= 4 else Qt.AlignmentFlag.AlignLeft |
                                        Qt.AlignmentFlag.AlignVCenter)
                    self.table.setItem(i, col, it)
                if it.text() != text:
                    it.setText(text)
                if 5 <= col < 13:
                    b = col - 5
                    if fresh[b]:
                        it.setBackground(changed_bg)
                        it.setForeground(changed_fg)
                    else:
                        it.setData(Qt.ItemDataRole.BackgroundRole, None)
                        it.setForeground(normal if (mask >> b) & 1 else muted)
        src = "firmware" if self.source._value == "fw" else "log ricevuto dal PC"
        self.info.setText(f"{len(rows)} ID · {s.frames_total} frame nel log · fonte: {src} · "
                          "giallo = byte appena cambiato, grigio = byte mai cambiato")

    def showEvent(self, event) -> None:
        super().showEvent(event)
        if self.source._value == "fw":
            self.win.send("ids json", quiet=True)


# ---------------------------------------------------------------- Emulatore


class EmuPage(QWidget):
    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        lay = page_layout(self)
        w = label("L'emulatore fa da modulo Blue&Me (nodo 0x4021) verso body computer, radio e quadro. Gli ID "
                  "vengono dal Doblò e vanno confermati con uno sniff sulla Panda prima di trasmettere. "
                  "Trasmette solo se è acceso E il CAN è in modo normale.", "warn", wrap=True)
        lay.addWidget(w)
        c, cl = card("Modo")
        self.mode = Segmented([("off", "Spento"), ("dry", "Prova (stampa, non trasmette)"), ("on", "Acceso")])
        cl.addLayout(form_row("Emulatore", self.mode))
        self.log = Switch("Stampa i frame che trasmette (o che trasmetterebbe)")
        cl.addWidget(self.log)
        self.tx_state = Led()
        self.bus_state = Led()
        cl.addLayout(row(self.tx_state, 18, self.bus_state, stretch_last=True))
        lay.addWidget(c)

        grid = QGridLayout()
        grid.setSpacing(12)
        self.tiles = {k: StatTile(t) for k, t in (("st", "Stato di rete (0E09)"), ("px", "PROXI (1E11)"),
                                                  ("tx", "Trasmessi"), ("radio", "Sorgente radio"),
                                                  ("btn", "Tasti al volante"), ("proxi", "Dati PROXI"))}
        for i, t in enumerate(self.tiles.values()):
            grid.addWidget(t, i // 3, i % 3)
        lay.addLayout(grid)

        p, pl = card("Testo sul quadro")
        self.text = QLineEdit()
        self.text.setMaxLength(64)
        self.text.setPlaceholderText("max 16 caratteri visibili")
        self.b_text = QPushButton("Mostra")
        self.b_text.setObjectName("primary")
        self.b_menu = QPushButton("Mostra come menu (frecce)")
        self.b_clear = QPushButton("Cancella")
        pl.addLayout(row(self.text, self.b_text, self.b_menu, self.b_clear))
        lay.addWidget(p)
        lay.addStretch(1)

        self.mode.chosen.connect(self._mode)
        self.log.toggled.connect(lambda on: win.send(f"emu log {'on' if on else 'off'}"))
        self.b_text.clicked.connect(lambda: self._text("text"))
        self.text.returnPressed.connect(lambda: self._text("text"))
        self.b_menu.clicked.connect(lambda: self._text("menu"))
        self.b_clear.clicked.connect(lambda: win.send("emu clear"))

    def _mode(self, v: str) -> None:
        if v == "on" and not confirm(self, "Emulatore acceso",
                                     "Con il CAN in modo normale l'emulatore trasmette sul B-CAN come nodo 0x4021 "
                                     "(ID da bme_ids.h, non ancora confermati sulla Panda).\n\nAccendere?",
                                     "Accendi"):
            return
        self.win.send(f"emu {v}")

    def _text(self, kind: str) -> None:
        t = self.text.text().strip()
        if t:
            self.win.send(f"emu {kind} {t}")

    def refresh(self) -> None:
        s = self.win.state
        e = s.emu
        if not e:
            return
        self.mode.set_value(e.get("mode"))
        self.log.set_state(bool(e.get("log")))
        mode = e.get("mode")
        if e.get("tx"):
            self.tx_state.set("red", "TRASMETTE sul B-CAN")
        elif mode == "on":
            self.tx_state.set("amber", "acceso ma il CAN è in solo ascolto o fermo: non trasmette")
        elif mode == "dry":
            self.tx_state.set("amber", "prova: calcola e stampa i frame")
        else:
            self.tx_state.set("faint", "spento")
        self.bus_state.set("green" if e.get("awake") else "faint",
                           "bus sveglio (traffico recente)" if e.get("awake") else "bus addormentato")
        self.tiles["st"].set(f"{e.get('st_rep', 0)} / {e.get('st_req', 0)}", "risposte / richieste")
        self.tiles["px"].set(f"{e.get('px_rep', 0)} / {e.get('px_req', 0)}", "risposte / richieste")
        self.tiles["tx"].set(str(e.get("tx_ok", 0)), f"falliti {e.get('tx_fail', 0)}")
        radio = e.get("radio", -1)
        self.tiles["radio"].set("mai vista" if radio < 0 else "Blue&Me" if radio else "altra", "")
        self.tiles["btn"].set(f"{e.get('buttons', 0):04X}", "ultimo valore visto")
        self.tiles["proxi"].set(e.get("proxi") or "—", "dal body computer")
        for b in (self.b_text, self.b_menu, self.b_clear):
            b.setEnabled(mode != "off")


# ---------------------------------------------------------------- Auto (frecce, luci, tergi...)


class CarPage(QWidget):
    """Spie dell'auto decodificate dai frame del B-CAN (tabella in bme/car.py)."""

    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        lay = page_layout(self)
        self.hint = label("", "warn", wrap=True)
        lay.addWidget(self.hint)
        lay.addWidget(label("Ipotesi dalla prima cattura: le righe con «?» vanno confermate con lo sniff guidato "
                            "(un'azione alla volta, con un mark). ID, byte e bit stanno in host/bme/car.py.",
                            "hint", wrap=True))
        grid = QGridLayout()
        grid.setSpacing(12)
        self.leds: dict[str, tuple[Led, QLabel]] = {}
        sigs = self.win.state.car.signals
        for gi, g in enumerate(GROUPS):
            c, cl = card(g)
            for s in (s for s in sigs if s.group == g):
                led = Led(s.label)
                val = label("", "muted")
                txt = "" if s.can_id is None else s.note if s.confirmed else f"? {s.note}" if s.note else "da confermare"
                note = label(txt, "hint")
                cl.addLayout(row(led, None, val, 10, note))
                self.leds[s.key] = (led, val)
            cl.addStretch(1)
            grid.addWidget(c, gi // 2, gi % 2)
        lay.addLayout(grid)
        lay.addStretch(1)

    def refresh(self) -> None:
        s = self.win.state
        log = s.can.get("log") if s.can else None
        if log == "off":
            self.hint.setText("Il log dei frame è spento: per vedere i segnali serve «log changes» (pagina CAN).")
        elif not s.car.data:
            self.hint.setText("Nessun frame del body ancora: B-CAN a 50 kbit/s e log dei frame acceso.")
        else:
            self.hint.setText("")
        self.hint.setVisible(bool(self.hint.text()))
        for v in s.car.values():
            led, val = self.leds[v.signal.key]
            sig = v.signal
            if sig.can_id is None or not v.seen:
                led.set("faint")
            elif sig.kind in ("bit", "blink"):
                led.set(("green" if sig.kind == "blink" else "amber") if v.on else "faint")
            else:
                led.set("green")
            val.setText(v.text)


# ---------------------------------------------------------------- Console


class ConsolePage(QWidget):
    QUICK = ["help", "status", "bt", "audio", "codec", "emu", "ids"]

    def __init__(self, win: "MainWindow") -> None:
        super().__init__()
        self.win = win
        lay = page_layout(self)
        self.show_esp = Switch("Log ESP-IDF (I/W/E)")
        self.show_esp.setChecked(True)
        self.show_frames = Switch("Frame CAN")
        self.clear = QPushButton("Svuota")
        quick = [QPushButton(q) for q in self.QUICK]
        for b in quick:
            b.clicked.connect(lambda _=False, t=b.text(): win.send(t))
        lay.addLayout(row(self.show_esp, 12, self.show_frames, None, *quick, 12, self.clear))
        self.out = QPlainTextEdit()
        self.out.setReadOnly(True)
        self.out.setMaximumBlockCount(5000)
        lay.addWidget(self.out, 1)
        self.input = QLineEdit()
        self.input.setObjectName("mono")
        self.input.setPlaceholderText("comando della console (es. codec spk on -10) — ↑/↓ per la cronologia")
        self.send_btn = QPushButton("Invia")
        self.send_btn.setObjectName("primary")
        lay.addLayout(row(self.input, self.send_btn))
        self.history: list[str] = []
        self._hpos = 0
        self.input.returnPressed.connect(self._send)
        self.send_btn.clicked.connect(self._send)
        self.clear.clicked.connect(self.out.clear)
        QShortcut(QKeySequence(Qt.Key.Key_Up), self.input, activated=lambda: self._hist(-1))
        QShortcut(QKeySequence(Qt.Key.Key_Down), self.input, activated=lambda: self._hist(1))
        self._pending: deque[str] = deque(maxlen=2000)

    def _send(self) -> None:
        t = self.input.text().strip()
        if not t:
            return
        if not self.history or self.history[-1] != t:
            self.history.append(t)
        self._hpos = len(self.history)
        self.input.clear()
        self.win.send(t)

    def _hist(self, d: int) -> None:
        if not self.history:
            return
        self._hpos = max(0, min(len(self.history), self._hpos + d))
        self.input.setText(self.history[self._hpos] if self._hpos < len(self.history) else "")

    def push(self, text: str, kind: str = "text") -> None:
        if kind == "esp" and not self.show_esp.isChecked():
            return
        if kind == "frame" and not self.show_frames.isChecked():
            return
        self._pending.append(text)

    def flush(self) -> None:
        if self._pending:
            self.out.appendPlainText("\n".join(self._pending))
            self._pending.clear()


# ---------------------------------------------------------------- pagine e finestra


class Pages:
    """Barra laterale (QListWidget) + QStackedWidget, con la stessa API minima di un QTabWidget."""

    def __init__(self, nav: QListWidget, stack: QStackedWidget, title: QLabel) -> None:
        self.nav, self.stack, self.title = nav, stack, title
        self._meta: list[tuple[str, str]] = []
        self._widgets: list[QWidget] = []
        nav.currentRowChanged.connect(self._show)

    def add(self, widget: QWidget, title: str, icon_kind: str, *, scroll: bool = True) -> None:
        self._widgets.append(widget)
        holder = widget
        if scroll:
            area = QScrollArea()
            area.setWidgetResizable(True)
            area.setFrameShape(QFrame.Shape.NoFrame)
            area.setWidget(widget)
            holder = area
        self.stack.addWidget(holder)
        self._meta.append((title, icon_kind))
        item = QListWidgetItem(icon(icon_kind, theme.color("text"), 20), title)
        item.setSizeHint(QSize(0, 36))
        self.nav.addItem(item)

    def retheme(self) -> None:
        for i, (title, kind) in enumerate(self._meta):
            self.nav.item(i).setIcon(icon(kind, theme.color("text"), 20))

    def index_of(self, widget: QWidget) -> int:
        return self._widgets.index(widget)

    def _show(self, i: int) -> None:
        if 0 <= i < len(self._meta):
            self.stack.setCurrentIndex(i)
            self.title.setText(self._meta[i][0])

    def count(self) -> int:
        return len(self._meta)

    def setCurrentIndex(self, i: int) -> None:
        self.nav.setCurrentRow(i)

    def currentIndex(self) -> int:
        return self.nav.currentRow()

    def tabText(self, i: int) -> str:
        return self._meta[i][0]


class MainWindow(QMainWindow):
    def __init__(self, backend: Backend, state: DeviceState | None = None, *, make_transport=None) -> None:
        super().__init__()
        self.backend = backend
        self.state = state or DeviceState()
        self.make_transport = make_transport
        self.setWindowTitle("b&me — cruscotto")
        self.resize(1360, 880)

        central = QWidget()
        root = QHBoxLayout(central)
        root.setContentsMargins(0, 0, 0, 0)
        root.setSpacing(0)
        side = QFrame()
        side.setObjectName("sidebar")
        side.setFixedWidth(230)
        sl = QVBoxLayout(side)
        sl.setContentsMargins(14, 18, 14, 14)
        sl.setSpacing(4)
        sl.addWidget(label("b&me", "brand"))
        sl.addWidget(label("Blue&Me per Panda 319 · ESP32", "brandSub"))
        sl.addSpacing(14)
        self.nav = QListWidget()
        self.nav.setObjectName("nav")
        self.nav.setIconSize(QSize(20, 20))
        sl.addWidget(self.nav, 1)
        self.side_led = Led("scollegato")
        sl.addWidget(self.side_led)
        root.addWidget(side)

        main = QWidget()
        main.setObjectName("page")
        ml = QVBoxLayout(main)
        ml.setContentsMargins(0, 0, 0, 0)
        ml.setSpacing(0)
        head = QHBoxLayout()
        head.setContentsMargins(24, 18, 24, 6)
        self.page_title = label("", "pageTitle")
        self.pill = label("", "pill")
        head.addWidget(self.page_title)
        head.addStretch(1)
        head.addWidget(self.pill)
        ml.addLayout(head)
        self.stack = QStackedWidget()
        ml.addWidget(self.stack, 1)
        root.addWidget(main, 1)
        self.setCentralWidget(central)

        self.tabs = Pages(self.nav, self.stack, self.page_title)
        self.overview = OverviewPage(self)
        self.player = PlayerPage(self)
        self.phone = PhonePage(self)
        self.audio = AudioPage(self)
        self.regs_page = RegistersPage(self)
        self.can_page = CanPage(self)
        self.traffic = TrafficPage(self)
        self.emu_page = EmuPage(self)
        self.car_page = CarPage(self)
        self.console = ConsolePage(self)
        self.tabs.add(self.overview, "Panoramica", "dashboard")
        self.tabs.add(self.player, "Bluetooth", "bluetooth")
        self.tabs.add(self.phone, "Telefono", "phone")
        self.tabs.add(self.audio, "Audio e codec", "speaker")
        self.tabs.add(self.regs_page, "Registri WM8960", "chip")
        self.tabs.add(self.can_page, "CAN", "can")
        self.tabs.add(self.traffic, "Traffico CAN", "table", scroll=False)
        self.tabs.add(self.emu_page, "Emulatore Blue&Me", "car")
        self.tabs.add(self.car_page, "Auto", "dashboard")
        self.tabs.add(self.console, "Console", "console", scroll=False)
        self.tabs.setCurrentIndex(0)
        self.refreshers = [self.overview, self.player, self.phone, self.audio, self.regs_page, self.can_page, self.emu_page, self.car_page]

        self.backend.event.connect(self.on_event)
        self._last_cmd_ts = 0.0
        self.timer = QTimer(self, interval=250)
        self.timer.timeout.connect(self.tick)
        self.timer.start()
        self.fast = QTimer(self, interval=100)
        self.fast.timeout.connect(self.console.flush)
        self.fast.start()
        self.refresh_all()

    # ------------------------------------------------------------ comandi e notifiche

    def send(self, command: str, *, quiet: bool = False) -> None:
        if self.backend.connection is None and not quiet:
            self.notify("nessuna scheda collegata")
            return
        self._last_cmd_ts = time.monotonic()
        if quiet:
            self.backend.client.send(command, quiet=True)
        else:
            self.backend.send(command)

    def notify(self, text: str, ms: int = 6000) -> None:
        self.statusBar().showMessage(text, ms)

    def show_page(self, widget: QWidget) -> None:
        self.tabs.setCurrentIndex(self.tabs.index_of(widget))

    def connect_to(self, port: str | None) -> None:
        """port=None: simulatore."""
        try:
            if port is None:
                from ..sim import SimTransport

                transport, name = SimTransport(), "simulatore"
            else:
                transport, name = tr.SerialTransport(port), port
        except Exception as e:
            self.notify(f"impossibile aprire {port}: {e}")
            return
        self.state.reset()
        self.backend.replace(transport, name, self.overview.period.currentData())
        self.notify(f"collegato a {name}")
        self.refresh_all()

    # ------------------------------------------------------------ eventi

    def on_event(self, ev) -> None:
        if isinstance(ev, (Json, Frame, Text)):
            self.state.apply(ev)
        if isinstance(ev, Json):
            if ev.type == "st":
                self.refresh_all()
            elif ev.type == "regs":
                self.regs_page.refresh()
            elif ev.type == "ids":
                self.traffic.refresh(force=True)
            elif ev.type == "hello":
                self.overview.refresh()
                self.send("codec regs", quiet=True)  # così la pagina dei registri è già piena
        elif isinstance(ev, Text):
            t = ev.text
            kind = "esp" if len(t) > 2 and t[0] in "IWEDV" and t[1] == " " and t[2] == "(" else "text"
            self.console.push(t, kind)
            # le risposte "#" ai comandi appena dati vanno anche nella barra di stato
            if t.startswith(("# ", "[bt]")) and time.monotonic() - self._last_cmd_ts < 1.5:
                self.notify(t.lstrip("# "))
            if ev.is_boot and self.state.boots > 1:
                self.notify("la scheda si è riavviata")
        elif isinstance(ev, Frame):
            if self.console.show_frames.isChecked():
                self.console.push(ev.candump(), "frame")
        elif isinstance(ev, Sent):
            self.console.push(f"> {ev.command}")
        elif isinstance(ev, SendError):
            self.notify(f"comando non inviato ({ev.command}): {ev.error}")
            self.console.push(f"! {ev.command}: {ev.error}")
        elif isinstance(ev, LinkEvent):
            self.state.link_up = ev.up
            self.refresh_header()
            self.overview.refresh()
            if not ev.up and ev.reason:
                self.notify(f"collegamento perso: {ev.reason}")

    def refresh_header(self) -> None:
        b = self.backend
        h = self.state.hello
        if b.connection is None:
            self.pill.setText("● scollegato")
            self.side_led.set("faint", "scollegato")
            return
        up = b.client.link_up
        fw = f" · fw {h.get('fw')}" if h else ""
        self.pill.setText(f"{'●' if up else '○'} {b.connection}{fw}")
        self.side_led.set("green" if up else "amber", b.connection if up else f"{b.connection}…")

    def refresh_all(self) -> None:
        self.refresh_header()
        for p in self.refreshers:
            p.refresh()

    def tick(self) -> None:
        self.player.tick()
        self.phone.tick()
        self.traffic.refresh()
        if self.car_page.isVisible():
            self.car_page.refresh()
        if self.traffic.isVisible() and self.traffic.source._value == "fw":
            self._fw_poll = getattr(self, "_fw_poll", 0) + 1
            if self._fw_poll % 8 == 0:  # ogni 2 s
                self.send("ids json", quiet=True)

    def retheme(self) -> None:
        self.tabs.retheme()
        self.player.retheme()
        self.update()

    def closeEvent(self, event) -> None:
        self.timer.stop()
        self.fast.stop()
        self.backend.close()
        super().closeEvent(event)
