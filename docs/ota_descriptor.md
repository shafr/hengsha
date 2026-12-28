# Bootloader OTA descriptor — byte-exact spec (image A, stock 350R-N)

Reverse-engineered statically from `stock_full.bin` *(local capture, excluded)* (image A: bootloader at
flash `0x0000–0xAB6C`, VMA = flash address). All multi-byte fields are
**little-endian**. No hardware writes were performed.

Companion tool: `tools/ota_desc.py` (`parse`, `build`, `crc`, `selftest`).
Self-test: `python3 tools/ota_desc.py selftest` (checks CRC-16/XMODEM vector,
CRC table vs flash `0xa888`, round-trip packing, marker/state byte patterns,
and rejection paths).

---

## 1. Record location

The **23-byte OTA record** lives in the last sector of internal flash. Its
address is chosen at boot by `0x8800`, which reads the 3-byte JEDEC ID from the
internal MSPI flash (`0x95cc`, command `0x9F`) up to 3 times (10 ms retries via
`0x9084`):

| capacity byte b2 | internal flash | record address |
|---|---|---|
| `0x13` (19) | 512 KiB | **`0x7C000`** |
| `0x14` (20) | 1 MiB | **`0xFC000`** |

Supported JEDEC mfr/type pairs checked by `0x8800`: `0x6085`, `0x60c8`, `0x325e`,
`0x60eb` (computed as `(b1<<8)|b0`, constants loaded from pool `0x889c/88a0/88a4/88a8`).
If the ID is unknown after 3 attempts, main blinks PD2 50× via `0x8498(0x304)`
(~5 s) and falls back to `0x7C000`.

The record is copied to the stack at boot (`0x854c`) and, on any bootloader
OTA result, written back byte-for-byte (with the new state word) after erasing
the containing 4 KiB sector (`0x8688` + `0x8690`, 23 bytes). **No other bytes in
the sector are preserved** — the rest of the sector is left erased (`0xFF`).

## 2. 23-byte layout (final, no field overlap)

| bytes | type | field | meaning |
|---|---|---|---|
| `[0..1]` | LE16 | `crc` | expected **CRC-16/XMODEM** of source image `[src, src+size)` |
| `[2..5]` | LE32 | `state` | state machine word, see §3 |
| `[6..9]` | LE32 | `src` | source flash address (image to verify/copy from) |
| `[10..13]` | LE32 | `dst` | destination flash address (erase/program to) |
| `[14..17]` | LE32 | `size` | image length in bytes |
| `[18]` | u8 | `reserved` | never interpreted; preserved only because the whole 23 B copy is rewritten |
| `[19..22]` | LE32 | `marker` | `0x55AA55AA` (bytes `aa 55 aa 55`) selects the alternate SPI source path; any other value = internal MSPI source path |

Repacking inside `0x81f0` / `0x82f8` was decoded instruction-by-instruction
(`ROR32(word16, 8)` shifts are just byte-stream repacks; bytes are not
word-aligned in the record). The previous "size/marker overlap" hypothesis was
an artifact of assuming `[16..19]`; the marker is at `[19..22]` and does **not**
overlap `size` at `[14..17]`.

This layout is **identical in both modes** — the marker changes only the
source/destination access paths, not the record structure.

## 3. State words (little-endian on flash)

| state constant | record bytes `[2..5]` | meaning after bootloader |
|---|---|---|
| `0x66886688` | `88 66 88 66` | **PENDING** — enter verify + finalize path |
| `0x22113344` | `44 33 11 22` | **CRC_FAILED** — verify rejected, old app kept |
| `0x99779977` | `77 99 77 99` | **INSTALLED** — finalize(copy) succeeded |
| `0x55667788` | `88 77 66 55` | **COPY_FAILED** — finalize failed / retries exhausted |
| anything else | — | normal app boot (no OTA work) |

Only `0x66886688` enters the OTA verify/finalize flow (`0x8588`). Every result
state is written back into the record and then the system boots the existing
application at `0xD000` (normal boot path `0x8596`); it does **not** auto-retry
the OTA across reboots. (A subsequent OTA attempt requires the app/host to
rewrite the record with state `0x66886688` again.)

## 4. Boot flow (`0x84f4` bootloader main)

1. Board/clock/GPIO init (`0xa37c`, `0x8908(0x42)`, reg `0x800066=0x42`, clear
   bit 0 of `0x800070`, delay 500 ms via `0x9084`).
2. `0x8800` selects the record address (`0x7C000` or `0xFC000`, §1).
3. Read 23-byte record at record address into stack (`sp+8`).
4. Read 12-byte boot descriptor at **`0xC100`** into stack (`sp+32`).
   - Bytes `[+4]` and `[+8]` are overwritten in RAM with `0xD000` and `0x40000`.
   - Byte 0 is the only other byte used:
     - `byte0 == 0x40` → **skip** the direct magic trial-boot check.
     - `byte0 != 0x40` → check magic below.
   - Bytes `[1..3]` and `[5..7]` are unused by boot. (Stock unit: `0xC100[0]=0x40`,
     so direct magic trial-boot is disabled.)
5. Direct magic trial boot (only if enabled above): read u32 at `0x40016`; if it
   equals `0x12345678`, read u32 size at `0x4001A`, round up to 256, copy
   `0x40000..` to SRAM via `0x8458`, write `0x88` to `0x00800602` (CPU start),
   spin. No CRC check, no state change. (This is the unsigned/legacy trial-boot
   bypass path.)
6. If record `state == 0x66886688` → **OTA path** (verify, §5; finalize, §6).
   Otherwise → normal application boot (`0x8596`): size at `0xD000+0x1A`,
   rounded to 256, copied to SRAM via `0x8458`, start CPU (`0x602=0x88`), spin.
7. Any OTA outcome writes the new state into the record copy in RAM and calls
   `0x85e2`: erase 4 KiB sector at the record address, program the 23 bytes,
   then jump to normal application boot `0x8596`.

## 5. Verify (`0x81f0`)

- Computes **CRC-16/XMODEM** over `size` bytes starting at `src`, in up to
  **3 attempts**.
- Input is read in 4 KiB chunks (`0x1000` bytes) into SRAM buffer `0x84AD00`:
  - normal mode: internal MSPI read `0x86f8` → `0x9374` (MSPI cmd `0x03`).
  - marker mode (`marker == 0x55AA55AA`): first calls `0x8084` (alt-SPI ID
    check, §7); reads via `0x81b0` → `0x814c` (alt SPI cmd `0x03`).
- Table-driven CRC at flash `0xA888` (512 bytes = 256 LE16 entries; identical
  copy in app at `0x276EC`). Accumulator starts at 0.
- Compare accumulated CRC to LE16 `record[0..1]`. Verify returns **1 = OK**,
  **0 = fail**.
- In marker mode, `0x8064` (alt-SPI deep power-down `0xB9` + transaction end) is
  called before returning on both success and failure.
- Result:
  - success → continue to `0x8612` (prep + finalize).
  - fail → write state `0x22113344`, jump `0x85e2` (rewrite record, boot old app).

## 6. Finalize / copy (`0x82f8`)

Called only after successful verify, via `0x8612`, which first calls `0x8760`.

- `0x8760`: reads 2-byte JEDEC ID (`0x95cc`, cmd `0x9F`) in up to 4 attempts
  (10 ms steps), compares against `0x8560/0xC860/0x311C/0x325E/0x60EB` and calls
  `0x97D8(mode)` → WREN (`0x06`) + WRSR (`0x01`) flash unlock/status prep.
  Also called on each copy retry.
- Erase phase: rounds `size` up to 4 KiB pages (`(size + 0xFFF) >> 12`) and
  erases each page at `dst + i*0x1000` via `0x8688`.
- Copy phase: for each 4 KiB chunk (last chunk `size` remainder):
  1. read source chunk into `0x84AD00` (normal `0x86f8` or marker `0x81b0`;
     marker mode enters via `0x8084` once at `0x843E`);
  2. write to `dst` via `0x8690` (program wrapper, ≤128 B chunks);
  3. read back from `dst` into `0x84BD00` and `memcmp` (`0x88D8`) against
     `0x84AD00`;
  4. on mismatch: delay 30 ms (`0x9084(0x7530)`), call `0x8760`, erase that 4 KiB
     page (`0x8688`), retry the chunk; limit **11 retries** (`r6 == 11` →
     finalize returns failure);
  5. on success: next chunk.
- On successful completion, marker mode calls `0x8064` (alt-SPI power-down)
  before returning 0. On failure return 1.
- Result handling at `0x8612`:
  - finalize returns 0 → write state `0x99779977`, jump `0x85e2` (rewrite record,
    boot app) — installed.
  - finalize returns 1 → write state `0x55667788`, blink PD2 50× via
    `0x8498(0x304)`, jump `0x85e2` (rewrite record, boot app) — copy failed.

### State machine diagram

```
                boot (0xC100[0] == 0x40 skips magic path)
                                  │
        ┌─────────────────────────┴─────────────────────────┐
        │ 0xC100[0] != 0x40 and u32[0x40016] == 0x12345678  │
        │  -> direct trial boot 0x40000 (no state change)   │
        └─────────────────────────┬─────────────────────────┘
                                  │ else
                                  ▼
                    state == 0x66886688 ? ── no ──► normal app boot 0x8596
                                  │yes
                                  ▼
                         verify CRC (0x81f0)
                          │                │
                       fail               ok
                          │                ▼
                          │        call 0x8760, finalize (0x82f8)
                          │          │                  │
                          │        fail                ok
                          │          │                  │
                          ▼          ▼                  ▼
                 state=0x22113344  state=0x55667788  state=0x99779977
                          │          │ (PD2 blink 50x) │
                          └──────────┴────────┬─────────┘
                                              ▼
                                  erase+program 23 B record @0x7C000/0xFC000
                                              │
                                              ▼
                                      normal app boot 0x8596
```

## 7. Alternate SPI source path (marker mode)

When `marker == 0x55AA55AA`:

- `0x8084` (called before verify at `0x82EA` and before copy at `0x843E`):
  sets up the alternate SPI/GPIO mux via `0x8c00(0)`/`0x8ca8(2,0)` on
  `0x8005B6/B7/0x800063`; sends `0xAB` (release power-down) on the SPI
  peripheral at `0x800008/0x800009` (`0x8d00` send / `0x8d64` recv, GPIO PD6
  bit ops `0x8de8/0x8e04` on `0x800583`); waits ready via `0x802C` (RDSR `0x05`);
  sends the 4-byte frame at SRAM `0x84A884` (`90 ff ff 00` = `0x00ffff90`
  little-endian) via `0x800C`; reads 2-byte JEDEC ID into `0x84ACF4`; searches
  the registry at SRAM `0x84AAF8` (flash `0xAAF8`) and stores the matched entry
  pointer at `0x84ACF0`. Returns 1 if matched, 0 otherwise.
- Registry entries (6 bytes each, LE32 capacity + manufacturer byte + device
  byte), terminated by six zero bytes:

  | mfr | dev | capacity |
  |---|---|---|
  | `0xC2` | `0x14/15/16` | 1/2/4 MiB |
  | `0xC8` | `0x11/12/13/14/15` | 256 KiB / 512 KiB / 1 MiB / 2 MiB / 4 MiB |
  | `0xEF` | `0x11/12/13/14/15` | same ladder |
  | `0x85` | `0x11/12/13/14/15` | same ladder |

  (Standard SPI flash JEDEC → capacity table; the list at `0xAAF8` ends at
  `0xAB64` with six zero bytes + `FF FF FF FF`.)
- Reads use `0x81B0(addr,buf,len)` → `0x814C`: wait-ready `0x802C`, send
  `0x03` + 24-bit address via `0x8000`/`0x800C`, receive bytes via `0x8D64`,
  end via `0x8020`; chunks ≤ 0x200 B.
- `0x8064`: sends `0xB9` (deep power-down) + transaction end; called on verify
  completion (both outcomes) and finalize success.

## 8. CRC-16/XMODEM

- Polynomial `0x1021`, initial value `0x0000`, MSB-first, no input/output
  reflection, no final XOR (`XMODEM`/`CRC-16/CCITT-FALSE` variant).
- Standard check: `CRC("123456789") == 0x31C3`.
- Table-driven loop (matches `0x88AC`):

  ```python
  crc = 0
  for b in data:
      crc = ((crc << 8) ^ TABLE[((crc >> 8) ^ b) & 0xFF]) & 0xFFFF
  ```

  with `TABLE[i]` generated per `i<<8` / 8 shifts on `0x1021`. The 512-byte
  table in the dump at flash `0xA888` equals this generated table (verified by
  `ota_desc.py selftest`).

## 9. Tool usage

```sh
# self-test (CRC vector, table cross-check, round-trip, state patterns)
python3 tools/ota_desc.py selftest

# compute CRC of an image, then build a pending record for it
python3 tools/ota_desc.py crc image.bin
python3 tools/ota_desc.py build --src 0x20000 --dst 0x10000 --size 0x10000 \
    --crc-file image.bin --state pending --marker normal --out-raw ota_rec.bin

# marker mode + alt SPI source
python3 tools/ota_desc.py build --src 0x0 --dst 0x40000 --size 0x10000 \
    --crc-file source.bin --marker alt --out-raw ota_rec_marker.bin

# parse 46 hex chars or a 23-byte file
python3 tools/ota_desc.py parse 3412886688660000040000d00000001000005a00000000
```

## 10. Notes / corrections to earlier provisional notes

- Earlier provisional state constants `0x88668866`, `0x22114433`, `0xffff9977`,
  `0x66558877` were byte-order artifacts. Because fields are packed as bytes and
  read as little-endian u32, the actual values are `0x66886688`, `0x22113344`,
  `0x99779977`, `0x55667788`.
- Marker is `record[19..22] == 0x55AA55AA` (raw bytes `aa 55 aa 55`), not
  `[16..19]`; `size` at `[14..17]` is unaffected.
- Record rewrite always programs the full 23-byte record (including preserved
  reserved byte `[18]`) into an erased sector; no other sector contents survive.
- `0xC100` 12-byte record: only byte 0 is used (0x40 gates the direct magic
  trial-boot path off). Stock dump has `0xC100[0] = 0x40`, so the descriptor OTA
  path is the stock mechanism.
- Still untested on hardware (out of scope for static work): actual flash writes
  and RF delivery.
