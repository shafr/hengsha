# Native RF / OTA PHY parameters — Hanshow Nebular 350R-N stock

Static analysis of `stock_full.bin` *(local capture, excluded)* (SHA256 `2aace6f5…4aa2a37`), read-only.
Flash addresses unless labelled SRAM/areg. `imgB.asm` VMA = flash − `0xd000`.
This is the consolidated, register-level view of what the **stock app actually
programs on the radio** — the companion to the logical command map in
`docs/ota_rf_commands.md` and the public comparison in
`docs/ota_rf_crosscheck.md`. Where a value is only obtainable by sniffing a live
tag it is marked **capture-only**.

---

## 0. Executive summary — dual-PHY radio, private rates & directions RESOLVED (2026-12-21)

The stock firmware sets up **two** radio personalities, and the **private 2-GFSK rate
and direction are now 100% resolved** from `imgB` disassembly *(local, excluded)* + live `-55 dBm` capture on
an unmodified stock 350R-N (`docs/display_over_rf.md`):

| PHY / Direction | Rate & mode | Access / sync word | Channel | Framing / whitening |
|---|---|---|---|---|
| **Private downlink (AP → Tag)** | **Native `RF_MODE_PRIVATE_500K`** (`mask 0x80`, table `0x27a38`, `rx_cfg_2` at `0x24268`) | **4-B dynamic ID** (`{wkup[0],wkup[1],0,wkup[3]}` in Stage 1, `wkup[0..3]` in Stage 2, `eslid[0..3]` in Stage 3), byte-swapped & bit-reversed into `0x408..0x40b` (`0xf3e4`/`0xee24`) | Unsigned `ch` (`0..255`), `MHz = 2400 + ch/2` (`set_wkup_chn`, `grp_wkup_chn`, AP-chosen `data_ch`) | **Unwhitened** (`8 B` Stage 1; `28 B` = 26 B + 2 B BE link CRC in Stage 2/3, plus inner LE16 XMODEM CRC at `[24..25]` via `0x1e8d0`) |
| **Private uplink (Tag → AP)** | **100 kbps simulated over `RF_MODE_PRIVATE_500K`** (`0x171c0` + `rf_tx_500k_simulate_100k` at `0xf510` using 5× bit-stretcher `0xee58`) | **5-B stretched preamble sync `1f 7c f0 c1 07`** (`0x276e4` → `f8 3e 0f 83 e0 = stretch(0xaa)`) + logical `0x52567853` from `0xc202`/`0x7d002` inside stretched payload | **`ch 2` (`2401.0 MHz`)** for heartbeats (`0x8437cc[2] = 0x02` in `0x15216`); **`data_ch`** for State 26 ACKs (`0x12a94`) | **Unwhitened**, fixed DMA `len = 180` (`0xb4` = `5 × (4B 0xAA + 4B 0x52567853 + 26B payload + 2B BE AUG-CCITT CRC)`) |
| **Private 9-B auxiliary class** | Native `PRIVATE_500K` (`0x16ce0` / `0x11b38` / `0x24464`) | Config sync `0x52567853` | Configured channel | **32-B XOR key `0x27D2C`** + CRC16 + trailing `0x00` + per-byte bit-reverse (`0xf63c`) |
| **BLE advertising** | `BLE_1M` (`mask 0x02`, table `0x27cd4`) | Hardcoded `0x8E89BED6` (`0x25964`) | BLE adv 37/38/39 (2402/2426/2480 MHz) | BLE PN9 (hardware) |

Key corrections:
1. The private sync `0x52567853` is **not** hardcoded in code — it is byte `[2..5]` of
   the device config record at `0xc200`/`0x7d000` (loaded into `0x843058[2..5]`).
2. **Direction correction (2026-12-21):** Earlier third-party notes claimed uplink = 500k
   and downlink = 100k. Direct RE of `0x171c0`/`0xf510`/`0x24268` + live `-55 dBm`
   capture of a stock `CTRL 0x84` heartbeat on ch 2 (`2401.0 MHz`) prove **uplink is
   100k-simulated over `PRIVATE_500K` and downlink is native `PRIVATE_500K`**!

---

## 1. Channel — decoded to MHz

* Channel **index** is `*(u8*)0x842FBE & 7` → **8 logical channels** (`0..7`),
  also emitted as `frame[8]` in the TX builders (`0x1184C`, `0x124BC`).
* In the RX-arm handler `0x240E4` the index is written to RF register
  **`0x800406`**, and `0x800404 |= 3` (RX/TX enable); the ramcode `rf_set_chn`
  (`0xFFFF4FCC`) programs the PLL. Sibling ramcode paths write the index to
  `0x800405` instead (`0xF3DC`/`0xF454`/`0xF4C0`).
* **Carrier encoding (authoritative, decoded from `rf_set_channel_500k` flash
  `0xf10c`).** The frequency is programmed as a **0.5 MHz counter** into
  `0x801244`/`0x801245`:

  ```
  MHz = 2400 + chn/2                 ; chn = 2*(MHz-2400), passed with set=0
  val = MHz*2 = chn + 4800
  reg[0x1244]      = (val<<1 | 1) & 0xFF
  reg[0x1245][5:0] = (val>>7) & 0x3F   ; bits 7:6 preserved
  ```
  So `val` is **twice the MHz**, `val=4804 ⇔ 2402 MHz`. `tools/rf_mode_probe.py`
  implements both directions and self-tests the anchors `2402→reg1244=0x89`,
  `2426→0xe9`, `2480→0xc1`.
* **BLE-advertising channels (decoded from init flash `0x258b4`).** That routine
  switches on the adv-channel index and sets `r5`, then calls
  `rf_set_channel_500k(r5<<1, 0)` → `MHz = 2400 + r5`:

  | adv channel | `r5` | carrier |
  |---|---|---|
  | 37 (`0x25`) | `2` | **2402 MHz** |
  | 38 (`0x26`) | `0x1a` | **2426 MHz** |
  | 39 (`0x27`) | `0x50` | **2480 MHz** |
  | any other | — | init loops forever (invalid channel) |

  This is the standard BLE advertising set and, with the `0x8E89BED6` AA it
  programs (§0), confirms the tag **advertises on the BLE PHY** (mode table
  `0x27cd4` = `BLE_1M`, mask `2` written to `0x845E4A`).
* A 16-byte **index-offset table at flash `0x27d4c`** feeds the `set & 0x8000`
  index path of both `rf_set_channel`/`rf_set_channel_500k`:
  `05 09 0d 11 16 1a 1e 23 28 2d 32 37 3c 41 46 4c`. Interpretation A
  (`MHz=2400+tbl`) → `2405,2409,…2476`; interpretation B (`MHz=2400+tbl/2`) →
  `2402.5,2404.5,…2438`. The vendored app ramcode only ever calls the **direct**
  path (`set=0`), so A/B is not distinguishable statically and is left open.
* **Private-link channels (RESOLVED 2026-12-21):** the app passes an **unsigned** byte
  `ch` (`0..255`) directly to `rf_set_channel_500k((signed short)(unsigned char)ch, 0)` →
  **`MHz = 2400 + ch/2`** (note the SDK `rf_trx_state_set(signed char)` pitfall for
  `ch >= 128`, e.g. `0x9e = 158 → 2479.0 MHz`):
  * **Heartbeats (`CTRL 0x81` / `0x84`):** hardcoded default **`ch 2` (`2401.0 MHz`)**
    in `0x15216` (`0x8437cc[2] = 0x02`, persisted at `0x7d100`) — **live-verified** at
    `-55 dBm`!
  * **Stage 1 wakeup:** `set_wkup_chn` (`config[18]`, e.g. `0x9e` = 2479.0 MHz on violet).
  * **Stage 2 group-select:** `grp_wkup_chn` (`config[19]`).
  * **Stage 3 data & State 26 ACK:** `data_ch` (`*(u8*)0x8430a0`, dynamically set by the
    AP's Stage 2 `class 0xC0` frame byte `[1]`).


## 2. Modulation / data rate — table-driven; RESOLVED & LIVE-PROVEN (2026-12-21)

* Modulation is **2-GFSK** (public cross-check; consistent with the Telink TLSR
  baseband this firmware drives).
* The rate is **not a bare constant** — it is chosen by a **mode bitmask** handed
  to `rf_set_mode` (ramcode flash `0xeee0`), which writes a **7-entry common
  prelude table** (flash `0x27bf4`) followed by one of ten **rate tables** and
  stores the mask at SRAM `0x845E4A`. Decoded from the dispatcher `0x1ee0`:

  | mask | mode | table | mask | mode | table |
  |---|---|---|---|---|---|
  | `0x001` | BLE_2M | `0x27970` | `0x020` | LR_S8_125K | `0x27c68` |
  | `0x002` | BLE_1M | `0x27cd4` | `0x040` | PRIVATE_250K | `0x27c10` |
  | `0x004` | BLE_1M_NO_PN | `0x27afc` | `0x080` | PRIVATE_500K | `0x27a38` |
  | `0x008` | ZIGBEE_250K | `0x279cc` | `0x100` | PRIVATE_1M | `0x27b54` |
  | `0x010` | LR_S2_500K | `0x27a90` | `0x200` | PRIVATE_2M | `0x27ba0` |

  The ten tables **structurally match** Telink's B85 SDK `libdriver.a` `.rodata
  tbl_rf_*` tables (cross-checked against the vendored SDK
  `.../chip/B85/drivers/lib/libdriver.a`): ~20–27 of ~22–28 registers identical
  per mode (the SDK is a different vintage), and the mask→name map is confirmed
  both by the SDK's `RF_ModeTypeDef` bit order (mask value = bit index) and by
  content (e.g. mask `0x8` ↔ `rf_zigbee_250k`, `0x40` ↔ `rf_private_250k`).
  Table sizes reconcile exactly: the last table ends at `0x27d2c`, where the
  whitening key begins.
* **The BLE-advertising path is confirmed:** the init `0x258b4` writes mask `2`
  (`BLE_1M`) to `0x845E4A`, so the tag's idle radio is **BLE 1 Mbps advertising**
  on 2402/2426/2480 MHz (§1).
* **Private-link rate & exact modem register delta (RESOLVED & LIVE-PROVEN 2026-12-21):**
  Both private directions use **`RF_MODE_PRIVATE_500K` (`mask 0x080`, table `0x27a38`)**:
  * **Exact `0x27a38` table:** 21/22 entries match Telink B85 SDK `tbl_rf_private_500k`;
    entry 15 is `0x0430 = 0x3e`, with `0x400=0x1f`, `0x402=0x44`, `0x403=0x07`,
    `0x404=0xdb`. TX wrappers (`0x23fa0`, `0x241c0`) additionally call `0x23ee4(1)`,
    setting `0x122b = (r & ~0x0c) | 0x08` and clearing bit 5 of `0x1227`.
  * **Downlink (AP → Tag):** native `PRIVATE_500K` (`0x24268` / `0x1184c` / `0x124e0`).
  * **Uplink (Tag → AP):** 100 kbps simulated over `PRIVATE_500K` (`0x171c0` + `0xf510`
    `rf_tx_500k_simulate_100k` using 5× bit-stretcher `0xee58`, sync `1f 7c f0 c1 07`,
    `len = 180`). **Live-proven on bench** via `firmware/hb_sniff` (`-55 dBm` `CTRL 0x84`
    table heartbeat captured on ch 2 = 2401.0 MHz from an unmodified stock 350R-N).
  * **Why the 2026-12-19 90 s SWS monitor saw mode mask `0x0000`:** the tag only wakes
    the radio for **2.3 ms every 16 s** (`ser_wor_time = 16 s` in `0x23698`, State 5
    Timer1 `arg = 230 × 10 µs`) and transmits heartbeats only once every **180 s**
    (`0x8437cc[12..13] = 0x00b4` in `0x1f23c`), turning the radio back off immediately
    afterward — too brief for slow FT232R SWS polling to catch mid-window.
  *(The older 2026-12-19 `rf_mode_probe.py` / `rf_rate_sweep.py` notes below are retained
  for historical context; the rate sweep is no longer needed.)*

## 3. Framing / CRC / whitening

* **Link CRC**: **big-endian** CRC-16/AUG-CCITT, `poly 0x1021`, `init 0x1D0F` (bitwise
  helper `0xF4CC`, table/check helper `0x247E0`). Appended at wire `[6..7]` (Stage 1) or
  `[26..27]` (Stage 2/3 & 100k-sim heartbeats/ACKs). Exact match with Goyo2600's work.
* **Inner frame CRC (`0x1e8d0`)**: in 26-byte Stage 2/3 downlink frames, `frame[24..25]`
  is **`LE16(CRC-16/XMODEM(init=0, frame[0..23] || id_4B))`** (`id_4B = eslid` for State
  19 `0x40`/`0x60`/`0x80`/`0xE0`, `wakeUpId` for State 13 `0xC0`, `{wkup[0],wkup[1],0,wkup[3]}`
  for `0x20`). See `docs/ota_rf_commands.md` §2.
* **Access code bit order (`0xf3e4` / `0xee24`)**: 4-byte MSB-first access codes are
  byte-swapped (`[0]↔[3], [1]↔[2]`) and bit-reversed per byte into `0x800408..0x80040b`.
  Sync length = `reg 0x800405 & 7` bytes (`4` on native 500k downlink, `5` = `1f 7c f0 c1 07`
  on 100k-sim uplink).
* **Whitening**: the fixed 32-byte XOR key at **`0x27D2C`** is applied **only** on the
  auxiliary **9-byte frame class** (`0xF63C` de-whiten, called from `0x24464`←`0x11C04`,
  TX `0x16ce0`). All Stage 1/2/3 downlink frames (`0x124E0`/`0x243C4`) and 100k-sim
  uplink frames (`0xf510`) are **unwhitened**.

  Key bytes (`0x27D2C`):
  ```
  b1 4b ea 85 bc e5 66 0d ae 8c 88 12 69 ee 1f c7
  62 97 d5 0b 79 ca cc 1b 5d 19 10 24 d3 dc 3f 8e
  ```

## 4. RF register / analog-register map (what the stock app touches)

Confirmed from the RF-init function (literal pool flash `0x25950..0x25973`), the
RX-arm handlers (`0x24050`/`0x240E4`/`0x241C0`, pools at `0x2419C`), and the
ramcode codec (`0xF3DC…0xF4CC`, `0x23E4`/`0x2460`).

| reg | role (observed) |
|---|---|
| `0x800404` | RF ctrl / RX-TX enable (`\|= 3`); channel low bits |
| `0x800405` | sync-word length (`& 7`); channel (ramcode path) |
| `0x800406` | channel index (RX-arm path `0x240E4`) |
| `0x800407` | RF ctrl (`(x & ~0x3F) \| 1`) |
| `0x800428` | RF ctrl (cleared bit 1 in BLE init) |
| `0x800640` | `reg_irq_src` — `\|= 0x2000` to arm baseband RX IRQ |
| `0x800643` | RX-arm strobe (`= 1`) |
| `0x800C20` | RF/DMA pointer (in RF-init pool) |
| `0x800F02`/`0x800F15`/`0x800F1C`/`0x800F20` | RF status/IRQ bits toggled around arm |
| areg `0x0408` | **access code / sync word** (BLE AA written here as `0xD6BE898E`) |
| areg `0x0416` | bit-mirror scratch for sync bytes |
| areg `0x0424` | **preamble pattern** (`0x00555555` written here) |
| areg `0x040D`, `0x0F02` | analog PHY (gain/power; `0x0F02 = 0x45`) |

RX ring (SRAM): 4 × 128 B at `0x845BD0`, slot counter `0x845693`, current-slot
ptr `0x845694`, frame-ready flag `0x845DD0`. ISRs `0x24050`/`0x240E4`; consume
`0x243C4` (26-B class) / `0x24464` (9-B whitened class). See
`docs/ota_app_path.md` §5–§6.

## 5. Config record `0xc200` (newly decoded — it carries the RF identity)

```
0xc200: 7f f5 | 52 56 78 53 | 55 e9 be 66 | 00 00 00 00 | 45 5d d8 2d | 9b 9b 9b
0xc216: a0 4b a2 56 | 00 00 | "72430131116377809372"
```

| offset | bytes | meaning |
|---|---|---|
| `+0..1` | `7f f5` | record tag |
| **`+2..5`** | `52 56 78 53` | **private link sync word `0x52567853`** (→ SRAM `0x843058[2..5]`, bit-mirrored on air) |
| `+6..9` | `55 e9 be 66` | link params (preamble/addr-ish) |
| `+0x16..0x19` | `a0 4b a2 56` | `0x56A24BA0` = **OTA compatibility seed** (`E1/E2/E3`, `docs/ota_app_path.md` §2.2) |
| `+0x1C..` | ASCII `"7243…"` | device serial / barcode |

The `0x7D000` control header holds the same sync and seed (`0x7d002`,
`0x7d016`), and is the sector the OTA path persists (`0x7D300`, `0x150EC`).

## 6. Resolved vs. remaining live checks (2026-12-21)

All four PHY items previously marked capture-only are now **CLOSED**:

1. **Exact symbol rates & directions:** ✅ **CLOSED** — uplink = 100k simulated over
   `PRIVATE_500K` (live-proven at `-55 dBm` on ch 2); downlink = native `PRIVATE_500K`.
2. **Channel → carrier MHz:** ✅ **CLOSED** — `MHz = 2400 + (unsigned char)ch / 2`;
   heartbeats on ch 2 (`2401.0 MHz`), Stage 1 on `set_wkup_chn`, Stage 2 on `grp_wkup_chn`,
   Stage 3 & ACK on AP-chosen `data_ch`.
3. **Whitening scope:** ✅ **CLOSED** — `0x27D2C` XOR key is used only on the 9-byte
   class (`0x16ce0`/`0x24464`); standard 8-B/28-B wakeup/data/OTA frames and 180-B
   100k-sim uplinks are unwhitened.
4. **Live personality:** ✅ **CLOSED** — the private 2-GFSK PHY is active on stock tags
   (proven by live `CTRL 0x84` capture from an unmodified stock 350R-N).

**Only remaining bench verification:** confirm end-to-end downlink reception + State 26
ACK using `firmware/ap_emu` against our nearby unmodified stock tags (`45-55-3D-2D`,
`45-5E-92-2D`); tracked in `todo/todo_rf.md`.

## 7. Bottom line

The native private 2-GFSK PHY is **fully decoded and live-verified on the uplink**:
`RF_MODE_PRIVATE_500K` (`0x27a38` + `0x23ee4(1)` TX tweak) natively on the AP→Tag
downlink (4-B byte-swapped bit-reversed dynamic access codes, unwhitened, inner LE16
XMODEM CRC at `[24..25]` + outer BE AUG-CCITT CRC at `[26..27]`), and 5×-stretched
100k-simulated over `PRIVATE_500K` on the Tag→AP uplink (`1f 7c f0 c1 07`, `len = 180`,
ch 2 = 2401.0 MHz for heartbeats, `data_ch` for State 26 ACKs). Ready for live AP
emulation via `firmware/ap_emu` (`docs/display_over_rf.md`, `todo/todo_rf.md`).
