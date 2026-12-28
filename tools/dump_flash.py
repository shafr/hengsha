#!/usr/bin/env python3
"""Read-only flash dump for Hanshow HS9118 (Telink TLSR825x) over SWS.

Put this file in the tools/ folder of Norcom0s/Hanshow, next to sws.py.
It only uses read commands (sws.py refuses any erase/write SPI command).

Wiring (FT232R or similar, 3.3 V logic):
  adapter TXD --1k resistor--> SWS
  adapter RXD ---------------> SWS
  adapter RTS ---------------> NRST
  adapter GND ---------------> GND
  Tag powered from its battery or a separate 3.0 V supply (not adapter 3V3).

Usage:
  py dump_flash.py --port COM8 --out stock.bin          (Windows)
  python3 dump_flash.py --port /dev/ttyUSB0 --out stock.bin   (Linux/macOS)

Outputs (written even if the read fails partway):
  --out      binary of the bytes read so far
  <out>.csv  "address,value" per byte, appended as each byte is read
  --store    JSON of every value seen per address, merged across runs
"""
import argparse
import hashlib
import json
import os
import sys
import time

from sws import SWS


def hx(b):
    return " ".join(f"{x:02x}" for x in b)


def flash_read(d, addr, n, tries=6, sink=None):
    """Read n bytes at flash address addr. Each chunk is read until two
    consecutive reads agree, because single SWS reads can flip bits.
    sink(addr, value) is called for every byte of a successful read."""
    last = None
    errors = 0
    for attempt in range(1, tries + 1):
        try:
            data = d.spi_cmd_read([0x03, (addr >> 16) & 0xFF, (addr >> 8) & 0xFF, addr & 0xFF], n)
        except IOError as e:
            errors += 1
            print(f"    [0x{addr:06x} try {attempt}] IOError: {e}", flush=True)
            if errors >= 2 and n > 1:
                break  # two framing errors: stop retrying this size, go to single bytes
            continue
        print(f"    [0x{addr:06x} try {attempt}] got {hx(data)}"
              + ("  (matches previous)" if data == last else ""), flush=True)
        if data == last:
            if sink:
                for i, b in enumerate(data):
                    sink(addr + i, b)
            return data
        last = data
    if n > 1:
        # Fall back to single-byte reads for this range; each capture is simpler to decode.
        # Children call sink themselves, so this level must not call it again.
        print(f"    [0x{addr:06x}] {n}-byte reads failed, retrying byte by byte", flush=True)
        return b"".join(flash_read(d, addr + i, 1, tries, sink) for i in range(n))
    raise IOError(f"unstable read at 0x{addr:06x}")


DEFAULT_OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "dumps", "flash_dump.bin")


def merge_store(store_path, start, data):
    """Record every observed value per address across dumps. Returns (store, conflicts).
    store: {addr: {value: count}}. A conflict is an address that has seen more than one value."""
    store = {}
    if os.path.exists(store_path):
        with open(store_path) as f:
            store = json.load(f)
    for i, b in enumerate(data):
        counts = store.setdefault(str(start + i), {})
        counts[str(b)] = counts.get(str(b), 0) + 1
    with open(store_path, "w") as f:
        json.dump(store, f)
    conflicts = sum(1 for c in store.values() if len(c) > 1)
    return store, conflicts


def majority_image(store, fill=0x00):
    """Most-seen value per address over the stored range; addresses with a tie or no data get fill."""
    if not store:
        return b"", 0
    addrs = [int(k) for k in store]
    lo, hi = min(addrs), max(addrs)
    img = bytearray([fill] * (hi - lo + 1))
    for k, counts in store.items():
        best = max(counts.items(), key=lambda kv: kv[1])
        ties = [v for v, c in counts.items() if c == best[1]]
        if len(ties) == 1:
            img[int(k) - lo] = int(best[0])
    return bytes(img), lo


def save_results(a, out):
    """Write whatever was read so far. Called on success and on failure."""
    with open(a.out, "wb") as f:
        f.write(out)
    print(f"Wrote {len(out)} bytes to {a.out}  SHA256 {hashlib.sha256(out).hexdigest()}")
    if a.store and out:
        store, conflicts = merge_store(a.store, a.start, out)
        print(f"Store {a.store}: {len(store)} addresses, {conflicts} with conflicting values")
        img, lo = majority_image(store)
        mpath = a.store + ".majority.bin"
        with open(mpath, "wb") as f:
            f.write(img)
        print(f"Majority image: {mpath} (base 0x{lo:06x}, {len(img)} bytes)")
    if out and len(set(out)) == 1:
        print(f"WARNING: every byte is 0x{out[0]:02x} - likely read protection or bad read.")
    elif out[8:12] == b"KNLT":
        print("Image header 'KNLT' found - looks like a valid Telink firmware.")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM8")
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--start", type=lambda s: int(s, 0), default=0, help="first flash address to read (e.g. 0x1000)")
    ap.add_argument("--size", type=lambda s: int(s, 0), default=0, help="bytes to read from --start (default: whole flash from JEDEC ID)")
    ap.add_argument("--chunk", type=int, default=256)
    ap.add_argument("--store", help="JSON file accumulating per-address values across multiple runs")
    ap.add_argument("--act-baud", type=int, default=230400)
    ap.add_argument("--baud", type=int, default=1000000)
    ap.add_argument("--b2", type=lambda s: int(s, 0), default=0x60)
    a = ap.parse_args()
    csv_path = os.path.splitext(a.out)[0] + ".csv"

    d = SWS(a.port, a.act_baud)
    out = bytearray()
    csv_f = None
    try:
        print("Reset + halt CPU ...")
        d.activate()
        d.write(0x00B2, [a.b2])
        d.s.baudrate = a.baud
        time.sleep(0.02)
        d.s.reset_input_buffer()
        d.halt()

        cid = d.read_retry(0x007E, 2)
        print(f"Chip ID: {hx(cid)}  (expected 62 55)")
        if cid != b"\x62\x55":
            sys.exit("Chip not halted/answering. Check wiring, power, RTS->NRST.")

        jedec = None
        for _ in range(6):
            try:
                jedec = d.spi_cmd_read([0x9F], 3)
                break
            except IOError as e:
                print(f"  JEDEC read retry ({e})")
        if jedec is None:
            sys.exit("JEDEC read kept failing (SWS framing errors).")
        print(f"Flash JEDEC ID: {hx(jedec)}")
        if jedec in (b"\xff\xff\xff", b"\x00\x00\x00"):
            sys.exit("Flash did not answer (all FF/00).")

        flash_total = 1 << jedec[2] if 0x10 <= jedec[2] <= 0x18 else 512 * 1024
        size = a.size or (flash_total - a.start)
        end = a.start + size
        print(f"Dumping 0x{a.start:06x}..0x{end:06x} ({size} bytes) to {a.out} and {csv_path} ...")

        csv_f = open(csv_path, "w")
        csv_f.write("address,value\n")

        def sink(addr, value):
            # Called once per byte as soon as that byte's read is confirmed.
            out.append(value)
            csv_f.write(f"0x{addr:06x},0x{value:02x}\n")
            csv_f.flush()

        t0 = time.time()
        for addr in range(a.start, end, a.chunk):
            flash_read(d, addr, min(a.chunk, end - addr), sink=sink)
            if (addr - a.start) % 0x4000 == 0:
                pct = 100 * (addr - a.start) / size
                print(f"  0x{addr:06x}  {pct:5.1f}%  {time.time() - t0:6.0f}s", flush=True)
    except BaseException as e:
        print(f"\nStopped: {type(e).__name__}: {e}  (saving {len(out)} bytes read so far)")
        raise
    finally:
        if csv_f:
            csv_f.close()
        if out:
            save_results(a, out)
        d.reset_run()  # let the tag boot normally again
        d.close()


if __name__ == "__main__":
    main()
