#!/usr/bin/env python3
"""Genera lo schema KiCad 9 dell'interfaccia b&me (ESP32 + TJA1055 + WM8960).

Tutte le connessioni di segnale sono fili veri (niente net label); per le alimentazioni si
usano i simboli di potenza (GND, +5V, +3V3).

    python3 hardware/scripts/gen_schematic.py
    -> hardware/bme-interface/{bme-interface.kicad_sch, bme.kicad_sym, sym-lib-table, .kicad_pro}

ATTENZIONE: rigenerare sovrascrive le modifiche fatte a mano in KiCad.
Lo script verifica da solo le connessioni (vedi check_netlist() in fondo, lanciato con --check).
"""
import json
import os
import re
import subprocess
import glob
import shutil
import sys
import uuid as uuidlib

G = 2.54
# Librerie e kicad-cli: installazione di sistema oppure flatpak (org.kicad.KiCad)
STDLIB = next((d for d in ["/usr/share/kicad/symbols"] + sorted(glob.glob(os.path.expanduser(
    "~/.local/share/flatpak/runtime/org.kicad.KiCad.Library.Symbols/*/stable/*/files/symbols")))
    if os.path.isdir(d)), "/usr/share/kicad/symbols")
KICAD_CLI = ["kicad-cli"] if shutil.which("kicad-cli") else ["flatpak", "run", "--command=kicad-cli", "org.kicad.KiCad"]
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "bme-interface")
NAME = "bme-interface"

_uid_n = 0


def uid():
    # UUID deterministici: rigenerando lo stesso schema il diff resta pulito
    global _uid_n
    _uid_n += 1
    return str(uuidlib.uuid5(uuidlib.NAMESPACE_URL, "bme-%d" % _uid_n))


def mm(v):
    return round(v * G, 4)


def fmt(v):
    s = ("%.4f" % v).rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


# ---------------------------------------------------------------- simboli di libreria standard

def extract_block(text, start):
    d = 0
    j = start
    while True:
        c = text[j]
        if c == '"':
            j += 1
            while text[j] != '"':
                if text[j] == "\\":
                    j += 1
                j += 1
        elif c == "(":
            d += 1
        elif c == ")":
            d -= 1
            if d == 0:
                return text[start:j + 1]
        j += 1


def std_symbol(lib, name):
    text = open(os.path.join(STDLIB, lib + ".kicad_sym")).read()
    i = text.find('(symbol "%s"' % name)
    assert i >= 0, (lib, name)
    block = extract_block(text, i)
    assert "(extends" not in block
    pins = {}
    for m in re.finditer(r'\(pin (\w+) \w+\s*\(at ([-\d.]+) ([-\d.]+) (\d+)\).*?\(number "([^"]*)"', block, re.S):
        pins[m.group(5)] = (float(m.group(2)), float(m.group(3)))
    embedded = block.replace('(symbol "%s"' % name, '(symbol "%s:%s"' % (lib, name), 1)
    return embedded, pins


# ---------------------------------------------------------------- simboli di progetto (bme.kicad_sym)

class CustomSym:
    """Rettangolo con pin. Coordinate in unità di griglia (2,54 mm), y verso l'alto come in libreria."""

    def __init__(self, name, value, ref, body, footprint="", datasheet="", description=""):
        self.name, self.value, self.ref = name, value, ref
        self.body = body  # (x1, y1, x2, y2) in griglia
        self.footprint, self.datasheet, self.description = footprint, datasheet, description
        self.pins = []    # (num, name, type, side, x, y)

    def pin(self, num, name, ptype, side, pos):
        # side: L R T B ; pos = coordinata lungo il lato (y per L/R, x per T/B), in griglia
        x1, y1, x2, y2 = self.body
        if side == "L":
            x, y, ang = x1 - 1, pos, 0
        elif side == "R":
            x, y, ang = x2 + 1, pos, 180
        elif side == "T":
            x, y, ang = pos, y2 + 1, 270
        else:
            x, y, ang = pos, y1 - 1, 90
        self.pins.append((num, name, ptype, ang, x, y))

    def pin_xy(self):
        return {p[0]: (mm(p[4]), mm(p[5])) for p in self.pins}

    def sexpr(self, prefix=""):
        x1, y1, x2, y2 = self.body
        f = "(effects (font (size 1.27 1.27)))"
        out = ['(symbol "%s%s"' % (prefix, self.name),
               '(pin_names (offset 1.016)) (exclude_from_sim no) (in_bom yes) (on_board yes)',
               '(property "Reference" "%s" (at %s %s 0) %s)' % (self.ref, fmt(mm(x1)), fmt(mm(y2) + 1.27),
                                                                '(effects (font (size 1.27 1.27)) (justify left bottom))'),
               '(property "Value" "%s" (at %s %s 0) %s)' % (self.value, fmt(mm(x1)), fmt(mm(y1) - 1.27),
                                                            '(effects (font (size 1.27 1.27)) (justify left top))'),
               '(property "Footprint" "%s" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))' % self.footprint,
               '(property "Datasheet" "%s" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))' % self.datasheet,
               '(property "Description" "%s" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))' % self.description,
               '(symbol "%s_0_1" (rectangle (start %s %s) (end %s %s) (stroke (width 0.254) (type default)) (fill (type background))))'
               % (self.name, fmt(mm(x1)), fmt(mm(y2)), fmt(mm(x2)), fmt(mm(y1))),
               '(symbol "%s_1_1"' % self.name]
        for num, name, ptype, ang, x, y in self.pins:
            out.append('(pin %s line (at %s %s %d) (length 2.54) (name "%s" %s) (number "%s" %s))'
                       % (ptype, fmt(mm(x)), fmt(mm(y)), ang, name, f, num, f))
        out.append(')')
        out.append('(embedded_fonts no))')
        return "\n".join(out)


def make_custom():
    syms = {}

    # ESP32 DevKit v1 (DOIT, 30 pin). Numeri = posizione fisica: 1-15 lato sinistro dall'alto
    # (EN ... VIN), 16-30 lato destro dall'alto (D23 ... 3V3). Alimentazioni disegnate sopra/sotto.
    s = CustomSym("ESP32_DevKit_V1", "ESP32 DevKit V1 (30 pin)", "U", (-5, -7, 5, 7),
                  "", "", "ESP32-WROOM-32 DevKit V1 DOIT 30 pin")
    left = ["EN", "VP/IO36", "VN/IO39", "IO34", "IO35", "IO32", "IO33", "IO25", "IO26", "IO27", "IO14", "IO12", "IO13"]
    right = ["IO23", "IO22", "TX0/IO1", "RX0/IO3", "IO21", "IO19", "IO18", "IO5", "IO17", "IO16", "IO4", "IO2", "IO15"]
    for i, n in enumerate(left):
        s.pin(str(1 + i), n, "bidirectional", "L", 6 - i)
    for i, n in enumerate(right):
        s.pin(str(16 + i), n, "bidirectional", "R", 6 - i)
    s.pin("15", "VIN", "power_out", "T", -1)
    s.pin("30", "3V3", "power_out", "T", 1)
    s.pin("14", "GND", "power_out", "B", -1)
    s.pin("29", "GND", "passive", "B", 1)
    syms["esp"] = s

    # TJA1055T/3 (SO14) — pinout da datasheet NXP rev.5, Fig 2 / Tabella 3
    s = CustomSym("TJA1055T3", "TJA1055T/3", "U", (-3, -6, 3, 7), "Package_SO:SOIC-14_3.9x8.7mm_P1.27mm",
                  "https://www.nxp.com/docs/en/data-sheet/TJA1055.pdf",
                  "CAN fault-tolerant low-speed, I/O 3 V (RXD ed ERR open-drain)")
    s.pin("4", "~{ERR}", "open_collector", "R", 3)
    s.pin("3", "RXD", "open_collector", "R", 2)
    s.pin("6", "EN", "input", "R", 1)
    s.pin("5", "~{STB}", "input", "R", 0)
    s.pin("2", "TXD", "input", "R", -3)
    s.pin("1", "INH", "output", "R", -5)
    s.pin("8", "RTH", "passive", "L", 4)
    s.pin("11", "CANH", "bidirectional", "L", 1)
    s.pin("12", "CANL", "bidirectional", "L", -1)
    s.pin("9", "RTL", "passive", "L", -4)
    s.pin("14", "BAT", "passive", "T", -2)
    s.pin("7", "~{WAKE}", "input", "T", 0)
    s.pin("10", "VCC", "power_in", "T", 2)
    s.pin("13", "GND", "power_in", "B", 0)
    syms["tja"] = s

    # Presa OBD-II (lato auto: questo è il connettore maschio del cavo)
    s = CustomSym("OBD2_Male", "OBD-II maschio", "J", (-4, -9, 0, 8), "", "", "Connettore OBD-II 16 pin")
    obd = {1: "B-CAN", 4: "GND", 5: "GND", 6: "C-CAN_H", 9: "B-CAN", 14: "C-CAN_L", 16: "+12V", 7: "K-LINE"}
    for k in range(1, 17):
        s.pin(str(k), obd.get(k, "NC"), "passive", "R", 8 - k)
    syms["obd"] = s

    # SparkFun Audio Codec Breakout WM8960 (BOB-21250) — nomi dalla hookup guide SparkFun.
    # I numeri non sono fisici: la scheda ha due file di pin con le serigrafie.
    s = CustomSym("WM8960_Breakout", "WM8960 breakout (SparkFun BOB-21250)", "U", (-5, -12, 5, 9), "",
                  "https://learn.sparkfun.com/tutorials/audio-codec-breakout---wm8960-hookup-guide",
                  "Codec audio WM8960, oscillatore 24 MHz a bordo, I2C 0x1A")
    n = iter(range(1, 40))
    s.pin(str(next(n)), "DDAT", "input", "L", 6)
    s.pin(str(next(n)), "SCL", "input", "L", 5)
    s.pin(str(next(n)), "SDA", "bidirectional", "L", 2)
    s.pin(str(next(n)), "DLRC", "input", "L", 1)
    s.pin(str(next(n)), "BCLK", "input", "L", 0)
    s.pin(str(next(n)), "ALRC", "bidirectional", "L", -2)
    s.pin(str(next(n)), "ADAT", "output", "L", -4)
    s.pin(str(next(n)), "MICB", "passive", "R", 6)
    s.pin(str(next(n)), "LIN1", "passive", "R", 4)
    s.pin(str(next(n)), "LIN2", "passive", "R", 3)
    s.pin(str(next(n)), "LIN3", "passive", "R", 2)
    s.pin(str(next(n)), "RIN1", "passive", "R", 1)
    s.pin(str(next(n)), "RIN2", "passive", "R", 0)
    s.pin(str(next(n)), "RIN3", "passive", "R", -1)
    s.pin(str(next(n)), "HPL", "passive", "R", -3)
    s.pin(str(next(n)), "HPR", "passive", "R", -4)
    s.pin(str(next(n)), "OUT3", "passive", "R", -5)
    s.pin(str(next(n)), "SL+", "passive", "R", -8)
    s.pin(str(next(n)), "SL-", "passive", "R", -9)
    s.pin(str(next(n)), "SR+", "passive", "R", -10)
    s.pin(str(next(n)), "SR-", "passive", "R", -11)
    s.pin(str(next(n)), "VIN", "power_in", "T", -4)
    s.pin(str(next(n)), "3V3", "power_in", "T", -2)
    s.pin(str(next(n)), "SPKVDD", "passive", "T", 0)
    s.pin(str(next(n)), "AVDD", "passive", "T", 2)
    s.pin(str(next(n)), "EN", "passive", "T", 4)
    s.pin(str(next(n)), "GND", "power_in", "B", 0)
    syms["wm"] = s

    # Modulo buck LM2596 già pronto: ON/OFF è il pin 5 del chip, che sul modulo va staccato da
    # massa (di serie è a GND = sempre acceso). IN- e OUT- sono la stessa massa.
    s = CustomSym("LM2596_Module", "Modulo LM2596 (5 V)", "A", (-4, -3, 4, 3), "",
                  "https://www.ti.com/lit/ds/symlink/lm2596.pdf",
                  "Modulo buck LM2596 con ON/OFF (pin 5) portato fuori; uscita regolata a 5 V")
    s.pin("1", "IN+", "passive", "L", 1)
    s.pin("5", "ON/OFF", "input", "L", -2)
    s.pin("2", "IN-", "power_in", "B", 1)
    s.pin("4", "OUT-", "passive", "B", 3)
    s.pin("3", "OUT+", "passive", "R", 1)
    syms["buck"] = s
    return syms


# ---------------------------------------------------------------- schema

class Sch:
    def __init__(self):
        self.root = uid()
        self.libs = {}      # lib_id -> (sexpr, pins in mm, y-up)
        self.items = []
        self.wires = []     # segmenti ((x1,y1),(x2,y2)) in mm
        self.points = []    # punti di connessione dei pin (mm), per le giunzioni
        self.nc = []
        self.refs = {}
        self.pin_pos = {}   # (ref, pin) -> (x, y)

    def add_lib(self, lib_id, sexpr, pins):
        self.libs[lib_id] = (sexpr, pins)

    def place(self, lib_id, ref, value, at, rot=0, mirror=None, ref_pos=None, val_pos=None, hide_val=False,
              footprint="", just="left"):
        """at in griglia. rot 0/90/180/270 antiorario. Ritorna {pin: (x,y) mm schema}."""
        sexpr, pins = self.libs[lib_id]
        X, Y = mm(at[0]), mm(at[1])
        out = {}
        for num, (px, py) in pins.items():
            if mirror == "y":
                px = -px
            for _ in range(rot // 90):
                px, py = -py, px
            pos = (round(X + px, 4), round(Y - py, 4))
            out[num] = pos
            self.points.append(pos)
            self.pin_pos[(ref, num)] = pos
        is_power = ref.startswith("#")
        rp = ref_pos or (X + 2.54, Y - 1.27)
        vp = val_pos or (X + 2.54, Y + 1.27)
        hide_ref = is_power
        eff = lambda hide, j=just: '(effects (font (size 1.27 1.27)) (justify %s)%s)' % (j, " (hide yes)" if hide else "")
        fang = rot % 180  # KiCad somma la rotazione del simbolo: così il testo resta orizzontale
        pin_lines = "".join('(pin "%s" (uuid "%s"))' % (n, uid()) for n in pins)
        mir = " (mirror %s)" % mirror if mirror else ""
        self.items.append(
            '(symbol (lib_id "%s") (at %s %s %d)%s (unit 1) (exclude_from_sim no) (in_bom %s) (on_board %s) (dnp no) (uuid "%s")\n'
            '  (property "Reference" "%s" (at %s %s %d) %s)\n'
            '  (property "Value" "%s" (at %s %s %d) %s)\n'
            '  (property "Footprint" "%s" (at %s %s 0) (effects (font (size 1.27 1.27)) (hide yes)))\n'
            '  (property "Datasheet" "" (at %s %s 0) (effects (font (size 1.27 1.27)) (hide yes)))\n'
            '  %s\n'
            '  (instances (project "%s" (path "/%s" (reference "%s") (unit 1)))))'
            % (lib_id, fmt(X), fmt(Y), rot, mir, "no" if is_power else "yes", "no" if is_power else "yes", uid(),
               ref, fmt(rp[0]), fmt(rp[1]), fang, eff(hide_ref),
               value, fmt(vp[0]), fmt(vp[1]), fang, eff(hide_val),
               footprint, fmt(X), fmt(Y), fmt(X), fmt(Y),
               pin_lines, NAME, self.root, ref))
        return out

    def wire(self, *pts):
        """Polilinea; i punti sono in mm (tuple) già calcolati."""
        for a, b in zip(pts, pts[1:]):
            if a != b:
                assert a[0] == b[0] or a[1] == b[1], ("filo non ortogonale", a, b)
                self.wires.append((a, b))

    def no_connect(self, pos):
        self.nc.append(pos)

    def text(self, s, at, size=1.27, bold=False):
        s = s.replace('"', '\\"')
        self.items.append('(text "%s" (exclude_from_sim no) (at %s %s 0) (effects (font (size %s %s)%s) (justify left top)) (uuid "%s"))'
                          % (s, fmt(mm(at[0])), fmt(mm(at[1])), size, size, " (bold yes)" if bold else "", uid()))

    # -------- giunzioni: spezza i fili dove un estremo cade sul tratto di un altro
    def finalize_wires(self):
        def on_seg(p, a, b):
            if a[0] == b[0] == p[0]:
                return min(a[1], b[1]) < p[1] < max(a[1], b[1])
            if a[1] == b[1] == p[1]:
                return min(a[0], b[0]) < p[0] < max(a[0], b[0])
            return False

        ends = [p for w in self.wires for p in w] + self.points
        changed = True
        while changed:
            changed = False
            for i, (a, b) in enumerate(self.wires):
                for p in ends:
                    if on_seg(p, a, b):
                        self.wires[i] = (a, p)
                        self.wires.append((p, b))
                        changed = True
                        break
                if changed:
                    break
        count = {}
        for w in self.wires:
            for p in w:
                count[p] = count.get(p, 0) + 1
        for p in self.points:
            if p in count:
                count[p] += 1
        self.junctions = [p for p, c in count.items() if c >= 3]

    def write(self, path, title):
        self.finalize_wires()
        out = ['(kicad_sch (version 20250114) (generator "eeschema") (generator_version "9.0") (uuid "%s") (paper "A3")' % self.root,
               '(title_block (title "%s") (date "2026-11-15") (rev "0.1") (company "b&me ESP32 - Panda 319"))' % title,
               '(lib_symbols']
        for lib_id, (sexpr, _) in self.libs.items():
            out.append(sexpr)
        out.append(')')
        for (a, b) in self.wires:
            out.append('(wire (pts (xy %s %s) (xy %s %s)) (stroke (width 0) (type default)) (uuid "%s"))'
                       % (fmt(a[0]), fmt(a[1]), fmt(b[0]), fmt(b[1]), uid()))
        for p in self.junctions:
            out.append('(junction (at %s %s) (diameter 0) (color 0 0 0 0) (uuid "%s"))' % (fmt(p[0]), fmt(p[1]), uid()))
        for p in self.nc:
            out.append('(no_connect (at %s %s) (uuid "%s"))' % (fmt(p[0]), fmt(p[1]), uid()))
        out.extend(self.items)
        out.append('(sheet_instances (path "/" (page "1")))')
        out.append('(embedded_fonts no))')
        open(path, "w").write("\n".join(out) + "\n")


def P(g):
    """Punto in griglia -> mm."""
    return (mm(g[0]), mm(g[1]))


def build():
    sch = Sch()
    custom = make_custom()
    for key, s in custom.items():
        sch.add_lib("bme:" + s.name, s.sexpr(prefix="bme:"), s.pin_xy())
    for lib, n in [("Device", "R"), ("Device", "C"), ("Device", "D_Schottky"), ("Device", "D_Zener"), ("Device", "D_TVS"), ("Device", "Q_NPN"), ("Connector_Audio", "AudioJack3"),
                   ("Connector_Generic", "Conn_01x02"), ("power", "GND"), ("power", "+5V"), ("power", "+3V3")]:
        sexpr, pins = std_symbol(lib, n)
        sch.add_lib("%s:%s" % (lib, n), sexpr, pins)

    pw = {"n": 0}

    def power(kind, at_mm):
        pw["n"] += 1
        sexpr, pins = sch.libs["power:" + kind]
        # i simboli di potenza si piazzano con il pin esattamente sul punto
        g = (at_mm[0] / G, at_mm[1] / G)
        sch.place("power:" + kind, "#PWR%02d" % pw["n"], kind, g,
                  val_pos=(at_mm[0], at_mm[1] + (3.81 if kind == "GND" else -3.81)))

    def gnd(p):
        power("GND", p)

    # ======================= ESP32 =======================
    U1 = sch.place("bme:ESP32_DevKit_V1", "U1", "ESP32 DevKit V1", (80, 55),
                   ref_pos=(mm(75), mm(47.5)), val_pos=(mm(83), mm(64.5)))
    power("+5V", U1["15"])
    power("+3V3", U1["30"])
    gnd(U1["14"])
    gnd(U1["29"])
    for n in ["1", "2", "3", "8", "9", "11", "12", "13",       # EN VP VN IO25 IO26 IO14 IO12 IO13
              "18", "19", "23", "24", "25", "27", "28"]:       # TX0 RX0 IO5 IO17 IO16 IO2 IO15
        sch.no_connect(U1[n])

    # ======================= TJA1055 =======================
    U2 = sch.place("bme:TJA1055T3", "U2", "TJA1055T/3", (50, 55),
                   ref_pos=(mm(53.5), mm(62.5)), val_pos=(mm(53.5), mm(63.5)))  # sotto, a destra di GND
    # segnali logici: dritti verso l'ESP32
    sch.wire(U2["4"], U1["4"])    # ERR  -> IO34
    sch.wire(U2["3"], U1["5"])    # RXD  -> IO35
    sch.wire(U2["6"], U1["6"])    # EN   <- IO32
    sch.wire(U2["5"], U1["7"])    # STB  <- IO33
    sch.wire(U2["2"], U1["10"])   # TXD  <- IO27
    gnd(U2["13"])

    # pull-up a 3V3: RXD ed ERR sono open-drain nella versione /3; TXD ha un pull-down interno
    pullups = [("R3", "2k2", 60, U2["3"]), ("R4", "10k", 63, U2["4"]), ("R5", "10k", 66, U2["2"])]
    for ref, val, x, sig in pullups:
        r = sch.place("Device:R", ref, val, (x, 45.5), ref_pos=(mm(x) + 1.6, mm(45)), val_pos=(mm(x) + 1.6, mm(46.2)))
        power("+3V3", r["1"])
        sch.wire(r["2"], (r["2"][0], sig[1]))

    # VCC 5 V + disaccoppiamento
    c1 = sch.place("Device:C", "C1", "100n", (56, 47.5), ref_pos=(mm(56) + 1.6, mm(47)), val_pos=(mm(56) + 1.6, mm(48.2)))
    sch.wire(U2["10"], P((52, 46)), c1["1"])
    power("+5V", P((52, 46)))
    gnd(c1["2"])

    # BAT e WAKE dal +12 V della presa OBD (pin 16) tramite diodo; WAKE non usato -> a BAT (datasheet)
    sch.wire(U2["14"], P((48, 45)))
    sch.wire(U2["7"], P((50, 45)), P((48, 45)))
    c2 = sch.place("Device:C", "C2", "100n", (44, 46.5), ref_pos=(mm(44) - 1.6, mm(46)), val_pos=(mm(44) - 1.6, mm(47.2)),
                   just="right")
    sch.wire(P((48, 45)), c2["1"])
    gnd(c2["2"])
    d1 = sch.place("Device:D_Schottky", "D1", "1N5819", (39.5, 45), rot=180,
                   ref_pos=(mm(38), mm(43.6)), val_pos=(mm(38), mm(46.6)))
    sch.wire(d1["1"], c2["1"])   # K -> BAT

    # terminazioni fault-tolerant: RTH-CANH e RTL-CANL
    r1 = sch.place("Device:R", "R1", "4k7", (43, 52.5), ref_pos=(mm(43) - 1.6, mm(52)), val_pos=(mm(43) - 1.6, mm(53.2)),
                   just="right")
    r2 = sch.place("Device:R", "R2", "4k7", (43, 57.5), ref_pos=(mm(43) - 1.6, mm(57)), val_pos=(mm(43) - 1.6, mm(58.2)),
                   just="right")
    # le etichette di R1/R2 vanno a sinistra
    sch.wire(U2["8"], r1["1"])
    sch.wire(U2["9"], r2["2"])

    # ======================= OBD =======================
    J1 = sch.place("bme:OBD2_Male", "J1", "OBD-II (cavo)", (23, 54),
                   ref_pos=(mm(19), mm(44.5)), val_pos=(mm(19), mm(63.3)))
    # CAN: pin 1 -> CANH, pin 9 -> CANL (verificare col multimetro: H ~0 V, L ~5 V a riposo)
    sch.wire(J1["1"], P((35, 47)), P((35, 54)), U2["11"])
    sch.wire(J1["9"], P((33, 55)), P((33, 56)), U2["12"])
    # +12 V: pin 16 -> diodo
    sch.wire(J1["16"], P((37, 62)), P((37, 45)), d1["2"])
    # masse 4 e 5
    sch.wire(J1["4"], P((27, 50)), P((27, 51)), J1["5"])
    gnd(P((27, 51)))
    for k in [2, 3, 6, 7, 8, 10, 11, 12, 13, 14, 15]:
        sch.no_connect(J1[str(k)])

    # ======================= alimentazione =======================
    # +12 V permanente (dopo D1) -> TVS -> modulo LM2596 -> +5V. Il buck è acceso solo con il bus
    # sveglio: INH del TJA1055 (alto da sveglio, flottante in sleep) -> R7 -> Q1, che tira a massa
    # ON/OFF (attivo basso). R9 tiene il buck spento, D2 limita ON/OFF sotto i 25 V del datasheet.
    A1 = sch.place("bme:LM2596_Module", "A1", "Modulo LM2596 5 V", (50, 73),
                   ref_pos=(mm(46), mm(69.3)), val_pos=(mm(48), mm(69.3)))
    sch.wire(d1["1"], P((41, 42)), P((17, 42)), P((17, 72)), A1["1"])   # +12 V dopo D1
    d3 = sch.place("Device:D_TVS", "D3", "SMBJ24CA", (21, 73.5), rot=270,
                   ref_pos=(mm(21) + 1.6, mm(73)), val_pos=(mm(21) + 1.6, mm(74.2)))
    gnd(d3["2"])
    r9 = sch.place("Device:R", "R9", "100k", (33, 73.5), ref_pos=(mm(33) + 1.6, mm(73)), val_pos=(mm(33) + 1.6, mm(74.2)))
    sch.wire(r9["2"], A1["5"])                                          # nodo ON/OFF
    d2 = sch.place("Device:D_Zener", "D2", "BZX84C18", (31, 76.5), rot=270,
                   ref_pos=(mm(31) - 1.6, mm(76)), val_pos=(mm(31) - 1.6, mm(77.2)), just="right")
    sch.wire(d2["1"], r9["2"])
    gnd(d2["2"])
    q1 = sch.place("Device:Q_NPN", "Q1", "BC847", (37, 79), mirror="y",
                   ref_pos=(mm(35) - 0.3, mm(77.5)), val_pos=(mm(35) - 0.3, mm(78.6)), just="left")  # specchiato: diventa a destra
    sch.wire(q1["C"], P((36, 75)))
    gnd(q1["E"])
    r7 = sch.place("Device:R", "R7", "100k", (40.5, 79), rot=90, ref_pos=(mm(39.4), mm(77.9)),
                   val_pos=(mm(41.7), mm(77.9)), just="left")
    sch.wire(q1["B"], r7["1"])
    r8 = sch.place("Device:R", "R8", "100k", (39, 80.5), ref_pos=(mm(39) + 1.6, mm(80)), val_pos=(mm(39) + 1.6, mm(81.2)))
    gnd(r8["2"])
    sch.wire(r7["2"], P((42, 84)), P((58, 84)), P((58, 60)), U2["1"])  # INH
    gnd(A1["2"])
    gnd(A1["4"])
    power("+5V", A1["3"])

    # ======================= WM8960 =======================
    U3 = sch.place("bme:WM8960_Breakout", "U3", "WM8960 SparkFun", (110, 55),
                   ref_pos=(mm(103), mm(43.3)), val_pos=(mm(112), mm(68.5)))
    wm = {n: U3[str(i)] for i, n in enumerate(
        ["DDAT", "SCL", "SDA", "DLRC", "BCLK", "ALRC", "ADAT", "MICB", "LIN1", "LIN2", "LIN3", "RIN1", "RIN2", "RIN3",
         "HPL", "HPR", "OUT3", "SL+", "SL-", "SR+", "SR-", "VIN", "3V3", "SPKVDD", "AVDD", "EN", "GND"], start=1)}
    sch.wire(U1["16"], wm["DDAT"])   # IO23 -> DACDAT
    sch.wire(U1["17"], wm["SCL"])    # IO22 -> SCL
    sch.wire(U1["20"], wm["SDA"])    # IO21 <-> SDA
    sch.wire(U1["21"], wm["DLRC"])   # IO19 -> DACLRC (anche per l'ADC: ALRCGPIO)
    sch.wire(U1["22"], wm["BCLK"])   # IO18 -> BCLK
    sch.wire(U1["26"], wm["ADAT"])   # IO4  <- ADCDAT
    power("+5V", wm["VIN"])
    power("+3V3", wm["3V3"])
    gnd(wm["GND"])
    for n in ["ALRC", "LIN2", "LIN3", "RIN1", "RIN2", "RIN3", "OUT3", "SR+", "SR-", "SPKVDD", "AVDD", "EN"]:
        sch.no_connect(wm[n])

    # microfono electret dell'auto: MICBIAS -> 2k2 -> MIC+, MIC+ -> 1u -> LIN1
    r8 = sch.place("Device:R", "R6", "2k2", (119.5, 49), rot=90, ref_pos=(mm(119.5), mm(47.7)),
                   val_pos=(mm(122.5), mm(47.7)), just="left")
    c5 = sch.place("Device:C", "C5", "1u", (119.5, 51), rot=90, ref_pos=(mm(118.3), mm(52.3)),
                   val_pos=(mm(120.3), mm(52.3)), just="left")
    sch.wire(wm["MICB"], r8["1"])
    sch.wire(wm["LIN1"], c5["1"])
    J3 = sch.place("Connector_Generic:Conn_01x02", "J3", "MIC auto (+/-)", (130, 49),
                   ref_pos=(mm(131.5), mm(49)), val_pos=(mm(131.5), mm(50)))
    sch.wire(r8["2"], P((124, 49)), J3["1"])
    sch.wire(c5["2"], P((124, 51)), P((124, 49)))
    sch.wire(J3["2"], P((126, 50)))
    gnd(P((126, 50)))

    # uscita di linea verso la radio (AUX o ingresso Blue&Me): HPL/HPR con condensatori, schermo a GND.
    # Niente OUT3 (modo "capless"): il riferimento della radio è la massa.
    c3 = sch.place("Device:C", "C3", "10u", (119.5, 58), rot=90, ref_pos=(mm(118.3), mm(56.7)),
                   val_pos=(mm(120.3), mm(56.7)), just="left")
    c4 = sch.place("Device:C", "C4", "10u", (123.5, 59), rot=90, ref_pos=(mm(122.3), mm(60.3)),
                   val_pos=(mm(124.3), mm(60.3)), just="left")
    sch.wire(wm["HPL"], c3["1"])
    sch.wire(wm["HPR"], c4["1"])
    J2 = sch.place("Connector_Audio:AudioJack3", "J2", "Verso radio (AUX)", (132, 59), rot=180,
                   ref_pos=(mm(135), mm(58.5)), val_pos=(mm(135), mm(59.5)), just="right")
    sch.wire(c3["2"], J2["T"])
    sch.wire(c4["2"], J2["R"])
    sch.wire(J2["S"], P((128, 60)))
    gnd(P((128, 60)))

    # cassa per il banco (uscita a ponte classe D: nessun capo a massa)
    J4 = sch.place("Connector_Generic:Conn_01x02", "J4", "Cassa banco 4-8 ohm", (130, 63),
                   ref_pos=(mm(131.5), mm(63)), val_pos=(mm(131.5), mm(64)))
    sch.wire(wm["SL+"], J4["1"])
    sch.wire(wm["SL-"], J4["2"])

    # ======================= note =======================
    sch.text("b&me ESP32 - interfaccia B-CAN + audio per Panda 319 (2012)", (16, 8), 2.5, True)
    notes = [
        "Generato da hardware/scripts/gen_schematic.py - collegamenti verificati con la netlist (script --check).",
        "",
        "B-CAN (TJA1055T/3, datasheet NXP rev.5):",
        "- OBD pin 1/9: quale sia CAN-H va verificato col multimetro (H ~0 V, L ~5 V a quadro acceso). Se invertiti, scambiare i fili.",
        "- RXD ed ERR sono open-drain (versione /3): R3/R4 di pull-up a 3V3 obbligatorie (GPIO34/35 non hanno pull-up interni).",
        "- TXD ha un pull-down interno: R5 lo tiene recessivo finche' l'ESP32 non e' partito.",
        "- Modi: STB=1 EN=1 normale; STB=0 EN=0 standby. Non esiste un modo solo-ricezione: il silenzio lo garantisce il TWAI in listen-only.",
        "- VCC 4,75-5,25 V. Alimentato da USB il pin VIN della DevKit e' circa 4,7 V (diodo): in auto usare 5 V da buck su VIN.",
        "- R1/R2 terminazione 500 ohm - 16 kohm (datasheet). WAKE non usato collegato a BAT come da datasheet.",
        "",
        "Alimentazione (si accende e si spegne con il B-CAN):",
        "- A1 modulo LM2596: staccare il pin 5 (ON/OFF) da massa sul modulo. ON/OFF basso = acceso, alto = spento, max 25 V.",
        "- INH del TJA1055: alto da sveglio, flottante in sleep (max 0,18 mA). R7/Q1 tirano a massa ON/OFF; R8 tiene Q1 spento in sleep.",
        "- R9 pull-up di ON/OFF a +12 V, D2 zener 18 V per i picchi. D3 TVS sul +12 V (BAT TJA1055 max 40 V, LM2596 max 45 V).",
        "- Spegnimento: il firmware da' go-to-sleep (STB=0 EN=1 per almeno 50 us), INH si apre, il buck si spegne con l'ESP32.",
        "- Sveglia: frame sul bus con fase dominante >= 38 us -> INH alto -> buck acceso. A riposo circa 25 uA (TJA1055) + 80 uA (LM2596).",
        "",
        "Audio (WM8960, SparkFun BOB-21250):",
        "- ESP32 master I2S; il codec ha un oscillatore a 24 MHz e ricava i clock col PLL. ADC su DACLRC (bit ALRCGPIO).",
        "- Jumper di serie: SPKVDD=VIN, AVDD da regolatore, pull-up I2C 2k2 inseriti. I2C indirizzo 0x1A.",
        "- Uscita radio da HPL/HPR con C3/C4: il riferimento e' GND, OUT3 non va collegato alla massa della radio.",
        "- Microfono electret 2 fili: MICBIAS -> R6 -> MIC+, C5 verso LIN1. Se il microfono dell'auto ha 3 fili, rivedere.",
    ]
    for i, t in enumerate(notes):
        sch.text(t, (16, 11 + i * 0.8))

    os.makedirs(OUT, exist_ok=True)
    sch.write(os.path.join(OUT, NAME + ".kicad_sch"), "Interfaccia B-CAN + audio")

    # libreria di progetto, così i simboli si modificano dall'editor
    lib = ['(kicad_symbol_lib (version 20241209) (generator "bme_gen") (generator_version "9.0")']
    for s in custom.values():
        lib.append(s.sexpr())
    lib.append(')')
    open(os.path.join(OUT, "bme.kicad_sym"), "w").write("\n".join(lib) + "\n")
    open(os.path.join(OUT, "sym-lib-table"), "w").write(
        '(sym_lib_table (version 7)\n  (lib (name "bme")(type "KiCad")(uri "${KIPRJMOD}/bme.kicad_sym")(options "")(descr "Simboli b&me"))\n)\n')
    pro = os.path.join(OUT, NAME + ".kicad_pro")
    if not os.path.exists(pro):
        json.dump({"meta": {"filename": NAME + ".kicad_pro", "version": 1}, "schematic": {}, "boards": [],
                   "sheets": [], "text_variables": {}}, open(pro, "w"), indent=2)
    return sch


# ---------------------------------------------------------------- verifica

EXPECTED = [
    # rete attesa: insieme di (ref, pin)
    {("U2", "4"), ("U1", "4"), ("R4", "2")},                 # ERR - IO34 - pull-up
    {("U2", "3"), ("U1", "5"), ("R3", "2")},                 # RXD - IO35
    {("U2", "6"), ("U1", "6")},                              # EN  - IO32
    {("U2", "5"), ("U1", "7")},                              # STB - IO33
    {("U2", "2"), ("U1", "10"), ("R5", "2")},                # TXD - IO27
    {("U2", "11"), ("J1", "1"), ("R1", "2")},                # CANH
    {("U2", "12"), ("J1", "9"), ("R2", "1")},                # CANL
    {("U2", "8"), ("R1", "1")},                              # RTH
    {("U2", "9"), ("R2", "2")},                              # RTL
    {("J1", "16"), ("D1", "2")},                             # +12 V -> anodo
    {("D1", "1"), ("U2", "14"), ("U2", "7"), ("C2", "1"), ("D3", "1"), ("R9", "1"), ("A1", "1")},  # +12 V: BAT, WAKE, buck
    {("R9", "2"), ("D2", "1"), ("Q1", "C"), ("A1", "5")},    # ON/OFF del buck
    {("Q1", "B"), ("R7", "1"), ("R8", "1")},                 # base
    {("U2", "1"), ("R7", "2")},                              # INH
    {("U3", "1"), ("U1", "16")},                             # DDAT - IO23
    {("U3", "2"), ("U1", "17")},                             # SCL  - IO22
    {("U3", "3"), ("U1", "20")},                             # SDA  - IO21
    {("U3", "4"), ("U1", "21")},                             # DLRC - IO19
    {("U3", "5"), ("U1", "22")},                             # BCLK - IO18
    {("U3", "7"), ("U1", "26")},                             # ADAT - IO4
    {("U3", "8"), ("R6", "1")},                              # MICBIAS
    {("R6", "2"), ("C5", "2"), ("J3", "1")},                 # MIC+
    {("U3", "9"), ("C5", "1")},                              # LIN1
    {("U3", "15"), ("C3", "1")},                             # HPL
    {("U3", "16"), ("C4", "1")},                             # HPR
    {("C3", "2"), ("J2", "T")},
    {("C4", "2"), ("J2", "R")},
    {("U3", "18"), ("J4", "1")},
    {("U3", "19"), ("J4", "2")},
]
POWER = {
    "GND": {("U1", "14"), ("U1", "29"), ("U2", "13"), ("C1", "2"), ("C2", "2"), ("J1", "4"), ("J1", "5"),
            ("U3", "27"), ("J3", "2"), ("J2", "S"), ("D3", "2"), ("D2", "2"), ("Q1", "E"), ("R8", "2"), ("A1", "2"),
            ("A1", "4")},
    "+5V": {("U1", "15"), ("U2", "10"), ("C1", "1"), ("U3", "22"), ("A1", "3")},
    "+3V3": {("U1", "30"), ("R3", "1"), ("R4", "1"), ("R5", "1"), ("U3", "23")},
}


def check_netlist():
    sch = os.path.join(OUT, NAME + ".kicad_sch")
    net = os.path.join(OUT, NAME + ".net")
    subprocess.run(KICAD_CLI + ["sch", "export", "netlist", "--format", "kicadsexpr", "-o", net, sch], check=True,
                   capture_output=True)
    text = open(net).read()
    os.remove(net)
    nets = {}
    # formato su una riga (KiCad 9) o su più righe (KiCad 10): si spezza al prossimo "(net"
    text = text[text.find("(nets"):]
    for block in re.split(r'\(net\s', text)[1:]:
        m = re.search(r'\(name\s+"([^"]*)"\)', block)
        nodes = set(re.findall(r'\(node\s+\(ref\s+"([^"]+)"\)\s+\(pin\s+"([^"]+)"\)', block))
        nodes = {n for n in nodes if not n[0].startswith("#")}
        nets[m.group(1)] = nodes
    ok = True
    found = [n for n in nets.values() if len(n) > 1]
    for exp in EXPECTED:
        if exp not in found:
            ok = False
            print("RETE ATTESA NON TROVATA:", sorted(exp))
            for n in found:
                if n & exp:
                    print("   trovata:", sorted(n))
    for name, exp in POWER.items():
        if nets.get(name) != exp:
            ok = False
            print("ALIMENTAZIONE %s diversa:" % name, sorted(nets.get(name, set()) ^ exp))
    expected_all = EXPECTED + list(POWER.values())
    for n in found:
        if n not in expected_all:
            ok = False
            print("RETE INATTESA:", sorted(n))
    print("netlist OK" if ok else "netlist con ERRORI")
    return ok


if __name__ == "__main__":
    build()
    if "--check" in sys.argv:
        sys.exit(0 if check_netlist() else 1)
