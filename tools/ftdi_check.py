#!/usr/bin/env python3
"""Small sanity check for the FT232R (programmer) -> tag SWS wiring.

Mirrors tools/sram_read.py's proven sequence: attach WITHOUT reset, switch SWS
to 1 Mbaud, halt the CPU, read a couple of registers + SRAM 0x840000 byte-wise,
then resume.  Tells you whether the SWS wire / NRST / tag power are OK and which
image is resident.

Wiring (FT232R):  TXD --1k--> SWS(PA7),  RXD --> SWS(PA7),  RTS --> NRST,
                  GND <-> GND,  tag on its own 3 V.

Usage:
  python3 tools/ftdi_check.py --port /dev/ttyUSB0
  sg dialout -c "python3 tools/ftdi_check.py --port /dev/ttyUSB0"
"""
from __future__ import annotations

import argparse
import sys
import time

from sws import SWS

HEADER = bytes.fromhex("2880000000000000")   # first 8 bytes at SRAM 0x840000


def read_bytes(d: SWS, addr: int, n: int) -> tuple[bytes, int]:
    """Byte-wise read (multi-byte SWS reads corrupt the first bytes)."""
    buf = bytearray()
    fails = 0
    for a in range(addr, addr + n):
        b = None
        for _ in range(4):
            try:
                b = d.read(a, 1)
                break
            except Exception:
                time.sleep(0.001)
        if b is None:
            b = b"\x00"
            fails += 1
        buf += b
    return bytes(buf), fails


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyUSB0")
    ap.add_argument("--no-reset", action="store_true",
                    help="do not pulse NRST first (default: reset, so the app boots before sampling)")
    a = ap.parse_args()

    try:
        d = SWS.attach(a.port, 230400)
    except Exception as e:
        print(f"FAIL: cannot open {a.port}: {e} (FTDI driver / wrong port?)")
        return 2

    try:
        d.set_speed(0x60, 1000000)
        d.s.timeout = 0.05
        # pulse NRST so the tag boots the app, then let it settle before sampling
        if not a.no_reset:
            d.reset_run()
            time.sleep(0.3)
        # halt + watchdog off + clocks on (same as sram_read.py)
        d.write(0x0602, [0x05])
        d.write(0x0622, [0x00])
        d.write(0x0063, [0xFF])
        d.write(0x0064, [0xFF, 0xFF])
        d.write(0x0066, [0x86])
        time.sleep(0.02)

        # 1. chip ID at register 0x7E -> 62 55
        cid, cf = read_bytes(d, 0x7E, 2)
        if cid == bytes.fromhex("6255"):
            print("PASS: chip ID 62 55 (TLSR825x responding over SWS)")
        else:
            print(f"FAIL: chip ID {cid.hex()} != 6255 (fails={cf})")
            print("      check: TXD --1k--> SWS(PA7), RXD --> SWS(PA7), GND, tag powered")
            return 1

        # 2. boot header at SRAM 0x840000
        data, f = read_bytes(d, 0x840000, 16)
        print(f"  read 0x840000: {data.hex()}  (fails={f})")
        if data[:8] != HEADER:
            print("FAIL: no Telink boot header at 0x840000 "
                  "(NRST not on RTS? SWS not on PA7? tag brownout?)")
            return 1
        print("PASS: Telink boot header present")

        # 3. which image is resident
        disc = data[12:16]
        if disc == bytes.fromhex("f0028800"):
            print("PASS: APP resident (f0028800) -> the app is running")
        elif disc == bytes.fromhex("000b8800"):
            print("NOTE: BOOTLOADER resident (000b8800) -> app not running; "
                  "power the tag from its own 3 V (not the programmer)")
        else:
            print(f"NOTE: unexpected discriminator {disc.hex()} at +12..15")
    except Exception as e:
        print(f"FAIL: {type(e).__name__}: {e}")
        return 1
    finally:
        try:
            d.write(0x0602, [0x88])   # resume
        except Exception:
            pass
        d.close()

    return 0


if __name__ == "__main__":
    sys.exit(main())
