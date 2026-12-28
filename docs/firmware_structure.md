# Firmware Structure & Address Map — Hanshow Nebular 350R-N

Consolidated reference of the **SPI flash layout**, **boot header**, **key stock firmware entry points**, **SRAM state map**, **peripheral/analog registers**, **GPIO pinout**, and **FM11NC08 NFC EEPROM** on the Hanshow Nebular 350R-N (Telink TLSR825x, chip ID `62 55`).

---

## 1. Address Spaces & VMA Remap

| Space | Range | Notes |
|---|---|---|
| **SPI Flash** | `0x00000`–`0x7FFFF` (512 KiB) | External SPI flash |
| **MCU SRAM** | `0x840000`–`0x84FFFF` (64 KiB) | Directly readable over SWS (`PA7`) without halting CPU |
| **Peripheral Regs** | `0x800000`–`0x800FFF` | Memory-mapped I/O (`REG_ADDR*`) |
| **Analog Regs (`areg`)** | Base `0x01000000` | Accessed via analog port `0x0B8`–`0x0BA` (e.g., `0x01000F02` = `areg 0x0F02`) |

**Ramcode VMA Remap:**
- **Bootloader** (`0x00000`–`0x0AB6C`): `VMA == flash address`.
- **App** (`0x0D000`–`0x3CFFF`): `VMA == flash address − 0x0D000`. Its first `0x2F00` bytes (`0x0D000`–`0x0FF00`, including the SPI flash driver) are linked at **VMA 0** and copied to **SRAM `0x840000`** (cache control `0x60C = 0xF0`).
- **Live Boot/App Discriminator** at SRAM `0x840000 + 0x0C`:
  - `00 0B 88 00` → Bootloader resident
  - `F0 02 88 00` → Stock app resident

---

## 2. SPI Flash Layout (512 KiB)

| Flash Range / Addr | Size / Format | Contents |
|---|---|---|
| `0x00000`–`0x0001F` | 32 B | **Bootloader header** (`+0x00` reset `tj`, `+0x08` `"KNLT"` `0x544C4E4B`, `+0x0C` `0x00880000 + ramcode/16`, `+0x10` IRQ `tj`, `+0x18` `_bin_size_`) |
| `0x00000`–`0x0AB6C` | ~43 KiB | **Stock bootloader** (Image A; `0x01000`–`0x07FFF` reserved/zero; main body at `0x08000`, `main()` at `0x084F4`) |
| `0x0C100` | 12 B | Boot descriptor (`[+4] → 0x0D000`, `[+8] → 0x40000` in RAM) |
| `0x0C200` | — | Factory provisioning / beacon backup record |
| `0x0D000`–`0x0D01F` | 32 B | **App boot header** (`+0x1A` = `_icload_size_` ramcode copy-size word read by bootloader) |
| `0x0D000`–`0x0FEFF` | `0x2F00` B | App ramcode (copied to SRAM `0x840000` at boot) |
| `0x0FF00`–`0x10B77` | `0x0C78` B | App `.data` init image (copied by CRT `0x0D054` to SRAM `0x842F00`–`0x843B77`) |
| `0x0D000`–`0x27FFF` | ~108 KiB | **Stock application** (Image B; `0x27000`–`0x27FFF` holds NDEF handshake template & RF/trim tables) |
| `0x262B0` | — | FM11NC08 NFC chip config/provisioning template |
| `0x28000`–`0x3CFFF` | 84 KiB | Zero-filled (unused app space; available to custom XIP apps) |
| `0x3D000`–`0x3DDBE` | ~3.5 KiB | **Stock 200×200 BWR SSD16xx EPD driver** (bit-bang SPI) |
| `0x3F000` | — | **Panel descriptor** (200×200 BWR geometry & driver pointers) |
| `0x3F400` / `0x3F5E0` | — | EPD refresh bytecode table & vtable |
| `0x3F9E8`–`0x3FD13` | — | Built-in factory barcode / label assets |
| `0x40000`–`0x79FFF` | 232 KiB | **OTA staging & region/page store** (pages `0..7` or RF-OTA chunks; `0x40016` = direct-boot trial magic) |
| `0x7A000`–`0x7AFFF` | 4 KiB | Last staging sector (used by custom `TagAP` firmware for persistent CRC-protected tag cache, settings & PIN lock) |
| `0x7B000` | 126 B | **Region-store descriptor** (magic byte 0 = `0x24`; `+0x7A` → entry table) |
| `0x7C000` | 23 B | **Bootloader OTA record** (primary; CRC-16/XMODEM; fallback `0xFC000` on 1 MiB parts) |
| `0x7D000` | — | **Provisioning / identity record** (`sync 0x52567853` \| `wakeUpId` \| 4-B `ESL-ID` \| 3× channel bytes \| `product_id` \| ASCII serial) |
| `0x7D300` | 18 B | OTA session block header (offset `0x300` in the `0x7D000` sector) |

---

## 3. Notable Stock Firmware Addresses (Flash Offsets)

| Flash Addr | Role |
|---|---|
| `0x084F4` | Bootloader `main()` — checks `0x7C000` OTA record, copies/boots app at `0x0D000` |
| `0x0D054` | App CRT startup — copies `.data` (`0x0FF00`) to SRAM `0x842F00` |
| `0x0F510` | `rf_tx_500k_simulate_100k` — 5× bit-stretcher for 100 kbps uplink over `PRIVATE_500K` |
| `0x14F38` | Flash sector read-modify-write helper (stores CRC-16 at sector offset `0xFFE`) |
| `0x1752C` / `0x25F20` | 22-entry configuration TLV parser & table |
| `0x17A48` | Store `op 14` — RF → NFC EEPROM provisioning write (via shared 6 KiB scratch `0x84E800`) |
| `0x17C84` | Store `op 5` — page switch & `keep_mask` page erase (bit = `0` erases that page!) |
| `0x181F0` / `0x25FA8` | 20-opcode OSD / region-store parser (`op 3` GZIP `1f 8b` via `0x1DDA8`, `op 5`, `0x76` trailing CRC) |
| `0x18A08` / `0x26000` | NFC maintenance command dispatcher (`cmd 0x00..0x86`; auth state at SRAM `0x844E55`) |
| `0x19800` | Incoming NFC mailbox handler |
| `0x1E8D0` | Inner RF frame CRC-16/XMODEM (`frame[0..23] \|\| id_4B`) |
| `0x23EE4` / `0x27A38` / `0x27BF4` | Native `RF_MODE_PRIVATE_500K` baseband/modem register init tables |
| `0x2555C` | GPIO pin-mux table (mode 2 = FM11NC08 I²C on `PC0`/`PC1`/`PC6`) |
| `0x3D1C4` | SSD16xx panel init sequence (`0x11 = 0x01`, `X++` / `Y--` → `flip_y = True`) |
| `0x3D87C` | EPD supply-enable control (`PB7` active-LOW) |

---

## 4. MCU SRAM Map (`0x840000`+)

| SRAM Addr | Meaning |
|---|---|
| `0x840000` | RAM base / ramcode VMA-0 window (`+0x0C` = bootloader vs. app discriminator) |
| `0x842F00`–`0x843B77` | App `.data` section (copied from flash `0x0FF00`) |
| `0x842F94` | Main pending-event bitmask (`u32`: bit 3 `0x8` = cmd, bit 6 `0x40` = record parser, bit 13 `0x2000` = OTA staging) |
| `0x842FBA` | Protocol response/status byte (`12`/`16` = OTA handlers) |
| `0x842FD5` | OTA error code (`19` = bad chunk index) |
| `0x842FD7` | Current OTA session ID (low 5 bits) |
| `0x842FDC` / `0x842FDD` | OTA last-chunk flag / session-reset flag |
| `0x842FE2` | Region count (byte, clamped ≤ 30) |
| `0x84303C` | RF command state-machine session struct |
| `0x843044` | 18-byte OTA block header (persisted to flash `0x7D300`) |
| `0x843058` | Runtime provisioning record (`[2..5]` = RF sync `52567853`) |
| `0x8430A4` | OTA receive bitmap (`0x546` B = 10,800 chunk bits) |
| `0x8435F4` | Current slot/partition index |
| `0x843648` | Display `W, H` (`u16` pair) |
| `0x84392C` / `0x84392D` | Region-store descriptor (`[0] == 0x24`) / dirty flag |
| `0x8439AC` | Region entry table `{base: u32, size: u32}[]` |
| `0x844E55` | NFC maintenance auth state (consumed after one authenticated action) |
| `0x84568C` | Partition relocation base (`0` on stock) |
| `0x845693` / `0x845694` | RF RX ring slot counter `(c+1)&3` / current slot pointer |
| `0x84594C` | Active 26-byte RF command frame buffer |
| `0x845BD0`–`0x845DCF` | RF RX ring buffer (`4 × 128 B`; `0x845DD0` = frame-ready flag) |
| `0x84E800` | Shared 6 KiB scratch / NFC mailbox buffer |

---

## 5. Key Peripheral & Analog Registers

| Register | Role |
|---|---|
| `0x00`–`0x07` | I²C master (speed, ID, status, mode, addr, DO, DI, ctrl; slave `0xAE` / 7-bit `0x57`) |
| `0x0A` | SPI enable (bit 7; cleared while I²C master is active) |
| `0x0B2` / `0x0B3` | SWS clock divider / chip ID |
| `0x0B8`–`0x0BA` | Analog register access port (addr / data / ctrl) |
| `0x580`+ | GPIO ports (`in +0`, `oen +2`, `out +3`, `func +6`, stride `8` per port; Port C = `0x590`) |
| `0x5AC` | Port C pin-mux (I²C function select) |
| `0x602` | CPU control (`0x05` = stall, `0x88` = reset & run) |
| `0x60C` | Cache control (`0xF0` = map VMA 0 to SRAM) |
| `0x740` | `reg_system_tick` — free-running 16 MHz tick counter |
| `0x800400`–`0x800F1C` | RF baseband & modem (channel `0x800404/5`, PN/whitening `0x800401`, mode `0x80123F`, IRQ `0x800640`) |
| `areg 0x0C0` / `0x012` | Port C input-enable / `PC0`–`PC3` pull configuration |

---

## 6. Hardware Pinout Summary (350R-N)

| Subsystem | Pins | Notes |
|---|---|---|
| **Debug / SWS** | `PA7` | Single-Wire Slave (1 kΩ series from FT232R TXD; RXD direct; RTS → `NRST`) |
| **E-Paper (SSD16xx)** | `PB7` PWR, `PD4` RST, `PD7` DC, `PB4` CS, `PB5` CLK, `PB6` MOSI, `PA1` BUSY | `PB7` is **active-LOW**; `PA1` busy is **active-HIGH** |
| **NFC (FM11NC08)** | `PC0` SDA, `PC1` SCL, `PC6` EN, `PC4` FD/IRQ | I²C slave `0x57` (energy-harvesting only); `PC4` is **active-HIGH** field-detect wake |
| **Button / UART** | `PB1` | Mechanical button / hardware UART TX pad |

---

## 7. FM11NC08 NFC EEPROM (I²C Slave `0x57`)

Only responds over I²C while a **13.56 MHz RF field is present** (energy-harvesting).

| Offset | Contents |
|---|---|
| `0x000` | 7-byte NFC UID + BCC + config |
| `0x00C` | Type-2 Capability Container (`E1 10 6D 00`) |
| `0x010` | NDEF TLV → Text record (4-byte ESL-ID string) |
| `0x1FC` / `0x004` | Mailbox (4-byte handshake / payload between RF reader & MCU) |
| `0x390` | Config word `91 82 27 CB` (matches flash template at `0x262B0`) |
| `0x3B0` / `0x3BE` | RF parameters (ATS / ATQA), SAK `0x20` |
| `0x3F0` | Per-chip factory serial / trim / lock bytes |
