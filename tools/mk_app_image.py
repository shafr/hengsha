#!/usr/bin/env python3
"""Fix/verify the boot header of an app-region image (for the stock bootloader).

The stock bootloader's app path (flash 0x8596) reads a 32-bit size at flash
offset +0x1A, rounds it up to a 256-byte unit, copies that many bytes from
0xD000 to SRAM 0x840000, and starts the CPU there. Our startup.S (shared with
the RAM firmwares) instead places _bin_size_ at +0x18, so +0x1A is zero and the
bootloader would copy nothing.

`fix` rewrites the header for the app-region layout:
    +0x0C = 0x00880000 + copy_size/16      (copy_size = round_up(len,256))
    +0x18,+0x19 = 0
    +0x1A..+0x1D = size (LE32)
and requires the "KNLT" magic at +0x08.

Usage:
  python3 tools/mk_app_image.py selftest
  python3 tools/mk_app_image.py fix   build/minapp.bin build/minapp_app.bin
  python3 tools/mk_app_image.py verify dumps/stock_full.bin@0xd000
"""
from __future__ import annotations

import argparse
import struct
import sys

KNLT = b"KNLT"


def fix(raw: bytes, ramcode_size: int | None = None) -> bytes:
    if raw[8:12] != KNLT:
        raise ValueError("missing KNLT magic at +0x08")
    b = bytearray(raw)
    size = len(raw) if ramcode_size is None else ramcode_size
    if size <= 0 or size > len(raw):
        raise ValueError(f"invalid ramcode_size {size} for image len {len(raw)}")
    copy = (size + 255) & ~255
    struct.pack_into("<I", b, 0x0C, 0x00880000 + copy // 16)
    b[0x18] = 0
    b[0x19] = 0
    struct.pack_into("<I", b, 0x1A, size)
    return bytes(b)


def describe(img: bytes, off: int = 0) -> str:
    h = img[off:off + 0x20]
    magic = h[8:12]
    ram16 = struct.unpack_from("<I", h, 0x0C)[0]
    size = struct.unpack_from("<I", h, 0x1A)[0]
    bin18 = struct.unpack_from("<I", h, 0x18)[0]
    return (f"magic={magic!r} +0x0C={ram16:#010x} (copy_size={ (ram16 & 0xffff) * 16 }) "
            f"+0x18={bin18:#010x} +0x1A(size)={size} (len-0x20={len(img)-off-0x20})")


def cmd_fix(a) -> int:
    raw = open(a.src, "rb").read()
    ram_sz = int(a.ramcode_size, 0) if a.ramcode_size is not None else None
    out = fix(raw, ramcode_size=ram_sz)
    open(a.dst, "wb").write(out)
    print(f"fixed {a.src} ({len(raw)} B, ramcode={ram_sz or len(raw)} B) -> {a.dst}")
    print("  " + describe(out))
    return 0


def cmd_verify(a) -> int:
    spec = a.image
    off = 0
    if "@" in spec:
        path, o = spec.rsplit("@", 1)
        off = int(o, 0)
        img = open(path, "rb").read()
    else:
        img = open(spec, "rb").read()
    print(describe(img, off))
    return 0


def cmd_selftest(_a) -> int:
    ok = True
    base = bytearray(0x40)
    base[8:12] = KNLT
    # simulate startup.S: _bin_size_ (LE32) at +0x18, code at +0x20
    struct.pack_into("<I", base, 0x18, len(base))
    fixed = fix(bytes(base))
    if fixed[8:12] != KNLT:
        print("FAIL magic"); ok = False
    if fixed[0x18] != 0 or fixed[0x19] != 0:
        print("FAIL +0x18/19 not cleared"); ok = False
    if struct.unpack_from("<I", fixed, 0x1A)[0] != len(base):
        print("FAIL +0x1A size"); ok = False
    if struct.unpack_from("<I", fixed, 0x0C)[0] != 0x00880000 + ((len(base) + 255) & ~255) // 16:
        print("FAIL +0x0C"); ok = False
    # stock app header we know: +0x1A == 0x2f00
    stock = open("dumps/stock_full.bin", "rb").read()[0xd000:0xe000]
    if struct.unpack_from("<I", stock, 0x1A)[0] != 0x2f00:
        print("FAIL stock +0x1A"); ok = False
    import os
    if not os.path.isfile("dumps/stock_full.bin"):
        print("note: stock_full.bin not found; skipped cross-check")
    print("selftest:", "OK" if ok else "FAILED")
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("selftest")
    f = sub.add_parser("fix")
    f.add_argument("src")
    f.add_argument("dst")
    f.add_argument("--ramcode-size", default=None,
                   help="ramcode bytes copied to SRAM (default: whole file; set for XIP images)")
    v = sub.add_parser("verify"); v.add_argument("image")
    a = ap.parse_args()
    return {"selftest": cmd_selftest, "fix": cmd_fix, "verify": cmd_verify}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
