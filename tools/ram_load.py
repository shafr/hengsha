#!/usr/bin/env python3
"""Load a RAM firmware (KNLT image linked at 0x840000) onto a tag over SWS and run it.

Uses the FT232R SWS host path (tools/sws.py + full_dump.load_image). Volatile:
the firmware lives in SRAM only and is gone on the next power-cycle; flash is not
touched.

Usage:
  python3 tools/ram_load.py selftest
  sg dialout -c "python3 tools/ram_load.py /dev/ttyUSB1 firmware/magnettest/build/magnettest.bin"
"""
from __future__ import annotations

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))


def check_image(fw: bytes) -> None:
    if len(fw) < 0x20 or fw[8:12] != b"KNLT":
        raise SystemExit("not a KNLT RAM image")
    if len(fw) > 0x2000:
        raise SystemExit(f"image too big for a reliable SWS load ({len(fw)} B)")


def cmd_selftest(_a) -> int:
    ok = True
    hdr = bytearray(0x20)
    hdr[8:12] = b"KNLT"
    check_image(bytes(hdr))
    try:
        check_image(b"\x00" * 0x20)
        print("FAIL: bad image accepted"); ok = False
    except SystemExit:
        pass
    print("selftest:", "OK" if ok else "FAILED")
    return 0 if ok else 1


def main() -> int:
    if len(sys.argv) >= 2 and sys.argv[1] == "selftest":
        return cmd_selftest(None)
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    port, fwpath = sys.argv[1], sys.argv[2]
    fw = open(fwpath, "rb").read()
    check_image(fw)
    from sws import SWS
    from full_dump import load_image
    import time
    d = SWS(port, 230400)
    try:
        # Mirror full_dump.py: reset+hold-halt first, so the loaded image actually runs
        # (plain SWS.attach + 0x602=0x88 resumes the current PC, not our code).
        d.activate()
        d.write(0x00B2, [0x60])
        d.s.baudrate = 1000000
        time.sleep(0.02)
        d.s.reset_input_buffer()
        d.halt()
        cid = d.read_retry(0x7E, 2)
        print(f"chip id: {cid.hex()}  (expected 6255)")
        if cid != b"\x62\x55":
            sys.exit("tag not responding")
        load_image(d, fw, 0x840000, False)
        blocks = (len(fw) + 255) // 256
        d.write(0x060C, [blocks, blocks + 1])
        d.write(0x0602, [0x88])
        print(f"started {len(fw)} B from SRAM 0x840000 (0x60C={blocks},{blocks+1})")
    finally:
        d.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
