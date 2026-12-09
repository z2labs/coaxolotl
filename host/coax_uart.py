#!/usr/bin/env python3
"""Coaxolotl control board - USB debug port (J8, CH340C) tool.

  coax_uart.py PORT                 print the telemetry (firmware/src/telem.h), decoded
  coax_uart.py PORT --raw           print the lines as they come
  coax_uart.py PORT --reset         pulse RST (RTS) and keep listening
  coax_uart.py PORT --boot          reset into the factory UART bootloader (C2D low at reset), then exit;
                                    flash with Silicon Labs efm8load.py (AN945) on the same port, e.g.
                                    python efm8load.py -p PORT -b 115200 coaxolotl.efm8

The port runs at 38400 8N1. The auto-boot pair on the board (docs/hardware.md, "USB debug port"):
  DTR# low + RTS# high  -> C2D low      RTS# low + DTR# high -> RST low      both low -> nothing
so a terminal that asserts both lines on open does not reset the box. pyserial: rts/dtr = True drives the pin low.
"""
from __future__ import annotations

import argparse
import sys
import time

BAUD = 38400
ERR = {"SYNC", "CHK", "GAP", "RUNT", "TMO", "DROP"}
I_CLASS = ["none", "lo", "ok", "hi"]


def parse(line: str) -> dict | None:
    """one telemetry line -> dict (None if it is not one)"""
    f = line.strip().split()
    if not f:
        return None
    tag = f[0]
    try:
        if tag == "B" and len(f) >= 4:
            return {"tag": "boot", "ver": f[1], "mcu": f[2], "rst_abnormal": f[3] == "rst=1"}
        t = int(f[1])
        if tag == "F" and len(f) >= 7:
            return {"tag": "frame", "t": t, "nbits": int(f[2]), "bits": int(f[3], 16),
                    "payload": int(f[4][2:], 16), "bank": int(f[5][1:]), "lna": int(f[6][1:])}
        if tag == "X" and len(f) >= 4 and f[2] in ERR:
            return {"tag": "error", "t": t, "err": f[2], "nbits": int(f[3])}
        if tag == "G":
            return {"tag": "glitch", "t": t}
        if tag == "D" and len(f) >= 3:
            return {"tag": "drop", "t": t, "begin": f[2] == "1"}
        if tag == "T":
            return {"tag": "trip", "t": t}
        if tag == "M" and len(f) >= 7:
            kv = {k: int(v, 16 if k == "s" else 10) for k, v in (x.split("=") for x in f[2:7])}
            s = kv["s"]
            return {"tag": "meas", "t": t, "vc_mv": kv["vc"], "scap_mv": kv["sc"], "i_lna_ma": kv["il"],
                    "i_coax_ma": kv["it"], "link": bool(s & 1), "trip": bool(s & 2), "rail_low": bool(s & 4),
                    "budget": bool(s & 8), "scap_ok": bool(s & 0x10), "i_class": I_CLASS[(s >> 5) & 3]}
    except (ValueError, IndexError, KeyError):
        return None
    return None


def show(d: dict) -> str:
    tag = d["tag"]
    if tag == "boot":
        return f"boot  fw {d['ver']} {d['mcu']}" + ("  (abnormal reset: WDT / missing clock / pin)" if d["rst_abnormal"] else "")
    if tag == "frame":
        return f"frame payload 0x{d['payload']:02X} -> bank {d['bank']} lna {d['lna']} ({d['nbits']} bits)"
    if tag == "error":
        return f"frame ERROR {d['err']} after {d['nbits']} bits"
    if tag == "glitch":
        return "glitch tolerated"
    if tag == "drop":
        return "bias DROP begins" if d["begin"] else "bias back"
    if tag == "trip":
        return "LNA over-current TRIP"
    if tag == "meas":
        flags = [k for k in ("link", "trip", "rail_low", "budget") if d[k]] + (["scap"] if d["scap_ok"] else [])
        return (f"VCOAX {d['vc_mv'] / 1000:.2f} V  SCAP {d['scap_mv'] / 1000:.2f} V  "
                f"I_LNA {d['i_lna_ma']} mA ({d['i_class']})  I_COAX {d['i_coax_ma']} mA  [{' '.join(flags)}]")
    return str(d)


def lines(ser):
    buf = b""
    while True:
        buf += ser.read(ser.in_waiting or 1)
        while b"\n" in buf:
            ln, buf = buf.split(b"\n", 1)
            yield ln.decode("ascii", "replace").rstrip("\r")


def pulse_reset(ser):
    ser.dtr = False; ser.rts = True              # RTS# low, DTR# high: RST low
    time.sleep(0.05)
    ser.rts = False


def enter_bootloader(ser):
    ser.dtr = False; ser.rts = True              # RST low
    time.sleep(0.05)
    ser.rts = False; ser.dtr = True              # C2D low while RST is released
    time.sleep(0.05)
    ser.dtr = False                              # release C2D: the bootloader is running


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port")
    ap.add_argument("--raw", action="store_true")
    ap.add_argument("--reset", action="store_true")
    ap.add_argument("--boot", action="store_true")
    a = ap.parse_args(argv)
    import serial                                # pyserial
    ser = serial.Serial(a.port, BAUD, timeout=0.2)
    ser.dtr = False; ser.rts = False             # both pins high: neither line pulled
    if a.boot:
        enter_bootloader(ser)
        print("bootloader running on", a.port, "- flash with efm8load.py now")
        return 0
    if a.reset:
        pulse_reset(ser)
    for ln in lines(ser):
        d = None if a.raw else parse(ln)
        stamp = time.strftime("%H:%M:%S")
        print(f"{stamp} {ln if d is None else show(d)}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
