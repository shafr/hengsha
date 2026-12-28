#!/usr/bin/env python3
"""Read the tag ID (the 8-hex-digit value, e.g. 45-5D-D8-2D) over SWS.

The ID is the 4-byte field at record offset +0x0E of two flash records:
  * config record   base 0xC200   (ID at 0xC20E)
  * control header  base 0x7D000  (ID at 0x7D00E)
followed by an 8-byte key and then an ASCII serial from +0x1C. The same 4 bytes
are what the NFC frontend reports as its NDEF text (a phone tap shows it), so the
two are cross-checks of each other.

Usage:
  python3 tools/tagid.py selftest
  python3 tools/tagid.py offline dumps/stock_full.bin
  sg dialout -c "python3 tools/tagid.py read --port /dev/ttyUSB1"
"""
from __future__ import annotations

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

ID_OFF = 0x0E
SERIAL_OFF = 0x1C
RECORDS = [("config", 0xC200), ("control", 0x7D000)]
READ_LEN = 0x40


def fmt_id(b: bytes) -> str:
    return "-".join(f"{x:02X}" for x in b)


def parse_record(rec: bytes) -> tuple[bytes, str]:
    ident = rec[ID_OFF:ID_OFF + 4]
    tail = rec[SERIAL_OFF:]
    serial = ""
    for c in tail:
        if 0x20 <= c < 0x7F:
            serial += chr(c)
        else:
            break
    return ident, serial


def show(label: str, rec: bytes) -> bytes:
    ident, serial = parse_record(rec)
    print(f"{label}: id={fmt_id(ident)}  serial={serial!r}")
    return ident


def cmd_offline(a) -> int:
    data = open(a.dump, "rb").read()
    ids = [show(name, data[base:base + READ_LEN]) for name, base in RECORDS]
    ok = all(i == ids[0] and i != b"\xff\xff\xff\xff" for i in ids)
    print("cross-check:", "AGREE" if ok else f"DIFFER {[fmt_id(i) for i in ids]}")
    return 0 if ok else 1


def cmd_read(a) -> int:
    from sws import SWS
    from dump_flash import flash_read
    d = SWS(a.port, a.act_baud)
    try:
        d.activate()
        d.write(0x00B2, [a.b2])
        d.s.baudrate = a.baud
        import time
        time.sleep(0.02)
        d.s.reset_input_buffer()
        d.halt()
        cid = d.read_retry(0x007E, 2)
        print(f"chip id: {cid.hex()}  (expected 6255)")
        if cid != b"\x62\x55":
            sys.exit("tag does not answer - check wiring/power")
        ids = []
        for name, base in RECORDS:
            rec = flash_read(d, base, READ_LEN)
            if len(rec) != READ_LEN:
                print(f"{name}: short read ({len(rec)} bytes)"); continue
            ids.append(show(name, rec))
        if ids and all(i == ids[0] and i != b"\xff\xff\xff\xff" for i in ids):
            print("tag id:", fmt_id(ids[0]))
    finally:
        try:
            d.reset_run()
        except Exception:
            pass
        d.close()
    return 0


def cmd_selftest(_a) -> int:
    ok = True
    dump = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "dumps", "stock_full.bin")
    if os.path.isfile(dump):
        data = open(dump, "rb").read()
        ids = [parse_record(data[b:b + READ_LEN])[0] for _n, b in RECORDS]
        if ids[0] != ids[1] or ids[0] == b"\xff\xff\xff\xff":
            print("FAIL record cross-check", [fmt_id(i) for i in ids]); ok = False
    # formatting
    if fmt_id(bytes([0x45, 0x5d, 0xd8, 0x2d])) != "45-5D-D8-2D":
        print("FAIL fmt_id"); ok = False
    # parse a synthetic record
    rec = bytearray(b"\x00" * READ_LEN)
    rec[ID_OFF:ID_OFF + 4] = bytes([0x45, 0xE2, 0x92, 0x2D])
    rec[SERIAL_OFF:SERIAL_OFF + 5] = b"72430"
    i, s = parse_record(bytes(rec))
    if fmt_id(i) != "45-E2-92-2D" or s != "72430":
        print("FAIL parse", fmt_id(i), s); ok = False
    print("selftest:", "OK" if ok else "FAILED")
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("selftest")
    o = sub.add_parser("offline"); o.add_argument("dump", nargs="?", default="dumps/stock_full.bin")
    r = sub.add_parser("read")
    r.add_argument("--port", default="/dev/ttyUSB1")
    r.add_argument("--act-baud", type=int, default=230400)
    r.add_argument("--baud", type=int, default=1000000)
    r.add_argument("--b2", type=lambda s: int(s, 0), default=0x60)
    a = ap.parse_args()
    return {"selftest": cmd_selftest, "offline": cmd_offline, "read": cmd_read}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
