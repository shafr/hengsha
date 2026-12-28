# Stock OTA RF command map (Task 2.4 / 2.5)

Static analysis of `stock_full.bin` *(local capture, excluded)* (SHA256 `2aace6f5…4aa2a37`), read-only.
All addresses are **flash** addresses unless labelled SRAM (`0x84xxxx`).
`imgB` disassembly *(local, excluded)* line VMA = flash − `0xd000`; add `0xd000` to objdump `tjl`/branch
targets.

Companion docs: `docs/ota_descriptor.md` (bootloader record spec),
`docs/ota_app_path.md` (region store, manifest/descriptor build, RF ring),
`docs/ota_rf_crosscheck.md`.

This document completes the missing Task 2 output: the logical RF command
framing, the 19-entry handler dispatch table, the exact OTA staging write path,
and the end-to-end sequence from an RF chunk to the bootloader record at
`0x7C000`.

---

## 1. Where the command state machine lives

* **RF ring**: 4 slots × 128 B at SRAM `0x845BD0`, slot counter `0x845693`,
  current-slot pointer `0x845694`, frame-ready byte `0x845DD0` (base + `0x200`);
  see `docs/ota_app_path.md` §6.
* **Receive helper** `0x243C4(out_buf, total_len_arg)` (flash):
  advances the ring, clears the next slot, computes
  `CRC-16/AUG-CCITT(init=0x1D0F)` over `slot[4 .. 4+(total_len_arg-2))`,
  copies `total_len_arg-2` bytes to `out_buf`, and sets the ready byte only if
  the slot length and trailing CRC match.

  For command frames `0x124E0` calls it with `total_len_arg = 28`, so the
  **26-byte command frame** is copied to the caller's buffer and the 2-byte
  link CRC sits immediately after it in the ring slot (ring slot offset
  `0x1E`/`0x1F`).

* **Session struct**: SRAM **`0x84303C`** (5 bytes used):

  | off | meaning |
  |---|---|
  | `+0` | handler index / frame class (indexes table `0x25C64`) |
  | `+1` | previous class |
  | `+2` | previous FSM state |
  | `+3` | current FSM state (3..51) |
  | `+4` | next FSM state |

* **State machine**: flash **`0x14658`**, entered from flash **`0x1175C`**
  when main event word `0x842F94` bit 3 (`0x8`) is set. State table is
  `0x25A8C[state-3]` (49 entries, states 3..51).

* **Command code** byte `0x8437CC+9` selects the initial state in `0x1175C`:
  `7 -> 8`, `27 -> 28`, `30 -> 31`, anything else -> `4`. Event bit 3 is also
  raised by the heartbeat/entry queue processor `0x1C890` -> `0x1C830`, which
  writes command code `30` (flash `0x1C846`) and event bit `0x8`
  (flash `0x1C848`).

* **Timeouts / delays**: `0x11638` → `0x23354` arms Timer1 in units of **`10 µs`**
  (24 MHz / 1e6 = 24 ticks/µs); so states 4/8/28/31 arm **2.3 ms / 1.5 ms / 4.0 ms / 2.3 ms**
  RX listen windows (`arg = 230 / 150 / 400 / 230`), State 12/13 arms **1.000 s**
  (`arg = 100000`), and Stage 1 countdown slot wait (`0x20888`) is `160,000` ticks @ 16 MHz
  = **exact `10.000 ms` per slot**. See `docs/display_over_rf.md` §2 for the full 3-stage
  wakeup timing diagram.

---

## 2. Logical 26-byte command frame

The command handler receives a 26-byte buffer (`r0 = sp+8` in `0x14658`).
For the chunk-carrying classes (0x20/0x40), the fields are:

| frame bytes | meaning |
|---|---|
| `[0]` | bits 7..5 = **frame class** (`frame[0] & 0xE0`); bits 4..0 = **session id** |
| `[1..2]` | `X = LE16(frame[1] | frame[2]<<8)` for chunk classes: bits 15..14 = **kind**, bits 13..0 = **record index** (1-based) |
| `[3]` | encryption/transport selector (`frame[3] >> 4` checked by `0x209f4`/`0x20d5c` in State 19; `0x00` passes unencrypted when `(*(u8*)0x843b1c & 0x0f) == 0`) |
| `[4..23]` | 20-byte record payload for chunk classes |
| `[24..25]` | **Inner frame CRC-16 (`0x1e8d0`, CRITICAL — NOT padding):** **`LE16(CRC-16/XMODEM(init=0x0000, frame[0..23] \|\| id_4B))`** via `0x247e0` (table `0x276ec`), where `id_4B = eslid[0..3]` for State 19 (`class 0x40`/`0x60`/`0x80`/`0xE0`), `wakeUpId[0..3]` for State 13 (`class 0xC0`), and `{wakeUpId[0], wakeUpId[1], 0x00, wakeUpId[3]}` for `class 0x20` |

The **outer link CRC** over these 26 bytes is **big-endian CRC-16/AUG-CCITT**
(`poly 0x1021`, `init 0x1D0F`, helper `0x247E0`/`0xF4CC`), appended at wire offset
`[26..27]` (ring slot offset `0x1E`/`0x1F`, 28 bytes total on air). No XOR whitening
is applied on the 26-byte native `PRIVATE_500K` downlink path (`0x124E0` → `0x243C4`),
whereas the ramcode de-whitening codec `0xF63C` (32-byte key at `0x27D2C`) is used only
by the separate 9-byte class (`0x24464` ← `0x11C04`; see `docs/ota_app_path.md` §5).
Access codes (`eslid`, `wakeUpId`, etc.) are byte-swapped and bit-reversed per byte
(`0xee24`) into `0x800408..0x80040b` by `0xf3e4`; payload bytes themselves are sent
straight on the native `PRIVATE_500K` link.

Other frame classes use different layouts; their first byte class and
`frame[1..]` fields are parsed inside their handlers.

---

## 3. Handler dispatch table `0x25C64` (19 entries)

States 20 and 23 fetch `target = ((u32*)0x25C64)[session[0]]` and call it with
`r0` = the 26-byte frame buffer (via `tjex r3` wrapper `0x14DD8`). The handler
returns the next FSM state number (stored into `session+3` and looped; common
values: 19 = receive/handle next frame, 22 = send response/continue, 51 = end).

### 3.1 How `session[0]` is selected

1. **Initial response dispatch** (`0x11924`, called from state 5/6 on an
   8-byte response frame): maps `frame[0] & 0xE0`:

   | class | `0x00` | `0x20` | `0x40` | `0x60` | `0x80` | `0xA0` | `0xC0` | `0xE0` |
   |---|---|---|---|---|---|---|---|---|
   | index | 6 | 0 | 1 | 2 | 3 | 7 | 4 | 5 |

2. **Validated command dispatch** (`0x12864`, state 19 path): maps
   `frame[0] & 0xE0`:

   | class | `0x00` | `0x20` | `0x40` | `0x60` | `0x80` | `0xA0` | `0xC0` | `0xE0` |
   |---|---|---|---|---|---|---|---|---|
   | index | 9 | 12 | `0x12828` -> 11/13/14 | 15 | 17 | 10 | 19* | 18 |

   `*` index 19 is one past the 19-entry table (0..18); class `0xC0` thus
   appears unhandled/rejected on this path.

   `0x12828(frame)` compares the four bytes `frame[1..4]` with byte 2 masked to
   zero against the literals at flash `0x25A84/0x25A88`:
   * `frame[1]=0x01, frame[2]=0xC0, frame[4]=0x80` -> **13**
   * `frame[1]=0x01, frame[2]=0xC0, frame[4]=0x76` -> **14**
   * otherwise -> **11**

3. **Alternate dispatch** (`0x128C4`, state 23 path): `frame[0]&0xE0 == 0x20`
   -> **16**, anything else -> **18**.

### 3.2 Table

Handler addresses are flash addresses (pointer low bit in flash table is the
Thumb bit, cleared here). All handlers return the next FSM state.

| idx | handler | selected for | observed role / status |
|---|---|---|---|
| 0 | `0x141C0` | class `0x20` initial | config/ping handler; seeds params from config+6, handles command byte `frame[1]` (`0xE1`, `30`, `45`, ...) |
| 1 | `0x12CF8` | class `0x40` initial | validates length (`0x13888`) and template at `0x25A68`; updates config/global fields |
| 2 | `0x12DB8` | class `0x60` initial | similar template/field handler |
| 3 | `0x12ED0` | class `0x80` initial | writes `frame[1..3]` to config+18..20; calls `0x181C0` |
| 4 | `0x130A4` | class `0xC0` initial | length check; selects config template via `frame[5]&0xF` |
| 5 | `0x12F4C` | class `0xE0` initial | bitmask/field control handler |
| 6 | `0x13008` | class `0x00` initial | length check; writes fields to `0x8437CC+2..4`; calls `0x182A4` |
| 7 | `0x12E6C` | class `0xA0` initial | frame-length/timing/counter handler (template `0x25A68`) |
| 8 | `0x130FC` | default initial | returns 51 (error/unhandled) |
| 9 | `0x13100` | class `0x00` post | status `0x842FBA=9`; copies 22 B (`frame+4`) to `0x843698`; raises event bit `0x10000` when state allows |
| 10 | `0x13310` | class `0xA0` post | status `=10`; copies 26 B to `0x845984`; validates `frame[15]` in 1..255; sets event bit `0x400` |
| 11 | `0x133A4` | class `0x40` default post | **generic partition-record chunk uploader** (see §6) |
| 12 | `0x136A4` | class `0x20` post | **OTA staging wrapper**: calls `0x13568`, sets status `0x842FBA=12`, returns state 19 |
| 13 | `0x136B8` | class `0x40` subtype 13 | status `=13`; `frame[5]` -> `0x843012`; raises event bit `0x20` (format/reset) |
| 14 | `0x1857C` | class `0x40` subtype 14 | status `=14`; partition/config record update (slot table scan at `0x842F68`) |
| 15 | `0x1374C` | class `0x60` post | **Query ACK** (validator `0x136E0`): `[1]=seq`, `[2..3]=LE16(end_idx)`, `[4]=queried_class` (`0x40`/`0x80`/`0x00`); transitions to State 24 (`0x13D94`→`0x13A78`) → State 26 (`0x12A94`), transmitting a 100k-sim 26-B ACK on `data_ch` (`ack[4]=0x40, ack[5]=0x04` = complete) |
| 16 | `0x13568` | class `0x20` alternate | **OTA staging direct entry** (returns state 22; see §5) |
| 17 | `0x13804` | class `0x80` post | status `=17`; LED blink + timed stored-page switch (shared with NFC `cmd 0x00`), raises event bit `0x80` |
| 18 | `0x139A4` | class `0xE0` post / default alternate | **End Session**: calls `0x13970`, resets `0x842FB6`, adjusts command code (`0x8437CC+9`), returns State 51 (so main loop runs event bit 6/7) |

Only indices **11, 12, 16** carry 20-byte chunk payloads to flash. Indices 12
and 16 are the firmware/OTA slot path; 11 is the generic partition-record path.

---

## 4. OTA staging handler `0x13568` (index 16; called by 12)

### 4.1 Frame parsing

`0x13568(frame)` copies the 26-byte frame to stack and then:

```
sid   = frame[0] & 0x1F
X     = frame[1] | (frame[2] << 8)
kind  = X >> 14                  ; only 0 and 3 accepted
index = X & 0x3FFF               ; 1 .. 0x2A30 (10800)
payload = frame[4..23]           ; 20 bytes
```

On an invalid kind it returns state 22 without touching state. On
`index > 0x2A30` it sets error byte `0x842FD5 = 19` and returns state 22.

**Session handling:** if `sid != byte[0x842FD7]`, it treats this as a new
session:

1. sets `0x842FDD = 1`;
2. calls `0x11584` (session/log housekeeping in `0x843764`);
3. `memset(0x842F0C, 0xFF, 0x58)` (8 × 11-byte slot table) and
   `memset(0x843049, 0xFF, 8)` (slot map);
4. calls `0x183A8`: fills OTA bitmap `0x8430A4` with `0xFF` (0x546 bytes =
   10800 bits), clears counters `0x843638`/`0x84364C`, clears error byte,
   sets `0x842FDE = 1`;
5. calls `0x150EC`: persists the 18-byte block header at SRAM `0x843044` to
   flash `0x7D300` (offset `0x300` in sector `0x7D000`) via `0x14F38`;
6. stores `byte[0x842FD7] = sid`.

### 4.2 Per-chunk state and write

Global state used by the OTA path:

| SRAM | meaning |
|---|---|
| `0x842FD7` | current session id (low 5 bits) |
| `0x842FDC` | "last chunk seen" flag (kind 3) |
| `0x842FDD` | session-reset flag (set on new session; cleared on successful descriptor write attempt) |
| `0x842FD5` | error code (19 = bad index) |
| `0x842FBA` | protocol response/status byte (16 from `0x13568`, 12 from wrapper `0x136A4`) |
| `0x842F94` | main pending-event bitmask; bit 13 = `0x2000` |
| `0x8430A4` | receive bitmap, `0x546` bytes = 10800 bits, initially `0xFF` |
| `0x84364C[0..1]` | received-chunk count (LE16) |
| `0x84364C[2..3]` | expected end index (LE16, set by kind 3) |
| `0x8435F5` | byte read into `r1` before the bitmap helper on this path (the helper itself recomputes `r1` from `r0=index`) |
| `0x8435F4` | current slot/partition index used by handler 11 (and cleared in slot table) |

Bitmap helper **`0x13354(index)`** (input in `r0`):

```
bit = index - 1                     ; index is 1-based
if ((bit >> 3) > 0x545) { error 0x842FD5 = 6; return 0 }
byte = bitmap[bit >> 3]
if ((byte >> (bit & 7)) & 1) == 1:
    bitmap[bit >> 3] = byte & ~(1 << (bit & 7))
    return 1        ; newly received
return 0            ; duplicate / already cleared
```

Because the bitmap starts at `0xFF`, bit set means "not yet received"; the
helper clears it and returns 1 the first time an index is seen.

Processing:

* **kind 0 (data/continue):** call `0x13354(index)`.
  * if it returns 1: write 20 bytes from `frame[4..23]` to
    **flash `0x40000 + 20*(index-1)`** via the HAL thunk `0x1E358`
    (`0x244F0`, 256-byte page program wrapper); increment
    `0x84364C[0..1]`.
  * if it returns 0 (duplicate): skip the flash write and count increment.
* **kind 3 (last record):** store `index` into `0x84364C[2..3]`, set
  `0x842FDC = 1`, then fall through the same bitmap/write/increment path (the
  final record's 20 payload bytes are still written).

After either kind:

```
0x842FBA = 16
if (count == end_index) && (0x842FDC == 1):
    0x842FDC = 0
    0x842F94 |= 0x2000     ; flash 0x1361C -> main event bit 13
return 22
```

The handler returns **22** in both complete and incomplete cases; completion is
signalled solely by event bit 13. The wrapper `0x136A4` (index 12) calls
`0x13568`, overwrites `0x842FBA = 12`, and returns **19** so state 20 loops
back to state 19 to fetch the next 26-byte frame.

### 4.3 Address math

`0x13568` computes the flash address as:

```
offset = (index - 1) * 20
addr   = 0x40000 + offset          ; r3 = 128 << 11 = 0x40000
tjl 0x1E358                        ; HAL write(addr, payload, 20)
```

This is a direct HAL write, **not** the region-store/partition layer
(`0x1E438/0x1E4E0`), so it addresses `0x40000` unconditionally.

The flat layout of the 20-byte record stream is exactly the manifest consumed
by `0x1105C` (see `docs/ota_app_path.md` §2):

```
record index i (1-based) -> slot offset 20*(i-1)
0x40000 + 0x00 .. 0x0F : MD5 digest (16 B)
0x40000 + 0x10 .. 0x14 : header[16..20] (count N = header[20])
0x40000 + 0x15 ..      : N x LE32 compatibility tags
0x40000 + 0x15+4N ..   : 14-byte meta block (dst, _, size, crc16)
0x40000 + 0x23+4N ..   : payload image (size bytes)
```

Maximum records `0x2A30 = 10800` -> maximum manifest+payload size
`10800*20 = 216000` bytes (`0x34BC0`), i.e. slot addresses `0x40000..0x74BBF` (inside the `0x40000..0x7A000` store).

---

## 5. Complete RF -> OTA descriptor -> bootloader chain

1. Receiver/FSM: `0x1C890` heartbeat/entry queue or prior command sets command
   code and event bit 3 -> `0x1175C` initialises session state -> `0x14658`
   state 19 receives a 26-byte frame through `0x124E0`/`0x243C4`.
2. State 19 / `0x128C4` or `0x12864` sees `frame[0] & 0xE0 == 0x20`
   (session id in `frame[0]&0x1F`), selects **index 12** (`0x136A4`) or
   **index 16** (`0x13568`).
3. Handler parses `X = frame[1] | frame[2]<<8`, `kind=X>>14`,
   `index=X&0x3FFF`, and writes the 20-byte `frame[4..23]` payload to
   **flash `0x40000 + 20*(index-1)`** via `0x1E358` (`0x244F0`), guarded by
   the 10800-bit bitmap at `0x8430A4`.
4. When `kind == 3`, `0x842FDC = 1` and end index is stored. If received count
   (`0x84364C[0..1]`) equals end index, the handler clears the flag and sets
   main event bit 13 (`0x842F94 |= 0x2000` at flash `0x1361C`).
5. App main loop event bit 13 (`0x1EF6A` -> flash `0x1105C`):
   * reads 21-byte manifest header at `0x40000`, `N = header[20]`;
   * verifies **MD5** of flash `0x40010` for `size + 19 + 4*N` bytes against
     `header[0..15]` (`0x1D36C`, MD5 helpers `0x1C8E0/0x1D204/0x1D30C`);
   * validates the `N` LE32 compatibility tags against config-derived masks
     (`E1=C&0xfffff000`, `E2=C&0xff4fffff`, third `byte2&=0x40` form), requiring
     a match and `header[19] != 0x24`;
   * reads 14-byte meta at `0x40015+4*N`: `dst=meta[0..3]`, `size=meta[8..11]`,
     `crc16=meta[12..13]`;
   * builds 23-byte descriptor at SRAM `0x84596C`:
     `crc16=meta[12..13]`, `state=0x66886688`, `src=0x40023+4*N`, `dst`,
     `size`, `[18]=header[18]`, `marker=0xFFFFFFFF`;
   * writes it to **flash `0x7C000`** through `0x11034` -> `0x14F38`
     (4 KiB RMW helper; 3 retries; recomputes CRC at sector `0x7CFFE`), then
     calls `0x24708`, writes `[0x80006F]=0x20` and spins -> **reboot**.
6. Bootloader (`docs/ota_descriptor.md`) reads `0x7C000`; state `0x66886688`
   -> verifies CRC16/XMODEM over `src=0x40023+4N` length `size` against
   `desc[0..1]` -> erases/copies to `dst=meta[0..3]` -> writes result state
   (`0x99779977` installed or `0x55667788` / `0x22113344`) and boots the app.

The result state is stored in the record at `0x7C000`; the app path examined
does not itself read/report that state back over RF.

---

## 6. Handler 11 `0x133A4` — generic partition-record uploader (not OTA)

`0x133A4` uses the same 26-byte chunk framing (`X = kind<<14 | index`,
20-byte payload at `frame[4..23]`) but is a separate transfer mode for
uploading records into the mutable partition store:

* Rejects `frame[0] & 0x1F == 0` (returns 19).
* Maintains its own counters at **`0x843638`**: `+0..+1` received count,
  `+2..+3` end index (set by kind 3), `+4..+5` max index seen, plus the same
  10800-bit bitmap at `0x8430A4` (reset to `0xFF` when the slot/session
  changes via `0x182F8`; `0x843038`, `0x8435F4`/`0x8435F5` track slot IDs).
* On an accepted chunk it raises event bit 6 (`0x842F94 |= 0x40`) and stages
  the 20-byte payload **either**:
  * directly through the partition layer **`0x1E4E0(partition_id =
    byte[0x8435F4], offset = 20*(index-1), payload, 20)`** when the 20-byte
    record stays within one 256-byte flash page and `index != 1`, or
  * via a 22-byte `{LE16 index, 20B payload}` record appended to the queue at
    **SRAM `0x84E800`** (u16 count `0x842FE0`, stride 22) when it crosses a
    256-byte page boundary or `index == 1`.
* Main event bit 6 (`0x40`) runs **`0x18770`**, which drains any queued
  records via the same partition write `0x1E4E0`, then performs the
  partition/slot bookkeeping (and sets further event bits such as `0x80` when
  the partition state is committed).

So index 11 updates an arbitrary region selected by `0x8435F4` and is not the
OTA slot path; only indices 12 and 16 write fixed `0x40000` and raise event
bit 13.

## 7. Partition/store details found while tracing this path

* The region descriptor is 126 bytes at SRAM `0x84392C` loaded from flash
  `0x7B000` (magic `0x24`); table at `0x8439AC` entries are `{u32 base, u32
  size}`, base starts at `0x40000`, uniform size computed from panel geometry;
  count byte `0x842FE2` (clamped to 30).
* Partition headers: `0x15C74` reads the 18-byte control header from flash
  **`0x7D300`** into `0x843044`; for each of the `count` regions it reads an
  **11-byte partition header** (double-read compare, 11 retries, 10 ms):
  * `+0` slot index (must be `<= 7`)
  * `+1` region/partition id (must be `< count`)
  * `+4` state byte (must be `== 2` to accept)
  * `+5` field (must be `<= 3`)
  It installs accepted headers into the 8-slot table `0x842F0C`
  (stride 11), sets slot bits in `0x842F00`, tracks max field[1] in
  `0x842F08`, and writes a computed per-ID length into
  `0x84392C + 4*id + 2` (with an extra geometry term from `0x8436BC` when
  `0x847C00+7 == 2`).
* The global word at **`0x84568C`** read by the store read/write helpers
  (`0x1E430/0x1E4D8/0x1E57C`) has no writer in the app image and lies in the
  BSS range cleared by the CRT (`0x844C60..0x845E4C`), so it is **0** at run
  time; effective addresses are `entry.base + offset` directly.
* `0x14F38(sec_addr, offset, src, len)` is the shared 4 KiB sector read-modify-
  write helper (reads sector, overlays bytes, stores CRC16 at sector offset
  `0xFFE`, erase + program + verify with retries); used both for the OTA
  descriptor write (`0x11034`) and for persisting the 18-byte partition header
  (`0x150EC`: sector `0x7D000`, offset `0x300`).

---

## 8. Bottom line (2026-12-21 — framing & PHY fully resolved)

The stock OTA trigger is a class-`0x20` RF chunk stream (26-byte logical frame:
`class<<5|session`, `kind<<14|index`, 20-byte payload, plus **inner CRC-16/XMODEM** at
`frame[24..25]` over `frame[0..23] || id_4B` verified by `0x1e8d0`, and **outer BE
CRC-16/AUG-CCITT** at wire `[26..27]`) sent over the **native `PRIVATE_500K` downlink**
(`0x124E0`/`0x243C4`, unwhitened). It directly programs the OTA slot starting at flash
`0x40000` in 20-byte records. After the last record (`kind=3`, `count==end`), the app
builds the `0x7C000` bootloader descriptor from the manifest at `0x40000` and reboots.
The descriptor uses the same 23-byte layout documented in `docs/ota_descriptor.md` with
`marker=0xFFFFFFFF` and `state=0x66886688`.

The PHY, 3-stage wakeup sequence, inner/outer CRCs, and whitening scope are now **100%
resolved statically** and cross-verified by live `-55 dBm` heartbeat capture (see
`docs/display_over_rf.md` and `docs/rf_native_params.md`). Only the `0x24464` 9-byte
class uses the `0x27D2C` XOR whitening key.
