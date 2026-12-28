# Hanshow Nebular 350R-N — Protocol Overview

High-level overview of the stock **2.4 GHz RF** and **13.56 MHz NFC** protocols observed on the Hanshow Nebular 350R-N (Telink TLSR825x).

---

## 2.4 GHz RF Protocol (Unmodified Stock Tag)

### PHY & Link Directions

| Direction | Modulation / Rate | Notes |
|---|---|---|
| **Downlink (AP → Tag)** | Native `RF_MODE_PRIVATE_500K` (500 kbps GFSK) | Unwhitened, 4-byte dynamic access code (byte-swapped, bit-reversed), unsigned channel `ch` → `2400 + ch/2` MHz |
| **Uplink (Tag → AP)** | 100 kbps simulated over `RF_MODE_PRIVATE_500K` | 5× bit-stretched (`rf_tx_500k_simulate_100k`), 5-byte sync `1f 7c f0 c1 07`, fixed 180-byte DMA frame; used for ch 2 (`2401.0 MHz`) heartbeats (`0x81`/`0x84`) and State 26 ACKs |

### 3-Stage Wakeup & Data Session

```mermaid
sequenceDiagram
    participant AP as AP Radio (Donor Tag running ap_emu / TagAP)
    participant Tag as Unmodified Stock 350R-N (on battery)

    Note over Tag: Self-wakes every 16 s (ser_wor_time)<br/>for 2.3 ms on set_wkup_ch (0x9e)
    AP->>Tag: Stage 1 (500k native, 18 s burst, 8 B)<br/>Access {w0,w1,0,w3} · 10 ms countdown slots
    Note over Tag: Catches 1 packet, sleeps exact countdown
    AP->>Tag: Stage 2 (500k native, 250 ms, 28 B)<br/>Access wakeUpId · netmask bitmap + data_ch
    AP->>Tag: Stage 3 (500k native, N x 28 B)<br/>Access eslid · GZIP op3 BW+Red + op5(0xFF) + 0x76
    AP->>Tag: Query ACK (class 0x60, 28 B)
    Tag-->>AP: State 26 ACK (100k-sim over 500k, 180 B)<br/>ack[4]=0x40, ack[5]=0x04 (COMPLETE!)
    AP->>Tag: End Session (class 0xE0, 6 x 28 B)
    Note over Tag: Parses GZIP OSD -> writes flash page 0<br/>-> ~15 s full 200x200 BWR EPD refresh!
```

### Framing, CRCs & Key Details

- **Outer RF trailer** (wire `[6..7]` / `[26..27]` BE, 100k-sim heartbeats & ACKs): **CRC-16/AUG-CCITT** (poly `0x1021`, init `0x1D0F`).
- **Inner RF frame** (`frame[24..25]` LE over `frame[0..23] || id_4B`), **OSD payload** (`op 3` / `0x76`), and **bootloader OTA descriptor**: **CRC-16/XMODEM** (poly `0x1021`, init `0x0000`).
- **OTA manifest digest:** unkeyed **MD5** (no cryptographic signature verification).
- **Stage 3 classes:**
  - `0x20` — RF-OTA image chunks (writes staging flash `0x40000..0x7A000`; inner CRC uses `{wkup[0], wkup[1], 0x00, wkup[3]}`)
  - `0x40` — Display / OSD data stream (GZIP `1f 8b` `op 3` BW+Red planes + `op 5` page switch with `keep_mask = 0xFF` + `0x76` trailing CRC)
  - `0x60` — Query ACK (supports both `0x40` OSD and `0x20` RF-OTA; tag responds on `data_ch` with State 26 100k-sim ACK — `0x40 0x04` = complete, otherwise up to 10 LE16 missing chunk indices)
  - `0x80` — Control commands (e.g., LED blink)
  - `0xE0` — End session (triggers OSD parse & EPD refresh, or OTA finalize)
- **Display orientation:** The stock 200×200 BWR SSD16xx panel driver configures Data Entry Mode `0x11 = 0x01` (`X++`, `Y--`), so rows are ordered `py = 199 - y` (`flip_y = True`).

---

## 13.56 MHz NFC Protocol (FM11NC08)

- **Public NDEF (ISO-DEP / Type-4):** Read-only over RF; exposes the tag's 4-byte ESL-ID as a text record.
- **Maintenance channel:** Triggered via NDEF handshake (`汉朔科技E31`), framing `00 C0 00 len+1 cmd | data | CRC16-XMODEM LE`, authenticated via AES-128-ECB (factory default key `16×0xFF`, one authenticated action per handshake).
- **Supported stock NFC actions:** Read provisioning record (`cmd 0x05`), blink LED (`cmd 0x00`), switch stored flash pages `0..7` (`cmd 0x00`), repaint built-in factory barcode (`cmd 0x0B`), and write RF config to `0x7D000` (`cmd 0x09`). Arbitrary pixel-image upload and firmware OTA are **not** supported over stock NFC.
- **MCU-side I²C interface:** `SDA = PC0`, `SCL = PC1`, `EN = PC6` (high), slave address `0x57` (energy-harvesting — only responds while a 13.56 MHz field is present). Field-detect wakeup pin is `GPIO_PC4` (active-HIGH).

---

## Deep-Dive Specs

- [display_over_rf.md](display_over_rf.md) — Full 3-stage RF FSM, packet layouts, and GZIP OSD format
- [rf_native_params.md](rf_native_params.md) — Telink B85 baseband/modem registers and channel mapping
- [ota_descriptor.md](ota_descriptor.md) / [ota_app_path.md](ota_app_path.md) / [ota_rf_commands.md](ota_rf_commands.md) — Bootloader OTA record and `class 0x20` RF-OTA chain
- [display_partition.md](display_partition.md) — Flash region store, opcodes, and SSD16xx panel driver
- [handylink_nfc.md](handylink_nfc.md) / [nfc_i2c.md](nfc_i2c.md) — NFC maintenance protocol and FM11NC08 I²C interface
- [firmware_structure.md](firmware_structure.md) — Consolidated flash, SRAM, register, pinout, and EEPROM address map
