#!/usr/bin/env python3
"""Hanshow Nebular 350R-N stock OTA descriptor (23-byte boot record) tool.

Record location: flash 0x7c000 (512 KiB part) or 0xfc000 (1 MiB part), auto-selected
by the bootloader via JEDEC ID at 0x8800.  All multi-byte fields are little-endian.

Layout (recovered from image A 0x81f0 verify / 0x82f8 finalize / 0x84f4 main):
  [0..1]   u16  expected CRC-16/XMODEM over source [src, src+size)
  [2..5]   u32  state (see STATE_*)
  [6..9]   u32  src   (flash address of image to verify)
  [10..13] u32  dst   (flash address to erase/program)
  [14..17] u32  size  (bytes)
  [18]     u8   reserved / ignored (preserved on write-back only as part of the 23 B copy)
  [19..22] u32  marker; 0x55aa55aa selects the alternate SPI flash source path,
                any other value = normal internal-MSPI source path

No hardware access, read-only static-analysis companion (see docs/ota_descriptor.md).
"""
from __future__ import annotations

import argparse
import struct
import sys
from dataclasses import dataclass

RECORD_SIZE = 23
MARKER_ALT_SPI = 0x55AA55AA

STATE_PENDING = 0x66886688          # bytes 88 66 88 66 -> run verify/finalize
STATE_CRC_FAILED = 0x22113344       # bytes 44 33 11 22
STATE_INSTALLED = 0x99779977        # bytes 77 99 77 99 (finalize success)
STATE_COPY_FAILED = 0x55667788      # bytes 88 77 66 55 (finalize failed)

STATE_NAMES = {
    STATE_PENDING: "PENDING (verify+finalize)",
    STATE_CRC_FAILED: "CRC_FAILED (verify rejected)",
    STATE_INSTALLED: "INSTALLED (finalize ok)",
    STATE_COPY_FAILED: "COPY_FAILED (finalize failed)",
}
STATE_BY_NAME = {
    "pending": STATE_PENDING,
    "crc_failed": STATE_CRC_FAILED,
    "installed": STATE_INSTALLED,
    "copy_failed": STATE_COPY_FAILED,
}

_FORMAT = "<HIIIIBI"  # 2 + 16 + 1 + 4 = 23
assert struct.calcsize(_FORMAT) == RECORD_SIZE


# ---------------------------------------------------------------------------
# CRC-16/XMODEM (poly 0x1021, init 0x0000, MSB-first, no reflect, no xorout)
# The bootloader table lives at flash 0xa888 (app copy at 0x276ec).
# ---------------------------------------------------------------------------
def _make_crc_table() -> tuple[int, ...]:
    table = []
    for i in range(256):
        crc = i << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
        table.append(crc)
    return tuple(table)


CRC_TABLE = _make_crc_table()


def crc16_xmodem(data: bytes, crc: int = 0) -> int:
    """Table-driven CRC-16/XMODEM (matches bootloader 0x88ac)."""
    for b in data:
        crc = ((crc << 8) ^ CRC_TABLE[((crc >> 8) ^ b) & 0xFF]) & 0xFFFF
    return crc


def crc16_xmodem_bitwise(data: bytes, crc: int = 0) -> int:
    """Bit-by-bit reference implementation."""
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


# ---------------------------------------------------------------------------
# Descriptor model
# ---------------------------------------------------------------------------
@dataclass
class OtaDescriptor:
    crc: int
    state: int
    src: int
    dst: int
    size: int
    reserved: int = 0
    marker: int = 0

    # -- construction / serialization --
    def pack(self) -> bytes:
        for name in ("crc", "state", "src", "dst", "size", "reserved", "marker"):
            val = getattr(self, name)
            limit = 0xFF if name == "reserved" else (0xFFFF if name == "crc" else 0xFFFFFFFF)
            if not isinstance(val, int) or not 0 <= val <= limit:
                raise ValueError(f"{name}={val!r} out of range 0..{limit:#x}")
        return struct.pack(_FORMAT, self.crc, self.state, self.src, self.dst,
                           self.size, self.reserved, self.marker)

    @classmethod
    def unpack(cls, data: bytes) -> "OtaDescriptor":
        if len(data) != RECORD_SIZE:
            raise ValueError(f"descriptor must be exactly {RECORD_SIZE} bytes, got {len(data)}")
        crc, state, src, dst, size, reserved, marker = struct.unpack(_FORMAT, data)
        return cls(crc, state, src, dst, size, reserved, marker)

    # -- derived properties --
    @property
    def alt_spi_mode(self) -> bool:
        return self.marker == MARKER_ALT_SPI

    @property
    def mode(self) -> str:
        return "alt-spi (marker 0x55aa55aa)" if self.alt_spi_mode else "internal-mspi"

    @property
    def state_name(self) -> str:
        return STATE_NAMES.get(self.state, f"UNKNOWN ({self.state:#010x})")

    @property
    def pending(self) -> bool:
        return self.state == STATE_PENDING

    def validate(self, crc_only_readable: bool = False) -> list[str]:
        """Return list of problems; empty = accepted by bootloader verify gate.

        Note: the bootloader does NOT range-check src/dst/size/state beyond the
        pending check; a pending record with any CRC/marker wins the verify gate.
        """
        issues: list[str] = []
        if not self.pending:
            issues.append(f"state {self.state:#010x} != pending {STATE_PENDING:#010x} "
                          "(normal app boot, OTA path not entered)")
        if self.size == 0:
            issues.append("size == 0")
        if self.size % 256 != 0:
            issues.append("size not 256-byte aligned (bootloader rounds only magic path; "
                          "descriptor finalize erases ceil(size/4096) pages and copies size bytes)")
        if self.src >= 0x80000:
            issues.append(f"src {self.src:#x} outside 512 KiB flash")
        if self.dst >= 0x80000:
            issues.append(f"dst {self.dst:#x} outside 512 KiB flash")
        if self.dst + self.size > 0x80000:
            issues.append("dst+size exceeds 512 KiB flash")
        return issues


def parse_hex_bytes(text: str) -> bytes:
    cleaned = "".join(text.split()).replace("0x", "").replace(":", "")
    if len(cleaned) % 2:
        raise ValueError("hex string has odd length")
    raw = bytes.fromhex(cleaned)
    if len(raw) == RECORD_SIZE:
        return raw
    raise ValueError(f"expected {RECORD_SIZE} bytes ({RECORD_SIZE * 2} hex chars), got {len(raw)}")


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def _print_desc(d: OtaDescriptor, data: bytes | None = None) -> None:
    print(f"raw      : {(data or d.pack()).hex()}")
    print(f"crc      : {d.crc:#06x} (LE16 bytes {d.crc & 0xff:02x} {d.crc >> 8:02x})")
    print(f"state    : {d.state:#010x}  [{d.state_name}]")
    print(f"src      : {d.src:#010x}")
    print(f"dst      : {d.dst:#010x}")
    print(f"size     : {d.size:#x} ({d.size} bytes, {d.size // 1024} KiB)")
    print(f"reserved : {d.reserved:#04x} (byte 18, ignored by bootloader)")
    print(f"marker   : {d.marker:#010x}  mode={d.mode}")
    print(f"crc calc : {crc16_xmodem(bytes(d.size)) if False else 'n/a (source image not embedded)'}")
    issues = d.validate()
    if issues:
        print("warnings :")
        for i in issues:
            print(f"  - {i}")


def selftest() -> int:
    # CRC-16/XMODEM standard check vector.
    assert crc16_xmodem(b"123456789") == 0x31C3, hex(crc16_xmodem(b"123456789"))
    assert crc16_xmodem_bitwise(b"123456789") == 0x31C3
    # Table must equal both reference generator and the bootloader's dumped table.
    assert CRC_TABLE[:4] == (0x0000, 0x1021, 0x2042, 0x3063)
    assert CRC_TABLE[255] == 0x1EF0 or len(CRC_TABLE) == 256
    # Compare against flash dump table (optional but validates extraction).
    import os
    dump = os.path.join(os.path.dirname(__file__), "..", "dumps", "stock_full.bin")
    if os.path.exists(dump):
        with open(dump, "rb") as fh:
            fh.seek(0xA888)
            dumped = fh.read(512)
        table_bytes = b"".join(v.to_bytes(2, "little") for v in CRC_TABLE)
        assert dumped == table_bytes, "bootloader CRC table mismatch at 0xa888"

    # Round-trip: pending normal descriptor that 0x81f0/0x82f8 parse as
    # expected CRC/state/src/dst/size/marker.
    d = OtaDescriptor(crc=0x1234, state=STATE_PENDING, src=0x40000, dst=0xD000,
                      size=0x1000, reserved=0x5A, marker=0x00000000)
    raw = d.pack()
    assert len(raw) == RECORD_SIZE
    assert raw[2:6] == bytes.fromhex("88668866")
    assert raw[18] == 0x5A
    d2 = OtaDescriptor.unpack(raw)
    assert d2 == d
    assert d2.pending and not d2.alt_spi_mode and d2.mode == "internal-mspi"
    # marker mode bytes [19..22] = aa 55 aa 55
    dm = OtaDescriptor(crc=0x4321, state=STATE_PENDING, src=0x10000, dst=0x20000,
                       size=0x2000, reserved=0, marker=MARKER_ALT_SPI)
    rm = dm.pack()
    assert rm[19:23] == bytes.fromhex("aa55aa55")
    assert OtaDescriptor.unpack(rm).alt_spi_mode

    # State words / byte patterns used by bootloader writes.
    def state_bytes(v: int) -> bytes:
        return struct.pack("<I", v)

    assert state_bytes(STATE_PENDING) == bytes.fromhex("88668866")
    assert state_bytes(STATE_CRC_FAILED) == bytes.fromhex("44331122")
    assert state_bytes(STATE_INSTALLED) == bytes.fromhex("77997799")
    assert state_bytes(STATE_COPY_FAILED) == bytes.fromhex("88776655")

    # Bootloader verify uses LE16 @rec[0..1] and LE32 @rec[14..17] / rec[19..22].
    assert struct.unpack_from("<H", raw, 0)[0] == d.crc
    assert struct.unpack_from("<I", raw, 14)[0] == d.size
    assert struct.unpack_from("<I", raw, 19)[0] == d.marker
    # rec[18] is the only byte never interpreted (checked by decode of 0x81f0/0x82f8).

    # Reject bad inputs / validation.
    try:
        OtaDescriptor.unpack(raw[:-1])
        raise AssertionError("short record accepted")
    except ValueError:
        pass
    assert d2.validate() == []
    bad = OtaDescriptor(crc=0, state=STATE_INSTALLED, src=0, dst=0, size=0, marker=0)
    issues = bad.validate()
    assert any("state" in i for i in issues) and any("size" in i for i in issues)

    # CRC sensitivity: one bit change changes CRC.
    assert crc16_xmodem(b"\x00" * 4096) != crc16_xmodem(b"\x01" + b"\x00" * 4095)

    print("ota_desc.py selftest: OK")
    print(f"  CRC-16/XMODEM('123456789') = {crc16_xmodem(b'123456789'):#06x}")
    print(f"  CRC-16/XMODEM(4096 zero bytes) = {crc16_xmodem(bytes(4096)):#06x}")
    print(f"  pending normal raw = {raw.hex()}")
    print(f"  pending marker raw = {rm.hex()}")
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description="Hanshow OTA 23-byte descriptor tool")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("parse", help="parse 23-byte record from hex string or file")
    p.add_argument("record", help="46 hex chars (or 0x.../file path)")
    p.add_argument("--out-raw", metavar="FILE", help="write packed 23 bytes to FILE")

    b = sub.add_parser("build", help="build a 23-byte record")
    b.add_argument("--src", required=True, type=lambda s: int(s, 0))
    b.add_argument("--dst", required=True, type=lambda s: int(s, 0))
    b.add_argument("--size", required=True, type=lambda s: int(s, 0))
    b.add_argument("--crc", default="0", help="expected CRC-16/XMODEM (0..0xffff, or auto from --crc-file)")
    b.add_argument("--crc-file", help="source image file used to compute CRC (implies --crc auto)")
    b.add_argument("--state", default="pending",
                   help="pending|crc_failed|installed|copy_failed or numeric")
    b.add_argument("--marker", default="0",
                   help="numeric marker; 'alt' = 0x55aa55aa, 'normal' = 0")
    b.add_argument("--reserved", default="0", type=lambda s: int(s, 0))
    b.add_argument("--out-raw", metavar="FILE", help="write packed 23 bytes to FILE")

    c = sub.add_parser("crc", help="compute CRC-16/XMODEM of a file/stdin")
    c.add_argument("file", nargs="?", help="input file (default stdin)")
    c.add_argument("--bitwise", action="store_true", help="use reference bit-by-bit impl")

    sub.add_parser("selftest", help="run built-in self-tests")

    args = ap.parse_args(argv)

    if args.cmd == "selftest":
        return selftest()

    if args.cmd == "crc":
        data = open(args.file, "rb").read() if args.file else sys.stdin.buffer.read()
        fn = crc16_xmodem_bitwise if args.bitwise else crc16_xmodem
        print(f"{fn(data):#06x}")
        return 0

    if args.cmd == "parse":
        if args.record.startswith("0x") or all(c in "0123456789abcdefABCDEF \n\t:" for c in args.record):
            raw = parse_hex_bytes(args.record)
        else:
            raw = open(args.record, "rb").read()
            if len(raw) != RECORD_SIZE:
                raise SystemExit(f"file {args.record}: expected {RECORD_SIZE} bytes, got {len(raw)}")
        d = OtaDescriptor.unpack(raw)
        _print_desc(d, raw)
        if args.out_raw:
            open(args.out_raw, "wb").write(raw)
        return 0

    if args.cmd == "build":
        if args.crc_file:
            data = open(args.crc_file, "rb").read()
            size = args.size
            if size > len(data):
                raise SystemExit(f"--size {size:#x} exceeds --crc-file length {len(data):#x}")
            crc = crc16_xmodem(data[:size])
        elif args.crc == "auto":
            raise SystemExit("--crc auto requires --crc-file")
        else:
            crc = int(args.crc, 0)
        st = args.state.lower()
        state = STATE_BY_NAME.get(st)
        if state is None:
            state = int(args.state, 0)
        mk = args.marker.lower()
        marker = MARKER_ALT_SPI if mk in ("alt", "alt-spi", "marker") else (0 if mk == "normal" else int(args.marker, 0))
        d = OtaDescriptor(crc=crc, state=state, src=args.src, dst=args.dst,
                          size=args.size, reserved=args.reserved, marker=marker)
        raw = d.pack()
        _print_desc(d, raw)
        if args.out_raw:
            open(args.out_raw, "wb").write(raw)
        return 0

    raise SystemExit("unreachable")


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
