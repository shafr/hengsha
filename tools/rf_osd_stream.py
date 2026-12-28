#!/usr/bin/env python3
"""Hanshow Nebular 350R-N 2.4 GHz RF protocol & OSD image-stream builder.

Every byte layout, CRC polynomial/init, and bit-order is verified directly
against dumps/stock_full.bin (SHA256 2aace6f5...4aa2a37):
  - Link CRC (28B wire frame [26..27] BE): CRC-16/AUG-CCITT (poly 0x1021, init 0x1D0F)
  - Inner frame CRC (26B frame [24..25] LE, 0x1e8d0): CRC-16/XMODEM (init 0x0000)
    over frame[0..23] || id_4bytes (eslid for State 19 data, wakeUpId for State 13)
  - OSD stream CRC (0x181f0 / 0x1f654 / 0x186ec): CRC-16/XMODEM (init 0x0000)
    over stream[0..end_of_0x76_inclusive], stored LE16 immediately after 0x76
  - op 3 (0x1800c): 19-byte header + raw or GZIP (0x1f 0x8b, 0x1dda8) plane:
      [0]      = 0x03
      [1..4]   = LE32(14 + payload_len)   # 0x180b2 returns LE32(hdr[1..4]) + 5
      [5]      = page_id (0..7)
      [6]      = erase_slot_mask (0x00)
      [7]      = flags: low nibble 0=BW, 1=Red; bit4 (0x10) = GZIP compressed
      [8]      = 0x00
      [9]      = 0x00 (no XOR-diff, hdr_flags=0)
      [10]     = 0x00
      [11..12] = LE16(combined_crc16_xmodem)  # checked on plane 1 (BW+Red 10000B)
      [13..16] = LE32(uncompressed_len = 5000)
      [17..18] = LE16(uncompressed_plane_crc16_xmodem)  # checked by 0x18158 if gzip
  - op 5 (0x17fa8): 5 bytes: 05 00 00 <page_id> <keep_mask=0x00> -> commit + EPD refresh!
  - Framebuffer (200x200 BWR, 25B/row, 5000B/plane):
      BW  plane: 1 = WHITE, 0 = BLACK
      Red plane: 1 = NO-RED (white), 0 = RED (inverted by SSD16xx driver 0x3d3b8)
"""
from __future__ import annotations

import argparse
import gzip
import io
import struct
import sys

# 5x7 bitmap font for rendering crisp test labels
FONT_5X7 = {
    " ": [0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00],
    "!": [0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04],
    "-": [0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00],
    ".": [0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04],
    ":": [0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00],
    "0": [0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E],
    "1": [0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E],
    "2": [0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F],
    "3": [0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E],
    "4": [0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02],
    "5": [0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E],
    "6": [0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E],
    "7": [0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08],
    "8": [0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E],
    "9": [0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C],
    "A": [0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11],
    "B": [0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E],
    "C": [0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E],
    "D": [0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C],
    "E": [0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F],
    "F": [0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10],
    "G": [0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F],
    "H": [0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11],
    "I": [0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E],
    "K": [0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11],
    "L": [0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F],
    "M": [0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11],
    "N": [0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11],
    "O": [0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E],
    "P": [0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10],
    "R": [0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11],
    "S": [0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E],
    "T": [0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04],
    "U": [0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E],
    "V": [0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04],
    "W": [0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11],
    "X": [0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11],
    "Y": [0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04],
    "Z": [0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F],
}


def crc16_ccitt(data: bytes, init: int = 0x0000) -> int:
    crc = init & 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def crc16_xmodem(data: bytes, init: int = 0x0000) -> int:
    return crc16_ccitt(data, init)


def crc16_aug_ccitt(data: bytes, init: int = 0x1D0F) -> int:
    return crc16_ccitt(data, init)


def gzip_minimal(raw: bytes) -> bytes:
    """Produce a minimal 10-byte-header GZIP stream (no FNAME/FEXTRA, mtime=0)."""
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, compresslevel=9, mtime=0) as gz:
        gz.write(raw)
    return buf.getvalue()


def render_test_bwr(title: str = "RF OK!", subtitle: str = "2.4G STOCK",
                    flip_x: bool = False, flip_y: bool = True) -> tuple[bytes, bytes]:
    """Render a crisp 200x200 BWR test image (5000B BW + 5000B Red).

    Stock SSD16xx init (0x3d1c4) uses Data Entry Mode 0x11 = 0x01 (X++, Y--),
    scanning Y from 199 down to 0, so flip_y=True maps logical y=0 to the top.
    """
    W, H = 200, 200
    STRIDE = 25
    # 1 = white / no-red, 0 = black / red
    bw = bytearray([0xFF] * (H * STRIDE))
    red = bytearray([0xFF] * (H * STRIDE))

    def set_px(plane: bytearray, x: int, y: int, ink: bool):
        if 0 <= x < W and 0 <= y < H:
            px = (W - 1 - x) if flip_x else x
            py = (H - 1 - y) if flip_y else y
            idx = py * STRIDE + (px >> 3)
            bit = 7 - (px & 7)
            if ink:
                plane[idx] &= ~(1 << bit)
            else:
                plane[idx] |= (1 << bit)

    def fill_rect(plane: bytearray, x0: int, y0: int, x1: int, y1: int, ink: bool = True):
        for y in range(max(0, y0), min(H, y1)):
            for x in range(max(0, x0), min(W, x1)):
                set_px(plane, x, y, ink)

    def draw_text(plane: bytearray, text: str, x0: int, y0: int, scale: int = 4, ink: bool = True):
        cx = x0
        for ch in text.upper():
            glyph = FONT_5X7.get(ch, FONT_5X7[" "])
            for gy, row in enumerate(glyph):
                for gx in range(5):
                    if (row >> (4 - gx)) & 1:
                        fill_rect(plane, cx + gx * scale, y0 + gy * scale,
                                  cx + (gx + 1) * scale, y0 + (gy + 1) * scale, ink)
            cx += 6 * scale

    # Outer black border (6px)
    fill_rect(bw, 4, 4, 196, 10, True)
    fill_rect(bw, 4, 190, 196, 196, True)
    fill_rect(bw, 4, 4, 10, 196, True)
    fill_rect(bw, 190, 4, 196, 196, True)

    # Top red header banner (auto-centered)
    fill_rect(red, 14, 14, 186, 62, True)
    t_scale = 4 if len(title) <= 7 else (3 if len(title) <= 9 else 2)
    t_w = len(title) * 6 * t_scale - t_scale
    t_x = max(16, (W - t_w) // 2)
    t_y = 14 + (48 - 7 * t_scale) // 2
    draw_text(red, title, t_x, t_y, scale=t_scale, ink=False)  # white knockout text on red!

    # Middle black text (auto-scaled & centered so 11-char ESL-IDs fit cleanly)
    s_scale = 3 if len(subtitle) <= 9 else 2
    s_w = len(subtitle) * 6 * s_scale - s_scale
    s_x = max(14, (W - s_w) // 2)
    s_y = 70 + (54 - 7 * s_scale) // 2
    draw_text(bw, subtitle, s_x, s_y, scale=s_scale, ink=True)

    # Bottom bold black+red bars
    fill_rect(bw, 14, 132, 186, 152, True)
    fill_rect(red, 14, 160, 186, 182, True)

    return bytes(bw), bytes(red)


def build_op3_record(plane_bytes: bytes, page_id: int, plane_idx: int,
                     combined_crc: int, use_gzip: bool = True) -> bytes:
    """Build one OSD opcode 3 (0x1800c) record."""
    assert len(plane_bytes) == 5000
    assert 0 <= page_id <= 7
    assert plane_idx in (0, 1)

    plane_crc = crc16_xmodem(plane_bytes, 0x0000)
    if use_gzip:
        payload = gzip_minimal(plane_bytes)
        flags = 0x10 | plane_idx
    else:
        payload = plane_bytes
        flags = plane_idx

    # 0x180b2 returns LE32(hdr[1..4]) + 5; header is 19 bytes -> hdr[1..4] = 14 + len(payload)
    field_len = 14 + len(payload)
    hdr = struct.pack(
        "<BIBBBBBBHHIH"[:0] + "<BI6BHIH",
        0x03,
        field_len,
        page_id,
        0xFF,            # keep_mask (0x17c84 erases pages with bit=0; 0xFF keeps all!)
        flags,
        0x00,            # reserved
        0x00,            # xor-diff=0, hdr_flags=0
        0x00,            # reserved
        combined_crc if plane_idx == 1 else plane_crc,
        len(plane_bytes),  # uncompressed length (5000)
        plane_crc,         # uncompressed plane CRC (verified by 0x18158 when gzip)
    )
    assert len(hdr) == 19, len(hdr)
    return hdr + payload


def build_osd_image_stream(bw: bytes, red: bytes, page_id: int = 0, use_gzip: bool = True) -> bytes:
    """Build complete 0x181f0 OSD stream: op3(BW) + op3(Red) + op5(commit) + 0x76 + CRC16."""
    crc_bw = crc16_xmodem(bw, 0x0000)
    crc_both = crc16_xmodem(red, crc_bw)

    rec_bw = build_op3_record(bw, page_id=page_id, plane_idx=0, combined_crc=crc_bw, use_gzip=use_gzip)
    rec_red = build_op3_record(red, page_id=page_id, plane_idx=1, combined_crc=crc_both, use_gzip=use_gzip)
    rec_op5 = bytes([0x05, 0x00, 0x00, page_id, 0xFF])  # rec[4]=keep_mask (0x17c84 erases bit=0!)

    body = rec_bw + rec_red + rec_op5 + bytes([0x76])
    stream_crc = crc16_xmodem(body, 0x0000)
    return body + struct.pack("<H", stream_crc)


def wrap_inner_crc26(frame24: bytes, id4: bytes) -> bytes:
    """Append 2-byte LE CRC-16/XMODEM(frame24 || id4) -> 26-byte logical frame (0x1e8d0)."""
    assert len(frame24) == 24 and len(id4) == 4
    c = crc16_xmodem(frame24, 0x0000)
    c = crc16_xmodem(id4, c)
    return frame24 + struct.pack("<H", c)


def wrap_wire_crc(frame: bytes) -> bytes:
    """Append 2-byte BE CRC-16/AUG-CCITT (init 0x1D0F) -> wire payload for 500k TX."""
    c = crc16_aug_ccitt(frame, 0x1D0F)
    return frame + struct.pack(">H", c)


def build_stage1_wakeup(wakeup_id: bytes, countdown: int, timeout_nibble: int = 0x0A) -> bytes:
    """Build 8-byte wire frame (6B + 2B link CRC) for State 5 (Handler 1, class 0x40).

    Access code: {wakeUpId[0], wakeUpId[1], 0x00, wakeUpId[3]} on set_wkup_chn (config[18]).
    timeout_nibble=0x0A sets 0x8437cc[14]=8 -> ~8.1s RX window in State 19!
    """
    assert len(wakeup_id) == 4
    assert 0 <= countdown <= 0x1FFF
    f = bytearray(6)
    f[0] = 0x40 | ((countdown >> 8) & 0x1F)
    f[1] = countdown & 0xFF
    bit = wakeup_id[2] % 24
    f[2 + (bit >> 3)] |= 1 << (bit & 7)
    f[5] = timeout_nibble & 0xFF
    return wrap_wire_crc(bytes(f))


def build_stage2_group_select(wakeup_id: bytes, netmask: int, data_ch: int) -> bytes:
    """Build 28-byte wire frame (26B + 2B link CRC) for State 13 (class 0xC0).

    Access code: full wakeUpId[0..3] on grp_wkup_chn (config[19]).
    Sets tag's data channel (0x8430a0 = data_ch) and advances tag to State 19!
    """
    assert len(wakeup_id) == 4
    f = bytearray(24)
    f[0] = 0xC0
    f[1] = data_ch & 0xFF
    bit = netmask % 160
    f[2 + (bit >> 3)] |= 1 << (bit & 7)
    return wrap_wire_crc(wrap_inner_crc26(bytes(f), wakeup_id))


def build_data_chunks(osd_stream: bytes, eslid: bytes, sid: int = 1) -> list[bytes]:
    """Slice OSD stream into 28-byte wire frames (class 0x40, Handler 11)."""
    assert 1 <= sid <= 31
    assert len(eslid) == 4
    n_chunks = (len(osd_stream) + 19) // 20
    frames = []
    for idx in range(1, n_chunks + 1):
        chunk = osd_stream[(idx - 1) * 20 : idx * 20]
        if len(chunk) < 20:
            chunk = chunk + b"\x00" * (20 - len(chunk))
        kind = 3 if idx == n_chunks else 0
        x = (kind << 14) | (idx & 0x3FFF)
        f24 = struct.pack("<BHB", 0x40 | sid, x, 0x00) + chunk
        frames.append(wrap_wire_crc(wrap_inner_crc26(f24, eslid)))
    return frames


def build_query_ack(eslid: bytes, sid: int, seq: int, end_idx: int, query_class: int = 0x40) -> bytes:
    """Build 28-byte wire frame for State 19 Handler 15 (class 0x60) -> triggers State 26 ACK!"""
    f = bytearray(24)
    f[0] = 0x60 | (sid & 0x1F)
    f[1] = seq & 0xFF
    struct.pack_into("<H", f, 2, end_idx)
    f[4] = query_class & 0xE0
    return wrap_wire_crc(wrap_inner_crc26(bytes(f), eslid))


def build_end_session(eslid: bytes, sid: int = 1) -> bytes:
    """Build 28-byte wire frame for State 19 Handler 18 (class 0xE0) -> cleanly exits FSM!"""
    f = bytearray(24)
    f[0] = 0xE0 | (sid & 0x1F)
    return wrap_wire_crc(wrap_inner_crc26(bytes(f), eslid))


def selftest() -> int:
    assert crc16_aug_ccitt(b"123456789") == 0xE5CC
    assert crc16_xmodem(b"123456789") == 0x31C3

    bw, red = render_test_bwr("RF OK!", "2.4G STOCK")
    assert len(bw) == 5000 and len(red) == 5000

    stream = build_osd_image_stream(bw, red, page_id=0, use_gzip=True)
    # Verify stream parses identically to 0x181f0!
    off = 0
    for expected_plane in (0, 1):
        assert stream[off] == 0x03
        flen = struct.unpack_from("<I", stream, off + 1)[0]
        flags = stream[off + 7]
        assert (flags & 0x0F) == expected_plane and (flags & 0x10)
        uncomp_len = struct.unpack_from("<I", stream, off + 13)[0]
        assert uncomp_len == 5000
        comp = stream[off + 19 : off + 5 + flen]
        assert comp[:2] == b"\x1f\x8b"
        raw = gzip.decompress(comp)
        assert len(raw) == 5000
        assert crc16_xmodem(raw) == struct.unpack_from("<H", stream, off + 17)[0]
        off += flen + 5
    assert stream[off : off + 5] == b"\x05\x00\x00\x00\xff"
    off += 5
    assert stream[off] == 0x76
    want_crc = crc16_xmodem(stream[: off + 1])
    got_crc = struct.unpack_from("<H", stream, off + 1)[0]
    assert want_crc == got_crc

    eslid = bytes.fromhex("45553d2d")
    wkup = bytes.fromhex("50450466")
    chunks = build_data_chunks(stream, eslid, sid=1)
    s1 = build_stage1_wakeup(wkup, countdown=10)
    s2 = build_stage2_group_select(wkup, netmask=0x50, data_ch=0x9E)
    q = build_query_ack(eslid, sid=1, seq=1, end_idx=len(chunks), query_class=0x40)
    end = build_end_session(eslid, sid=1)
    assert len(s1) == 8 and len(s2) == 28 and len(q) == 28 and len(end) == 28
    print(f"rf_osd_stream.py selftest OK: stream={len(stream)} B -> {len(chunks)} RF chunks (28B each)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["selftest"])
    a = ap.parse_args()
    if a.cmd == "selftest":
        return selftest()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
