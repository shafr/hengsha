# pins — wiring quick-reference (so you stop re-deriving it)

Every host→tag SWS hookup in one place. Source of truth: `firmware/esp32_sws/esp32_sws.ino`
(pin `#define`s) + `docs/esp_sws.md`. The tag side is always the same; only the host pins change.

## The tag (Hanshow Nebular 350R-N, TLSR825x) — 6 debug pads

| pad | meaning |
|---|---|
| **SWS** | single-wire debug = MCU **PA7**. This is the data wire. |
| **NRST** | active-low reset. |
| **TX** | MCU PB1 UART TX (optional; not used by SWS). |
| **RX** | MCU UART RX (optional). |
| **VCC** | tag 3 V. **Power from its own 3 V supply, never the host 3V3** (display refresh browns out the host rail). |
| **GND** | common ground with the host. |

**SWS is half-duplex on one wire.** The host's **TX drives SWS through a 1 kΩ series resistor**;
the host's **RX taps the same SWS node directly** (no resistor). The 1 k lets the tag drive the
line back without the host's TX fighting it. So on every host below: `1 kΩ in series on TX→SWS`,
`RX straight to the same node`, `reset pin → NRST`, `GND↔GND`, tag on its own 3 V.

---

## Host 1 — FT232R (USB-UART)  ·  the proven, stock-capable host

The only host that reliably boots the **stock bootloader/app**. Use it for all stock-app work
(NFC correlation, OTA proofs, stock-app listening). `tools/sws.py` is calibrated for it.

| FT232R pin | → tag |
|---|---|
| **TXD** | —[ 1 kΩ ]→ **SWS (PA7)** |
| **RXD** | → **SWS (PA7)** (same node, no resistor) |
| **RTS** | → **NRST** |
| **GND** | → **GND** |

- Our unit: `A101KVGM` (by-id `usb-FTDI_FT232R_USB_UART_A101KVGM-if00-port0`).
- Check: `cd tools && sg dialout -c "../.venv/bin/python ftdi_check.py --port <by-id>"`
  → expect chip ID `62 55` and `f0028800` (app resident).

---

## Host 2 — ESP32-WROOM-32  ·  DevKit V1 **and** DevKitC V4 (same pins!)

**DevKit V1 and DevKitC V4 are both ESP32-WROOM-32 modules → identical GPIO numbers.**
They differ only in board size / pin count / silkscreen layout, not in which GPIO is which.
Use the WROOM-32 build profile for both: `-b esp32:esp32:esp32`.

| signal | tag 1 | tag 2 |
|---|---|---|
| **SWS TX** (via 1 kΩ) | **GPIO17** | **GPIO25** |
| **SWS RX** (same node) | **GPIO16** | **GPIO26** |
| **NRST** | **GPIO4** | **GPIO27** |
| console to PC | UART0 over the onboard USB bridge (GPIO1/3) | — |
| onboard LED | GPIO2 | — |

- Common GND; tag on its own 3 V.
- **Caveat: an ESP host cannot launch the stock bootloader** (freezes the system tick `0x740`
  → stock app never boots). Use ESP hosts for **RAM firmware / fast reads only**; use the
  **FT232R** for anything that must boot the stock image.
- Picking your own pins (WROOM-32): use only `4,5,13,14,16,17,18,19,21,22,23,25,26,27,32,33`.
  Avoid `6–11` (flash), `34–39` (input-only), `0/2/12/15` (strapping), `1/3` (USB serial).
- Check: `tools/esp_sws.py --port <by-id> ping` → `OK esp-sws`.

---

## Host 3 — ESP32-S3 Super Mini  ·  build `-b esp32:esp32:esp32s3:CDCOnBoot=cdc`

The WROOM defaults (`25/26/27`) are **flash pins** on the S3, so the S3 profile is different
(auto-selected at compile via `CONFIG_IDF_TARGET_ESP32S3`).

| signal | tag 1 | tag 2 |
|---|---|---|
| **SWS TX** (via 1 kΩ) | **GPIO5** | **GPIO3** |
| **SWS RX** (same node) | **GPIO6** | **GPIO4** |
| **NRST** | **GPIO7** | **GPIO6** |
| console to PC | **native USB CDC** (needs `CDCOnBoot=cdc`, else PING never replies) | — |

Avoid `GPIO8/9` on the S3 Super Mini for SWS (used elsewhere). `26..32` are flash.

---

## Host 4 — M5Stack Cardputer-Adv (ESP32-S3)  ·  build `make cardputer`

Portable host; free GPIOs are the EXT 2.54-14P header pins `G3,G4,G5,G6,G13,G15`.

| signal | tag 1 | tag 2 |
|---|---|---|
| **SWS TX** (via 1 kΩ) | **G13** | **G3** |
| **SWS RX** (same node) | **G15** | **G4** |
| **NRST** | **G5** | **G6** |
| console to PC | native USB CDC over USB-C | — |

---

## PN532 NFC reader (on an ESP32, I²C — not an SWS host)

Separate device: it reads the tag's NFC frontend over 13.56 MHz; it is **not** wired to the
tag's SWS. Firmware `firmware/pn532_test/pn532_test.ino`. Red V3 board in **I²C mode**
(DIP SET0=ON, SET1=OFF). PN532 VCC → ESP **3V3** (not 5 V), GND→GND.

| PN532 | ESP32-WROOM | ESP32-S3 Super Mini |
|---|---|---|
| **SDA** | **GPIO21** | **GPIO8** |
| **SCL** | **GPIO22** | **GPIO9** |
| IRQ / RSTO | unused | unused |

Our unit: CP2102 bridge (by-id `usb-Silicon_Labs_CP2102_USB_to_UART_Bridge_Controller_0001-if00-port0`).
It prints the PN532 firmware version, then any ISO-14443A UID it sees (read-only; no NDEF write yet).

---

## ⚠️ Ports renumber — use by-id, not ttyUSBn

`/dev/ttyUSB0..3` get reassigned on replug/re-enumeration (the CP2102 has jumped between
USB0 and USB3 in one session). Always address adapters by their stable
`/dev/serial/by-id/usb-...` path. List them: `ls -l /dev/serial/by-id/`.
