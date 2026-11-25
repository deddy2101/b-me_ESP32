from bme.proto import Frame, Json, LineSplitter, Text, parse_frame, parse_line


def test_json_line():
    (item,) = parse_line('@{"t":"st","up":5,"bt":{"conn":true}}')
    assert isinstance(item, Json) and item.type == "st" and item.data["bt"]["conn"] is True


def test_json_after_log_fragment():
    items = parse_line('I (123) bt: qualcosa@{"t":"hello","fw":"0.2.0"}')
    assert isinstance(items[0], Text) and items[0].text.startswith("I (123)")
    assert isinstance(items[1], Json) and items[1].data["fw"] == "0.2.0"


def test_broken_json_is_text():
    (item,) = parse_line('@{"t":"st",')
    assert isinstance(item, Text)


def test_candump_ext_std_rtr():
    f = parse_frame("(1234.567890) can0 0A394021#0102030405060708")
    assert f == Frame(1234.56789, 0x0A394021, True, False, bytes(range(1, 9)))
    assert f.candump() == "(1234.567890) can0 0A394021#0102030405060708"
    s = parse_frame("(1.000001) can0 7DF#")
    assert s.id == 0x7DF and not s.ext and s.data == b""
    r = parse_frame("(1.000001) can0 123#R")
    assert r.rtr


def test_candump_rejects_garbage():
    assert parse_frame("(1.0) can0 123#00") is None
    assert parse_frame("(1.000000) can0 12#00") is None
    assert parse_frame("(1.000000) can0 123#001") is None


def test_boot_banner():
    (t,) = parse_line("# b&me ESP32 — sniffer CAN Panda 319. 'help' per i comandi.")
    assert isinstance(t, Text) and t.is_boot


def test_splitter_utf8_and_partial():
    sp = LineSplitter()
    data = "# Dedda’s iPhone\n@{\"t\":".encode()
    assert sp.feed(data[:5]) == []
    assert sp.feed(data[5:]) == ["# Dedda’s iPhone"]
    assert sp.pending() == '@{"t":'
