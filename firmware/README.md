# Firmware (`tag_ap`)

Custom Telink TLSR825x **TagAP** BLE-to-2.4 GHz RF coordinator firmware (`v0.1.24`) for the Hanshow Nebular 350R-N.

## Features
- **XIP App-Region Boot (`0x0D000`)** — preserves the stock bootloader (`0x00000`) so the tag can be updated over BLE self-OTA or wire-free RF-OTA.
- **BLE GATT + 2.4 GHz `PRIVATE_500K` Coexistence** — half-duplex radio handoff with full 57-register BLE baseband/modem save & restore.
- **Unmodified Stock Tag Control** — ch 2 heartbeat discovery, 3-stage wakeup/data FSM, 200×200 BWR GZIP image upload, LED blink, and `class 0x20` wire-free RF-OTA.
- **200×200 BWR EPD Status UI** — `< 512 B` SRAM row-streamed SSD16xx driver.
- **Power & Security** — persistent `0x7A000` tag/config cache, `GPIO_PC4` NFC field-detect wake from deep sleep, and optional 6-digit BLE connection PIN lock.

## Build

Requires the `tc32-elf` toolchain (`TC32_BIN`) and Telink 8258 SDK (`TELINK_SDK`, e.g., `atc_sdk`):

```sh
cd firmware/tag_ap
make TC32_BIN=~/.local/opt/tc32/bin TELINK_SDK=~/.local/opt/telink_sdk/atc_sdk
```

Outputs:
- `build/tag_ap_app.bin` — XIP coordinator image (header stamped via `tools/mk_app_image.py`)
- `build/sws_flasher.bin` — RAM-boot SWS SPI flash programmer
- `build/xip_smoke_app.bin` — minimal XIP smoke-test image
