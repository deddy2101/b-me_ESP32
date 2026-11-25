"""Tema della GUI: colori in un solo posto, chiaro e scuro, e il foglio di stile Qt che ne deriva.

I widget disegnati a mano leggono i colori con `color("nome")` al momento del paint, così un cambio
di tema (anche quello di sistema, a finestra aperta) li ridisegna giusti.
"""

import tempfile
from pathlib import Path

from PySide6.QtCore import QPointF, Qt
from PySide6.QtGui import QColor, QFont, QPainter, QPalette, QPen, QPixmap, QPolygonF
from PySide6.QtWidgets import QApplication

LIGHT = {
    "bg": "#f5f5f7",
    "sidebar": "#ebebef",
    "card": "#ffffff",
    "card_alt": "#f7f7f9",
    "border": "#e2e2e7",
    "text": "#1d1d1f",
    "muted": "#6e6e73",
    "faint": "#a1a1a6",
    "accent": "#0a84ff",
    "accent_hover": "#0071e3",
    "on_accent": "#ffffff",
    "hover": "#e4e4e9",
    "selected": "#dcdce3",
    "green": "#28a745",
    "amber": "#f29c0f",
    "red": "#ff3b30",
    "input": "#ffffff",
    "track": "#dedee3",
    "plot_line_1": "#0a84ff",
    "plot_line_2": "#f29c0f",
    "changed": "#ffe08a",      # byte CAN appena cambiato
    "changed_text": "#5a4300",
    "warn_bg": "#fff4e0",
}

DARK = {
    "bg": "#1b1b1d",
    "sidebar": "#222225",
    "card": "#2a2a2d",
    "card_alt": "#313135",
    "border": "#3a3a3e",
    "text": "#f5f5f7",
    "muted": "#a1a1a8",
    "faint": "#6c6c72",
    "accent": "#0a84ff",
    "accent_hover": "#409cff",
    "on_accent": "#ffffff",
    "hover": "#333337",
    "selected": "#3d3d42",
    "green": "#32d74b",
    "amber": "#ffb340",
    "red": "#ff453a",
    "input": "#1f1f22",
    "track": "#46464b",
    "plot_line_1": "#409cff",
    "plot_line_2": "#ffb340",
    "changed": "#6b5400",
    "changed_text": "#ffe9a8",
    "warn_bg": "#3a2e17",
}

_current = dict(LIGHT)
_dark = False


def color(name: str) -> QColor:
    return QColor(_current[name])


def hexcolor(name: str) -> str:
    return _current[name]


def is_dark() -> bool:
    return _dark


def system_is_dark(app: QApplication) -> bool:
    try:
        return app.styleHints().colorScheme() == Qt.ColorScheme.Dark
    except AttributeError:  # Qt < 6.5
        return app.palette().window().color().lightness() < 128


def _chevron(color_hex: str) -> str:
    """Freccia del menu a tendina come PNG (il foglio di stile accetta solo immagini)."""
    path = Path(tempfile.gettempdir()) / "bme-theme" / f"chevron-{color_hex.lstrip('#')}.png"
    if not path.exists():
        path.parent.mkdir(parents=True, exist_ok=True)
        pm = QPixmap(24, 24)
        pm.fill(Qt.GlobalColor.transparent)
        p = QPainter(pm)
        p.setRenderHint(QPainter.RenderHint.Antialiasing)
        p.setPen(QPen(QColor(color_hex), 2.6, Qt.PenStyle.SolidLine, Qt.PenCapStyle.RoundCap, Qt.PenJoinStyle.RoundJoin))
        p.drawPolyline(QPolygonF([QPointF(6, 9), QPointF(12, 15), QPointF(18, 9)]))
        p.end()
        pm.save(str(path))
    return path.as_posix()


def stylesheet() -> str:
    c = _current
    chevron = _chevron(c["muted"])
    return f"""
    QWidget {{ color: {c['text']}; font-size: 13px; }}
    QMainWindow, #page {{ background: {c['bg']}; }}
    QToolTip {{ background: {c['card']}; color: {c['text']}; border: 1px solid {c['border']}; padding: 4px 6px; }}

    /* barra laterale */
    #sidebar {{ background: {c['sidebar']}; border-right: 1px solid {c['border']}; }}
    #brand {{ font-size: 17px; font-weight: 700; }}
    #brandSub {{ color: {c['muted']}; font-size: 11px; }}
    QListWidget#nav {{ background: transparent; border: none; outline: none; }}
    QListWidget#nav::item {{ padding: 7px 8px; margin: 1px 0; border-radius: 8px; color: {c['text']}; }}
    QListWidget#nav::item:hover {{ background: {c['hover']}; }}
    QListWidget#nav::item:selected {{ background: {c['selected']}; color: {c['text']}; font-weight: 600; }}

    /* intestazione */
    #pageTitle {{ font-size: 22px; font-weight: 700; }}
    #pill {{ background: {c['card']}; border: 1px solid {c['border']}; border-radius: 13px; padding: 4px 12px; }}

    /* card */
    QFrame#card {{ background: {c['card']}; border: 1px solid {c['border']}; border-radius: 14px; }}
    QFrame#card QLabel {{ background: transparent; }}
    #cardTitle {{ font-size: 14px; font-weight: 700; }}
    #muted {{ color: {c['muted']}; }}
    #hint {{ color: {c['muted']}; font-size: 12px; }}
    #trackTitle {{ font-size: 24px; font-weight: 700; }}
    #trackArtist {{ font-size: 16px; }}
    #trackAlbum {{ color: {c['muted']}; font-size: 13px; }}
    #time {{ color: {c['muted']}; font-size: 11px; font-family: Menlo, "DejaVu Sans Mono", monospace; }}
    #bigValue {{ font-size: 20px; font-weight: 700; }}

    /* pulsanti */
    QPushButton {{ background: {c['card']}; border: 1px solid {c['border']}; border-radius: 8px; padding: 6px 14px; }}
    QPushButton:hover {{ background: {c['hover']}; }}
    QPushButton:pressed {{ background: {c['selected']}; }}
    QPushButton:disabled {{ color: {c['faint']}; background: {c['card_alt']}; }}
    QPushButton#primary {{ background: {c['accent']}; color: {c['on_accent']}; border: none; font-weight: 600; }}
    QPushButton#primary:hover {{ background: {c['accent_hover']}; }}
    QPushButton#primary:disabled {{ background: {c['track']}; color: {c['faint']}; }}
    QPushButton#danger {{ color: {c['red']}; }}
    QPushButton#recording {{ background: {c['red']}; color: white; border: none; font-weight: 600; }}
    QToolButton#transport {{ background: transparent; border: none; border-radius: 22px; }}
    QToolButton#transport:hover {{ background: {c['hover']}; }}
    QToolButton#playButton {{ background: {c['accent']}; border: none; border-radius: 30px; }}
    QToolButton#playButton:hover {{ background: {c['accent_hover']}; }}
    QToolButton#playButton:disabled, QToolButton#transport:disabled {{ background: transparent; }}

    /* campi */
    QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox {{ background: {c['input']}; border: 1px solid {c['border']};
                                      border-radius: 8px; padding: 5px 8px; selection-background-color: {c['accent']}; }}
    QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus {{ border: 1px solid {c['accent']}; }}
    QSpinBox::up-button, QSpinBox::down-button {{ width: 0px; border: none; }}
    QSpinBox::up-arrow, QSpinBox::down-arrow {{ width: 0px; height: 0px; }}
    QLineEdit#mono {{ font-family: Menlo, "DejaVu Sans Mono", monospace; }}
    QComboBox {{ padding-right: 26px; }}
    QComboBox::drop-down {{ border: none; background: transparent; width: 24px; }}
    QComboBox::down-arrow {{ image: url({chevron}); width: 12px; height: 12px; }}
    QComboBox QAbstractItemView {{ background: {c['card']}; border: 1px solid {c['border']};
                                   selection-background-color: {c['selected']}; selection-color: {c['text']}; }}
    QCheckBox {{ spacing: 8px; background: transparent; }}
    QCheckBox:disabled {{ color: {c['faint']}; }}

    /* slider sottili */
    QSlider::groove:horizontal {{ height: 4px; background: {c['track']}; border-radius: 2px; }}
    QSlider::sub-page:horizontal {{ background: {c['accent']}; border-radius: 2px; }}
    QSlider::sub-page:horizontal:disabled {{ background: {c['muted']}; }}
    QSlider::handle:horizontal {{ background: white; border: 1px solid {c['border']}; width: 14px; height: 14px;
                                  margin: -6px 0; border-radius: 7px; }}
    QSlider#progress::handle:horizontal {{ width: 0px; height: 0px; margin: 0; border: none; }}

    QProgressBar {{ background: {c['track']}; border: none; border-radius: 5px; height: 10px; text-align: center;
                    color: transparent; }}
    QProgressBar::chunk {{ background: {c['green']}; border-radius: 5px; }}

    QTableView, QTreeView {{ background: {c['input']}; border: 1px solid {c['border']}; border-radius: 10px;
                             gridline-color: {c['border']}; selection-background-color: {c['selected']};
                             selection-color: {c['text']}; alternate-background-color: {c['card_alt']};
                             font-family: Menlo, "DejaVu Sans Mono", monospace; font-size: 12px; }}
    QHeaderView::section {{ background: {c['card']}; color: {c['muted']}; border: none;
                            border-bottom: 1px solid {c['border']}; padding: 4px 6px; font-weight: 600; }}
    QTableCornerButton::section {{ background: {c['card']}; border: none; }}
    #warn {{ background: {c['warn_bg']}; border: 1px solid {c['amber']}; border-radius: 10px; padding: 8px 10px; }}
    #mono {{ font-family: Menlo, "DejaVu Sans Mono", monospace; }}
    #segment QPushButton {{ border-radius: 0; margin: 0; }}
    QPushButton:checked {{ background: {c['accent']}; color: {c['on_accent']}; border: 1px solid {c['accent']}; }}
    QListWidget#models {{ background: transparent; border: none; outline: none; }}
    QListWidget#models::item {{ border-radius: 10px; padding: 6px 4px; margin: 3px; color: {c['text']}; }}
    QListWidget#models::item:hover {{ background: {c['hover']}; }}
    QListWidget#models::item:selected {{ background: {c['selected']}; color: {c['text']};
                                         border: 1.5px solid {c['accent']}; }}
    QListWidget#phones {{ background: transparent; border: none; outline: none; }}
    QListWidget#phones::item {{ padding: 10px 8px; border-bottom: 1px solid {c['border']}; }}
    QListWidget#phones::item:selected {{ background: {c['selected']}; color: {c['text']}; border-radius: 8px; }}
    QPlainTextEdit {{ background: {c['input']}; border: 1px solid {c['border']}; border-radius: 10px; padding: 6px;
                      font-family: Menlo, "DejaVu Sans Mono", monospace; font-size: 12px; }}
    QStatusBar {{ background: {c['bg']}; color: {c['muted']}; }}
    QScrollBar:vertical {{ background: transparent; width: 10px; }}
    QScrollBar::handle:vertical {{ background: {c['track']}; border-radius: 4px; min-height: 30px; }}
    QScrollBar::add-line, QScrollBar::sub-line {{ height: 0; }}
    """


def apply(app: QApplication, dark: bool | None = None) -> None:
    """Applica il tema: `dark=None` segue il sistema."""
    global _current, _dark
    _dark = system_is_dark(app) if dark is None else dark
    _current = dict(DARK if _dark else LIGHT)

    pal = QPalette()
    pal.setColor(QPalette.ColorRole.Window, color("bg"))
    pal.setColor(QPalette.ColorRole.WindowText, color("text"))
    pal.setColor(QPalette.ColorRole.Base, color("input"))
    pal.setColor(QPalette.ColorRole.AlternateBase, color("card_alt"))
    pal.setColor(QPalette.ColorRole.Text, color("text"))
    pal.setColor(QPalette.ColorRole.Button, color("card"))
    pal.setColor(QPalette.ColorRole.ButtonText, color("text"))
    pal.setColor(QPalette.ColorRole.Highlight, color("accent"))
    pal.setColor(QPalette.ColorRole.HighlightedText, color("on_accent"))
    pal.setColor(QPalette.ColorRole.PlaceholderText, color("faint"))
    pal.setColor(QPalette.ColorGroup.Disabled, QPalette.ColorRole.Text, color("faint"))
    pal.setColor(QPalette.ColorGroup.Disabled, QPalette.ColorRole.WindowText, color("faint"))
    pal.setColor(QPalette.ColorGroup.Disabled, QPalette.ColorRole.ButtonText, color("faint"))
    app.setPalette(pal)

    font = QFont(app.font())
    font.setPointSizeF(max(font.pointSizeF(), 10.0))
    app.setFont(font)
    app.setStyleSheet(stylesheet())
