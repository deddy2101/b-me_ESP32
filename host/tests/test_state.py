from bme.proto import Frame, Json
from bme.state import DeviceState, dbfs, fmt_bitrate, fmt_time


def st(up, rx=0, pushed=0, **bt):
    return Json({"t": "st", "up": up, "bt": bt, "au": {"pushed": pushed, "peak_l": 3276, "peak_r": 0},
                 "can": {"rx": rx}})


def test_rates_and_peaks():
    s = DeviceState()
    s.apply(st(1000))
    s.apply(st(2000, rx=100, pushed=176400))
    assert s.rates["can_fps"] > 30
    assert 60 < s.rates["audio_kbs"] < 80
    l, r = s.peaks_dbfs()
    assert round(l) == -20 and r == -90


def test_position_interpolation_paused():
    s = DeviceState()
    s.apply(st(1000, play=2, pos=5000, dur=10000))
    assert s.position_ms() == 5000
    s.apply(st(1100, play=2, pos=-1, dur=-1))
    assert s.position_ms() is None


def test_id_table_changes():
    s = DeviceState()
    s.apply(Frame(1.0, 0x123, False, False, b"\x01\x02"))
    s.apply(Frame(1.1, 0x123, False, False, b"\x01\x02"))
    s.apply(Frame(1.2, 0x123, False, False, b"\x01\x05"))
    e = s.ids[(0x123, False)]
    assert e.count == 3 and e.changes == 1 and e.changed_mask == 0b10
    assert abs(e.period_ms - 100) < 1


def test_fw_ids_in_parts():
    s = DeviceState()
    s.apply(Json({"t": "ids", "part": 0, "parts": 2, "total": 2, "full": 0,
                  "l": [[0x200, 0, 0, 1, "AA", 0, 5, 0, 100, 10]]}))
    assert s.fw_ids == []
    s.apply(Json({"t": "ids", "part": 1, "parts": 2, "total": 2, "full": 0,
                  "l": [[0x100, 0, 0, 1, "BB", 0, 5, 0, 100, 10]]}))
    assert [r[0] for r in s.fw_ids] == [0x100, 0x200]


def test_formats():
    assert dbfs(32767) == 0
    assert fmt_time(61000) == "1:01" and fmt_time(-1) == "--:--"
    assert fmt_bitrate(50000) == "50k" and fmt_bitrate(83333) == "83.3k" and fmt_bitrate(1000000) == "1M"


def test_car_decoder_blink_bit_scale():
    from bme.car import CarDecoder
    from bme.proto import Frame
    d = CarDecoder()
    val = lambda k: d.value(next(s for s in d.signals if s.key == k))  # noqa: E731
    assert val("turn_left").text == "nessun dato"   # ID noto ma frame non ancora arrivato
    assert val("brake").text == "da mappare"         # ID non assegnato
    body = 0x02214000
    d.apply(Frame(1.0, body, True, False, bytes([0, 0x28, 0x00, 0, 0, 0])))   # anab, freccia off
    d.apply(Frame(1.34, body, True, False, bytes([0, 0x38, 0x40, 0, 0, 0])))  # abbaglianti + freccia sx
    assert val("turn_left").on and val("high_beam").on and val("low_beam").on
    d.apply(Frame(3.0, body, True, False, bytes([0, 0x28, 0x40, 0, 0, 0])))   # >1 s senza lampeggio
    assert not val("turn_left").on and not val("high_beam").on
    d.apply(Frame(3.1, 0x063D4000, True, False, bytes([0x5D, 0x59, 0, 0x50])))
    assert val("battery").text == "14.2 V"
