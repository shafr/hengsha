# Host CLI Tools

Python utilities for flashing, inspecting, and controlling Hanshow Nebular 350R-N tags and **TagAP** coordinators.

## Coordinator & OTA Tools

| Script | Purpose |
|---|---|
| `tagap_ble.py` | Linux/macOS BLE CLI for `TagAP` (discover nearby tags, upload BWR images, BLE self-OTA, **wire-free `rf-ota`**, PIN unlock, deep sleep) |
| `sws_flash_app.py` | CRC-verified SWS-mailbox SPI flasher (flashes `tag_ap_app.bin` to `0x0D000` via `sws_flasher.bin`) |
| `mk_app_image.py` | Stamps the stock bootloader's `+0x0C` / `+0x1A` header fields on XIP app binaries (called automatically by `firmware/tag_ap/Makefile`) |
| `ota_manifest.py` | Builds and verifies stock app-level OTA manifests (`0x40000`, MD5 + CRC-16) |
| `ota_desc.py` | Builds and verifies the 23-byte `0x7C000` bootloader OTA descriptor |
| `rf_osd_stream.py` | 2.4 GHz RF protocol & GZIP OSD image-stream encoder |

## SWS Hardware & Read-Only Inspection Tools

| Script | Purpose |
|---|---|
| `sws.py` | Minimal Telink SWS master over USB-UART (`TX —1kΩ→ PA7 ← RX`, `RTS → NRST`) |
| `dump_flash.py` | Byte-by-byte read-only SPI flash dumper over SWS (with retry/verification) |
| `sram_probe.py` | Robust byte-by-byte live SRAM reader over SWS (no reset) |
| `ram_load.py` | Loads a KNLT RAM-boot firmware image into SRAM `0x840000` over SWS |
| `ftdi_check.py` | Quick FT232R → tag SWS wiring sanity check |
| `tagid.py` | Reads a tag's 4-byte ESL-ID over SWS (or from a local flash capture) |
| `udev/` | Linux udev rules (`99-hangsha.rules`) for non-root USB-serial access |

## Quick Offline Selftests

```sh
python3 tools/mk_app_image.py selftest
python3 tools/ota_desc.py selftest
python3 tools/ota_manifest.py selftest
python3 tools/rf_osd_stream.py selftest
```
