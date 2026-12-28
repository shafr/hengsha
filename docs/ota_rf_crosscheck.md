# Cross-check: stock RF/OTA findings vs public work (Task 2.7)

Comparing our static findings on the **Hanshow 350R-N stock dump (Telink TLSR825x,
`stock_full.bin` *(local capture, excluded)*)** with the two best public sources:

- **dustybee/HanshowESL** — field-level *heartbeat* description (2.401 GHz GFSK,
  sync `0x52567853`, CTRL `0x81` normal / `0x84` table heartbeats, `HEARTBEAT_LEN 26`).
- **Goyo2600/hanshow-esl-cc2640r2f-reversing** — a CC2640R2F Hanshow ESL, reverse
  engineered bottom-up + passively captured: 2401 MHz, 2-GFSK 100 kbaud, sync
  `0x52567853`, **no whitening**, **CRC-16/AUG-CCITT**, proprietary **dual-PHY**
  (GenFSK + BLE5), **AES-128-ECB (no MAC)** transport key, unsigned OTA/image,
  NFC `FM11NC08S`.

## Summary table

| aspect | public (dustybee / Goyo2600) | our TLSR dump | verdict |
|---|---|---|---|
| PHY band/rate | 2401 MHz, 2-GFSK, 100 kbaud | 2401 MHz class; RF regs `0x800404/5/7` | **agree** |
| Sync word | `0x52567853` | `0x52567853` at flash `0xc202` (and `0x7d002`) | **agree** |
| Dual-PHY (GenFSK + BLE5) | yes | BLE AA `0x8E89BED6` + CRC init `0x555555` at flash `0x25964`/`0x2595c` **and** proprietary sync | **agree** |
| Link CRC | CRC-16/AUG-CCITT | CRC `poly 0x1021`, `init 0x1d0f` = **AUG-CCITT** exactly | **agree (exact)** |
| Whitening | **none** (Goyo, 5/5 frames) | an **XOR transform** (≤32 B) with a fixed 32-byte key at flash `0x27d2c` | **disagree — see §1** |
| Transport crypto | **AES-128-ECB**, per-deployment key | **no AES**; app does contain **unkeyed MD5** (used only for OTA manifest integrity, see §3) | **disagree — see §2** |
| Heartbeats | CTRL `0x81` normal / `0x84` table, len 26 | 26-byte frame builds; `0x84` handler writes display registers; `0x81`/`0x84` immediates present | **agree** |
| OTA/image | unsigned (BIM CRC16; app MD5 unkeyed) | unsigned; descriptor gate = plain CRC-16/XMODEM + magic `0x12345678`; OTA manifest checked by **unkeyed MD5** (header `[0..15]`) | **agree on unsigned / unkeyed integrity (see §3)** |
| NFC frontend | Fudan `FM11NC08S` (SPI) | Fudan `FM11NC08` (I2C variant) | **agree (family)** |

## 1. Whitening — the main open discrepancy

Goyo2600's passive HackRF capture is explicit: **no whitening**, and dustybee's
decoded heartbeat fields are plainly readable (`product_id 0x2026A354`,
`screen_high 0x007A`, `flash_size 0xE800`, …). A frame XOR-whitened with the key
below would **not** show those values.

Our TLSR dump nevertheless contains an RF-path XOR step: ramcode flash `0xf63c`
de-whitens `buf[4 .. 4+len)` (len ≤ 32) with a **fixed 32-byte key at flash
`0x27d2c`** before the CRC-16 check:

```
b1 4b ea 85 bc e5 66 0d ae 8c 88 12 69 ee 1f c7
62 97 d5 0b 79 ca cc 1b 5d 19 10 24 d3 dc 3f 8e
```

Reconciliation hypotheses (to verify with a live capture):

1. **Per-frame-class transform.** The heartbeat class may be plaintext (as
   dustybee/Goyo see) while a *different* class — e.g. the command/config record
   or **image/OTA data** — is XOR-obfuscated on the TLSR generation. The XOR
   routine is reached via flash `0x24464` ← flash `0x11c00` (the app command
   code), not via the heartbeat path.
2. **Generation difference.** The TLSR (newer HS9118) design may add a frame-level
   XOR where the CC2640R2F (older) did not.
3. **Not on-air at all.** The XOR could apply to an internal RAM record that
   happens to sit in the RF path; needs capture to confirm.

Either way, this is the single point where the public CC2640R2F result does **not**
transfer byte-for-byte, and it should not be assumed away.

## 2. Crypto — TLSR is weaker than the CC2640R2F

- Goyo2600: transport is **AES-128-ECB with a provisioned key** (F-07, no MAC);
  OTA/image AES-encrypted.
- Our workload: **no AES primitives** in image B (no S-box / inverse / rcon),
  no TEA/ChaCha. An **unkeyed MD5** implementation is present (`0x1c8e0` init,
  `0x1d204` update, `0x1d30c` final; round constants at `0x1cd84`) and is used to
  check the OTA manifest digest — this is integrity only, not transport crypto.
  The only key-like constant in the RF path is the
  **fixed** 32-byte XOR key at `0x27d2c` (device-independent → not a secret).
- Consequence: on this TLSR model the link/app data is **not encrypted** at the
  software level; at most it is XOR-whitened with a constant. This strengthens the
  AI.MD conclusion that the TLSR tag has no software AES.
- dustybee's `HARTESL_INFO_T` carries `encryption_enable`/`isencryption` bits — if
  our unit's heartbeats report 0, that is consistent with a plaintext link; worth
  checking against a capture.

## 3. OTA integrity

- Goyo2600: unsigned; bootloader/BIM integrity = CRC16, app integrity = unkeyed MD5.
- Our dump: unsigned; the bootloader gate is the plain magic `0x12345678` at
  `0x40016` plus the 23-byte descriptor's **CRC-16/XMODEM** (`poly 0x1021`,
  `init 0x0000`) over the payload; the app's OTA manifest adds an **unkeyed MD5**
  digest in header `[0..15]` over bytes from `0x40010` to end of payload
  (`0x1d36c`, MD5 helpers `0x1c8e0/0x1d204/0x1d30c`), while the descriptor CRC
  bytes come from the manifest metadata. So the "app uses MD5" detail **does**
  transfer in kind (unkeyed integrity hash), although the bootloader itself uses
  CRC16.
- Note the two CRC variants are distinct and intentionally so: **AUG-CCITT
  (init 0x1D0F)** on the RF link, **XMODEM (init 0x0000)** on the OTA descriptor.

## 4. Heartbeat protocol (dustybee) — agrees with our code

- `HEARTBEAT_LEN 26` matches our 26-byte frame builds (e.g. `r2 = #26` in the
  frame senders around flash `0x136xx` / `0xbaxx`).
- CTRL `0x84` (table heartbeat) in dustybee carries product/screen geometry; our
  flash `0xbbc2` handler for `0x84` writes display registers (`0x84`, `0x8f`),
  consistent.
- CTRL `0x81` (normal heartbeat) is heavily referenced in our app.
- The BLE `FM11NC08` NFC chip family matches (S = SPI vs I = I2C variant).

## Action items

- Capture one live heartbeat + one command/image frame and test which classes are
  XOR-whitened with `0x27d2c` — resolves §1.
- Read dustybee's `ESL_INFO.encryption_enable` from our unit's heartbeat to confirm
  the plaintext-link hypothesis (§2).
