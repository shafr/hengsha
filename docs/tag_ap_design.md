# TagAP Orchestrator & Android App — Architecture & Protocol Design

**Implementation:** [`firmware/tag_ap/`](../firmware/tag_ap/) · [`android/`](../android/).
**Hardware target:** Hanshow Nebular 350R-N (TLSR825x, 512 KiB flash, 64 KiB SRAM, 200×200 BWR
SSD16xx EPD, `PD2` Red / `PD3` Green LEDs, FM11NC08 NFC, internal LiPo/lithium battery, **no physical button**).

---

## 1. MVP Feature Scope (Locked)

### In MVP
1. **BLE Orchestrator Link (`TagAP-<LAST4>`):**
   - Always-on low-power BLE advertising (~1000 ms interval in TLSR825x suspend, ~25–35 µA;
     switches to fast 100 ms advertising for 60 s after any job or wake event).
   - Auto-status via BLE manufacturer advertising data (so the phone knows immediately when an RF
     job finishes without needing an active connection during `PRIVATE_500K` TX).
2. **Nearby Tag Discovery (`ch 2`, 2401.0 MHz):**
   - Trigger 100k-sim heartbeat sniff (`CTRL 0x81`/`0x84`) on the orchestrator for a chosen
     duration (default 30 s / 180 s).
   - Pull discovered tag table (`eslid`, `wkup`, `set/grp/data_ch`, `netmask`, `rssi`) to the phone,
     merge into local JSON registry compatible with `tools/rf_tags.json` (import/export supported).
3. **Target Tag Updates (Unmodified Stock 350R-N Tags):**
   - **Image:** pick photo from gallery/camera, 1:1 crop, BWR threshold or Floyd-Steinberg dither,
     red bias slider, live 200×200 preview with compressed OSD size & RF chunk count.
   - **Label:** crisp 2–3 line BWR banner (red title + black body).
   - **QR Code:** QR generator with optional red header + density warning.
   - **Control:** target flash page `0..7`, quick **Blink LED** (`class 0x80`), **Switch Page**
     (`class 0x80`).
   - **RF Reliability:** State 26 ACK parsing + **selective missing-chunk retry** on the orchestrator.
4. **On-Tag E-Paper Process UI (200×200 BWR, Smart Segmented Partial Refresh):**
   - Fast BW partial refresh for live status/progress zones; full BWR refresh only on boot,
     critical error, or every N partial updates to clear ghosting.
5. **Orchestrator Maintenance & Safety:**
   - **BLE Self-OTA** (upgrade `tag_ap.bin` or revert to stock `imgB.bin` at `dst = 0xD000` via
     stock bootloader `0x7C000` descriptor).
   - Battery voltage (mV) monitoring, hardware watchdog, mandatory 30 s boot BLE safety window,
     and optional FM11NC08 NFC field-detect wake/recovery trigger (to verify on yellow in Phase 2).

### Deferred (Out of MVP)
- Phone NFC tap-to-select tag
- Multi-tag batch update queue
- Tag-to-Tag RF OTA triggered from Android app (RF-OTA delivery of `tag_ap` itself stays in Phase 3)
- Live BLE-interleaved RF telemetry during Stage 1

---

## 2. Orchestrator State Machine & Power Model

```
                 ┌─────────────────────────────────────────┐
                 ▼                                         │
  [BOOT_SAFE (30s fast BLE adv, Self-OTA ready)]           │
                 │                                         │
                 ▼                                         │
  [IDLE_LP_ADV (1000ms BLE adv in TLSR825x suspend)] ◄─────┼─── (timeout / job done)
         │  ▲                     ▲                        │
  connect│  │disconnect           │ NFC field-detect wake  │
         ▼  │                     │ (optional ultra-sleep) │
  [BLE_CONNECTED (GATT control + 0x40000 bulk staging)]    │
         │                        │                        │
         ├── START_SNIFF ──► [RF_SNIFF_CH2] ───────────────┤
         ├── JOB_START   ──► [RF_EXEC_JOB]  ───────────────┤
         └── SELF_OTA_COMMIT ──► write 0x7C000 ──► REBOOT ─┘
```

### State & LED Behavior (No Button Needed)
| State | Radio | EPD action | LED (`PD2` Red / `PD3` Green) |
|---|---|---|---|
| `BOOT_SAFE` (30 s) | BLE fast adv (100 ms) | Full BWR Idle screen | 2× green blink at boot |
| `IDLE_LP_ADV` | BLE low-power adv (300 ms, suspend) | No refresh (holds image) | Off (saves battery) |
| `BLE_CONNECTED` | BLE GATT active (MTU ≤ 247) | Partial Zone B: `"BLE LINK"` | Off / quiet |
| `RF_SNIFF_CH2` | `PRIVATE_500K` 100k-sim RX (ch 2) | Partial Zone B: `"SNIFFING..."` | Yellow blink (R+G) + green flash on each HB |
| `RF_EXEC_JOB` | `PRIVATE_500K` Stage 1→2→3→ACK→End | Partial Zone B: `"TX -> <ID>"` before RF | Fast red blink (Stage 1) → solid red (Stage 2/3 data) |
| `JOB_DONE` | BLE fast adv (100 ms, 60 s) with result in adv | Partial Zone B+C: `"OK 40 04 -39dBm"` (or full BWR every 8 jobs / error) | 2× green (OK) or 3× red (ERR) |
| `SELF_OTA` | BLE GATT staging → `0x7C000` → reboot | Partial Zone B: `"OTA REBOOT..."` | Fast alternating R/G |

### Power & Safety Invariants
1. **No EPD + RF overlap:** Always finish the short BW partial refresh (`~0.5–1 s`) *before*
   starting RF TX, and wait until RF TX ends before painting the final result zone.
2. **Battery floor guard:** Read TLSR825x VBAT ADC before starting an EPD refresh or RF job;
   if below safe threshold (e.g. `< 2500 mV` — tune on yellow), abort with `ERR_LOW_BATT` and
   report it in BLE advertising.
3. **Zero-button recovery:**
   - Stock bootloader (`0x00000`) is never overwritten; failed Self-OTA CRC keeps the previous app.
   - `BOOT_SAFE` guarantees BLE advertising + Self-OTA is reachable on every reboot before any
     RF/EPD task runs.
   - Hardware watchdog resets the MCU if any RF or EPD busy-wait hangs.
   - *(Phase 2 bench check on yellow):* verify if FM11NC08 field-detect toggles a wake-capable GPIO
     (`PC5` / `PC6` / `PB1`) so a simple phone NFC tap can force immediate fast BLE advertising
     (or cancel an active sniff / enter recovery mode).

---

## 3. On-Tag 200×200 BWR Smart-Segmented EPD Layout

To keep SRAM usage `< 512 B` (row-streamed directly to SSD16xx `0x24`/`0x26`) and minimize
refresh time/power, the 200×200 panel is split into **three clean horizontal bands** (aligned to
8-pixel boundaries for SSD16xx RAM windowing `0x44`/`0x45`/`0x4E`/`0x4F`):

```
y=0   ┌──────────────────────────────────────────┐
      │ ZONE A (0..39, 40 px) — STATIC HEADER    │  Full BWR on boot / ghosting-clear only
      │ [RED BAR] TagAP-9C2D          3.12V 92%  │  (White text on Red bar, or Red text on White)
y=40  ├──────────────────────────────────────────┤
      │ ZONE B (40..143, 104 px) — LIVE PROCESS  │  FAST BW PARTIAL REFRESH (~0.5-1 s)
      │                                          │
      │   READY  (or: SENDING / SNIFFING / OK)   │  16x24 bold status word
      │   Target: 45-5E-92-2D   (pg 0, 18 chks)  │  8x16 details
      │   Stage:  ACK 40 04   RSSI -39 dBm       │  8x16 telemetry
      │   [████████████████████░░░░] 100%        │  1-bit progress bar
y=144 ├──────────────────────────────────────────┤
      │ ZONE C (144..199, 56 px) — SUMMARY FOOT  │  FAST BW PARTIAL REFRESH (with Zone B)
      │   Tags cached: 38    Last: 12s ago       │  8x16 counters
      │   BLE: Adv 1s        FW: v0.1.0          │  8x16 link + version
y=200 └──────────────────────────────────────────┘
```

### Smart Refresh Policy
- **Boot / First paint:** Full 3-color BWR refresh (~15 s) — paints red header Zone A + clean
  Zones B & C; resets `partial_count = 0`.
- **State updates (BLE connect, Start Job, Sniff, Job Done):** Update **only Zone B (+ Zone C
  when counters change)** using **fast BW partial refresh** (`~0.5–1 s`, black/white only — leaves
  red Zone A crisp and untouched!).
- **Ghosting & error policy:** Increment `partial_count` on each partial update. Trigger a full
  3-color BWR refresh automatically on:
  - `partial_count >= 10` (clears partial-refresh ghosting), OR
  - Fatal/RF error (so the error banner can show in **RED**), OR
  - Explicit `CMD_EPD_FULL_REFRESH` from the app.
- *(Fallback if yellow's SSD16xx LUT does not support partial refresh cleanly: paint Zone B+C with
  a fast BW-only LUT or skip mid-job refresh and paint only the final post-job summary screen.)*

---

## 4. BLE GATT Binary Protocol Specification (v1)

All multi-byte integers are **little-endian (LE)** unless noted.

### 4.1 UUIDs
- **Service UUID:** `48530001-3530-524e-4150-68616e677368`
- **Control Characteristic (`Write`):** `48530002-3530-524e-4150-68616e677368`
- **Bulk Data Characteristic (`Write Without Response`):** `48530003-3530-524e-4150-68616e677368`
- **Status / Events Characteristic (`Read`, `Notify`):** `48530004-3530-524e-4150-68616e677368`

### 4.2 Advertising Manufacturer Data (Company ID `0xFFFF`, 14 bytes payload)
| Offset | Type | Field | Meaning |
|---|---|---|---|
| `0` | `u8` | `proto_ver` | `0x01` |
| `1` | `u8` | `state` | `0=IDLE, 1=SNIFFING, 2=RF_TX, 3=DONE_OK, 4=DONE_ERR, 5=OTA_READY` |
| `2` | `u8` | `job_seq` | Monotonic job sequence (`0..255`, echoed from `JOB_START`) |
| `3` | `u8` | `last_err` | Error code (§4.6; `0 = OK`) |
| `4..5` | `u8[2]` | `last_ack` | State 26 ACK `ack[4], ack[5]` (e.g. `0x40, 0x04`) |
| `6` | `i8` | `last_rssi` | Last target ACK RSSI in dBm (signed, e.g. `-39`) |
| `7..8` | `u16` | `batt_mv` | Orchestrator battery voltage in mV (e.g. `3120`) |
| `9` | `u8` | `tag_count` | Number of discovered tags cached (`0..64`) |
| `10..13` | `u8[4]` | `own_eslid` | Orchestrator's own 4-byte ESL-ID from `0x7D000` |

### 4.3 Control Commands (Phone → `Control` `...0002`)
Format: `[u8 cmd_id][u8 req_seq][payload...]`

| `cmd_id` | Name | Payload | Notes |
|---|---|---|---|
| `0x01` | `GET_INFO` | *(empty)* | Returns `fw_major/minor/patch`, `own_eslid[4]`, `batt_mv`, `staging_max_bytes (u32)`, `tag_count`, `partial_cnt`, `caps_mask` |
| `0x02` | `START_SNIFF` | `duration_s (u16)`, `ch (u8, def 2)`, `flags (u8: bit0=clear_cache)` | ACKs `EVT_ACK`, disconnects BLE, sniffs ch 2 heartbeats, re-advertises with `DONE_OK` + new `tag_count` |
| `0x03` | `GET_TAGS` | `start_idx (u8)`, `max_cnt (u8)` | TagAP streams `EVT_TAG_PAGE` notifications (up to N records per MTU) |
| `0x04` | `JOB_BEGIN` | `job_type (u8)`, `wkup[4]`, `eslid[4]`, `set_ch (u8)`, `grp_ch (u8)`, `data_ch (u8)`, `netmask (u8)`, `sid (u8)`, `page_id (u8)`, `aux (u16)`, `payload_len (u32)`, `payload_crc16 (u16)` | `job_type`: `1=OSD_IMAGE`, `2=LED_BLINK`, `3=PAGE_SWITCH`. Erases required 4 KiB sectors at `0x40000` (if `payload_len > 0`) and replies `EVT_READY(chunk_size, window_size)` |
| `0x05` | `JOB_START` | `job_seq (u8)`, `burst_slots (u16, def 1800)`, `data_repeats (u8, def 1)`, `query_rounds (u8, def 4)` | Verifies `0x40000` CRC (if payload > 0), replies `EVT_JOB_ACCEPTED`, updates EPD Zone B, disconnects BLE, runs RF job, updates EPD & re-advertises |
| `0x06` | `GET_JOB_STATUS` | *(empty)* | Returns `EVT_JOB_STATUS` (full telemetry of last job) |
| `0x07` | `EPD_REFRESH` | `mode (u8: 0=partial, 1=full_bwr)` | Forces EPD refresh (diagnostic / clear ghosting) |
| `0x08` | `ENTER_SLEEP` | `auto_wake_s (u16, 0=NFC-only)` | Paints `"SLEEPING / TAP NFC TO WAKE"`, arms `GPIO_PC4` (`PM_PIN_UP_DOWN_FLOAT`, `Level_High`), enters `DEEPSLEEP_MODE` (~1–2 µA) |
| `0x09` | `SET_CONFIG` | `auto_sleep_min (u16, 0=Off)` | Persists inactivity auto-sleep timeout in `0x7A000` header (echoed in `EVT_INFO[22..23]`) |
| `0x10` | `SELF_OTA_BEGIN` | `size (u32)`, `crc16_xmodem (u16)`, `dst (u32, must be 0xD000)` | Validates bounds (`size <= 192 KiB`, `dst == 0xD000`), erases `0x40000` sectors, replies `EVT_READY` |
| `0x11` | `SELF_OTA_COMMIT` | `crc16_xmodem (u16)` | Re-reads flash `0x40000..+size`, verifies `KNLT` magic + CRC-16/XMODEM, writes 23-B `0x7C000` descriptor (`0x66886688`), replies `EVT_ACK`, reboots after 200 ms |

### 4.4 Bulk Data Transfer (`Bulk Data` `...0003` + Windowed Flow Control)
- Packet format: `[u16 block_idx][data: 1..chunk_size bytes]` where `chunk_size = min(mtu - 5, 240)`
  (aligned to a convenient power/divisor like `128` or `240` B, negotiated in `EVT_READY`).
- **Windowed ACK:** Phone sends up to `window_size` blocks (e.g., `16` blocks ≈ 2–4 KiB) via
  `Write Without Response`, then waits for `EVT_BULK_ACK(next_expected_block, crc_running_or_err)`
  on `Status`. This guarantees TLSR825x flash page writes (`256 B`) never drop BLE packets.

### 4.5 Status / Event Notifications (TagAP → `Status` `...0004`)
Format: `[u8 evt_id][u8 req_seq][u8 err_code][payload...]`
- `0x81 EVT_INFO`: firmware version + own ESL-ID + battery + staging size + caps
- `0x82 EVT_READY`: `chunk_size (u16)`, `window_size (u8)` (ready to receive Bulk Data)
- `0x83 EVT_BULK_ACK`: `next_block (u16)`, `bytes_written (u32)`
- `0x84 EVT_JOB_ACCEPTED`: `job_seq (u8)`, `est_seconds (u16)`
- `0x85 EVT_JOB_STATUS`: `job_seq`, `job_type`, `stage_reached`, `err_code`, `ack[2]`, `rssi (i8)`,
  `chunks_total (u16)`, `chunks_retried (u16)`, `query_rounds_used (u8)`, `elapsed_ms (u32)`
- `0x86 EVT_TAG_PAGE`: `total_tags (u8)`, `start_idx (u8)`, `cnt (u8)`, followed by `cnt × 16 B`
  records: `{ eslid[4], wkup[4], set_ch, grp_ch, data_ch, netmask, rssi (i8), flags, age_s (u16) }`

### 4.6 Error Codes
`0=OK`, `1=BAD_CMD`, `2=BAD_STATE`, `3=BAD_PARAM`, `4=CRC_MISMATCH`, `5=FLASH_ERR`,
`6=LOW_BATT`, `7=RF_NO_ACK`, `8=RF_INCOMPLETE`, `9=BAD_IMAGE_HDR`, `10=BUSY`.

---

## 5. Android Companion App Screen Map (MVP — 4 Screens)

1. **Dashboard (Home):**
   - Orchestrator card: `TagAP-<LAST4>` connection badge, battery mV/%, FW version, current state
     (updated live from BLE advertising even while disconnected during RF!).
   - Last job card: target ESL-ID, ACK status (`40 04`), RSSI, elapsed time, retries.
   - Quick actions: **Scan/Connect**, **Sniff Nearby Tags**, **Maintenance / Self-OTA**.
2. **Nearby Tags:**
   - Trigger `START_SNIFF` (30 s quick / 180 s full sweep) with live countdown.
   - Searchable list of tags (nickname, ESL-ID, RSSI bars, channels/netmask, last seen).
   - Actions per tag: **Compose Update**, **Blink LED** (`class 0x80`), **Switch Page `0..7`**.
   - Overflow menu: **Import / Export `rf_tags.json`**.
3. **Composer (for selected target tag):**
   - Mode tabs: **Image** (gallery/camera + 1:1 crop + threshold / Floyd-Steinberg dither + red
     sensitivity) · **Label** (red title + black body lines) · **QR** (text/URL + optional red title).
   - Live pixel-accurate **200×200 BWR preview** + compressed OSD byte count & RF chunk count.
   - Target page selector (`0..7`) + **Send to Tag** button → modal progress timeline:
     `Uploading via BLE → TagAP RF Wakeup (~18s) → Waiting for TagAP Result → ACK 40 04 (-39 dBm)`.
4. **Maintenance & Self-OTA:**
   - Pick `.bin` file (`tag_ap.bin` or stock `imgB.bin` revert).
   - Header inspection card (`KNLT` valid, ramcode size, total size, CRC-16/XMODEM, `dst=0xD000`).
   - **Flash Orchestrator over BLE** button → progress bar → reboot → verify new FW version.

---

## 6. Memory & Flash Budget Check (TLSR825x)

| Resource | Total | Estimated `tag_ap` budget | Headroom |
|---|---|---|---|
| **Flash app slot (`0xD000..0x3CFFF`)** | 192 KiB | ~50–80 KiB (BLE LL/GATT ~35 KiB + AP RF ~10 KiB + EPD/fonts ~10 KiB + logic ~10 KiB) | **> 110 KiB** |
| **Flash staging (`0x40000..0x79FFF`)** | 232 KiB | Up to 192 KiB Self-OTA image OR 0.4–15 KiB target OSD stream | **> 40 KiB** |
| **Flash tag cache (`0x7A000..0x7AFFF`)** | 4 KiB | CRC-16/XMODEM-verified persistent cache of up to 64 discovered/learned tags (`1,036 B`) | **~3 KiB** |
| **SRAM (`0x840000..0x84FFFF`)** | 64 KiB | `.ram_code` ~10–12 KiB + BLE LL/buffers ~18 KiB + RF DMA/tag table (~64×16B=1 KiB) + EPD row scratch (< 0.5 KiB) + stack ~4 KiB ≈ **~36 KiB** | **~28 KiB** |

*(No 10 KiB EPD framebuffer in SRAM and no 128-frame RF array in SRAM — both are streamed!)*.
