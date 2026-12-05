"""Widget disegnati a mano: icone, interruttore, card, misuratore di livello, LED, riquadri numerici.

Switch, card, label e il sistema delle icone vengono da dummyEarPods (host/dep/gui/widgets.py).
"""

from functools import lru_cache

from PySide6.QtCore import QEasingCurve, QPointF, QRectF, QSize, Qt, QVariantAnimation, Signal
from PySide6.QtGui import QColor, QFont, QIcon, QPainter, QPainterPath, QPen, QPixmap, QPolygonF
from PySide6.QtWidgets import (QCheckBox, QFrame, QHBoxLayout, QLabel, QPushButton, QSizePolicy, QVBoxLayout,
                               QWidget)

from . import theme

# ---------------------------------------------------------------- icone vettoriali (griglia 24×24)


def _poly(points) -> QPolygonF:
    return QPolygonF([QPointF(x, y) for x, y in points])


def _draw_icon(p: QPainter, kind: str, c: QColor) -> None:
    pen = QPen(c, 2.0, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap, Qt.PenJoinStyle.RoundJoin)
    p.setPen(pen)
    p.setBrush(Qt.BrushStyle.NoBrush)
    if kind == "dashboard":
        for x, y in ((3.5, 3.5), (13, 3.5), (3.5, 13), (13, 13)):
            p.drawRoundedRect(QRectF(x, y, 7.5, 7.5), 2, 2)
    elif kind == "bluetooth":
        p.drawPolyline(_poly([(7, 7.5), (16.5, 16), (12, 20.5), (12, 3.5), (16.5, 8), (7, 16.5)]))
    elif kind == "player":
        p.setBrush(c)
        p.drawEllipse(QPointF(7, 17.5), 3, 2.6)
        p.drawEllipse(QPointF(17, 15.5), 3, 2.6)
        p.setBrush(Qt.BrushStyle.NoBrush)
        p.drawLine(QPointF(9.8, 17), QPointF(9.8, 6.5))
        p.drawLine(QPointF(19.8, 15), QPointF(19.8, 4.5))
        p.setPen(QPen(c, 3.0, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap))
        p.drawLine(QPointF(9.8, 6.5), QPointF(19.8, 4.5))
    elif kind == "audio":
        p.setPen(QPen(c, 2.4, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap))
        for x, h in ((4, 5), (8, 11), (12, 17), (16, 11), (20, 6)):
            p.drawLine(QPointF(x, 12 - h / 2), QPointF(x, 12 + h / 2))
    elif kind == "chip":
        p.drawRoundedRect(QRectF(6, 6, 12, 12), 2, 2)
        for t in (9, 12, 15):
            p.drawLine(QPointF(t, 2.5), QPointF(t, 6))
            p.drawLine(QPointF(t, 18), QPointF(t, 21.5))
            p.drawLine(QPointF(2.5, t), QPointF(6, t))
            p.drawLine(QPointF(18, t), QPointF(21.5, t))
    elif kind == "can":
        p.drawLine(QPointF(2.5, 9), QPointF(21.5, 9))
        p.drawLine(QPointF(2.5, 15), QPointF(21.5, 15))
        p.setBrush(c)
        for x in (6, 12, 18):
            p.drawEllipse(QPointF(x, 9 if x != 12 else 15), 2, 2)
    elif kind == "table":
        p.drawRoundedRect(QRectF(3.5, 4.5, 17, 15), 2, 2)
        p.drawLine(QPointF(3.5, 9.5), QPointF(20.5, 9.5))
        p.drawLine(QPointF(3.5, 14.5), QPointF(20.5, 14.5))
        p.drawLine(QPointF(10, 4.5), QPointF(10, 19.5))
    elif kind == "car":
        path = QPainterPath()
        path.moveTo(3, 15)
        path.lineTo(5.5, 9)
        path.quadTo(6.5, 7, 9, 7)
        path.lineTo(15, 7)
        path.quadTo(17.5, 7, 18.5, 9)
        path.lineTo(21, 15)
        path.lineTo(21, 18)
        path.lineTo(3, 18)
        path.closeSubpath()
        p.drawPath(path)
        p.drawLine(QPointF(5, 12.5), QPointF(19, 12.5))
        p.setBrush(c)
        p.drawEllipse(QPointF(7.5, 18.5), 1.8, 1.8)
        p.drawEllipse(QPointF(16.5, 18.5), 1.8, 1.8)
    elif kind == "console":
        p.drawRoundedRect(QRectF(3, 4.5, 18, 15), 2.5, 2.5)
        p.drawPolyline(_poly([(7, 9.5), (10, 12), (7, 14.5)]))
        p.drawLine(QPointF(12, 15), QPointF(16.5, 15))
    elif kind == "log":
        for y, x2 in ((7, 19.5), (12, 19.5), (17, 14)):
            p.drawLine(QPointF(4.5, y), QPointF(x2, y))
    elif kind == "speaker":
        p.setBrush(c)
        p.setPen(Qt.PenStyle.NoPen)
        p.drawPolygon(_poly([(3, 9.5), (7, 9.5), (12, 5), (12, 19), (7, 14.5), (3, 14.5)]))
        p.setPen(pen)
        p.setBrush(Qt.BrushStyle.NoBrush)
        p.drawArc(QRectF(10, 8.5, 6, 7), -60 * 16, 120 * 16)
        p.drawArc(QRectF(10, 5, 11, 14), -60 * 16, 120 * 16)
    elif kind == "wave":
        path = QPainterPath()
        path.moveTo(2.5, 12)
        path.cubicTo(5, 2, 7, 2, 9.5, 12)
        path.cubicTo(12, 22, 14, 22, 16.5, 12)
        path.cubicTo(18, 6, 20, 6, 21.5, 9)
        p.drawPath(path)
    elif kind == "plug":
        p.drawLine(QPointF(9, 3), QPointF(9, 7.5))
        p.drawLine(QPointF(15, 3), QPointF(15, 7.5))
        path = QPainterPath()
        path.moveTo(6, 7.5)
        path.lineTo(18, 7.5)
        path.lineTo(18, 11)
        path.quadTo(18, 16, 12, 16)
        path.quadTo(6, 16, 6, 11)
        path.closeSubpath()
        p.drawPath(path)
        p.drawLine(QPointF(12, 16), QPointF(12, 21))
    elif kind == "reset":
        p.drawArc(QRectF(4.5, 4.5, 15, 15), 60 * 16, 290 * 16)
        p.setBrush(c)
        p.drawPolygon(_poly([(15.5, 2.5), (19.5, 6.5), (14, 8)]))
    elif kind in ("prev", "next"):
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(c)
        tris = [[(12, 12), (20, 6.5), (20, 17.5)], [(4, 12), (12, 6.5), (12, 17.5)]]
        for tri in tris:
            if kind == "next":
                tri = [(24 - x, y) for x, y in tri]
            p.drawPolygon(_poly(tri))
        x = 3 if kind == "prev" else 19
        p.drawRoundedRect(QRectF(x, 6.5, 2, 11), 0.8, 0.8)
    elif kind in ("rew", "ffwd"):
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(c)
        tris = [[(12, 12), (21, 6), (21, 18)], [(3, 12), (12, 6), (12, 18)]]
        for tri in tris:
            if kind == "ffwd":
                tri = [(24 - x, y) for x, y in tri]
            p.drawPolygon(_poly(tri))
    elif kind == "play":
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(c)
        p.drawPolygon(_poly([(8, 4.5), (8, 19.5), (20, 12)]))
    elif kind == "pause":
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(c)
        p.drawRoundedRect(QRectF(6.5, 5, 4, 14), 1.2, 1.2)
        p.drawRoundedRect(QRectF(13.5, 5, 4, 14), 1.2, 1.2)
    elif kind == "stop":
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(c)
        p.drawRoundedRect(QRectF(6, 6, 12, 12), 2, 2)
    elif kind == "phone":
        # cornetta
        path = QPainterPath()
        path.moveTo(5, 4)
        path.lineTo(9, 3.5)
        path.lineTo(10.5, 8.5)
        path.lineTo(8, 10)
        path.cubicTo(9.2, 12.8, 11.2, 14.8, 14, 16)
        path.lineTo(15.5, 13.5)
        path.lineTo(20.5, 15)
        path.lineTo(20, 19)
        path.cubicTo(11, 19.5, 4.5, 13, 5, 4)
        p.drawPath(path)
    elif kind in ("vol_low", "vol_high"):
        p.setBrush(c)
        p.setPen(Qt.PenStyle.NoPen)
        p.drawPolygon(_poly([(3, 9.5), (7, 9.5), (12, 5), (12, 19), (7, 14.5), (3, 14.5)]))
        p.setPen(pen)
        p.setBrush(Qt.BrushStyle.NoBrush)
        if kind == "vol_low":
            p.drawLine(QPointF(15, 12), QPointF(20, 12))
        else:
            p.drawLine(QPointF(15, 12), QPointF(21, 12))
            p.drawLine(QPointF(18, 9), QPointF(18, 15))


def icon(kind: str, color: QColor | str | None = None, size: int = 24) -> QIcon:
    c = QColor(color) if color is not None else theme.color("text")
    return _icon(kind, c.name(QColor.NameFormat.HexArgb), size)


@lru_cache(maxsize=256)
def _icon(kind: str, color_hex: str, size: int) -> QIcon:
    c = QColor(color_hex)
    pm = QPixmap(size * 2, size * 2)
    pm.setDevicePixelRatio(2)
    pm.fill(Qt.GlobalColor.transparent)
    p = QPainter(pm)
    p.setRenderHint(QPainter.RenderHint.Antialiasing)
    p.scale(size / 24, size / 24)
    _draw_icon(p, kind, c)
    p.end()
    return QIcon(pm)


# ---------------------------------------------------------------- interruttore


class Switch(QCheckBox):
    """Interruttore a pillola (stile macOS). È una QCheckBox: stessa API (isChecked, toggled, toggle…)."""

    TRACK_W, TRACK_H = 36, 20

    def __init__(self, text: str = "") -> None:
        super().__init__(text)
        self.setCursor(Qt.CursorShape.PointingHandCursor)
        self._pos = 0.0
        self._anim = QVariantAnimation(self, duration=140, easingCurve=QEasingCurve.Type.OutCubic)
        self._anim.valueChanged.connect(self._on_anim)
        self.toggled.connect(self._animate)

    def _animate(self, on: bool) -> None:
        self._anim.stop()
        self._anim.setStartValue(self._knob())
        self._anim.setEndValue(1.0 if on else 0.0)
        self._anim.start()

    def _on_anim(self, value) -> None:
        self._pos = float(value)
        self.update()

    def _knob(self) -> float:
        if self._anim.state() == QVariantAnimation.State.Running:
            return self._pos
        return 1.0 if self.isChecked() else 0.0

    def set_state(self, on: bool) -> None:
        """Aggiorna da programma senza emettere toggled (stato confermato dalla scheda)."""
        if self.isChecked() != on:
            self.blockSignals(True)
            self.setChecked(on)
            self.blockSignals(False)
            self._anim.stop()
            self.update()

    def sizeHint(self) -> QSize:
        fm = self.fontMetrics()
        text_w = fm.horizontalAdvance(self.text()) + 10 if self.text() else 0
        return QSize(self.TRACK_W + text_w + 2, max(self.TRACK_H, fm.height()) + 6)

    def minimumSizeHint(self) -> QSize:
        return self.sizeHint()

    def hitButton(self, pos) -> bool:
        return self.rect().contains(pos)

    def paintEvent(self, event) -> None:
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        enabled = self.isEnabled()
        y = (self.height() - self.TRACK_H) / 2
        track = QRectF(1, y, self.TRACK_W, self.TRACK_H)
        k = self._knob()
        off, on = theme.color("track"), theme.color("accent")
        col = QColor.fromRgbF(off.redF() + (on.redF() - off.redF()) * k, off.greenF() + (on.greenF() - off.greenF()) * k,
                              off.blueF() + (on.blueF() - off.blueF()) * k)
        if not enabled:
            col.setAlphaF(0.45)
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(col)
        p.drawRoundedRect(track, self.TRACK_H / 2, self.TRACK_H / 2)
        d = self.TRACK_H - 4
        x = track.x() + 2 + (self.TRACK_W - 4 - d) * k
        p.setBrush(QColor(0, 0, 0, 40))
        p.drawEllipse(QRectF(x, y + 2.6, d, d))
        knob = QColor("white")
        if not enabled:
            knob.setAlphaF(0.8)
        p.setBrush(knob)
        p.drawEllipse(QRectF(x, y + 2, d, d))
        if self.text():
            p.setPen(theme.color("text") if enabled else theme.color("faint"))
            p.setFont(self.font())
            p.drawText(QRectF(track.right() + 10, 0, self.width() - track.right() - 10, self.height()),
                       Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignLeft, self.text())
        p.end()


# ---------------------------------------------------------------- card e testo


def card(title: str | None = None, *, spacing: int = 10) -> tuple[QFrame, QVBoxLayout]:
    frame = QFrame()
    frame.setObjectName("card")
    lay = QVBoxLayout(frame)
    lay.setContentsMargins(18, 16, 18, 16)
    lay.setSpacing(spacing)
    if title:
        t = QLabel(title)
        t.setObjectName("cardTitle")
        lay.addWidget(t)
    return frame, lay


def label(text: str = "", name: str | None = None, *, wrap: bool = False) -> QLabel:
    lbl = QLabel(text)
    if name:
        lbl.setObjectName(name)
    lbl.setWordWrap(wrap)
    return lbl


# ---------------------------------------------------------------- LED di stato


class Led(QWidget):
    """Pallino colorato con testo: "green", "amber", "red", "faint" (spento)."""

    def __init__(self, text: str = "", state: str = "faint") -> None:
        super().__init__()
        self._text = text
        self._state = state
        self.setSizePolicy(QSizePolicy.Policy.Preferred, QSizePolicy.Policy.Fixed)

    def set(self, state: str, text: str | None = None) -> None:
        if text is not None:
            self._text = text
        self._state = state
        self.updateGeometry()
        self.update()

    def sizeHint(self) -> QSize:
        fm = self.fontMetrics()
        return QSize(18 + fm.horizontalAdvance(self._text), max(16, fm.height()) + 4)

    def paintEvent(self, event) -> None:
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        c = theme.color(self._state)
        h = self.height()
        p.setPen(Qt.PenStyle.NoPen)
        glow = QColor(c)
        glow.setAlphaF(0.25)
        p.setBrush(glow)
        p.drawEllipse(QPointF(7, h / 2), 6, 6)
        p.setBrush(c)
        p.drawEllipse(QPointF(7, h / 2), 4, 4)
        p.setPen(theme.color("text"))
        p.drawText(QRectF(18, 0, self.width() - 18, h), Qt.AlignmentFlag.AlignVCenter, self._text)
        p.end()


# ---------------------------------------------------------------- misuratore di livello


class LevelMeter(QWidget):
    """Barra orizzontale in dBFS (da -60 a 0) con picco trattenuto: verde, giallo sopra -12, rosso sopra -3."""

    FLOOR = -60.0

    def __init__(self, name: str = "") -> None:
        super().__init__()
        self._name = name
        self._db = -90.0
        self._hold = -90.0
        self._hold_age = 0
        self.setMinimumHeight(22)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Fixed)

    def set_level(self, db: float) -> None:
        # discesa morbida, salita immediata
        self._db = db if db > self._db else max(db, self._db - 3.0)
        if db >= self._hold:
            self._hold = db
            self._hold_age = 0
        else:
            self._hold_age += 1
            if self._hold_age > 8:
                self._hold = max(db, self._hold - 1.5)
        self.update()

    def _x(self, db: float, w: float) -> float:
        return max(0.0, min(1.0, (db - self.FLOOR) / -self.FLOOR)) * w

    def paintEvent(self, event) -> None:
        p = QPainter(self)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        label_w = 18 if self._name else 0
        h = self.height()
        bar = QRectF(label_w, h / 2 - 5, self.width() - label_w - 96, 10)
        if self._name:
            p.setPen(theme.color("muted"))
            p.drawText(QRectF(0, 0, label_w, h), Qt.AlignmentFlag.AlignVCenter, self._name)
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(theme.color("track"))
        p.drawRoundedRect(bar, 5, 5)
        w = self._x(self._db, bar.width())
        if w > 0:
            col = theme.color("green") if self._db < -12 else theme.color("amber") if self._db < -3 else theme.color("red")
            p.setBrush(col)
            p.drawRoundedRect(QRectF(bar.x(), bar.y(), max(w, 10), bar.height()), 5, 5)
        if self._hold > self.FLOOR:
            x = bar.x() + self._x(self._hold, bar.width())
            p.setBrush(theme.color("text"))
            p.drawRect(QRectF(x - 1, bar.y() - 2, 2, bar.height() + 4))
        # tacche a -48 -36 -24 -12 -6 -3
        p.setPen(QPen(theme.color("bg"), 1))
        for t in (-48, -36, -24, -12, -6, -3):
            x = bar.x() + self._x(t, bar.width())
            p.drawLine(QPointF(x, bar.y() + 1), QPointF(x, bar.bottom() - 1))
        p.setPen(theme.color("text") if self._hold > -90 else theme.color("faint"))
        f = QFont(self.font())
        f.setFamily("monospace")
        p.setFont(f)
        txt = f"{self._hold:5.1f} dBFS" if self._hold > -90 else "   — dBFS"
        p.drawText(QRectF(bar.right() + 8, 0, 92, h), Qt.AlignmentFlag.AlignVCenter, txt)
        p.end()


# ---------------------------------------------------------------- riquadro numerico


class StatTile(QFrame):
    """Riquadro con titolo, valore grande e dettaglio sotto."""

    def __init__(self, title: str) -> None:
        super().__init__()
        self.setObjectName("card")
        lay = QVBoxLayout(self)
        lay.setContentsMargins(14, 12, 14, 12)
        lay.setSpacing(2)
        self._title = label(title, "muted")
        self._value = label("—", "bigValue")
        self._detail = label("", "hint", wrap=True)
        lay.addWidget(self._title)
        lay.addWidget(self._value)
        lay.addWidget(self._detail)

    def set(self, value: str, detail: str = "") -> None:
        self._value.setText(value)
        self._detail.setText(detail)


# ---------------------------------------------------------------- pulsanti a segmenti


class Segmented(QWidget):
    """Gruppo di pulsanti esclusivi; `chosen(valore)` quando l'utente ne sceglie uno."""

    chosen = Signal(str)

    def __init__(self, options: list[tuple[str, str]]) -> None:
        super().__init__()
        self.setObjectName("segment")
        lay = QHBoxLayout(self)
        lay.setContentsMargins(0, 0, 0, 0)
        lay.setSpacing(4)
        self.buttons: dict[str, QPushButton] = {}
        for value, text in options:
            b = QPushButton(text)
            b.setCheckable(True)
            b.setCursor(Qt.CursorShape.PointingHandCursor)
            b.clicked.connect(lambda _=False, v=value: self._click(v))
            lay.addWidget(b)
            self.buttons[value] = b
        lay.addStretch(1)
        self._value: str | None = None

    def _click(self, value: str) -> None:
        self.set_value(self._value)  # torna allo stato confermato finché la scheda non risponde
        self.chosen.emit(value)

    def set_value(self, value: str | None) -> None:
        self._value = value
        for v, b in self.buttons.items():
            b.setChecked(v == value)
