<p align="center">
  <img src="photos/003_more_tags.webp" alt="hengsha — Hanshow Nebular 350R-N tags" width="336" />
</p>

<h1 align="center">hengsha</h1>

<p align="center">
  <sub><em>(do not ask why I came up with this name)</em></sub>
</p>

<p align="center">
  <strong>TL;DR: OTA screen updates on <code>base firmware</code> Hanshow tags + <code>OTA</code> AP firmware + Android app.</strong><br />
  Requires only one tag to be disassembled for the initial Orchestrator update.
</p>

<p align="center">
  2.4 GHz RF · Stock-Tag Screen Updates · Wire-Free RF-OTA · BLE TagAP Coordinator · NFC Tap-to-Wake · Android App
</p>

<p align="center">
  <a href="https://github.com/shafr/hengsha/releases"><img src="https://img.shields.io/github/v/release/shafr/hengsha?include_prereleases&label=release" alt="Release" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/github/license/shafr/hengsha" alt="License" /></a>
  <img src="https://img.shields.io/badge/target-Hanshow%20Nebular%20350R--N-red" alt="Target: Hanshow Nebular 350R-N" />
  <img src="https://img.shields.io/badge/MCU-Telink%20TLSR825x-blue" alt="MCU: Telink TLSR825x" />
</p>

<p align="center">
  <a href="#components--releases">Components &amp; Releases</a> ·
  <a href="#documentation">Documentation</a> ·
  <a href="#overview--architecture">Architecture</a> ·
  <a href="#24-ghz-rf--display-specs">RF &amp; Display</a> ·
  <a href="#ota-specs">OTA Specs</a> ·
  <a href="#nfc-specs">NFC Specs</a> ·
  <a href="#progress">Progress</a> ·
  <a href="#sources--attribution">Sources</a>
</p>

Reverse engineering, protocol documentation, and open-source firmware tooling for the **Hanshow Nebular 350R-N** (200×200 Black/White/Red e-paper shelf label, Telink TLSR825x).

> [!NOTE]
> This is an experimental community research project built and tested on the **Hanshow Nebular 350R-N** (Telink TLSR825x). Other Hanshow tag models, panel revisions, or stock firmware builds may behave differently or be incompatible. See [Documentation](#documentation) and [Progress](#progress) for verified setups.

> [!IMPORTANT]
> This is an independent, unofficial project created for interoperability, education, and hardware reuse. It is not affiliated with, endorsed by, or sponsored by Hanshow Technology Co., Ltd. No proprietary firmware binaries, memory dumps, vendor manuals, or third-party APKs are included in this repository — use your own legally owned hardware.

> [!WARNING]
> **Hardware damage & bricking risk:** Disassembling a sealed tag, soldering SWS debug pads, applying incorrect voltage (the TLSR825x is a 3 V device — never apply 5 V), or writing to SPI flash can permanently damage or brick your tag, battery, or e-paper panel. Always make a full read-only flash backup with [`tools/dump_flash.py`](tools/README.md) before flashing, and avoid overwriting the stock bootloader or `0x7D000` provisioning record. Proceed at your own risk.

---

## Components & Releases

Prebuilt coordinator firmware (`tag_ap_v0.1.24.bin`), RAM SWS flasher (`sws_flasher.bin`), and Android debug APK (`tagap_android_v0.1.6-debug.apk`) are published on **[GitHub Releases](https://github.com/shafr/hengsha/releases)**.

| Directory | Description |
|---|---|
| **[`firmware/tag_ap/`](firmware/README.md)** | Custom TLSR825x **TagAP** BLE-to-2.4 GHz RF coordinator firmware (`v0.1.24`, XIP @ `0x0D000`, stock bootloader preserved) — controls unmodified stock tags, supports BLE self-OTA and wire-free `class 0x20` RF-OTA |
| **[`android/`](android/README.md)** | Kotlin + Jetpack Compose companion app (`v0.1.6`) — BLE coordinator control, BWR image/text/QR composer, NFC tap-to-wake & tap-to-select, and BLE/RF OTA |
| **[`tools/`](tools/README.md)** | Host Python CLI utilities — BLE/RF-OTA client (`tagap_ble.py`), SWS flasher (`sws_flash_app.py`), byte-by-byte read-only flash dumper (`dump_flash.py`), OTA manifest/descriptor builders, and Linux `udev` rules |

---

## Documentation

### Overview & Architecture
- **[Timeline](docs/timeline.md)** — Chronological overview of breakthroughs and milestones
- **[Diary](docs/diary.md)** — Personal build & research notes
- **[Protocol Overview](docs/protocol.md)** — High-level 2.4 GHz RF 3-stage wakeup/data protocol, PHY/CRCs, and 13.56 MHz NFC summary
- **[Firmware Structure & Address Map](docs/firmware_structure.md)** — Consolidated SPI flash layout, stock entry points, SRAM map, registers, pinout, and FM11NC08 EEPROM map
- **[TagAP Architecture & BLE Protocol](docs/tag_ap_design.md)** — Coordinator & Android companion app design
- **[Wiring Quick-Reference](docs/pins.md)** — SWS/NRST/1 kΩ host-to-tag pinouts

### 2.4 GHz RF & Display Specs
- **[Display Over RF](docs/display_over_rf.md)** — Full 3-stage wakeup/data FSM, inner/outer CRCs, and GZIP OSD stream format
- **[Display, Partition Store & EPD Driver](docs/display_partition.md)** — Flash region store opcodes, config TLVs, and stock 200×200 BWR SSD16xx panel driver (`0x3D000` / `0x3F000`)
- **[Native RF PHY Parameters](docs/rf_native_params.md)** — Telink B85 baseband/modem register tables, `PRIVATE_500K` downlink vs. 100k-sim uplink, and channel mapping

### OTA Specs
- **[Bootloader OTA Descriptor](docs/ota_descriptor.md)** — Byte-exact 23-byte `0x7C000` bootloader OTA record
- **[App-Side OTA Path](docs/ota_app_path.md)** — Staging flash (`0x40000`), MD5 manifest, and descriptor build
- **[OTA RF Command Map](docs/ota_rf_commands.md)** — 26-byte RF command frame and 19-handler dispatch table
- **[RF / OTA Cross-Check](docs/ota_rf_crosscheck.md)** — Comparison against public community findings
- **[ATC / OEPL Stock-OTA Feasibility](docs/atc_oepl_ota_feasibility.md)** — Why third-party ATC/OEPL binaries cannot be installed directly through the stock app-level OTA updater

### NFC Specs
- **[Handy Link NFC Protocol](docs/handylink_nfc.md)** — Proprietary maintenance framing, AES-128-ECB auth, and supported commands
- **[FM11NC08 MCU-Side I²C](docs/nfc_i2c.md)** — `PC0`/`PC1`/`PC6` I²C bus (slave `0x57`), energy-harvesting invariant, EEPROM map, and mailbox protocol

---

## Progress

Chronological bench notes from the Hanshow Nebular 350R-N reverse-engineering and custom firmware bring-up (December 2026).

> [!NOTE]
> Local firmware/EEPROM captures, disassemblies, and third-party APK files referenced during analysis are intentionally excluded from this repository.

| Log | Summary |
|---|---|
| [2026-12-15](docs/progress/2026-12-15.md) | Read-only SPI flash extraction via RAM-boot PA7 UART, flash layout, `0x7D000` provisioning record, no firmware signing |
| [2026-12-17](docs/progress/2026-12-17.md) | Static OTA & RF command chain decode, ramcode VMA remap, `tjl` callgraph decoder, XMODEM vs AUG-CCITT CRCs |
| [2026-12-18](docs/progress/2026-12-18.md) | First live tag-to-tag GFSK RF link (58/58 packets), ESP32 SWS host, e-paper panel brownout diagnosis |
| [2026-12-19](docs/progress/2026-12-19.md) | Wired OTA boot proof PASS, first persistent custom app from `0xD000`, native RF params, PB1 button, PN532 bring-up |
| [2026-12-20](docs/progress/2026-12-20.md) | RF NDEF read-only proof, MCU-side FM11NC08 I²C solved (`PC0`/`PC1`/`PC6`, `0x57`), maintenance NFC protocol decoded |
| [2026-12-21](docs/progress/2026-12-21.md) | Live PN532 NFC control, SSD16xx EPD driver RE, RF rate/direction reversal, live `-55 dBm` heartbeat capture, 2/2 unmodified stock tags repainted over 2.4 GHz RF |
| [2026-12-23](docs/progress/2026-12-23.md) | `TagAP` BLE/RF orchestrator (`v0.1.0` → `v0.1.17`), Android companion app, `PC4` NFC deep-sleep wake, 6-digit PIN lock, and **wire-free 2.4 GHz `class 0x20` RF-OTA proven live** |

---

## Sources & Attribution

- **slurdge.org — *"Hacking Hanshow Nebular ESL for fun and fun"*** (`2026-11-12`): https://www.slurdge.org/posts/hacking-hanshow-nebular-for-fun-and-fun/ — independent TLSR Nebular RE, confirmed sync `52567853`, `PRIVATE_500K` ch 2 (`2401.0 MHz`), `len=0xb4`, `sync 1f 7c f0 c1 07`, and `0x7d000` field layout (`product_id`).
- **dustybee / HanshowESL**: https://github.com/dustybee/HanshowESL/blob/main/Hanshow%20RF%20Protocol/readme.md — `esl_regist` struct (`CTRL 0x81/0x82/0x83/0x84`, `HARTESL_INFO_T`, `ser_wor_time`, `page_map`).
- **0xD34D / telink_gfsk_packet_sniffer** (MIT) + **telink-semi / tc_platform_sdk**: https://github.com/0xD34D/telink_gfsk_packet_sniffer — Telink B85 RF SDK base.
- **Goyo2600 / hanshow-esl-cc2640r2f-reversing**: earlier TI CC2640R2F Hanshow RF protocol reference (`0x52567853` PHY family).
- **kalijerry / NFC-tools (`esl_core.py`)**: cross-check vectors for Handy Link NFC `cmd 0x0A` / `0x0C`, status words (`9000`/`6A83`/`6A82`), and `汉朔科技E31` NDEF handshake.
- **niruvibes / nebular-rs** (MIT), **atc1441 / ATC_TLSR_Paper**, **OpenEPaperLink**, **dontrajik / Nebular**, **pvvx / TlsrTools825x**: SWS wiring, TLSR825x flash/display cross-checks.
- **FCC Filings:** `2AHB5-C09959` (HS-AP-GEN3001) and `2AYMH-C09979` (HS-AP-USB5001) — Hanshow AP architecture survey.
