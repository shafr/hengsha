#!/usr/bin/env python3
"""Linux BLE CLI tester & Self-OTA uploader for TagAP Orchestrator (TagAP-*).

Implements the exact TagAP BLE GATT Binary Protocol v1 (docs/tag_ap_design.md §4).

Usage:
  .venv/bin/python3 tools/tagap_ble.py info
  .venv/bin/python3 tools/tagap_ble.py epd --full
  .venv/bin/python3 tools/tagap_ble.py sniff --seconds 30
  .venv/bin/python3 tools/tagap_ble.py tags
  .venv/bin/python3 tools/tagap_ble.py ota firmware/tag_ap/build/tag_ap_app.bin
"""
from __future__ import annotations

import argparse
import asyncio
import struct
import sys
import time

from bleak import BleakClient, BleakScanner

UUID_SVC  = "48530001-3530-524e-4150-68616e677368"
UUID_CTRL = "48530002-3530-524e-4150-68616e677368"
UUID_BULK = "48530003-3530-524e-4150-68616e677368"
UUID_STAT = "48530004-3530-524e-4150-68616e677368"

CMD_GET_INFO        = 0x01
CMD_START_SNIFF     = 0x02
CMD_GET_TAGS        = 0x03
CMD_JOB_BEGIN       = 0x04
CMD_JOB_START       = 0x05
CMD_GET_JOB_STATUS  = 0x06
CMD_EPD_REFRESH     = 0x07
CMD_ENTER_SLEEP     = 0x08
CMD_SET_CONFIG      = 0x09
CMD_UNLOCK          = 0x0A
CMD_SET_PIN         = 0x0B
CMD_REVEAL_PIN      = 0x0C
CMD_SELF_OTA_BEGIN  = 0x10
CMD_SELF_OTA_COMMIT = 0x11

EVT_ACK          = 0x80
EVT_INFO         = 0x81
EVT_READY        = 0x82
EVT_BULK_ACK     = 0x83
EVT_JOB_ACCEPTED = 0x84
EVT_JOB_STATUS   = 0x85
EVT_TAG_PAGE     = 0x86


def crc16_xmodem(data: bytes, init: int = 0) -> int:
    crc = init & 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def compute_unlock_token(nonce: int, pin: str) -> int:
    p6 = pin.strip().zfill(6)[:6].encode("ascii")
    n4 = struct.pack("<I", nonce & 0xFFFFFFFF)
    lo = crc16_xmodem(n4 + p6 + b"T1")
    hi = crc16_xmodem(p6 + n4 + b"A2")
    return (hi << 16) | lo


async def get_info_and_maybe_unlock(client: BleakClient, q: asyncio.Queue[bytes], pin: str | None, seq: int = 1):
    await client.write_gatt_char(UUID_CTRL, bytes([CMD_GET_INFO, seq & 0xFF]), response=True)
    while True:
        rsp = await asyncio.wait_for(q.get(), timeout=10.0)
        if rsp and rsp[0] == EVT_INFO:
            break
    info = {
        "err": rsp[2],
        "fw": f"v{rsp[3]}.{rsp[4]}.{rsp[5]}",
        "eslid": "-".join(f"{b:02X}" for b in rsp[6:10]),
        "batt_mv": struct.unpack_from("<H", rsp, 10)[0],
        "smax": struct.unpack_from("<I", rsp, 12)[0],
        "tags": rsp[16],
        "partials": rsp[17],
        "caps": struct.unpack_from("<H", rsp, 18)[0],
        "temp": struct.unpack_from("<b", rsp, 20)[0],
        "proto": rsp[21],
        "auto_sleep_min": struct.unpack_from("<H", rsp, 22)[0] if len(rsp) >= 24 else 0,
        "auth_flags": rsp[24] if len(rsp) >= 30 else 0x02,
        "nfc_rem_s": rsp[25] if len(rsp) >= 30 else 0,
        "nonce": struct.unpack_from("<I", rsp, 26)[0] if len(rsp) >= 30 else 0,
    }
    pin_en = bool(info["auth_flags"] & 1)
    unlocked = bool(info["auth_flags"] & 2)
    if pin_en and not unlocked and pin is not None:
        tok = compute_unlock_token(info["nonce"], pin)
        await client.write_gatt_char(UUID_CTRL, struct.pack("<BBI", CMD_UNLOCK, (seq + 1) & 0xFF, tok), response=True)
        while True:
            ack = await asyncio.wait_for(q.get(), timeout=5.0)
            if ack and ack[0] == EVT_ACK:
                if ack[2] != 0:
                    raise RuntimeError(f"CMD_UNLOCK rejected: err={ack[2]}")
                info["auth_flags"] |= 2
                break
    return info


async def find_tagap(address: str | None = None, timeout: float = 10.0):
    devs = await BleakScanner.discover(timeout=timeout, return_adv=True)
    for addr, (dev, adv) in devs.items():
        if address and addr.lower() != address.lower():
            continue
        uuids = [u.lower() for u in (adv.service_uuids or [])]
        if address or UUID_SVC in uuids or (dev.name and dev.name.startswith("TagAP-")):
            mfg = adv.manufacturer_data.get(0xFFFF)
            extra = ""
            if mfg and len(mfg) >= 14:
                ver, st, jseq, err, a0, a1, rssi, batt, tcnt = struct.unpack_from("<BBBBBBbHB", mfg, 0)
                eslid = "-".join(f"{b:02X}" for b in mfg[10:14])
                extra = f" id={eslid} state={st} batt={batt}mV tags={tcnt} ack={a0:02x}{a1:02x}"
            print(f"Found {dev.name} [{addr}] rssi={adv.rssi}{extra}")
            return dev
    raise SystemExit("No TagAP-* device found over BLE")


async def run_cmd(a) -> int:
    dev = await find_tagap(a.addr)
    addr = dev.address
    q: asyncio.Queue[bytes] = asyncio.Queue()

    def on_notify(_sender, data: bytearray):
        q.put_nowait(bytes(data))

    async def wait_evt(want_evt: int, timeout: float = 10.0) -> bytes:
        deadline = time.time() + timeout
        while True:
            rem = deadline - time.time()
            if rem <= 0:
                raise TimeoutError(f"Timeout waiting for evt 0x{want_evt:02x}")
            pkt = await asyncio.wait_for(q.get(), timeout=rem)
            if pkt and pkt[0] == want_evt:
                return pkt

    async with BleakClient(dev, timeout=20.0) as client:
        if hasattr(client._backend, "_acquire_mtu"):
            await client._backend._acquire_mtu()
        print(f"Connected to {addr} (mtu={client.mtu_size})")
        await client.start_notify(UUID_STAT, on_notify)
        await asyncio.sleep(0.15)

        if a.cmd == "info":
            inf = await get_info_and_maybe_unlock(client, q, a.pin, seq=1)
            af = inf["auth_flags"]
            print(f"EVT_INFO err={inf['err']}: fw={inf['fw']} id={inf['eslid']} batt={inf['batt_mv']}mV "
                  f"staging={inf['smax']}B tags={inf['tags']} partials={inf['partials']} "
                  f"caps=0x{inf['caps']:04x} temp={inf['temp']}C proto={inf['proto']} "
                  f"auto_sleep={inf['auto_sleep_min']}m pin_en={int(bool(af & 1))} "
                  f"unlocked={int(bool(af & 2))} nfc={inf['nfc_rem_s']}s nonce=0x{inf['nonce']:08x}")
            return 0 if inf["err"] == 0 else 1

        if a.pin is not None:
            await get_info_and_maybe_unlock(client, q, a.pin, seq=1)

        if a.cmd == "set-pin":
            if a.new_pin.lower() == "off":
                pkt = bytes([CMD_SET_PIN, 2, 0])
            else:
                p6 = a.new_pin.strip()
                if len(p6) != 6 or not p6.isdigit():
                    raise SystemExit("PIN must be 6 digits or 'off'")
                pkt = bytes([CMD_SET_PIN, 2, 1]) + p6.encode("ascii")
            await client.write_gatt_char(UUID_CTRL, pkt, response=True)
            rsp = await wait_evt(EVT_ACK)
            print(f"SET_PIN err={rsp[2]}")
            return 0 if rsp[2] == 0 else 1

        if a.cmd == "reveal-pin":
            await client.write_gatt_char(UUID_CTRL, bytes([CMD_REVEAL_PIN, 2]), response=True)
            rsp = await wait_evt(EVT_ACK)
            print(f"REVEAL_PIN err={rsp[2]}")
            return 0 if rsp[2] == 0 else 1

        if a.cmd == "epd":
            await client.write_gatt_char(UUID_CTRL, bytes([CMD_EPD_REFRESH, 1, 1 if a.full else 0]), response=True)
            rsp = await wait_evt(EVT_ACK)
            print(f"EVT_ACK err={rsp[2]}")
            return 0 if rsp[2] == 0 else 1

        if a.cmd == "sleep":
            await client.write_gatt_char(UUID_CTRL, struct.pack("<BBH", CMD_ENTER_SLEEP, 1, a.seconds), response=True)
            rsp = await wait_evt(EVT_ACK)
            print(f"ENTER_SLEEP accepted (err={rsp[2]}, auto_wake={a.seconds}s)")
            return 0 if rsp[2] == 0 else 1

        if a.cmd == "sniff":
            pkt = struct.pack("<BBHBB", CMD_START_SNIFF, 1, a.seconds, a.ch, 1 if a.clear else 0)
            await client.write_gatt_char(UUID_CTRL, pkt, response=True)
            rsp = await wait_evt(EVT_ACK)
            print(f"START_SNIFF accepted (err={rsp[2]}), waiting {a.seconds + 5}s for ch {a.ch} sniff + EPD...")

        if a.cmd == "tags":
            return await fetch_tags(client, q)

        if a.cmd == "led":
            eslid = bytes.fromhex(a.eslid.replace("-", "").replace(":", ""))
            wkup = bytes.fromhex(a.wkup)
            # job_type=2 (LED_BLINK), wkup[4], eslid[4], set_ch, grp_ch, data_ch, netmask, sid, page_id, aux(u16), payload_len(u32), crc16(u16)
            jb = struct.pack("<BB B 4s 4s BBBBBB H I H",
                             CMD_JOB_BEGIN, 1, 2, wkup, eslid,
                             a.ch, a.ch, a.ch, a.netmask, 1, 0, a.dur, 0, 0)
            await client.write_gatt_char(UUID_CTRL, jb, response=True)
            rsp = await wait_evt(EVT_READY, timeout=10.0)
            if rsp[2] != 0:
                raise SystemExit(f"JOB_BEGIN failed: err={rsp[2]}")
            js = struct.pack("<BBBHBB", CMD_JOB_START, 2, 1, 1800, 1, 4)
            await client.write_gatt_char(UUID_CTRL, js, response=True)
            rsp = await wait_evt(EVT_JOB_ACCEPTED, timeout=10.0)
            print(f"LED job accepted (err={rsp[2]}, seq={rsp[3]}), waiting 26s for RF + EPD...")

        if a.cmd == "rf-ota":
            raw = open(a.image, "rb").read()
            if raw[8:12] == b"KNLT":
                import importlib.util, os
                spec = importlib.util.spec_from_file_location(
                    "ota_manifest", os.path.join(os.path.dirname(__file__), "ota_manifest.py")
                )
                om = importlib.util.module_from_spec(spec)
                spec.loader.exec_module(om)
                raw = om.build_manifest(raw)
                print(f"Wrapped {a.image} into stock 0x40000 manifest ({len(raw)} B = {(len(raw)+19)//20} chunks)")
            else:
                print(f"Using pre-wrapped manifest {a.image} ({len(raw)} B = {(len(raw)+19)//20} chunks)")
            eslid = bytes.fromhex(a.eslid.replace("-", "").replace(":", ""))
            wkup = bytes.fromhex(a.wkup)
            crc = crc16_xmodem(raw)
            jb = struct.pack("<BB B 4s 4s BBBBBB H I H",
                             CMD_JOB_BEGIN, 1, 4, wkup, eslid,
                             a.ch, a.ch, a.ch, a.netmask, a.sid, 0, 0, len(raw), crc)
            await client.write_gatt_char(UUID_CTRL, jb, response=True)
            rsp = await wait_evt(EVT_READY, timeout=15.0)
            if rsp[2] != 0:
                raise SystemExit(f"JOB_BEGIN (RF_OTA) failed: err={rsp[2]}")
            chunk_sz, win_sz = struct.unpack_from("<HB", rsp, 3)
            print(f"Staging erased! Uploading manifest ({len(raw)} B, chunk={chunk_sz}, win={win_sz})...")
            t0 = time.time()
            total_blks = (len(raw) + chunk_sz - 1) // chunk_sz
            blk = 0
            while blk < total_blks:
                while not q.empty():
                    q.get_nowait()
                win_end = min(blk + win_sz, total_blks)
                for b in range(blk, win_end):
                    off = b * chunk_sz
                    await client.write_gatt_char(UUID_BULK, struct.pack("<H", b) + raw[off:off+chunk_sz], response=False)
                    await asyncio.sleep(0.018)
                try:
                    ack = await wait_evt(EVT_BULK_ACK, timeout=3.0)
                except TimeoutError:
                    continue
                blk = struct.unpack_from("<HI", ack, 3)[0]
                if blk % (win_sz * 16) == 0 or blk == total_blks:
                    print(f"  [{blk * 100 // total_blks:3d}%] {blk}/{total_blks} blks ({time.time()-t0:.1f}s)")
            js = struct.pack("<BBBHBB", CMD_JOB_START, 2, 1, 1800, 1, 4)
            await client.write_gatt_char(UUID_CTRL, js, response=True)
            rsp = await wait_evt(EVT_JOB_ACCEPTED, timeout=10.0)
            print(f"RF_OTA job accepted (err={rsp[2]}, seq={rsp[3]}) — orchestrator will now stream class 0x20!")
            return 0

        if a.cmd == "ota":
            raw = open(a.image, "rb").read()
            if raw[8:12] != b"KNLT":
                raise SystemExit("Missing KNLT magic at +0x08")
            copy_sz = struct.unpack_from("<I", raw, 0x1A)[0]
            crc = crc16_xmodem(raw)
            print(f"Self-OTA: {a.image} ({len(raw)} B, +0x1A=0x{copy_sz:x}, CRC=0x{crc:04x})")

            pkt = struct.pack("<BBIHI", CMD_SELF_OTA_BEGIN, 1, len(raw), crc, 0x0000D000)
            await client.write_gatt_char(UUID_CTRL, pkt, response=True)
            rsp = await wait_evt(EVT_READY, timeout=15.0)
            if rsp[2] != 0:
                raise SystemExit(f"SELF_OTA_BEGIN failed: err={rsp[2]}")
            chunk_sz, win_sz = struct.unpack_from("<HB", rsp, 3)
            print(f"Staging erased! Streaming chunk_sz={chunk_sz} B, window={win_sz}...")

            t0 = time.time()
            total_blks = (len(raw) + chunk_sz - 1) // chunk_sz
            blk = 0
            retries = 0
            while blk < total_blks:
                # Drain any stale notifications before sending window
                while not q.empty():
                    q.get_nowait()
                win_end = min(blk + win_sz, total_blks)
                for b in range(blk, win_end):
                    off = b * chunk_sz
                    chunk = raw[off : off + chunk_sz]
                    await client.write_gatt_char(UUID_BULK, struct.pack("<H", b) + chunk, response=False)
                    await asyncio.sleep(0.018)  # allow 256-B SPI flash page write to settle
                try:
                    ack = await wait_evt(EVT_BULK_ACK, timeout=3.0)
                except TimeoutError:
                    retries += 1
                    print(f"  window timeout at blk {blk}, resyncing...")
                    # Send block 0xFFFF or repeat blk to trigger immediate resync ACK
                    continue
                err = ack[2]
                next_blk, written = struct.unpack_from("<HI", ack, 3)
                if err != 0:
                    retries += 1
                    print(f"  resync err={err} -> blk {next_blk}")
                    await asyncio.sleep(0.04)
                blk = next_blk
                if blk % (win_sz * 8) == 0 or blk == total_blks:
                    pct = blk * 100 // total_blks
                    print(f"  [{pct:3d}%] {written}/{len(raw)} B  (retries={retries}, {time.time() - t0:.1f}s)")

            print("Committing Self-OTA (CRC verify + 0x7C000 descriptor + reboot)...")
            await client.write_gatt_char(UUID_CTRL, struct.pack("<BBH", CMD_SELF_OTA_COMMIT, 2, crc), response=True)
            rsp = await wait_evt(EVT_ACK, timeout=15.0)
            if rsp[2] != 0:
                raise SystemExit(f"SELF_OTA_COMMIT failed: err={rsp[2]}")
            print(f"PASS: Self-OTA committed in {time.time() - t0:.1f}s! Tag rebooting via stock bootloader...")
            return 0
    if a.cmd == "sniff":
        await asyncio.sleep(a.seconds + 5)
        return await run_tags_only(addr)
    if a.cmd == "led":
        await asyncio.sleep(26)
        dev2 = await find_tagap(addr, timeout=15.0)
        q2: asyncio.Queue[bytes] = asyncio.Queue()
        async with BleakClient(dev2, timeout=20.0) as client:
            await client.start_notify(UUID_STAT, lambda _s, d: q2.put_nowait(bytes(d)))
            await client.write_gatt_char(UUID_CTRL, bytes([CMD_GET_JOB_STATUS, 1]), response=True)
            while True:
                pkt = await asyncio.wait_for(q2.get(), timeout=10.0)
                if pkt and pkt[0] == EVT_JOB_STATUS:
                    jseq, jtype, stg, err, a0, a1, rssi, qr, ctot, cret, ms = struct.unpack_from("<BBBBBBbBHHI", pkt, 3)
                    print(f"JOB_STATUS seq={jseq} type={jtype} stage={stg} err={err} ack={a0:02x}{a1:02x} rssi={rssi}dBm qr={qr} time={ms}ms")
                    return 0 if err == 0 else 1
    return 0


async def fetch_tags(client: BleakClient, q: asyncio.Queue[bytes]) -> int:
    await client.write_gatt_char(UUID_CTRL, bytes([CMD_GET_TAGS, 1, 0, 64]), response=True)
    tags = []
    total = None
    while total is None or len(tags) < total:
        rsp = await asyncio.wait_for(q.get(), timeout=10.0)
        if rsp[0] != EVT_TAG_PAGE:
            continue
        total, start, cnt = rsp[3], rsp[4], rsp[5]
        off = 6
        for _ in range(cnt):
            rec = rsp[off : off + 16]
            off += 16
            eslid = "-".join(f"{b:02X}" for b in rec[0:4])
            wkup = rec[4:8].hex()
            sch, gch, dch, nm, rssi, flags, age = struct.unpack_from("<BBBBbBH", rec, 8)
            tags.append((eslid, wkup, sch, gch, dch, nm, rssi, age))
        if cnt == 0:
            break
    print(f"Discovered tags ({len(tags)}):")
    for t in tags:
        print(f"  {t[0]}  wkup={t[1]}  ch={t[2]}/{t[3]}/{t[4]}  nm={t[5]:3d}  rssi={t[6]:4d} dBm  age={t[7]}s")
    return 0


async def run_tags_only(addr: str) -> int:
    dev = await find_tagap(addr, timeout=15.0)
    q: asyncio.Queue[bytes] = asyncio.Queue()
    async with BleakClient(dev, timeout=20.0) as client:
        if hasattr(client._backend, "_acquire_mtu"):
            await client._backend._acquire_mtu()
        print(f"Reconnected (mtu={client.mtu_size})")
        await client.start_notify(UUID_STAT, lambda _s, d: q.put_nowait(bytes(d)))
        await asyncio.sleep(0.15)
        return await fetch_tags(client, q)


async def run_stress(addr: str | None, cycles: int, pause_s: float, pin: str | None = None) -> int:
    passed = 0
    times = []
    for i in range(1, cycles + 1):
        t0 = time.time()
        try:
            dev = await find_tagap(addr, timeout=10.0)
            addr = dev.address
            q: asyncio.Queue[bytes] = asyncio.Queue()
            async with BleakClient(dev, timeout=15.0) as client:
                if hasattr(client._backend, "_acquire_mtu"):
                    await client._backend._acquire_mtu()
                await client.start_notify(UUID_STAT, lambda _s, d: q.put_nowait(bytes(d)))
                await asyncio.sleep(0.15)
                inf = await get_info_and_maybe_unlock(client, q, pin, seq=i)
                await client.write_gatt_char(UUID_CTRL, bytes([CMD_GET_TAGS, (i + 2) & 0xFF, 0, 64]), response=True)
                got_tags = 0
                total_tags = None
                while total_tags is None or got_tags < total_tags:
                    pkt = await asyncio.wait_for(q.get(), timeout=5.0)
                    if pkt and pkt[0] == EVT_TAG_PAGE:
                        if pkt[2] != 0:
                            raise RuntimeError(f"GET_TAGS err={pkt[2]}")
                        total_tags = pkt[3]
                        got_tags += pkt[5]
                        if pkt[5] == 0:
                            break
                dt = time.time() - t0
                times.append(dt)
                passed += 1
                print(f"  [cycle {i:2d}/{cycles}] PASS  fw={inf['fw']} mtu={client.mtu_size} batt={inf['batt_mv']}mV tags={got_tags}/{inf['tags']} ({dt:.1f}s)")
        except Exception as e:
            dt = time.time() - t0
            print(f"  [cycle {i:2d}/{cycles}] FAIL  {type(e).__name__}: {e} ({dt:.1f}s)")
        if i < cycles:
            await asyncio.sleep(pause_s)
    avg = (sum(times) / len(times)) if times else 0.0
    print(f"STRESS SUMMARY: {passed}/{cycles} PASS (avg {avg:.1f}s/cycle)")
    return 0 if passed == cycles else 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--addr", default=None, help="BLE MAC address (auto-discovers TagAP-* if omitted)")
    ap.add_argument("--pin", default=None, help="6-digit connection PIN (auto-unlocks if locked)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    sp = sub.add_parser("set-pin"); sp.add_argument("new_pin", help="6 digits or 'off'")
    sub.add_parser("reveal-pin")
    e = sub.add_parser("epd"); e.add_argument("--full", action="store_true")
    sl = sub.add_parser("sleep"); sl.add_argument("--seconds", type=int, default=0)
    st = sub.add_parser("stress"); st.add_argument("--cycles", type=int, default=10); st.add_argument("--pause", type=float, default=3.0)
    s = sub.add_parser("sniff"); s.add_argument("--seconds", type=int, default=30); s.add_argument("--ch", type=int, default=2); s.add_argument("--clear", action="store_true")
    sub.add_parser("tags")
    ld = sub.add_parser("led")
    ld.add_argument("eslid")
    ld.add_argument("--wkup", default="50450466")
    ld.add_argument("--ch", type=int, default=158)
    ld.add_argument("--netmask", type=int, required=True)
    ld.add_argument("--dur", type=int, default=30)
    ro = sub.add_parser("rf-ota")
    ro.add_argument("eslid")
    ro.add_argument("image", help="tag_ap_app.bin (auto-wrapped) or pre-wrapped .ota manifest")
    ro.add_argument("--wkup", default="50450466")
    ro.add_argument("--ch", type=int, default=158)
    ro.add_argument("--netmask", type=int, default=255)
    ro.add_argument("--sid", type=int, default=5)
    o = sub.add_parser("ota"); o.add_argument("image")
    a = ap.parse_args()
    if a.cmd == "stress":
        return asyncio.run(run_stress(a.addr, a.cycles, a.pause, a.pin))
    return asyncio.run(run_cmd(a))


if __name__ == "__main__":
    sys.exit(main())
