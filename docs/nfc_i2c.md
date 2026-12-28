# FM11NC08 — MCU-side (I²C) host interface

How the tag's TLSR825x MCU talks to the Fudan **FM11NC08I** NFC frontend over the
wired host bus. This is the *host* face of the chip (not the 13.56 MHz RF face,
which exposes only a Type-4 CC+NDEF and is read-only for writes — see
`docs/nfc_type4.md`). Proven on violet 2026-12-20: full EEPROM dumped
(local FM11NC08 EEPROM capture *(excluded)*), cross-validated against the RF NDEF.

## Bus / wiring (decoded from the stock app, confirmed on hardware)

| item | value | source |
|---|---|---|
| transport | I²C (software or hardware master) | — |
| **SCL** | **PC1** (port C, mask 0x02) | pin-mux `0x2555c` mode 2 = group C0/C1 |
| **SDA** | **PC0** (port C, mask 0x01) | same |
| **power/enable** | **PC6** driven **high** (output, input-disabled) | stock app `0x1a712`, before I²C init |
| slave address | `0xae` (7-bit `0x57`) | i2c-init `0x25364` sets `reg_i2c_id=0xae` |
| internal addressing | **2 bytes**, big-endian, auto-increment | read helper cmdtype 2 |
| clock | 24 MHz sysclk / divider (stock uses div 6 → 4 MHz) | init wrapper `0x24710(0xae,24e6)` |

Empirical confirmation: a 4-way scan over both orderings of PC0/PC1 and PC2/PC3
(PC6 powered) ACKs **exactly one address — `0x57` — only on SCL=PC1/SDA=PC0**.

> **The host I²C only responds while an RF field is present.** Proven 2026-12-20:
> with the PN532 field off, the chip gives **0 ACKs** (reads all `0xFF`); with the
> field held on (background PN532 poll), `0x57` ACKs and the EEPROM reads back
> **byte-identical** (SHA256 `86c71eed…556ce8ec`, reproduced). The FM11NC08 is an
> energy-harvesting NFC frontend, so its digital core / host port is powered (or
> gated) by the 13.56 MHz field. Practical consequence: **any MCU-side I²C read or
> mailbox exchange must happen during a tap** (field present) — which is exactly
> when the phone↔MCU mailbox is meant to be used. Asserting PC6 alone is not enough.

The 4 pin-mux modes of `0x2555c` map to the 4 Telink I²C pin groups:
mode0=PA3/PA4, mode1=PB/PD, **mode2=PC0/PC1 (NFC)**, mode3=PC2/PC3.

## Stock-app I²C routines (full disassembly (local), actual addresses)

| addr | role |
|---|---|
| `0x24710` | init wrapper: `(slave=0xae, clk=24 MHz)` → pin-mux mode 2 → `0x25364` |
| `0x2555c` | pin-mux: `switch(mode)` selects I²C pin group (==`0x1855c` under VMA remap) |
| `0x25364` | hw i2c master init: `reg_i2c_speed/id(0xae)/mode|=2/clk_en/spi_dis` |
| `0x2546c` | hw i2c **read** helper `(?, cmdtype 0..3, buf, len)` — reads `reg_i2c_di` |
| `0x253a0` | hw i2c **write** helper (mirror of read) |
| `0x1a760` | **`nfc_read(buf, addr16, len)`** → `0x2546c` cmdtype 2 |
| `0x1a778` | **`nfc_write(buf, addr16, len)`** → `0x253a0` cmdtype 2 |
| `0x1a378/0x1a4cc/0x1a470/0x1a3c4` | a *second*, software-GPIO (bit-bang) I²C (start/wr/rd/stop) |
| flash `0x262b0` | **FM11NC08 config/provisioning template** the app writes to the chip: config word `918227cb` (== EEPROM 0x390), RF-params template `0572f0578060021e908221 0b 44 00 04 20…`, Type-2 CC template `e1 40 40 00`, hex table `"0123456789ABCDEF"`; debug strings `"write ee…"/"addr:%x"/"len:%d"` next to it |

The app **provisions** the chip's EEPROM (config/CC/RF params) over I²C from the
`0x262b0` template. Note the flash CC template is `e1 40 40` while the live chip CC
is `e1 10 6d` — the chip's actual CC was set differently (factory vs app default),
so not every byte the app can write is currently applied.

## EEPROM / register map (from the dump)

| offset | bytes | meaning |
|---|---|---|
| 0x000 | `1de7dc ae 11050010 04b0` | UID `1DE7DC11050010` + BCC `ae` + config |
| 0x00c | `e1 10 6d 00` | NFC-Forum **Type-2 CC** (v1.0, size 0x6d×8 ≈ 872 B) |
| 0x010 | `03 12` + 18 B | NDEF TLV → Text record (the tag-ID string) |
| 0x024–0x383 | 0 | user memory (empty on a provisioned-but-unused tag) |
| 0x384 | `18` | byte at the 900-B user boundary |
| 0x390 | `918227cb` | config word |
| 0x3b0 | `0578f0578060021e908621e444` | RF protocol params (ATS `0578806002`, ATQA low `44`) |
| 0x3be | `04 20 01` | SAK `0x20` (ISO-14443-4) |
| 0x3f0 | `14160908c13aa0a5 004a5ad20b83b649` | high-entropy factory/serial/lock block |

The chip stores NDEF natively as **Type-2**; the stock app emulates Type-4 over RF.

## Mailbox / handshake protocol (phone ↔ MCU)

Decoded from the transfer routine around `0x17a48`:

- **`0x1FC`** (4 bytes) = mailbox **control/handshake**. The MCU writes a 4-byte
  command (`nfc_write(buf,0x1FC,4)`), then reads 4 bytes back
  (`nfc_read(buf,0x1FC,4)`); the readback carries a **status + payload length**.
- **`0x04`..** = payload region, streamed in chunks (per-chunk cap ~0x80/0x100)
  until the length from the handshake is exhausted.

This is the real bidirectional channel: the RF side (phone) deposits data and
raises the `0x1FC` handshake; the MCU polls `0x1FC`, learns the length, and reads
the payload from `0x04`. It is **host-side only** — invisible over RF, which is
why NDEF writes never reached it. A custom MCU app can implement the same
read/write sequence to exchange arbitrary data with a phone.

## Tooling

- `firmware/nfcdump` — RAM-only: PC6 power-on, software I²C on PC1/PC0, 4-way scan,
  2-phase read (read into SRAM powered, stream out with PC6 low to avoid rail droop).
- `tools/nfc_i2c_dump.py` — load over SWS, run, capture, parse (scan table + dump).

## Where the mailbox data goes (NFC ≠ OTA)

Resolved by cross-referencing the command/event chain in `docs/ota_app_path.md`:

```
phone --RF--> FM11NC08 mailbox
   MCU: nfc_read 0x1FC (status+len) + 0x04.. (payload)
        --> SRAM queue 0x84e800
        --> record parser 0x18770 (event bit 6; also RF handler 11 = 0x133a4)
        --> generic PARTITION STORE via partition-write 0x1e4e0
```

- The NFC buffer `0x84e800` feeds the **generic partition store** (display image /
  config records, 20-byte records), **explicitly not the OTA firmware slot**
  (`docs/ota_app_path.md` §4.2, handler 11).
- **OTA firmware staging** (`0x13568`, handlers 12/16, event bit 13 `0x2000` set
  from the RF command path ~`0x1361c`) is reached **only via RF commands**, not NFC.
- **Conclusion:** on stock firmware, NFC can push partition/config/display data to
  the MCU, but **cannot trigger a firmware (OTA) update** — that channel is RF-only
  (or wired SWS, already proven). NFC and OTA are distinct subsystems.

## Open

- Decode config blocks `0x390/0x3b0/0x3f0` against the Fudan register map
  (0x3f0 is high-entropy — possible per-chip serial/lock).
- Exercise an I²C **write** (mailbox or EEPROM) — implemented in-app (`0x1a778` /
  `0x253a0`) but not yet done by us (mutates the chip; only with explicit OK).
- Confirm empirically that an NFC-pushed partition record lands in the store
  (needs the RF reader active + SWS watch; a future bench run).
