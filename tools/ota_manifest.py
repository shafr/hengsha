#!/usr/bin/env python3
"""Build / inspect Hanshow Nebular 350R-N stock app-level OTA manifests (flash 0x40000).

Exact format decoded from dumps/stock_full.bin (0x1105C, docs/ota_app_path.md §2):
  0x00..0x0F : 16-B MD5 digest over [0x10 .. end]
  0x10..0x14 : 5-B header [16..20] ([18]=reserved, [19]=gate != 0x24, [20]=N compat tags)
  0x15..     : N x LE32 compatibility tags (matched against config C = LE32(0xC216))
  +0..+13    : 14-B meta block: dst(LE32), unused(4B), size(LE32), payload_crc16(LE16)
  +14..      : payload image bytes (size B), bootloader src = 0x40023 + 4*N

Usage:
  python3 tools/ota_manifest.py selftest
  python3 tools/ota_manifest.py wrap firmware/tag_ap/build/tag_ap_app.bin /tmp/tag_ap.ota
  python3 tools/ota_manifest.py verify /tmp/tag_ap.ota
"""
from __future__ import annotations

import argparse
import hashlib
import os
import struct
import sys

STOCK_CONFIG_C = 0x56A24BA0  # LE32 at flash 0xC216 (dumps/stock_full.bin)
DEFAULT_DST = 0x0000D000
MAX_MANIFEST_BYTES = 10800 * 20  # 216,000 B (class 0x20 index limit 0x2A30)


def crc16_xmodem(data: bytes, init: int = 0x0000) -> int:
    crc = init & 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def compat_matches(tag: int, config_c: int = STOCK_CONFIG_C) -> bool:
    """Exact compatibility check from stock 0x110bc..0x11128."""
    e1 = config_c & 0xFFFFF000
    e2 = config_c & 0xFF4FFFFF
    e3 = config_c & 0xFF400000
    if tag == e1:
        return True
    if (tag & 0xFF4FFFFF) == e2:
        return True
    t_b2 = (tag & 0xFF00FFFF) | ((tag & 0x00400000))
    if t_b2 == e3:
        return True
    return False


def build_manifest(
    payload: bytes,
    dst: int = DEFAULT_DST,
    config_c: int = STOCK_CONFIG_C,
    compat_tags: list[int] | None = None,
    gate_byte: int = 0x01,
    reserved_b18: int = 0x00,
) -> bytes:
    if gate_byte == 0x24:
        raise ValueError("header[19] gate byte MUST NOT be 0x24 (stock app rejects it)")
    if payload[8:12] != b"KNLT":
        raise ValueError("payload missing KNLT magic at +0x08")
    tags = compat_tags if compat_tags is not None else [config_c & 0xFFFFF000]
    if not (1 <= len(tags) <= 16):
        raise ValueError("compat tag count N must be 1..16")
    if not any(compat_matches(t, config_c) for t in tags):
        raise ValueError("no compat tag matches config_c")

    payload_crc = crc16_xmodem(payload)
    hdr_16_20 = bytes([0x00, 0x00, reserved_b18 & 0xFF, gate_byte & 0xFF, len(tags)])
    tag_bytes = b"".join(struct.pack("<I", t & 0xFFFFFFFF) for t in tags)
    meta = struct.pack("<IIIH", dst, 0, len(payload), payload_crc)

    body = hdr_16_20 + tag_bytes + meta + payload
    digest = hashlib.md5(body).digest()
    manifest = digest + body
    if len(manifest) > MAX_MANIFEST_BYTES:
        raise ValueError(f"manifest {len(manifest)} B exceeds max {MAX_MANIFEST_BYTES} B")
    return manifest


def parse_manifest(blob: bytes, config_c: int = STOCK_CONFIG_C) -> dict:
    if len(blob) < 0x23:
        raise ValueError("manifest too short")
    md5_hdr = blob[0:16]
    hdr_16_20 = blob[16:21]
    gate = hdr_16_20[3]
    n_tags = hdr_16_20[4]
    off_meta = 21 + 4 * n_tags
    off_payload = off_meta + 14
    if len(blob) < off_payload:
        raise ValueError("manifest truncated in tags/meta")

    tags = [struct.unpack_from("<I", blob, 21 + 4 * i)[0] for i in range(n_tags)]
    dst, _u, size, meta_crc = struct.unpack_from("<IIIH", blob, off_meta)
    payload = blob[off_payload : off_payload + size]
    if len(payload) != size:
        raise ValueError(f"payload truncated: got {len(payload)}, meta says {size}")

    calc_md5 = hashlib.md5(blob[16 : off_payload + size]).digest()
    calc_crc = crc16_xmodem(payload)
    return {
        "md5_ok": calc_md5 == md5_hdr,
        "gate_ok": gate != 0x24,
        "compat_ok": any(compat_matches(t, config_c) for t in tags),
        "crc_ok": calc_crc == meta_crc,
        "dst": dst,
        "src": 0x40000 + off_payload,
        "size": size,
        "payload_crc": meta_crc,
        "chunks_20b": (len(blob) + 19) // 20,
        "tags": [f"0x{t:08x}" for t in tags],
    }


def cmd_wrap(a) -> int:
    payload = open(a.src, "rb").read()
    m = build_manifest(payload, dst=int(a.dst, 0))
    open(a.out, "wb").write(m)
    info = parse_manifest(m)
    print(f"wrapped {a.src} ({len(payload)} B) -> {a.out} ({len(m)} B, {info['chunks_20b']} RF chunks)")
    print(f"  src=0x{info['src']:05x} dst=0x{info['dst']:05x} crc=0x{info['payload_crc']:04x} md5_ok={info['md5_ok']} compat_ok={info['compat_ok']}")
    return 0


def cmd_verify(a) -> int:
    info = parse_manifest(open(a.manifest, "rb").read())
    for k, v in info.items():
        print(f"  {k}: {v}")
    ok = info["md5_ok"] and info["gate_ok"] and info["compat_ok"] and info["crc_ok"]
    print("verify:", "OK" if ok else "FAILED")
    return 0 if ok else 1


def cmd_selftest(_a) -> int:
    assert crc16_xmodem(b"123456789") == 0x31C3
    if os.path.isfile("dumps/stock_full.bin"):
        stock = open("dumps/stock_full.bin", "rb").read()
        c_val = struct.unpack_from("<I", stock, 0xC216)[0]
        assert c_val == STOCK_CONFIG_C, f"stock 0xC216 {c_val:#x} != {STOCK_CONFIG_C:#x}"

    fake = bytearray(512)
    fake[8:12] = b"KNLT"
    m = build_manifest(bytes(fake))
    info = parse_manifest(m)
    assert info["md5_ok"] and info["gate_ok"] and info["compat_ok"] and info["crc_ok"]
    assert info["src"] == 0x40027  # 0x40023 + 4*1
    assert info["dst"] == 0x0D000

    tag_ap_bin = "firmware/tag_ap/build/tag_ap_app.bin"
    if os.path.isfile(tag_ap_bin):
        raw = open(tag_ap_bin, "rb").read()
        m2 = build_manifest(raw)
        i2 = parse_manifest(m2)
        assert i2["md5_ok"] and i2["compat_ok"] and i2["crc_ok"]
        print(f"  tag_ap_app.bin manifest: {len(m2)} B -> {i2['chunks_20b']} RF chunks (src=0x{i2['src']:05x}, crc=0x{i2['payload_crc']:04x})")
    print("ota_manifest.py selftest: OK")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("selftest")
    w = sub.add_parser("wrap")
    w.add_argument("src")
    w.add_argument("out")
    w.add_argument("--dst", default=f"0x{DEFAULT_DST:x}")
    v = sub.add_parser("verify")
    v.add_argument("manifest")
    a = ap.parse_args()
    return {"selftest": cmd_selftest, "wrap": cmd_wrap, "verify": cmd_verify}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
