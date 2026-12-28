# Display, Partition Record & NFC Control Path (350R-N Static RE)

Byte-exact static reverse-engineering of the Hanshow Nebular 350R-N stock app
(`stock_full.bin` *(local capture, excluded)*, SHA256 `2aace6f5…4aa2a37`, `imgB` disassembly *(local, excluded)*, full disassembly *(local, excluded)*).
Closes **`todo/task_display_over_nfc.md`**.

> **Address convention:** All code addresses are given as **`flash` (`VMA <x>`)**, where
> `imgB.asm` VMA = `flash − 0xd000` for `0x0d000..0x26ffe`, and `full.asm` VMA = `flash`
> (used for the `0x3d000..0x3fd14` panel driver / descriptor region). Ramcode helpers
> linked at VMA `0` appear as `0xffffXXXX` in `imgB.asm`.

---

## 0. Executive Summary & Q5 Verdict

**Can we change the display image on stock firmware purely over NFC?**

| Capability over stock NFC (`00 C0 ...` ISO-DEP) | Possible? | Exact mechanism |
|---|---|---|
| **Upload an arbitrary new pixel image** | **NO** | No NFC command writes image flash partitions or sets event bit 6 (`0x40`). Only RF handler 11 (`0x133a4`) feeds the `0x181f0` OSD record parser. |
| **Switch between already-stored flash pages (`0..7`)** | **YES** | **NFC `cmd 0x00`** (`0x18f12` → `0x13804`) with non-zero LE16 timeout at payload offset `16..17` and page index `0..7` at offset `18` (requires `0x843044[5+page] == page`). Raises event bit 7 (`0x80`). |
| **Trigger built-in factory-label repaint** | **YES** | **NFC `cmd 0x0B`** (`0x18f56`) sets `*(u8*)0x847c1e = arg ? arg : 2` and immediately executes `0x22d54` (full EPD refresh), rendering the built-in Code128 ESL-ID barcode + factory graphics (`arg=1` hides the black/red bar element; `arg>=2` draws it). Zero flash writes. |
| **Write RF config (`wakeUpId`, channel, netmask) persistently to flash `0x7D000`** | **YES** | **NFC `cmd 0x09`** (`0x18c00`) overwrites `wakeUpId` (`4 B`), all 3 channel bytes (`1 B`), and `netmask` (`1 B`), updates CRC, persists to `0x7D000` (`0x151c0`), and triggers heartbeats `0x84` + `0x8f`. |

### Major Architectural Correction (`0x84e800` & `0x17a48`)

Earlier notes (`docs/nfc_i2c.md`, `todo/task_display_over_nfc.md`) hypothesized that
`0x17a48` pulled incoming NFC mailbox payloads into SRAM `0x84e800` → `0x18770` → flash
partitions. **Static RE disproves that direction:**

1. **`0x17a48` (VMA `0xaa48`) is inside `0x178bc` (VMA `0xa8bc`) = OSD record opcode `14`**,
   which reads data **FROM** a flash partition (received over 2.4 GHz RF) into `0x84e800`
   and writes it **TO** the FM11NC08 EEPROM (`0x0004` + `0x01FC`) — i.e., **RF→NFC
   provisioning**, not NFC→flash.
2. **`0x84e800` (`0x1800` = 6144 B) is a shared scratch buffer**, reused sequentially by:
   - RF handler-11 chunk staging across flash pages (`0x133a4` → `0x18770`),
   - Image decompression / XOR-diff (`0x1800c`, `0x17cf8`),
   - EPD BW/Red plane transfer (`0x22518`, `0x2286c`, `0x21bfc`),
   - RF→NFC EEPROM write (`0x178bc`), and
   - NFC proprietary command response scratch (`0x18a08`).
3. **All incoming NFC traffic** enters exclusively through **`0x19800` (VMA `0xc800`,
   event bit `0x800`)** → FM11NC08 I²C poll into `0x8456fc` → ISO-DEP dispatcher
   **`0x18a08` (VMA `0xba08`, 135-entry table `0x26000`)**.

---

## 1. Partition Store & 20-Byte RF Chunk / Record Stream

### 1.1 Flash Partition Store (`0x1e224..0x1e8b6`, VMA `0x11224..0x118b6`)

| Flash (`VMA`) | Function | Signature / behavior |
|---|---|---|
| `0x1e224` (`0x11224`) | `part_validate` | Checks `part_id < *(u8*)0x842fe2` and `*(u8*)0x84392c == 0x24` (`0x7b000` magic). |
| `0x1e358` (`0x11358`) | `flash_write_raw` | Direct flash write wrapper (`0x174f0`), used by RF handler 12 (`0x13568`) to stage OTA at `0x40000 + (idx-1)*20`. |
| `0x1e3d0` (`0x113d0`) | `part_read(part_id, off, dst, len)` | Reads `len` bytes from flash `*(u32*)0x84568c + part_table[part_id].base + off` into SRAM `dst`. |
| `0x1e438` (`0x11438`) | `part_write_raw(part_id, off, src, len)` | Writes `len` bytes to flash partition `part_id` at `off` (calls `0x1e5a0` on sector boundaries). |
| `0x1e4e0` (`0x114e0`) | `part_write(part_id, off, src, len)` | Checked partition write with erase-on-sector-start and read-back verification. |
| `0x1e584` (`0x11584`) | `part_erase_all(part_id)` | Erases all 4 KiB sectors belonging to `part_id`. |
| `0x1e69c` (`0x1169c`) | `part_erase_slot(part_id)` | Erases a queued image partition (`0x15c00` GC loop). |
| `0x1e770` (`0x11770`) | `part_table_init` | Builds the runtime partition table at `0x8439ac` from panel geometry (`W`, `H`, `planes`) and loads/initializes `0x7b000` (`126 B` → `0x84392c`). |

### 1.2 Runtime Region-ID → Flash Map (`0x1e770` + `0x7b000`)

Flash **`0x7b000`** (`126 B`, loaded into SRAM `0x84392c`) holds `[0] = 0x24` (magic),
`[1]` = dirty/init flag, `[2..121]` = `30 × LE32` per-partition used lengths, and
`[122..125]` = pointer `0x008439ac` to the runtime `{base, size}` array built at boot by
**`0x1e770` (VMA `0x11770`)**:

- **Plane stride in flash (`*(u32*)0x8436bc`):**
  `plane_alloc = ((W * H / 8) + 7 + 0x3ff) & ~0x3ff` (`11794..1179a`, constant `0x406 = 1023 + 7`).
  On 350R-N (`200 × 200`, `5000 B` raw plane): `(5000 + 1030) & ~0x3ff` = **`0x1400` (5120 B = 5 KiB)**.
- **Partition size:** `planes × plane_alloc = 2 × 0x1400` = **`0x2800` (10,240 B = 10 KiB)** per partition.
- **Partition count (`*(u8*)0x842fe2`):** `min(30, pool_bytes / 0x2800)` starting at flash **`0x40000`** (`0x80 << 11`, `11812..11814`):
  - **`part_id = k` → flash `0x40000 + k × 0x2800`, size `0x2800` (`k = 0 .. N-1`)**.
- **No fixed "config vs image" region IDs:** All partitions `0 .. N-1` form a **generic
  round-robin pool** (`0x15e34` / VMA `0x8e34`). Any free partition can serve as the active
  RF staging slot (`*(u8*)0x8435f4`, erased after parsing) or as a committed display page
  (`0..7`, identified by its 7-byte header). Persistent configuration lives outside this
  pool in dedicated sectors: **`0x7B000`** (partition descriptor), **`0x7D000`** (RF/ID),
  **`0x7D200`** (LED/params), and **`0x7D300`** (18-B display page state `0x843044`).

### 1.3 Page-Slot Directory (`0x842f00`) & Display State (`0x843044`)

The stock app manages **8 logical image pages (`page_id = 0..7`)** mapped onto physical
image partitions (`0 .. *(u8*)0x842fe2 - 1`), scanned at boot by **`0x15c74` (VMA `0x8c74`)**:

- **`0x842f00` (SRAM page-slot manager):**
  - `+0x00` (`u32`): bitmask of active/occupied image partitions (`1 << part_id`).
  - `+0x04` (`u32`): bitmask of partitions pending background erase (`0x15c00` / VMA `0x8c00`).
  - `+0x08` (`u8`): round-robin allocation cursor (`0x15e34` / VMA `0x8e34` picks next free partition).
  - `+0x0C + page*11` (`8 × 11 B`): cached 11-byte page header for each populated page `0..7`.
- **`0x843044` (18-byte display-state block, persisted at flash `0x7d300`):**
  - `+0x02` (`u8`): default/base page ID (`0..7`).
  - `+0x03` (`u8`): currently requested/active page ID (`0..7`).
  - `+0x05..+0x0C` (`u8[8]`): page presence table — `[5 + page] == page` if valid, `0xFF` if empty.
  - `+0x0D..+0x0E` (`u16 LE`): timed page-switch timeout (from op `7` / NFC `cmd 0x00`).
  - `+0x11` (`u8`): dirty/updated page bitmask (`1 << page`, or `0xFF` to force refresh).
- **7-byte image-partition header** (at offset `0` of every valid image partition, verified at boot by `0x15c74` and written by `0x16100` / `0x16398`):

| Offset | Size | Field |
|---|---|---|
| `0` | 1 B | `page_id` (`0..7`) |
| `1` | 1 B | `part_id` (`< *(u8*)0x842fe2`) |
| `2..3` | 2 B | `LE16` image CRC-16 |
| `4` | 1 B | `state` — **`2` = committed / valid** (`0x15d34` rejects anything ≠ 2) |
| `5` | 1 B | `plane_mode` (`0..3`: `0`=BW, `1`=Red/BWR) |
| `6` | 1 B | `flags` (from op 3/15 `hdr[9] >> 4`) |

Pixel data starts immediately at **partition offset `7`**:
- **BW plane:** `[7 .. 5006]` (`0x0007 .. 0x138E`, `5000 B`)
- **Red plane:** `[7 + *(u32*)0x8436bc .. 7 + *(u32*)0x8436bc + 4999]` = **`[5127 .. 10126]` (`0x1407 .. 0x278E`, `5000 B`)** on 350R-N (`*(u32*)0x8436bc == 0x1400 == 5120`).

### 1.4 20-Byte RF Chunk Layout (`0x133a4`) → `0x84e800` Queue → `0x18770` → `0x181f0`

1. **RF handler 11 (`0x133a4`, VMA `0x63a4`)** receives a 26-byte RF frame:

| RF Frame Offset | Size | Meaning |
|---|---|---|
| `0` | 1 B | Control/class byte (bits `4..0` must be non-zero) |
| `1..2` | 2 B | `LE16 hdr`: **bits `15..14`** = chunk flag (`0b00` = normal chunk, `0b11` = final chunk → stores `end_idx` at `0x843638[2..3]`; `0b01`/`0b10` rejected); **bits `13..0`** = **1-based `chunk_idx` (`1 .. 10800`, `0x2a30`)** |
| `3` | 1 B | Sub-header / spare |
| `4..23` | **20 B** | **20-byte OSD stream payload** written to staging partition `*(u8*)0x8435f4` at byte offset **`(chunk_idx - 1) × 20`** |
| `24..25` | 2 B | **Inner frame CRC-16** (`0x1e8d0`): `LE16(CRC-16/XMODEM(init=0, frame[0..23] \|\| eslid[0..3]))` (checked before dispatch; separate from the trailing 2-B BE link CRC-16/AUG-CCITT at wire `[26..27]`) |

   - Deduplicates chunks via a 1-bit/chunk bitmap at `0x8430a4` (`0x13354`, up to `0x546` B = `10800` bits).
   - **Direct vs `0x84e800` queue (`0x13478..0x134fc`):**
     - If `chunk_idx != 1` and `[(idx-1)*20 .. idx*20 - 1]` does **not** cross a 256-byte flash page boundary, `0x133a4` writes the 20-B payload directly via **`0x1e4e0`**.
     - If `chunk_idx == 1` **or** the 20-B chunk crosses a 256-byte page boundary, `0x133a4` appends a **22-byte record** (`[0..1] = LE16 chunk_idx`, `[2..21] = 20-B payload`) at **`0x84e800 + queue_cnt × 22`** and increments `*(u16*)0x842fe0`.
   - Raises **event bit 6 (`0x40` at `0x842f94`)** (`0x134ca..0x134d2`). **No NFC code path sets event bit 6.**
2. **`0x18770` (VMA `0xb770`, event bit 6 handler)** drains all `*(u16*)0x842fe0` 22-byte entries from `0x84e800` to staging partition `*(u8*)0x8435f4` via `0x1e4e0`, calls **`0x18698` (VMA `0xb698`)** to check completion (`rx_count == end_idx`), and when complete:
   - Calls **`0x181f0(part_id)` (VMA `0xb1f0`)** to parse all records in the staging partition.
   - Calls **`0x1f654` (VMA `0x12654`)** to verify the stream-wide **CRC-16/XMODEM (`init=0`)** over bytes `0 .. *(u32*)0x8435f0 - 1` (i.e. `stream[0 .. offset_of_0x76_inclusive]`) against `*(u16*)0x842f68` (verified via `0x186ec`).
   - If display dirty/page switched, raises **event bit 7 (`0x80` = display refresh)**.
3. **Stream framing in `0x181f0`:**
   - Starts at `offset = 0` in staging partition `part_id`.
   - Reads 1-byte `op` via `part_read(part_id, offset, &op, 1)`:
     - **`op == 0x76` (stream terminator):** stores `offset + 1` into `*(u32*)0x8435f0`, reads the 2-byte `LE16` expected CRC-16 at `offset + 1` into `*(u16*)0x842f68`, and returns `1` (success).
     - **`1 <= op <= 19`:** calls `((u32*)0x25fa8)[op](part_id, offset)` (**indexed directly by `op`**, not `op - 1`), and advances `offset += ret` (aborts if `ret <= 0`).
     - Any other `op` (including `0` or `> 19`): returns `0` (error).
   - **Error string anchors (`0x25f78..0x25fa4`, VMA `0x18f78..0x18fa4`):** `0x25f78` = `"error\n"`, `0x25f80` = `"osd 15 cmd error\r\n"` (logged by `0x25fa8[15]` = `0x17cf8`), `0x25f94` = `"osd 3 cmd error\r\n"` (logged by `0x25fa8[3]` = `0x1800c`).

---

## 2. Store-Opcode Table `0x25fa8` (VMA `0x18fa8`, 20 Entries + `0x76`)

| `op` | Flash (`VMA`) | Record Size / Stride | Function & Side Effects |
|---|---|---|---|
| `0,1,2,4,6,9,18` | `0x17450` (`0xa450`) | — | Stub, returns `-1` (aborts stream). |
| **`3`** | **`0x1800c` (`0xb00c`)** | `19 + payload` | **Single-Block Image Write ("SET IMAGE", `"osd 3 cmd error"`).** See §2.1. |
| **`5`** | **`0x17fa8` (`0xafa8`)** | `5 B` | **Page Switch + Slot Erase.** `[3]=page_id`, `[4]=keep_mask` (calls `0x17c84`). Sets `0x843044[2]=page`; if `[0x842fed]==0` sets `0x843044[3]=page`, `0x843044[17]=0xFF`, raises **event bit 7 (`0x80`)**. |
| `7` | `0x17be4` (`0xabe4`) | `3 + LE16(rec[1..2])` | **Timed Page Switch + LED Control.** Copies 20 B `[3..22]` to `0x8435fc` (`[10..11]=LE16 timeout`, `[12]=page_id`). If timeout≠0, sets `0x843044[3]=page`, `[13..14]=timeout`, `0x842fed=1`, `0x845684[1]=1`, raises event bit 7 (`0x80`), calls `0x1d6a4` (LED). |
| `8` | `0x174d8` (`0xa4d8`) | `21 B` | **Write Config/LED Params.** Copies 21 B to `0x843614` + persists via `0x151e8`. |
| `10` | `0x20e50` (`0x13e50`) | `37 B` | **Set RF/NFC AES Keys** at `0x843b1c` (`0x843b2e..0x843b51`), CRC-checked, persisted (`0x20b64`). |
| `11` | `0x20ecc` (`0x13ecc`) | `20 B` | **Set Secondary Key** at `0x843b1c`, CRC-checked, persisted (`0x20b64`). |
| `12` | `0x20f34` (`0x13f34`) | `5 B` | **Clear RF Key** at `0x843b1c`, persisted (`0x20b64`). |
| `13` | `0x20fb8` (`0x13fb8`) | `5 B` | **Clear Secondary Key** at `0x843b1c`, persisted (`0x20b64`). |
| `14` | `0x178bc` (`0xa8bc`) | variable | **RF→NFC EEPROM Write** (contains `0x17a48`). Reads payload from staging partition via `0x84e800` and writes FM11NC08 EEPROM `0x0004` + `0x01FC` over I²C with read-back verify. |
| **`15`** | **`0x17cf8` (`0xacf8`)** | `19 + chunks` | **Multi-Chunk Image Write ("SET IMAGE", `"osd 15 cmd error"`).** See §2.2. |
| `16` | `0x177e4` (`0xa7e4`) | `3 B` | **Config/Key Factory Reset.** Resets NFC key (`0x843670`/`0x843b62`) to `0xFF`×16, resets `0x8437cc`/`0x8437f4`, raises events `0x20000`, `0x400000`, `0x800000`. |
| **`17`** | **`0x1752c` (`0xa52c`)** | `3 + LE16(rec[1..2])` | **OSD Config Sub-Dispatcher** (22-entry table `0x25f20`). See §3. |
| `19` | `0x17458` (`0xa458`) | `5 B` (`4+1`) | **Display Mode / Screen-Clear Flag.** Writes `rec[4]` → `0x843023`, sets `0x847c00[21] |= 0x80`, sets `0x843022`, raises event bit 15 (`0x8000`). |
| **`0x76`** | *(inline in `0x181f0`)* | `3 B` | **End-of-Stream + CRC-16 Trailer:** `76 <crc16_lo> <crc16_hi>`. |

### 2.1 Opcode `3` (`0x1800c`, Single-Block Image Write)

19-byte header immediately followed by raw or **GZIP-compressed** (`0x1f 0x8b`) pixel plane data (verified against `0x1800c`, `0x15f38`, `0x1dda8`, and `tools/rf_osd_stream.py`):

| Offset | Size | Field |
|---|---|---|
| `0` | 1 B | `0x03` (opcode) |
| `1..4` | 4 B | `LE32 (14 + payload_len)` — `0x180b2` returns `LE32(hdr[1..4]) + 5` = `19 + payload_len` as the record stride for `0x181f0` |
| `5` | 1 B | `page_id` (`0..7`) |
| `6` | 1 B | `erase_slot_mask` |
| `7` | 1 B | `flags`: **low nibble (`& 0x0F`)** = plane (`0` = BW / allocate new partition, `1` = Red / append at `+plane_size`, `2` → coerced to `1`); **bit 4 (`0x10`)** = **GZIP compressed** (`0x1f 0x8b` magic checked by `0x1dda8` at `0x1e064 = 0x8b1f` before inflating via `0x1da08` — NOT raw RFC-1951 DEFLATE or zlib!) |
| `8` | 1 B | reserved / spare |
| `9` | 1 B | **low nibble (`& 0x0F`)** ≠ 0 → XOR-diff against previous page (`*(u8*)0x8435f7`); **high nibble (`>> 4`)** → stored in image header `[6]` |
| `10` | 1 B | reserved |
| `11..12` | 2 B | `LE16 combined_crc16`: on plane 1 (Red) for 2-plane BWR, **`CRC-16/XMODEM(init=0, BW_5000B \|\| Red_5000B)`** (verified in `0x15f38` / VMA `0x8f38` and stored in the 7-B image header `[2..3]`) |
| `13..16` | 4 B | `LE32 uncompressed_len` (`5000` on 350R-N; raw plane byte count even when `flags & 0x10` is set) |
| `17..18` | 2 B | `LE16 uncompressed_plane_crc16`: **`CRC-16/XMODEM(init=0)` of the uncompressed 5000-byte plane** (checked at `0x18158` after GZIP inflate when `flags & 0x10` is set — NOT the compressed bytes' CRC) |

Pipeline: reads/inflates plane into `0x84e800` → verifies uncompressed plane CRC (`0x18158`) → `0x15f38` (VMA `0x8f38`: verifies combined CRC-16 + applies optional XOR-diff) → `0x16100` (VMA `0x9100`: writes 7-byte header + plane pixels into allocated image partition) → marks `0x843044[5 + page_id] = page_id` and `0x843044[17] |= (1 << page_id)`.

### 2.2 Opcode `15` (`0x17cf8`, Multi-Chunk Image Write)

Same 19-byte header as opcode `3`, except:
- `hdr[17]` = `num_chunks` (`u8`)
- `hdr[18]` = `chunk_unit_512B` (each chunk writes at partition offset `7 + plane_off + chunk_idx * (hdr[18] << 9)`)

Followed by `num_chunks` chunks, each prefixed with a **10-byte chunk header**:
- `[0..3]`: `LE32 uncomp_len`
- `[4..5]`: `LE16 chunk_crc16`
- `[6..9]`: `LE32 comp_len` (bit 31 set = DEFLATE compressed via `0x1da08`)

Each chunk is validated/XOR-diffed by `0x1624c` (VMA `0x924c`) and written by `0x16398` (VMA `0x9398`).

---

## 3. `0x1752c` OSD Sub-Dispatcher (`0x25f20`, 22 Entries)

`0x1752c` (VMA `0xa52c`, reached via `0x25fa8[17]`) is **not** a graphics/drawing engine —
it is a **device configuration & telemetry TLV sub-dispatcher**.

**Sub-record layout** (read into a 33-byte stack buffer inside `0x1752c`):
- `[0]`: `sub_op` (`0..21`; `> 21` aborts loop)
- `[1..2]`: `LE16 sub_len`
- `[3 .. 3+sub_len-1]`: payload bytes (stride = `sub_len + 3`)

| `sub_op` | Flash (`VMA`) | Action / Target State |
|---|---|---|
| `0,6,9,15,17,18,19` | `0x175ce` (`0xa5ce`) | No-op (skip `sub_len + 3`). |
| `1` | `0x1773e` (`0xa73e`) | Copy 19-B config + CRC-16 verify → `0x843614`, persist via `0x151e8`. |
| `2` | `0x1771c` (`0xa71c`) | Set NFC AES-128 key (`0x843670` → `0x843b62`, calls `0x1ae98`). |
| `3` | `0x17704` (`0xa704`) | `0x8437cc[0x24] = rec[3]` (gated by `0x3f000`/`0x843027`), event `0x20000`. |
| `4` | `0x176fa` (`0xa6fa`) | `0x8437cc[15] = rec[3]`, event `0x20000`. |
| `5` | `0x176e8` (`0xa6e8`) | `0x8437cc[10]` (or `0x8437f4[2]`) `= rec[3]` (service work interval), event `0x20000`. |
| `7` | `0x176de` (`0xa6de`) | `0x8437cc[6] = rec[3]`, event `0x20000`. |
| `8` | `0x176c8` (`0xa6c8`) | `0x8437cc[5]` bit 0 `= rec[3] & 1`, event `0x20000`. |
| `10` | `0x176b0` (`0xa6b0`) | `0x8437cc[5]` bit 1 `= (rec[3] & 1) << 1`, event `0x20000`. |
| `11` | `0x176a6` (`0xa6a6`) | `0x8437f4[7] = rec[3]` (LED blink unit/scale), event `0x20000`. |
| `12` | `0x1769c` (`0xa69c`) | `0x8437f4[12] = rec[3]` (screen-clear flash cycles `1..5`), event `0x20000`. |
| `13` | `0x17690` (`0xa690`) | If `[0x842f90] == 1`: `0x8437f4[0x4e] = rec[3]` (temp sensor enable), event `0x20000`. |
| `14` | `0x1758a` (`0xa58a`) | `0x8437f4[0x4a] = rec[3]` (temp alarm enable); calls `0x23274(1)` if `1`, event `0x20000` (and `0x8000` if clearing active alarm). |
| `16` | `0x17634` (`0xa634`) | `0x8437f4[0x51..0x54]` (timer/schedule), events `0x800000` + `0x20000`. |
| `20` | `0x1761e` (`0xa61e`) | `0x8437f4[0x4f] = rec[3]` (auto page-switch mode), event `0x20000`. |
| `21` | `0x175da` (`0xa5da`) | If NFC chip is `0x66`/`0x55`: `0x8437f4[0x50] = rec[3]`, events `0x20000` + `0x400000`. |

---

## 4. NFC Proprietary Dispatcher (`0x18a08`, Table `0x26000`)

Incoming NFC ISO-DEP frames (`00 C0 00 <len+1> <cmd> <data...> <crc16_le>`) are polled
by `0x19800` (VMA `0xc800`, event bit `0x800`) into `0x8456fc` and dispatched by
**`0x18a08` (VMA `0xba08`)** via the 135-entry jump table at **`0x26000` (VMA `0x19000`)**
covering `cmd 0x00..0x86`.

- Every command **except `0x05`** is AES-128-ECB decrypted in-place with the 16-byte key
  at `0x843b61` (`16×0xFF` default).
- Auth state lives at **`*(u8*)0x844e55`**: `0` = idle, `2` = challenge issued (`cmd 0x02`),
  `1` = authenticated (`cmd 0x08`). Most action commands clear `[0x844e55] = 0` upon
  completion (confirming the live-observed **"one authenticated action per handshake"** rule).
- All unimplemented opcodes jump to `0x18a74` (VMA `0xba74`), returning ISO SW `6A 82`.

| `cmd` | Flash (`VMA`) | Auth? | Decoded Payload & Exact Behavior |
|---|---|---|---|
| **`0x00`** | `0x18f12` (`0xbf12`) → `0x13804` (`0x6804`) | Yes (`==1`) | **LED Control + Stored-Page Switch.** Passes `r4+2` to `0x13804` (shared with RF handler 17!). Runs LED pattern (`0x1d6a4`, VMA `0x106a4`). **If `LE16(r4[16..17]) != 0`** (timeout) and `page = r4[18]` (`0..7`) is valid (`0x843044[5+page] == page`), sets `0x843044[3] = page`, `0x843044[13..14] = timeout`, `0x842fed = 1`, and raises **event bit 7 (`0x80` = display refresh)**! |
| `0x02` | `0x18ee2` (`0xbee2`) | No | **`getRandomNumber`.** Returns 8-B challenge, sets `[0x844e55] = 2`. |
| `0x05` | `0x18a7e` (`0xba7e`) | No (plain) | **`getEslId`.** Returns 20-B private identity record from `0x84305a` unencrypted. |
| `0x06` | `0x18e7c` (`0xbe7c`) | Yes (`==1`) | **`getPrivate`.** Reads FM11NC08 EEPROM via `0x1FC`/`0x04` using `r4[6..9]` address/len params. (Earlier live `audit` got `6a82` because auth was consumed by a prior command or params failed validation.) |
| `0x08` | `0x18e1a` (`0xbe1a`) | Challenge (`==2`) | **`verifyRandomNumber`.** Verifies AES response, sets `[0x844e55] = 1`. |
| **`0x09`** | **`0x18c00` (`0xbc00`)** | Yes (`==1`) | **Write RF Config to Flash (`0x7D000`)!** Overwrites `wakeUpId` (`r4[6..9]`), all 3 RF channel bytes (`r4[10]`), and `netmask` (`r4[11]`), recomputes CRC, saves persistently to flash `0x7D000` via `0x151c0` (VMA `0x81c0`), updates `0x8437cc`, and triggers RF heartbeats `0x84` & `0x8f`. |
| `0x0A` | `0x18b98` (`0xbb98`) | Yes (`==1`) | **Trigger RF Heartbeats.** Sends `0x84` (`count = r4[6]`) and `0x8f` (`count = r4[7]`). |
| **`0x0B`** | **`0x18a58` (`0xba58`) → `0x18f56` (`0xbf56`)** | Yes (`==1`) | **Repaint Display with Built-In Factory Screen!** Sets `*(u8*)0x847c1e = (r4[6] != 0) ? r4[6] : 2` and synchronously invokes **`0x22d54` (VMA `0x15d54` = full EPD refresh)**! Renders the factory Code128 ESL-ID barcode + graphics (`r4[6]=1` draws white/blank box for element type `0`; `r4[6]>=2` draws black/red box). Clears `[0x847c1e] = 0` when done. |
| `0x0C` | `0x18b58` (`0xbb58`) | Yes (`==1`) | **Read Status Byte.** Returns 1-B `[0x8437ce]` AES-encrypted. |
| `0x0D` | `0x18ad0` (`0xbad0`) | Yes (`==1`) | **Read 64-B Config/Status** AES-encrypted. |
| `0x81..0x84, 0x86` | `0x18a9a` (`0xba9a`) | Yes (`==1`) | **RF Factory/Binding Relay.** Calls `0x1c6d8(cmd, r4+6)` (builds 26-B RF packet `0x70 \| eslId[14..17] \| seq++ \| eslId[18] \| cmd \| 16B_data \| crc16` at `0x84594c`) + `0x1c890()` (transmits over RF up to 10×, blinks LED on reply). Does **not** touch display or partitions. |
| All others | `0x18a74` (`0xba74`) | — | Unimplemented → returns `6A 82`. |

---

## 5. Framebuffer Format, 350R-N Panel Geometry & EPD Driver (`0x3d000` / `0x3f000`)

Static RE of `0x22480` (VMA `0x15480`), `0x22d54` (VMA `0x15d54`), and full disassembly *(local, excluded)*
located the previously unlocated **stock EPD driver and panel descriptor** in flash
`0x3d000..0x3fd13` (a separate resident module after the zero-filled `0x28000..0x3cfff` gap!).

### 5.1 Panel Descriptor at Flash `0x3f000` (Loaded into SRAM `0x847c00`)

Raw bytes at flash `0x3f000..0x3f00f` (from full disassembly *(local, excluded)*):
```
3f000: 01 43 00 00 00 a0 4b 02 46 00 c8 00 c8 00 9a b7
3f029: 07   (7 factory-label elements at 0x3f9e8)
3f02a: aa   (BUSY polarity = active-HIGH)
```

Decoded fields loaded into SRAM **`0x847c00`** by `0x22480` (VMA `0x15480`):

| Flash `0x3f000` offset | Raw bytes | SRAM `0x847c00` | Decoded value for 350R-N |
|---|---|---|---|
| `[5..8]` | `a0 4b 02 46` | *(checked vs `0x843058[22..25]` & `0x0fc0ffe6`)* | Panel descriptor signature (`0x4ba0` = `product_id` low halfword) |
| `0x4ba0 >> 13` | `2` | `[7]` | **`2` color planes (BWR: Black/White + Red)** |
| `(0x4ba0>>8)&0x0f` | `0x0b` | `[8]` | Driver type `11` (`0x0B` = SSD16xx, single-buffer path) |
| `[9..10]` (BE16) | `00 c8` | `[4..5]` (LE16) | **Height `H = 200` px** |
| `[11..12]` (BE16) | `00 c8` | `[2..3]` (LE16) | **Width `W = 200` px** |
| `[13..14]` (BE16) | `00 9a` | `[0..1]` (LE16) | **Panel/DPI ID = `0x009A` (154)** |
| `[15]` | `b7` | `[20]` | Flags (`0xB7`) |
| — | — | `[10], [11..14]` | BW `part_id`, BW byte offset (`7`) |
| — | — | `[15], [16..19]` | Red `part_id`, Red byte offset (`7 + *(u32*)0x8436bc = 5127 = 0x1407`) |
| — | — | `[22]` | Internal EPD temperature reading (`0x1B`) |
| — | — | `[0x1e]` (`0x847c1e`) | **Built-in factory-screen override** (`0` = flash partition image, `!=0` = factory barcode screen; set by NFC `cmd 0x0B`) |

### 5.2 Exact Framebuffer Format (350R-N 200×200 BWR)

- **Stride:** `(W + 7) >> 3 = 207 >> 3 = 25` bytes/row
- **Plane size:** `H × stride = 200 × 25 = 5000` bytes (`0x1388`) per plane (**10,000 B total** for BWR)
- Because `H × (W + 7) = 41,400 <= 49,151 (0xbfff)`, `0x22d54` uses the **single-pass
  buffer path** (`0x230dc` → `0x22518` BW + `0x2286c` Red): each 5000-B plane fits entirely
  inside the 6144-B (`0x1800`) scratch buffer `0x84e800`.
- **Pixel order & polarity** (verified from SSD16xx driver `0x3d1c4`, `0x3d360`, `0x3d3b8`, `0x3d414`):
  - Data Entry Mode `0x11 = 0x01`: **X increments (`0..24`), Y decrements (`199..0`)**;
    bits shifted **MSB-first** (`0x3d000`).
  - **BW plane (flash offset `7..5006` → SSD16xx cmd `0x24`, non-inverted in `0x3d360`):**
    **`1` = WHITE, `0` = BLACK** (`0x3d414` clear-white sends `0xFF`).
  - **Red plane (flash offset `5127..10126`, i.e., `7 + 0x1400` → SSD16xx cmd `0x26`, bit-inverted `~byte` in `0x3d3b8`):**
    **In flash: `1` = WHITE / NO-RED (`~1 = 0` on wire), `0` = RED (`~0 = 1` on wire)**!
    (Confirmed: clear-white `0x21e74` fills `0x84e800` with `0xFF` for both planes; `0x3d3b8`
    inverts `0xFF → 0x00` before sending to `0x26`.)
- **Low-battery / alarm icon overlay:** if `*(u8*)0x845690 != 0`, `0x21bfc` composites a
  32×32 icon (`panel_id <= 0x1a3`, true for `0x9a`) at `(y = H-32, x = 0)`.

### 5.3 EPD Refresh Bytecode Table (`0x3f400`) & Bit-Bang SSD16xx Driver (`0x3d000`)

`0x22d54` executes bytecode sequences at flash **`0x3f400`**, where each byte `idx` invokes
Thumb function pointer `((u32*)0x3f5e0)[idx]` (terminated by `0xFF`):

| Sequence offset | Bytecode | Executed driver steps (`0x3f5e0[idx]`) |
|---|---|---|
| `0x3f400` (Init) | `00 01 02 03 05 04 05 06 ff` | Power/GPIO init (`0..3`) → wait BUSY (`0x3d16c`) → SWRESET `0x12` (`0x3d17c`) → wait BUSY → **SSD16xx init (`0x3d1c4`)** |
| `0x3f450` (BW) | `07 08 ff` | Start BW RAM `0x4E/0x4F/0x24` (`0x3d2ac`) → push 5000 B raw (`0x3d360`) |
| `0x3f478` (Red) | `09 0a ff` | Start Red RAM `0x4E/0x4F/0x26` (`0x3d2d4`) → push 5000 B inverted (`0x3d3b8`) |
| `0x3f4a0` (Update) | `0b 05 0c 0d 10 0e 0f ff` | Display Update `0x22 0xC7, 0x20` (`0x3d30c`) → wait BUSY (`0x22594`) → Deep Sleep `0x10 0x01` (`0x3d2fc`) → power-off (`0x3da78..0x3dd00`) |

**Exact SSD16xx pinout & init sequence (`0x3d87c` / `0x3d8f0` / `0x3d1c4`) — reusable directly in custom firmware (`firmware/displaytest` / OEPL):**
- **350R-N panel pins** (decoded from `0x3d87c`, `0x3d8f0`, `0x3d92c`, `0x3d000`):
  - **`PB7` (`0x180`)** = EPD supply-enable (**active-LOW** output in `0x3d87c`; Hi-Z + pull-up in `0x3d8ac` — note: **differs from E3HG's `PC5`**!)
  - **`PD4` (`0x310`)** = RESET (`0x3d8f0`: 2 ms HIGH → 2 ms LOW → 2 ms HIGH via `0x3d040(200)`)
  - **`PD7` (`0x380`)** = DC
  - **`PB4` (`0x110`)** = CS
  - **`PB5` (`0x120`)** = CLK
  - **`PB6` (`0x140`)** = MOSI
  - **`PA1` (`0x002`)** = BUSY (active-HIGH, per `0x3f02a = 0xAA`)
  - *(also configures `PB2` output and `PA5` input in `0x3d92c`)*
- Commands sent by `0x3d1c4`:
  1. `0x0C` (Booster Soft-Start): `8B 9C 96 0F`
  2. `0x01` (Driver Output Control): `C7 00 00` (200 gate lines)
  3. `0x11` (Data Entry Mode): `01` (X++, Y--)
  4. `0x44` (RAM X Start/End): `00 18` (`0..24` = 25 B = 200 px)
  5. `0x45` (RAM Y Start/End): `C7 00 00 00` (`199..0` = 200 lines)
  6. `0x3C` (Border Waveform): `05` (or `04`/`07` per `0x847c00[21] & 0x78`)
  7. `0x18 80`, `0x22 B1`, `0x20`, wait BUSY, `0x1B` (read internal temperature → `0x847c00[22]`)
- Write BW (`0x3d2ac`): `0x4E 00`, `0x4F C7 00`, `0x24`, 5000 B (`1`=white, `0`=black)
- Write Red (`0x3d2d4`): `0x4E 00`, `0x4F C7 00`, `0x26`, 5000 B (`0`=no-red, `1`=red on wire)
- Update (`0x3d30c`): `0x22 C7`, `0x20`, wait BUSY low
- Sleep (`0x3d2fc`): `0x10 01`

---

## 6. Candidate Packets & Practical Paths to Display Updates (Approval-Gated)

> **Do not send any state-changing NFC/RF/SWS write without explicit bench approval.**

### 6.1 Safe Non-Persistent NFC Display Proof (`cmd 0x0B`)

After standard Handy Link handshake (`汉朔科技E31`) + `cmd 0x02`/`0x08` AES auth (default `16×FF` key):
- Command byte `r4[5] = 0x0B` (unencrypted), plaintext 16-byte block `r4[6..21]`:
  - `plain[0]` (`r4[6]`) = `0x01` (factory screen, blank box) or `0x02` (factory screen, filled box; `0x00` defaults to `2`), `plain[1..15]` = `0x00`.
  - Encrypted with AES-128-ECB (`16×FF`), wrapped in `00 C0 00 11 0B <cipher_16B> <crc16_xmodem_le>`.
- **Effect:** Replies `90 00` immediately via `0xe2d0`, then synchronously executes `0x22d54`
  (full ~13–15 s 200×200 BWR e-paper refresh to the built-in factory barcode display) without
  modifying any flash sector (requires tag powered by proper 3 V supply to avoid brownout).
- **Tooling:** `tools/handylink_nfc.py` (`factory_display_cmd`) and
  `tools/pn532_bridge.py --port /dev/ttyUSB0 --cmd factory --mode 2`.

### 6.2 Stored-Page Switch over NFC (`cmd 0x00`)

After auth, send `cmd 0x00` with 16-byte plaintext `r4[6..21]`:
- `plain[0..1]` (`r4[6..7]`): `48 EC` (magic checked against `0x843615` in `0x13804`)
- `plain[2..9]` (`r4[8..15]`): LED pattern/duration/brightness (all-zero disables LED blink)
- `plain[10..11]` (`r4[16..17]`): `LE16 timeout` (non-zero triggers page switch)
- `plain[12]` (`r4[18]`): `page_id` (`0..7`)
- `plain[13..15]` (`r4[19..21]`): `00 00 00`
- Encrypted 16 B + trailing `plain[15]` (`0x00`), wrapped with `combine_packet(..., eslid)` (ESL-ID mixed into CRC).
- **Effect:** Succeeds (`90 00`, raises event bit 7 = full EPD refresh) if flash already holds
  a valid image partition for `page_id` (`0x843044[5+page_id] == page_id`), else returns `6A 83`
  (`SW_NO_PAGE`).
- **Tooling:** `tools/handylink_nfc.py` (`page_switch_cmd`) and
  `tools/pn532_bridge.py --port /dev/ttyUSB0 --cmd page --page 0 --timeout 30`.

### 6.3 Persistent RF Config Write over NFC (`cmd 0x09` — writes flash `0x7D000`)

After auth, send `cmd 0x09` with 16-byte plaintext `r4[6..21]`:
- `plain[0..3]` (`r4[6..9]`): new 4-byte `wakeUpId`
- `plain[4]` (`r4[10]`): new RF channel byte (written to all 3 channel slots)
- `plain[5]` (`r4[11]`): new `netmask`
- `plain[6]` (`r4[12]`): optional mode byte (`1..254` writes `0x8437ce`, `0`/`0xFF` skips)
- `plain[7]` (`r4[13]`): `ser_wor_time` (`1..64` s, else defaults to `16`)
- `plain[8..9]` (`r4[14..15]`): `BE16` heartbeat interval (`1..1800` s, else defaults to `180`)
- `plain[10..11]` (`r4[16..17]`): `BE16` timer parameter
- **Effect:** Reprograms the tag's RF channel/ID in `0x7D000` over NFC without SWS, enabling
  direct RF communication from our own transceiver.
- **Tooling:** `tools/handylink_nfc.py` (`set_rf_config_cmd`) and
  `tools/pn532_bridge.py --port /dev/ttyUSB0 --cmd rfconfig --wakeup-id 50450466 --channel 0x9e --netmask 0x50 --confirm-flash-write`.

### 6.4 Changing Arbitrary Display Images (Three Concrete Routes)

Because stock NFC cannot write image partitions, arbitrary custom images require one of:

1. **Custom firmware via wired SWS (recommended for Home Assistant / NFC image updates):**
   We already have a proven `flashwrite` install path (`docs/ota_wired_proof.md`,
   `firmware/minapp`), the exact **FM11NC08 I²C driver** (`docs/nfc_i2c.md`), and now the
   exact **350R-N SSD16xx init/refresh sequence** (`0x3d1c4` above). Custom firmware (or an
   OEPL port) can expose an NFC ISO-DEP / mailbox image-upload command directly.
2. **Stock firmware + SWS image-partition write + NFC `cmd 0x00` trigger (no RF radio needed):**
   Write a valid 7-byte header (`[page, part, crc_lo, crc_hi, 0x02, 0x01, 0x00]`) +
   5000 B BW (offset `7`) + 120 B padding + 5000 B Red inverted (offset `5127 = 0x1407`)
   into flash `0x40000 + part * 0x2800` via SWS, reboot (so `0x15c74` indexes the page in
   `0x843044[5+page]`), and switch to it via NFC `cmd 0x00`.
3. **Stock firmware over 2.4 GHz RF (native `PRIVATE_500K` downlink, 100k-sim uplink):** See **`docs/display_over_rf.md`**
   (full 3-stage wakeup/data FSM decoded, live heartbeat capture proven, `firmware/ap_emu` + `tools/rf_osd_stream.py` built; next steps in `todo/todo_rf.md`).
   Send RF handler-11 20-byte chunks carrying an `0x181f0` stream:
   - `op 3` (`0x03`, `flags=0x10` GZIP BW, 19-B header + `gzip(5000 B BW)`)
   - `op 3` (`0x03`, `flags=0x11` GZIP Red, 19-B header + `gzip(5000 B Red)`)
   - `op 5` (`0x05`, 5 B: `05 00 00 <page_id> ff` — **`rec[4]` is `keep_mask` passed to `0x17c84`, which erases every page whose bit is `0`, so `0xFF` keeps all pages!**)
   - `0x76 <crc16_lo> <crc16_hi>` (CRC-16/XMODEM over `stream[0..0x76 inclusive]`)
   *(With GZIP `flags |= 0x10`, a full 200×200 BWR test image compresses to ~358 B = 18 RF chunks.)*
