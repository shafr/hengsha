#!/usr/bin/env python3
"""CRC-verified SWS-mailbox SPI flash programmer for TLSR825x (any size up to 192 KiB).

Uses a tiny RAM-boot flasher (firmware/tag_ap/build/sws_flasher.bin) over a single
open serial port without halting the CPU while polling. Verifies CRC-16/XMODEM
on EVERY 256-byte page (catching SWS bit-flips before programming AND verifying
SPI flash readback), plus a final full-image flash CRC check before reset!

Usage:
  python3 tools/sws_flash_app.py --port /dev/ttyUSB0 --addr 0xD000 --image firmware/tag_ap/build/tag_ap_app.bin
  # Revert to stock app:
  python3 tools/sws_flash_app.py --port /dev/ttyUSB0 --addr 0xD000 --stock-revert
"""
from __future__ import annotations

import argparse
import os
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from full_dump import load_image
from sws import SWS

DEFAULT_FW = os.path.join(HERE, "..", "firmware", "tag_ap", "build", "sws_flasher.bin")
STOCK_DUMP = os.path.join(HERE, "..", "dumps", "stock_full.bin")

MB_ADDR = 0x84A000
BUF_ADDR = 0x84A100

CMD_IDLE = 0
CMD_UNLOCK = 1
CMD_ERASE4K = 2
CMD_WRITE256 = 3
CMD_CRC_RANGE = 4


def crc16_xmodem(data: bytes, init: int = 0) -> int:
    crc = init & 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def read_byte_fast(d: SWS, addr: int) -> int:
    for _ in range(8):
        try:
            hdr = d.header(addr, 0x80)
            d.s.reset_input_buffer()
            d.s.write(hdr)
            d.s.flush()
            d.s.read(len(hdr))
            time.sleep(0.0004)
            d.s.write(b"\xff")
            d.s.flush()
            rx = d.s.read(9)
            end = d.end()
            d.s.write(end)
            d.s.flush()
            d.s.read(len(end))
            if len(rx) == 9:
                return d._decode(rx, 1)[0]
        except Exception:
            time.sleep(0.002)
    raise IOError(f"byte read failed at 0x{addr:06x}")


def read_mem(d: SWS, addr: int, n: int) -> bytes:
    return bytes(read_byte_fast(d, addr + i) for i in range(n))


def read_u32(d: SWS, addr: int) -> int:
    return struct.unpack("<I", read_mem(d, addr, 4))[0]


def write_u32_verified(d: SWS, addr: int, val: int) -> None:
    b = struct.pack("<I", val)
    for _ in range(5):
        d.write(addr, list(b))
        if read_mem(d, addr, 4) == b:
            return
    raise IOError(f"SWS u32 write failed at 0x{addr:06x}")


def run_cmd(d: SWS, cmd: int, addr: int = 0, length: int = 0, crc_in: int = 0, timeout: float = 5.0) -> tuple[int, int]:
    seq_before = read_u32(d, MB_ADDR + 0x1C)
    # Write addr, len, crc_in in one 12-byte transaction (on-tag CRC catches any glitch)
    args_bytes = list(struct.pack("<III", addr, length, crc_in))
    d.write(MB_ADDR + 0x0C, args_bytes)

    # Do NOT read-verify cmd itself: the tag executes it in <1 ms and clears cmd to 0!
    cmd_bytes = list(struct.pack("<I", cmd))
    d.write(MB_ADDR + 0x04, cmd_bytes)

    deadline = time.time() + timeout
    next_retry = time.time() + 0.4
    while time.time() < deadline:
        seq = read_u32(d, MB_ADDR + 0x1C)
        if seq != seq_before:
            rc = read_u32(d, MB_ADDR + 0x08)
            crc_out = read_u32(d, MB_ADDR + 0x18)
            return rc, crc_out
        if time.time() >= next_retry:
            d.write(MB_ADDR + 0x0C, args_bytes)
            d.write(MB_ADDR + 0x04, cmd_bytes)
            next_retry = time.time() + 0.4
        time.sleep(0.002)
    raise TimeoutError(f"flasher cmd {cmd} timed out at addr 0x{addr:06x}")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default="/dev/ttyUSB0")
    ap.add_argument("--fw", default=DEFAULT_FW)
    ap.add_argument("--image", default=None)
    ap.add_argument("--stock-revert", action="store_true", help="flash dumps/stock_full.bin[0xD000:0x28000]")
    ap.add_argument("--addr", type=lambda s: int(s, 0), default=0xD000)
    ap.add_argument("--chunk", type=int, default=64, help="SWS RAM write burst bytes (64 is fast; retries on CRC)")
    a = ap.parse_args()

    if a.stock_revert:
        stock = open(STOCK_DUMP, "rb").read()
        img = stock[0xD000:0x28000]
        print(f"Stock revert image: {len(img)} B (0xD000..0x27FFF)")
    else:
        if not a.image:
            ap.error("provide --image or --stock-revert")
        img = open(a.image, "rb").read()
        print(f"Image: {a.image} ({len(img)} B)")

    if a.addr & 0xFFF:
        sys.exit(f"addr 0x{a.addr:x} must be 4 KiB aligned")
    if img[8:12] != b"KNLT":
        sys.exit("Image missing KNLT magic at +0x08")

    fw = open(a.fw, "rb").read()
    full_crc = crc16_xmodem(img)
    print(f"Flasher: {len(fw)} B | Target: 0x{a.addr:05x} | Full CRC-16/XMODEM: 0x{full_crc:04x}")

    d = SWS(a.port, 230400)
    try:
        d.activate()
        d.set_speed(0x60, 1000000)
        d.halt()
        d.s.timeout = 0.035

        cid = read_mem(d, 0x007E, 2)
        if cid != b"\x62\x55":
            sys.exit(f"Bad chip ID {cid.hex()} != 6255")
        print("Chip ID 62 55 OK; loading RAM flasher (64-B chunks)...")

        for off in range(0, len(fw), 64):
            d.write(0x840000 + off, list(fw[off : off + 64]))
        d.halt()
        time.sleep(0.01)
        # Spot-check head/mid/tail and repair any flips
        for off in (0, (len(fw) // 2) & ~15, max(0, len(fw) - 16)):
            got = read_mem(d, 0x840000 + off, 16)
            want = fw[off : off + 16]
            for i in range(len(want)):
                if got[i] != want[i]:
                    d.write(0x840000 + off + i, [want[i]])
        blocks = (len(fw) + 255) // 256
        d.write(0x060C, [blocks, blocks + 1])
        d.write(0x0602, [0x88])
        time.sleep(0.35)

        magic = read_u32(d, MB_ADDR)
        if magic != 0x48534C46:
            sys.exit(f"Flasher did not boot (magic=0x{magic:08x}, expected 0x48534C46)")
        print("Flasher alive (FLSH)! Unlocking SPI flash...")

        rc, _ = run_cmd(d, CMD_UNLOCK)
        assert rc == 0, f"unlock rc={rc}"

        t0 = time.time()
        n_sectors = (len(img) + 4095) // 4096
        print(f"Erasing {n_sectors} sectors (4 KiB each)...")
        for s in range(n_sectors):
            rc, _ = run_cmd(d, CMD_ERASE4K, addr=a.addr + s * 4096)
            assert rc == 0, f"erase sector {s} rc={rc}"

        retries = 0
        n_pages = (len(img) + 255) // 256
        print(f"Programming {n_pages} pages (256 B each)...")
        for p in range(n_pages):
            off = p * 256
            page = img[off : off + 256]
            pcrc = crc16_xmodem(page)
            for attempt in range(8):
                # Write page buffer in bursts (on-tag CRC catches any SWS flip!)
                for bo in range(0, len(page), a.chunk):
                    d.write(BUF_ADDR + bo, list(page[bo : bo + a.chunk]))
                rc, got_crc = run_cmd(d, CMD_WRITE256, addr=a.addr + off, length=len(page), crc_in=pcrc)
                if rc == 0:
                    break
                retries += 1
                if attempt == 7:
                    sys.exit(f"Page {p} (0x{a.addr + off:05x}) failed after 8 tries (rc={rc}, got=0x{got_crc:04x}, want=0x{pcrc:04x})")
            if (p + 1) % 32 == 0 or (p + 1) == n_pages:
                pct = (p + 1) * 100 // n_pages
                print(f"  [{pct:3d}%] {p + 1}/{n_pages} pages  (retries={retries}, {time.time() - t0:.1f}s)")

        print("Verifying full SPI flash range CRC-16/XMODEM...")
        rc, got_full = run_cmd(d, CMD_CRC_RANGE, addr=a.addr, length=len(img), crc_in=full_crc, timeout=15.0)
        if rc != 0:
            sys.exit(f"FINAL VERIFY FAILED: rc={rc}, got=0x{got_full:04x}, want=0x{full_crc:04x}")
        print(f"PASS: 0x{a.addr:05x}..0x{a.addr + len(img):05x} verified bit-exact on-chip (CRC 0x{full_crc:04x}) in {time.time() - t0:.1f}s!")

        print("Resetting tag to boot new firmware...")
        d.reset_run()
        time.sleep(0.5)
        return 0
    finally:
        d.close()


if __name__ == "__main__":
    sys.exit(main())
