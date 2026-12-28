# Task — refresh the image on a STOCK tag over 2.4 GHz RF (no firmware change)

**Goal:** push a new 200×200 BWR picture to an *unmodified* Hanshow Nebular 350R-N
(stock firmware intact) over its native 2.4 GHz radio, the way the real Access Point
does — i.e. emulate the AP's **downlink** and **uplink RX** well enough that the stock
app wakes, ingests an OSD image stream, ACKs completion, and refreshes the panel.
**No OTA, no custom firmware, no SWS writes to the target tag.**

**Status (2026-12-21 — END-TO-END VISUALLY PROVEN LIVE ON 2/2 UNMODIFIED TAGS!):**
- **Static RE of the entire air protocol is complete** (`stock_full.bin` *(local capture, excluded)*, SHA256
  `2aace6f5…4aa2a37`, `imgB` disassembly *(local, excluded)*): PHY direction, exact modem registers (`0x27a38`),
  3-stage wakeup/data FSM (`ser_wor_time = 16 s`, 10 ms slots, Stage 1/2/3/Query-ACK/End),
  inner frame CRC-16/XMODEM (`0x1e8d0`), and GZIP `op 3` + `op 5` (`keep_mask=0xFF`!) +
  `0x76` OSD stream format are all pinned to exact flash addresses.
- **Live bidirectional 2.4 GHz RF image updates VISUALLY PROVEN on 2/2 unmodified stock
  350R-N tags** using violet (`/dev/ttyUSB1`) as a RAM-boot AP transceiver (zero flash writes):
  - **`45-5E-92-2D`** (`netmask=28`): `class 0x80` LED + `0x60` Query → State 26 ACK
    (`ctrl=0x61, ack=40 06, -45 dBm`), then 200×200 BWR GZIP image → State 26 ACK
    **`ack=40 04` (complete, 1st query)** + `0xE0` End Session → visually confirmed upright
    (`tag-new.jpg`), then updated with its own ESL-ID (`RF OK! / 45-5E-92-2D`).
  - **`45-55-3D-2D`** (`netmask=60`): 200×200 BWR GZIP image → State 26 ACK
    **`ack=40 04` (complete, 1st query, `-42 dBm`)** + `0xE0` End Session → visually
    confirmed (`RF OK! / 45-55-3D-2D`).
- **Critical live-verified subtleties:**
  - `op 5` `rec[4]` (and `op 3` `hdr[6]`) is a **`keep_mask`** passed to `0x17c84`, which
    erases every page whose bit is `0` — must be **`0xFF`** (or `1 << page_id`), NOT `0x00`!
  - Stock SSD16xx init (`0x3d1c4`) uses Data Entry Mode `0x11 = 0x01` (`X++`, `Y--`), so
    pixel rows must use **`flip_y=True` (`py = 199 - y`)** for upright, un-mirrored output.
- **Ready-to-use tooling:**
  - **`tools/rf_send_image.py`** + **`tools/rf_tags.json`** (38 discovered tags): upload any
    PNG/JPG/BMP/GIF/WebP by ESL-ID (`--eslid 45-5E-92-2D --image photo.png`), with `--preview`,
    `--dry-run`, `--dither`, and `--discover`.
  - `firmware/ap_emu` (`firmware/ap_emu/build/ap_emu.bin`, 7,990 B RAM-boot),
    `tools/ap_emu_run.py` (`sniff`/`led`/`image`), and `tools/rf_osd_stream.py` (`selftest` PASS).

> Scope note: there are two non-firmware ways to repaint a stock tag. This doc covers
> the **RF** one (route 3 in `docs/display_partition.md` §6.4). The **SWS** one (write
> the image partition over the wire + flip the page with NFC `cmd 0x00`, no radio at
> all) is route 2. Neither changes firmware.

---

## 1. Major Correction: Exact RF Rate & Direction (Disproves Earlier Assumption)

Earlier external-research notes (`progress/2026-12-21.md` §1–§4) assumed uplink = 500k
and downlink = 100k. **Direct machine-code RE of `imgB` disassembly *(local, excluded)* + our live `-55 dBm`
capture proves the exact opposite:**

| Direction | Link role | Real PHY / Rate | Exact stock path |
|---|---|---|---|
| **Uplink (Tag → AP)** | Periodic heartbeats (`CTRL 0x81`, `0x84`) & State 26 ACKs | **100 kbps simulated over `RF_MODE_PRIVATE_500K`** (5× bit-stretch) | `0x171c0` (`tx_cfg_3`) + `0x171f0`/`0x24358` → `rf_tx_500k_simulate_100k` (`0xf510`) using 5× stretcher `0xee58` |
| **Downlink (AP → Tag)** | Stage 1 wakeup, Stage 2 group-select, Stage 3 OSD/OTA/control frames | **Native `RF_MODE_PRIVATE_500K`** (`mask 0x80`, unwhitened) | `0x24268` (`rx_cfg_2`) / `0x1184c` / `0x124e0` → `0x243c4` (26 B + 2 B BE link CRC) |

*(Secondary TX/RX paths also exist in the binary: native 500k TX at `0x16f7c`/`0x16d84`
for `0x8d` when `[0x842fbc]==1`, and a 9-byte whitened class at `0x16ce0`/`0x11b38` using
the 32-byte XOR key `0x27d2c` + CRC16 + trailing `0x00` + per-byte bit-reverse. Neither
is used by the standard wakeup/OSD-image path.)*

### 1.1 Uplink PHY (Tag → AP: Heartbeats & ACKs)

- **Carrier / Channel:**
  - Heartbeats default to **`ch 2` (`2401.0 MHz`)** — hardcoded in `0x15216`
    (`0x8437cc[2] = 0x02`, persisted at flash `0x7d100`). Every **180 s**
    (`0x8437cc[12..13] = 0x00b4`), `0x1f23c` transmits **3× `CTRL 0x81`** (`0x1654c`)
    followed by **1× `CTRL 0x84`** (`0x16840`).
  - State 26 ACKs (`0x12a94`) use the same 100k-simulated TX format on **`data_ch`**
    (`*(u8*)0x8430a0`, chosen by the AP in Stage 2).
- **Modem config:** `RF_MODE_PRIVATE_500K` (`0x27a38`), **5-byte access/sync word**
  `1f 7c f0 c1 07` (`0x276e4`, which bit-reverses to `f8 3e 0f 83 e0 = stretch_5x(0xAA)`
  in `0x800408..0x80040c`), fixed DMA payload **`len = 180` (`0xb4`)** bytes.
- **Logical 36-byte pre-stretch frame** (`36 × 5 = 180 B` on air):
  ```
  [0..3]   aa aa aa aa   4-byte preamble
  [4..7]   52 56 78 53   4-byte sync word (from config 0x843058[2..5])
  [8..33]  payload[26]   26-byte logical heartbeat or State 26 ACK
  [34..35] crc16_be      2-byte BE CRC-16/AUG-CCITT (poly 0x1021, init 0x1D0F, 0xf4cc)
                         over payload[0..25]
  ```
- **Receiver decoding (implemented in `firmware/ap_emu/ap_emu_main.c`):**
  Lock with the exact 5-byte sync `1f 7c f0 c1 07` and `len = 180`, 5× majority-vote
  across phases `0..4`, search for the 32-bit sync `0x52567853` at any bit offset, then
  extract the 26 B payload + 2 B BE CRC and verify `CRC-16/AUG-CCITT`.

### 1.2 Downlink PHY (AP → Tag: Native `PRIVATE_500K`)

- **Modem registers (`0x27a38`):** 21 of 22 entries match Telink B85 SDK
  `tbl_rf_private_500k`; entry 15 is `0x0430 = 0x3e`, plus `0x400=0x1f`, `0x402=0x44`,
  `0x403=0x07`, `0x404=0xdb`. Stock TX wrappers (`0x23fa0`, `0x241c0`) also invoke
  `0x23ee4(1)`, setting `0x122b = (r & ~0x0c) | 0x08` and clearing bit 5 of `0x1227`.
- **Channel math (`rf_set_channel_500k` at `0xf10c`):**
  `MHz = 2400 + ch/2` with **`ch` unsigned (`0..255`)**!
  > **SDK pitfall:** Telink's `rf_trx_state_set()` accepts `signed char` — for
  > `ch >= 128` (like our tag's `0x9e = 158 → 2479.0 MHz`), you MUST program PLL
  > registers `0x1244`/`0x1245` using `(unsigned char)ch` (`val = 4800 + ch`), not a
  > sign-extended negative byte.
- **4-byte MSB-first access code (`0xf3e4` / `0xee24`):**
  Given logical 4-byte ID `id[0..3]`, write byte-swapped and bit-reversed per byte into
  `0x800408..0x80040b`:
  `reg[0x408 + i] = bitrev8(id[3 - i])` (`i = 0..3`), with sync length `4` (`0x405 = 0x04`).
- **Link CRC (`0x243c4`):** 2-byte **big-endian** `CRC-16/AUG-CCITT(init=0x1D0F)`
  appended directly after the logical frame (`8 B = 6 B + 2 B` in Stage 1;
  `28 B = 26 B + 2 B` in Stage 2 & Stage 3). Unwhitened.
- **Inner Frame CRC (`0x1e8d0` — CRITICAL, previously mislabelled "reserved"):**
  In every 26-byte Stage 2 and Stage 3 frame, **`frame[24..25]` is NOT padding** — it is
  **`LE16(CRC-16/XMODEM(init=0x0000, frame[0..23] || id_4B))`**, checked via `0x247e0`
  (standard MSB-first poly `0x1021` table `0x276ec`), where:
  - `id_4B = wakeUpId[0..3]` for Stage 2 (`class 0xC0`),
  - `id_4B = eslid[0..3]` for Stage 3 (`class 0x40`, `0x60`, `0x80`, `0xE0`),
  - `id_4B = {wakeUpId[0], wakeUpId[1], 0x00, wakeUpId[3]}` for `class 0x20`.
- **Encryption selector (`frame[3] >> 4`):** Checked by `0x209f4`/`0x20d5c` in State 19.
  `0x00` passes unencrypted when `(*(u8*)0x843b1c & 0x0f) == 0` (also advertised by
  `info` bits in `CTRL 0x81` heartbeats).

---

## 2. Complete 3-Stage AP → Tag Wakeup & Data Protocol (Decoded from `0x14658`)

**No heartbeat alignment is required to wake a stock tag.** The tag wakes autonomously
on a periodic timer (`0x23698`) every **`ser_wor_time = 16 s`**
(`0x8437cc[10] * 100` ticks @ 10 ms), raises event bit 3 (`0x842f94 |= 8`), and enters
`0x1175c` → RF FSM `0x14658` **State 4 → State 5** (since default `0x8437cc[9] == 3`).

Timing units verified in `imgB` disassembly *(local, excluded)*:
- **Timer1 (`0x11638` → `0x23354`):** `arg × 10 µs` (24 MHz / 1e6 = 24 ticks/µs).
- **Countdown slot wait (`0x20888`):** `160,000` ticks @ 16 MHz (`reg_system_tick`
  `0x800740`) = **exact `10.000 ms` per slot**.

### Stage 1 — Periodic Wakeup (State 5, `0x118f0` → Handler 1 `0x12cf8`)
- **Tag RX:** listens **2.3 ms** (`arg = 230`) on **`set_wkup_chn`** (`config[18]`, e.g.
  `0x9e` = 2479.0 MHz on violet), 4-byte access code
  **`{wakeUpId[0], wakeUpId[1], 0x00, wakeUpId[3]}`**, wire length **`8 B`**
  (`6 B + 2 B BE link CRC`).
- **AP TX (18 s burst):** transmit continuously every ~1 ms for 18 s (exceeding the 16 s
  WOR period), decrementing the 13-bit slot countdown in lockstep with a 10 ms clock
  until countdown reaches 0:
  - `[0..1]`: `BE16(0x4000 | (countdown & 0x1FFF))` (class `0x40` + remaining 10 ms slots)
  - `[2..4]`: 24-bit bitmap with bit `(wakeUpId[2] % 24)` set
    (`bit_idx = wakeUpId[2] % 24`, `frame[2 + (bit_idx >> 3)] |= 1 << (bit_idx & 7)` —
    exact bit layout in `tools/rf_osd_stream.py`)
  - `[5]`: timeout nibble indexing `0x25a68` (`01 02 04 ... 06 08`) → stored into
    `0x8437cc[14]` (`0x0A` → `8`, giving an **8.1 s** State 19 data window).
  - `[6..7]`: `BE16(CRC-16/AUG-CCITT(frame[0..5]))`.
- **Tag transition:** sleeps `(countdown - 1) × 10 ms`, then enters **State 12 → State 13**
  just as the AP's countdown reaches 0.

### Stage 2 — Group-Select & Data Channel Assignment (State 12/13, `0x122bc` → `0x1234c`)
- **Tag RX:** listens **1.000 s** (`arg = 100000`) on **`grp_wkup_chn`** (`config[19]`),
  4-byte access code **`wakeUpId[0..3]`**, wire length **`28 B`** (`26 B + 2 B BE link CRC`).
- **AP TX (class `0xC0`):**
  - `[0]`: `0xC0 | sid`
  - `[1]`: **`data_ch`** — stored into `*(u8*)0x8430a0` (**the AP chooses the data channel!**)
  - `[2..21]`: 160-bit bitmap with bit `(esl_netmask % 160)` set
  - `[22..23]`: `0x00, 0x00`
  - `[24..25]`: `LE16(CRC-16/XMODEM(frame[0..23] || wakeUpId[0..3]))`
  - `[26..27]`: `BE16(CRC-16/AUG-CCITT(frame[0..25]))`
- **Tag transition:** arms State 19 timer `(500 * 200 * r2 + 10000) × 10 µs` (`1.1 s .. 8.1 s`
  depending on Stage 1 `[5]`) and enters **State 18 → State 19**.

### Stage 3 — Data Transfer, Query ACK & End Session (State 19, `0x124e0` → `0x12864`)
- **Tag RX:** listens on **`data_ch`** (`*(u8*)0x8430a0`), 4-byte access code
  **`eslid[0..3]`**, wire length **`28 B`**. Every frame carries
  `frame[24..25] = LE16(CRC-16/XMODEM(frame[0..23] || eslid[0..3]))` and
  `frame[26..27] = BE16(CRC-16/AUG-CCITT(frame[0..25]))`.
- **OSD image chunks (`class 0x40` → Handler 11, `0x133a4`):**
  - `[0] = 0x40 | sid` (`sid` in `1..31`, non-zero)
  - `[1..2] = LE16((kind << 14) | idx)` (`idx` 1-based; `kind = 0` normal, `kind = 3` last chunk)
  - `[3] = 0x00` (unencrypted)
  - `[4..23]` = 20-byte slice of the OSD stream (§3)
- **Benign LED / Page-Switch command (`class 0x80` → Handler 17, `0x13804`):**
  - Useful for a zero-flash-write reception proof (blinks LED without touching image partitions).
- **Query ACK (`class 0x60` → Handler 15, `0x1374c`, validator `0x136e0`):**
  - `[0] = 0x60 | sid`, `[1] = seq`, `[2..3] = LE16(end_idx)`, **`[4] = queried_class`**
    (`0x40` for Handler 11 OSD chunks, `0x80` for Handler 17, `0x00` for Handler 9).
  - Tag transitions to **State 24 (`0x13d94` → `0x13a78`) → State 26 (`0x12a94`)**, and
    transmits a **100k-simulated 26 B ACK on `data_ch`**:
    - `ack[4] == 0x40, ack[5] == 0x04` → **all chunks received**;
    - otherwise `ack` carries missing-chunk bitmap/indices for retransmission.
- **End Session (`class 0xE0` → Handler 18, `0x139a4`):**
  - Cleanly terminates the FSM → State 51 → main loop runs event bit 6 (`0x18770` →
    `0x181f0` OSD parse + `0x1f654` CRC verify) → **event bit 7 (EPD refresh)**!

---

## 3. OSD Image Stream Format (Refined & Verified against `0x1800c`/`0x1dda8`/`0x1f654`)

Built and self-tested in **`tools/rf_osd_stream.py`** (`python3 tools/rf_osd_stream.py selftest`):

```
op 3  (0x03, flags=0x10 GZIP BW,  19-B header + gzip(5000 B BW plane))
op 3  (0x03, flags=0x11 GZIP Red, 19-B header + gzip(5000 B Red plane))
op 5  (0x05, 5 B: 05 00 00 <page_id> 00)              # commit + EPD refresh (event bit 7)
0x76  <crc16_lo> <crc16_hi>                           # CRC-16/XMODEM over [0..0x76 inclusive]
```

**Four critical details verified from `imgB` disassembly *(local, excluded)* (correcting earlier assumptions):**
1. **Compression (`flags |= 0x10`) is GZIP (`0x1f 0x8b`), NOT raw DEFLATE:** `0x1dda8`
   explicitly checks the `0x8b1f` GZIP header magic (`0x1e064`) before inflating.
   GZIP compresses our 200×200 BWR `"RF OK! / 2.4G STOCK"` test image from 10,000 B down
   to **`358 B` total stream = just `18` RF chunks**!
2. **`hdr[1..4]` (`LE32`) = `14 + payload_len`** (NOT `19 + payload_len`), because
   `0x180b2` returns `LE32(hdr[1..4]) + 5` as the record stride to `0x181f0`.
3. **`hdr[13..16]` (`LE32`) = uncompressed plane length (`5000`)**, and
   **`hdr[17..18]` (`LE16`) = `CRC-16/XMODEM(init=0)` of the uncompressed 5000-byte plane**
   (checked by `0x18158` after GZIP inflate — NOT the compressed bytes' CRC).
4. **`hdr[11..12]` (`LE16`)** on plane 1 (Red) for 2-plane BWR is
   **`CRC-16/XMODEM(init=0, BW_5000B || Red_5000B)`** (verified in `0x15f38`), and the
   **`0x76` stream trailer** is `LE16(CRC-16/XMODEM(init=0, stream[0 .. offset_of_0x76_inclusive]))`
   (verified in `0x1f654` / `0x186ec`).

Plane geometry (`docs/display_partition.md` §5.2): **200×200, stride 25 B, 5000 B/plane**;
BW `1 = white, 0 = black`; Red (in flash) `1 = no-red, 0 = red` (inverted by `0x3d3b8`).

---

## 4. Live Capture Proof & Built Tooling (2026-12-21)

### 4.1 Live Capture on Unmodified Stock 350R-N

Using the connected FT232R tag (`/dev/ttyUSB1`, violet `45-5D-D8-2D`) running RAM-boot
`firmware/hb_sniff/build/hb_sniff.bin` (no flash modification) controlled by
`tools/hb_sniff_run.py`, we captured a real unmodified stock 350R-N tag transmitting
nearby on **Channel 2 (`2401.0 MHz`)**:

- **Hit 1 (`-41 dBm`):** sync match at 38 s (lost before dump due to an earlier
  `0x0602 = 0x88` resume-reset bug in the poller).
- **Hit 2 (`-55 dBm`, full decode):** captured at 25.4 s with non-halting SWS reads;
  160 B raw DMA buffer decoded bit-exact at `ph=0..4, bit_off=29..30`:
  ```
  52 56 78 53  84  a0 4b a2 56  c8 00 c8 00  b7 08 e8 00  00 02 28 01  9a 00 08 20 03
  ^sync        ^84 ^product_id  ^200x200     ^flags...                  ^panel 0x009a
  ```
  Matches the exact stock `CTRL 0x84` table heartbeat (`0x16840`) field-for-field,
  confirming **uplink = 100k-simulated over `PRIVATE_500K` on ch 2 (`2401.0 MHz`)**.

*(SWS operational lesson learned: opening `/dev/ttyUSB1` with `SWS()` pulses RTS→NRST
and wipes RAM firmware, and writing `0x0602 = 0x88` resets the CPU; because SWS is a bus
master, **read SRAM live without writing `0x0602` at all** inside a single-process loader
+ poller.)*

### 4.2 Verified Artifacts

| Artifact | Purpose | Status |
|---|---|---|
| `firmware/hb_sniff/` (`hb_sniff.bin`, 5,506 B) | RAM-boot 100k-sim heartbeat sniffer | ✅ Live-proven (`-55 dBm` `CTRL 0x84`) |
| `tools/hb_sniff_run.py` | Single-port-open RAM loader + non-halting live SWS poller | ✅ Live-proven on `/dev/ttyUSB1` |
| `tools/rf_osd_stream.py` | Offline 200×200 BWR GZIP OSD stream (`keep_mask=0xFF`, `flip_y=True`) + Stage 1/2/3/Query/End builder | ✅ `selftest` PASS & visually proven on 2/2 tags |
| `firmware/ap_emu/` (`ap_emu.bin`, 7,990 B) | Full RAM-boot AP transceiver (`CMD_SNIFF_HB` `len=180` + autonomous `CMD_RUN_SESSION`) | ✅ **Visually live-proven** on `45-5E-92-2D` & `45-55-3D-2D` |
| `tools/ap_emu_run.py` | Host controller for `ap_emu.bin` (`selftest`/`sniff`/`led`/`image`) | ✅ **Visually live-proven** on `/dev/ttyUSB1` |
| `tools/rf_send_image.py` + `tools/rf_tags.json` | Upload any PNG/JPG/BMP/GIF/WebP by ESL-ID (38-tag registry, BWR quantization/dithering, `--preview`, `--dry-run`, `--discover`) | ✅ `selftest` & dry-run PASS |

---

## 5. Live Verification Results (CLOSED 2026-12-21)

All four staged verification milestones completed and **visually confirmed on 2/2
unmodified stock 350R-N tags** (`45-5E-92-2D` and `45-55-3D-2D`), with violet
(`/dev/ttyUSB1`) running strictly from RAM (`ap_emu.bin`, zero flash writes):

1. **`tools/ap_emu_run.py`:** single-port-open SWS loader + verified 4-B `ap_ctrl_t` /
   `0x84B000` writer + non-halting live poller (`selftest` PASS).
2. **`CTRL 0x81` heartbeat discovery (`CMD_SNIFF_HB`, ch 2, 210 s):** captured 46 live
   heartbeats across 35 nearby unmodified tags (`45-5E-92-2D` at `-37 dBm`, `45-55-3D-2D`
   at `-36 dBm`; saved 38 tags to `tools/rf_tags.json`).
3. **Zero-flash-write downlink proof:** `ap_emu_run.py led` (`class 0x80` LED + `0x60`
   Query) on `45-5E-92-2D` → immediate **State 26 100k-sim ACK** on ch 158
   (`ctrl=0x61, ack[4]=0x40, ack[5]=0x06, rssi=-45 dBm, q=1, ack=1`).
4. **Full 200×200 BWR image refresh proof (2/2 tags):**
   - `45-5E-92-2D` (`netmask=28`): `ACK 40 04` (`-39 dBm`, 1st query) → upright,
     un-mirrored `"RF OK! / 2.4G STOCK"` (`tag-new.jpg`), then `"RF OK! / 45-5E-92-2D"`.
   - `45-55-3D-2D` (`netmask=60`): `ACK 40 04` (`-42 dBm`, 1st query) → `"RF OK! / 45-55-3D-2D"`.

## 6. Empirical Checks — ALL RESOLVED (2026-12-21)

- **`encryption_enable` / `isencryption`:** `0 / 0` (unencrypted) across all 35 captured
  unmodified tags (`info = 0x24`, `ser_wor_time = 16 s`, `ch = 9e 9e 9e`).
- **`wakeUpId[3]`:** confirmed **`0x66`** (`wkup = 50450466`) on both `45-5E-92-2D` and
  `45-55-3D-2D` (Stage 1 woken and Stage 2 group-selected on first attempt).
- **`op 5` `keep_mask`:** confirmed **`0xFF`** required (`0x17c84` erases every page whose
  bit is `0`; `0x00` erased page 0 immediately after `op 3` wrote it).
- **Panel orientation:** confirmed **`flip_y=True` (`py = 199 - y`)** required for upright,
  un-mirrored output under stock SSD16xx `0x11 = 0x01` (`X++`, `Y--`).

## 7. Guardrails

- The **target tags stay stock** — no SWS flash writes, no OTA, no NFC config changes.
- The AP-emulator tag (`/dev/ttyUSB1`) runs strictly from **RAM** (`ap_emu.bin`); a power
  cycle restores its stock firmware.
- Keep `dumps/` golden (`stock_full.bin` *(local capture, excluded)* SHA256 `2aace6f5…4aa2a37`).
- Note the pre-change `page_map` / `default_page_crc` from `CTRL 0x81` before streaming
  an image to page 0.

---

**Cross-refs:** next steps `todo/todo_rf.md`; payload/opcodes `docs/display_partition.md`
(§1.4, §2, §5, §6.4); RF frame/handler `docs/ota_rf_commands.md` (§2, §3, §6); PHY
`docs/rf_native_params.md`; beacon structs & live session log `progress/2026-12-21.md`;
AP/sniffer firmware `firmware/ap_emu`, `firmware/hb_sniff`; host tools
`tools/rf_osd_stream.py`, `tools/hb_sniff_run.py`.
