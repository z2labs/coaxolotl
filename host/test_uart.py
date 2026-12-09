"""coax_uart.parse against the lines firmware/src/telem.c writes"""
from coax_uart import parse, show


def test_frame():
    d = parse("F 12345 15 6AA5 p=15 b5 l1")
    assert d == {"tag": "frame", "t": 12345, "nbits": 15, "bits": 0x6AA5, "payload": 0x15, "bank": 5, "lna": 1}
    assert "bank 5" in show(d)


def test_meas_flags():
    d = parse("M 3 vc=4300 sc=3900 il=100 it=140 s=71")
    assert d["vc_mv"] == 4300 and d["i_coax_ma"] == 140
    assert d["link"] and not d["trip"] and d["scap_ok"] and d["i_class"] == "hi"


def test_error_boot_drop():
    assert parse("X 9 CHK 15")["err"] == "CHK"
    assert parse("B 0.3 bb52 rst=1")["rst_abnormal"]
    assert parse("D 7 1")["begin"] and not parse("D 8 0")["begin"]


def test_garbage():
    for s in ("", "hello", "F x", "M 1 vc=a", "X 1 FOO 3"):
        assert parse(s) is None
