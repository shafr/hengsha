#!/usr/bin/env python3
"""Probe live SRAM byte-by-byte via SWS (no reset), robust."""
import sys
import time
from sws import SWS

port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyUSB0"
addr = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x840000
n = int(sys.argv[3], 0) if len(sys.argv) > 3 else 32
tries = int(sys.argv[4], 0) if len(sys.argv) > 4 else 10

d = SWS.attach(port, 230400)
d.set_speed(0x60, 1000000)
ok = 0
t0 = time.time()
try:
    for a in range(addr, addr + n):
        b = None
        for _ in range(tries):
            try:
                b = d.read(a, 1)
                break
            except Exception:
                time.sleep(0.002)
        if b is None:
            print(f"{a:06x}: FAIL")
        else:
            print(f"{a:06x}: {b.hex()}")
            ok += 1
finally:
    d.close()
print(f"ok={ok}/{n}  {time.time()-t0:.1f}s")
