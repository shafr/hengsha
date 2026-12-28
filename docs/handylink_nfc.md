# Handy Link app ↔ ESL NFC protocol

Recovered from the **Handy Link 2.1.0** APK, whose Flutter/Dart AOT code is
**not obfuscated**: the full Dart source layout (`package:handy_link/nfc/*`)
survives in the blutter output under `<local-blutter-out>/asm/`.
Handy Link **3.1.2** is obfuscated, but a direct cross-check of its Dart AOT
confirms the same protocol core (packet framing, CRC, AES, key default, NDEF
handshake/regexes, `AF E0 01 91`, auth tables) with a few changed constants and
new commands; see §8.

Offline helper implementing every command/parser below:
**`tools/handylink_nfc.py`** (`selftest`, `plan`, `parse-eslid`, `ndef`).

> Scope: this is the **phone app's** protocol. It is separate from the tag's
> RF NDEF/Type-4 details (`docs/nfc_type4.md`) and the MCU↔FM11NC08 I²C
> mailbox (`docs/nfc_i2c.md`). The app packet CRC is **CRC-16/XMODEM** — not the
> RF link's CRC-16/AUG-CCITT.

## 1. Tag tech selection and transport

The app uses the `nfc_manager` Flutter plugin. Dart handlers (`package:handy_link/nfc/*`):

| handler | selection | transport |
|---|---|---|
| `NFCChipHandlerFudanMicroSingle` | Android: `Ndef` + `IsoDep`; iOS: `Ndef` + `Iso7816` | Android raw `IsoDep.transceive(data)`; iOS `Iso7816.sendCommandRaw` |
| `NFCChipHandlerFudanMicroDouble` | Android: `Ndef` + `NfcA`; iOS: `Ndef` + `MiFare` | `NfcA.transceive` / `MiFare.sendMiFareCommand` |
| `NFCChipHandlerGiantec` | `Ndef` + `NfcA`, plus UID check via `parseGiantecUID` | NfcA |

Our violet tag exposes **NDEF + ISO-DEP**, so it matches the Android
**FudanMicroSingle** handler. On Android the app sends the packet bytes as-is
to `IsoDep.transceive` (there is **no ISO 7816 APDU wrapper**); it logs
`> HEX`, the reply, and `< HEX`. On iOS it goes through
`Iso7816.sendCommandRaw` (a leading-zero-bytes variant in the Dart code) and
logs `sw1`/`sw2`.

## 2. NDEF handshake and public NDEF ESL ID

`NFCChipHandlerFudanMicroSingle.getEslId()`:

1. Requires an `Ndef` tag object.
2. On Android waits **200 ms** (`Future.delayed`).
3. `handShakeAction()` writes an NDEF message via `Ndef.write` containing one
   custom text record. The plugin's `NdefRecord.createText` is patched in this
   app to hard-code language **`zh`** and text **`汉朔科技E31`** (TNF
   `nfcWellknown`, type `T`).
4. Creates `NFCCommander(key)` and sends `getEslIdCmd()` (command 5).
5. Parses the reply with `parseEslId`, returns the 4-byte `eslid`.

The **public NDEF fast path** is tried before the private command in
`getEslIdAction()` and in the double handler's `getEslIdAction()`:

- `Ndef.read()` → take a record's payload → convert bytes to text (looks at
  the text record; logs `NDEF公共区域尝试寻找价签ID：`).
- First regex: `([0-9A-Fa-f]{2}-[0-9A-Fa-f]{2}-[0-9A-Fa-f]{2}-[0-9A-Fa-f]{2})$`
- Fallback regex: `labelid=([0-9A-Fa-f]{2}-[0-9A-Fa-f]{2}-[0-9A-Fa-f]{2}-[0-9A-Fa-f]{2})`
  (the `labelid=` prefix is stripped).
- If found, returns that string immediately; otherwise falls back to the
  private `getEslId()` + `translateToEslIdString()`.

Our violet tag's existing NDEF Text record is **`45-5D-D8-2D`** (and matches
the provisioning record / EEPROM NDEF), so the public path would obtain its ID
without any key or private command. No app/key-server login was needed to
decode the protocol.

## 3. Key and crypto

`NFCCommander`:

```dart
key = base64Decode(currentUser?.key ?? "/////////////////////w==");
encrypter = Encrypter(AES(Key(key), mode: AESMode.ecb, padding: null));
```

- `currentUser?.key` is the backend-provided per-user key (JSON field `key` in
  the User model, base64). Default base64 is 16 × `0xFF` (verified:
  `/////////////////////w==` = `ffffffffffffffffffffffffffffffff`).
- Cipher: **AES-128-ECB**, **no padding** (`padding: null`), 16-byte blocks.
- `encryptBytes(data)` = raw ECB encryption of each 16-byte block.
- There is also an unrelated app-level `handy_flutter_encrypt_key` utility; it
  is not this NFC key.

The new 3.1.2 app adds a key-check/self-test path with logs `验证密钥：` /
`验证密钥成功：` and embedded test vectors, but the packet crypto is the same.

## 4. Packet format

`NFCCommander.makePacket(data, cmd)`:

```
offset  size  value / meaning
0       1     0x00
1       1     0xC0
2       1     0x00
3       1     len(data) + 1
4       1     cmd
5       N     data
5+N     2     CRC-16/XMODEM over bytes[0 .. 5+N), little-endian
```

- CRC polynomial `0x1021`, init `0x0000`, no reflection, no xorout
  (`crclib` ParametricCrc in the app).
- The app appends CRC bytes via a little-endian `asUint16List()[0]`.
- `makePacket` caps the header length at `0xF0` (data ≤ 240 bytes).
- Example: `getEslIdCmd()` = `00 C0 00 01 05 30 D0` (verified locally with the
  recovered algorithm).

## 5. Commands

All commands below are the exact data passed to `makePacket(data, cmd)`.

| cmd | builder | data | wire length |
|---|---|---|---|
| `5` | `getEslIdCmd()` | empty | 7 B: `00 C0 00 01 05 30 D0` |
| `2` | `getRandomNumberCmd()` | `AES_ECB(00 00 10 01 + 12×00)` (16 B) | 23 B |
| `6` | `getPrivateCmd()` | `AES_ECB(00 00 02 00 + 12×00)` (16 B) | 23 B |
| `8` | `verifyRandomNumberCmd(enc)` | `00 00 10 01 + enc` | 27 B for enc=16 B |
| `0` | `lightCmd()` | `AES_ECB(light_plain) + last_byte(light_plain)` (17 B) | 24 B |

### `lightCmd()` plaintext (16 bytes)

Built in this order:

```
48 EC 03 02 03 03
00 1E                    # BE16 duration = 30
00 0A                    # BE16 brightness = 10
00 00                    # BE16 colour = 0
00 00 00 00              # BE32 extra = 0
```

= `48 ec 03 02 03 03 00 1e 00 0a 00 00 00 00 00 00` (big-endian
`reverseNum(value, size)` calls in Dart). It is AES-ECB encrypted; then the
app appends `plain.last()` (normally `0x00`) as a 17th data byte and wraps it
with `makePacket(data, cmd=0)`.

### `combinePacket(lightPacket, eslid)`

The ESL ID is **not** appended in clear. The app:

```
body = lightPacket[0 : len-2]          # drop the original 2-byte CRC
crc  = CRC16_XMODEM(body + eslid4)      # eslid is the 4-byte raw ID
out  = body + crc.to_bytes(2, 'little') # still 24 bytes
```

### Private-area flow (`getPrivateAreaAction`, single handler)

```
id = getEslId()                         # handshake + cmd 5
log("解析出的价签ID：" + translateToEslIdString(id))
private = getPrivateCmd()               # built, but only logged ("获取私有区域指令：")
sendData(getRandomNumberCmd())          # cmd 2
resp = <reply>
sendData(verifyRandomNumberCmd(encryptBytes(resp)))   # cmd 8
```

Note: in this version the `getPrivateCmd()` result is only logged; the wire
traffic is the command 2 → command 8 exchange.

### Light action flow (`lightAction`, single handler)

```
eslid          = getEslId()                       # handshake + cmd 5
lightPacket    = lightCmd()                       # cmd 0, 24 B, before ID CRC
rndResponse    = sendData(getRandomNumberCmd())   # cmd 2
encResp        = encryptBytes(rndResponse)        # AES-ECB, no padding
sendData(verifyRandomNumberCmd(encResp))          # cmd 8
sendData(combinePacket(lightPacket, eslid))       # cmd 0 with ESL-ID CRC
```

Every `sendData` is the raw ISO-DEP transceive. The `light` command changes the
tag's LED/bind state (depending on tag firmware), so treat the final command 0
as a write/action, not a read.

With the default all-`FF` key and `lightCmd(30, 10, 0, 0)`, the recovered
bytes are:

```
getEslIdCmd        00 c0 00 01 05 30 d0
getRandomNumberCmd 00 c0 00 11 02 c8 51 06 4f 93 e8 98 55 41 27 17 94 49 48 e2 1f 2c 20
getPrivateCmd      00 c0 00 11 06 24 7d f8 b1 ec 3b f1 13 47 4a 15 b5 4a c5 03 75 50 66
lightCmd           00 c0 00 12 00 ef 03 39 32 b9 6d e5 4c 27 6d 33 cf 04 2d 5a e3 00 ac 9e
lightCmd+45-5D-D8-2D
                   00 c0 00 12 00 ef 03 39 32 b9 6d e5 4c 27 6d 33 cf 04 2d 5a e3 00 3f 0b
```

(These are generated by `python3 tools/handylink_nfc.py plan --eslid 45-5D-D8-2D`;
they are offline test vectors, not a request to write the tag.)

## 6. Response / ESL ID parsing

`parseEslId(response)`:

```
payload = response[5 : 5 + response[3]]
NFCEslId(payload):
  masterId     = payload[0:4]      # 4 bytes
  wakeUpId     = payload[4:8]      # 4 bytes
  extendEslId  = payload[8:12]     # 4 bytes
  eslid        = payload[12:16]    # 4 bytes  <-- returned
  setChannel   = payload[17]
  groupChannel = payload[18]
  eslChannel   = payload[19]
  eslMask      = payload[20]
```

Index 16 is skipped by the model. `translateToEslIdString(eslid)` renders each
byte as two uppercase hex digits joined by `-`, e.g. `45-5D-D8-2D`.

## 7. Other chip handlers (FudanMicroDouble / Giantec)

These are not our violet tag's path, but are present in the old app for other
Hanshow tags (and in the new app):

- **FudanMicroDouble** (`NfcA` on Android, `MiFare` on iOS):
  - `keepAlive()` sends two bytes `AA 55`; loops while the reply is 4 bytes
    with `reply[0] == 0x90` and `reply[2] == 0x00` (sleeps between polls).
  - `switchChannel()` sends constant **`AF E0 01 91`**; success requires a
    4-byte reply with `reply[0] == 0xAA` and `reply[2] == 0xAA`.
  - `auth()` sends the one-byte command **`B0`** (the stored Smi value `0x160`
    decodes to `0xB0`); it then runs a multi-step challenge/decrypt routine
    using four 8-byte permutation tables:
    `[0,1,7,2,5,6,3,4]`, `[0,1,7,4,3,6,5,2]`,
    `[0,2,7,1,6,5,3,4]`, `[0,4,7,2,5,3,6,1]`, plus bit/nibble helpers.
    (Not fully transcribed; our tag does not take this handler.)
  - `getEslIdAction()`: try NDEF public ID; else `auth()` → if success
    `switchChannel()` → if success send command 5 and parse.
- **Giantec** (`Ndef` + `NfcA` + `parseGiantecUID`): `lightAction` throws
  unsupported; `getEslIdAction` uses the NDEF/ID path. Not our tag.

The Dart chip handler also has `NFCError`/`NFC` singleton helpers (`observeWithHandler`
starts an `NfcManager.startSession` with polling and logs `read nfc error message:`,
`NFC通信成功，全程耗时：`, `不支持该NFC标签`, etc.).

## 8. Cross-check against Handy Link 3.1.2 (confirmed matches + deltas)

Cross-checked directly in `<local-apk-libs>/lib/arm64-v8a/libapp.so`
using the blutter hidden-function dump + raw AArch64 disassembly of the
unattributed NFC functions. Obfuscated class mapping:

| 2.1.0 | 3.1.2 | evidence |
|---|---|---|
| `NFCCommander` | `Ocb` (`key` @8, `jXg` = encrypter @c) | `VVl.dart`, field refs at `0x8efd30`, `0x8f0edc`, ctor `0x8f0808` |
| `NFCEslId` | `Ncb` (`CZg` @0x14) | `UVl.dart`, `Field <Ncb.CZg>` at `0xb3e1a8` |
| chip-handler base/constants | `Ccb` | `FVl.dart`, static fields/NDEF callbacks |
| AES wrapper | `Ecb` + `Fcb`..`Mcb` subclasses | `MVl.dart` etc. |

**Confirmed identical:**

- `makePacket` (`0x8efd3c`): `00 C0 00 (len+1) cmd | data | CRC16/XMODEM LE`,
  240-byte cap, CRC table built with polynomial `0x1021` (`0x8ef9f4`), same
  little-endian `strh` append.
- `Ocb` constructor (`0x8f0808`): default key string `/////////////////////w==`
  → 16×`FF`; `Encrypter(AES(..., ECB, padding: null))`; the same `padding:
  null` argument object is used.
- `encryptBytes` (`0x8f0e64`), `combinePacket` (`0x8ef574`), `reverseNum`
  (`0x8f0178`), `translateToEslIdString` (`0x8f0f80`) unchanged in behaviour.
- Command 2 (`getRandomNumberCmd`, `0x8f0c34`): same
  `AES_ECB(00 00 10 01 + 12×00)` → `makePacket(data, 2)`.
- Command 8 (verify random): inline code at `0xc541f0–0xc5429c` builds the same
  `00 00 10 01 + AES(response)` body → `makePacket(..., 8)`.
- Command 0 (`lightCmd`, `0x8efae8`): same `48 EC 03 02 03 03` prefix, same
  16-byte structure, same AES + trailing last-byte (0), same `makePacket(...,
  0)`; `combinePacket` still mixes the 4-byte ESL ID into the final CRC. **But
  see the changed constants below.**
- NDEF handshake text `汉朔科技E31` (`0xb3e048`), `Ndef#write` call
  (`0xc7d0b8`), public-NDEF regexes (`0x316b0/0x316b8`), log
  `NDEF公共区域尝试寻找价签ID：` (`0x316c0`), `Ndef#read` (`0xc86984`).
- Double handler: `AF E0 01 91` list (`0x31668`/`0xc85e4c`), `切通道返回：`
  (`0xc85e88`), `准备发送鉴权命令：` (`0xc8664c`), `鉴权返回：` (`0xc86690`),
  four auth permutation tables (`0x31688`), `AA 55` keepalive (by code shape).
- `NfcA#transceive` (`0xc7da60`), `IsoDep#transceive` (`0xc7dc6c`), session
  helpers (`0xc85d78`, `Ndef#write` flows), and error log
  `read nfc error message:` (`0xc7d768`).

**Confirmed differences / additions in 3.1.2:**

1. **Command 5 (`getEslId`) now has a 1-byte `0x06` payload.**
   2.1.0 sends empty data: `00 C0 00 01 05 30 D0`.
   3.1.2 function at `0xb3e1b4` (called from all three handler sites:
   `0xc7d184`, `0xc7d6a0`, `0xc85d78`) constructs a one-element list with
   Smi-tagged `0x0C` (= byte `0x06`) and calls `makePacket(data, 5)`:
   `00 C0 00 02 05 06 EB C2`. The handler still parses the reply the same way
   (ESL-ID fields / channel mapping).
2. **`lightCmd` second constant changed 10 → 30.**
   `0x8efb94` and `0x8efbb0` both pass `r2=30` into `reverseNum(value,2)`;
   the old 2.1.0 code passed 30 then 10. New plaintext:
   `48 EC 03 02 03 03 00 1E 00 1E 00 00 00 00 00 00` (old had `00 0A` in
   the second field). Default-key packet:
   `00 C0 00 12 00 FB 19 E2 E4 0F B0 12 90 FB F8 A5 A1 E4 16 77 B5 00 E9 5B`.
3. **New commands `0x53` and `0x54`** (not in 2.1.0's NFCCommander):
   - `0x8f0a6c`: `makePacket(data, 0x53)`; caller `0xc54400` feeds it 16 random
     bytes (`0x8f0ad8` = 16 × `Random.nextInt(256)`).
   - `0xc5490c`: inline `makePacket(data, 0x54)` with a derived payload.
   These sit in the new key-verification routine around `验证密钥：`
   (`0xc53fe8`/`0xc546c8`), `验证密钥成功：` (`0xc54a78`),
   `验证过程发生异常: ` (`0xc54b1c`), together with `五代价签` (`0xc5344c`),
   `三代价签` (`0xc53458`) and `  version byte:0x` (`0xc53398`). Old command 6
   (`getPrivateCmd`) is absent from the new binary's direct `makePacket` call
   sites, consistent with 2.1.0 never transmitting it.
4. **New Dart `NfcV#transceive`** reference (`0xc7d938`) and NFC base-station
   config strings (`NFC快速配置`, `写入配置`, `NFC写前获取配置 = ` etc.).
5. **New key-check/test vectors** and obfuscated AES wrapper classes
   (`Ecb`/`Hcb`…), plus `双模价签获取价签ID异常：` (`0x31608`) and
   `初始化EslId错误：` (`0x31620`).
6. **Java `nfc_manager` plugin patch** adds `performRestartPolling` and
   `SetRetryInterval` (absent in 2.1.0); existing transceive/read/write
   wrappers are otherwise the same.

`tools/handylink_nfc.py plan --variant 3.1.2` now renders the 3.1.2 defaults
(command 5 with `06`, brightness 30); `--variant 2.1.0` (default) renders the
older bytes.

## 9. Cross-checks / caveats

- `docs/nfc_i2c.md` and `docs/nfc_type4.md` describe the tag side; this app
  protocol explains why the NDEF text (`45-5D-D8-2D`) is the public ESL ID and
  how the private command/key path works for tags/configurations without an
  ID in NDEF.
- No key/server capture or login was performed; the default key is all `FF`
  unless the logged-in user's `key` field is valid base64 16 bytes.
- No commands were sent to the tag from the Android app or PN532 during this
  RE; `tools/handylink_nfc.py` is offline only. Treat command 0 (`light`) and
  the handshake NDEF write as state-changing before testing on hardware.

## 10. Source artifacts

- Authoritative Dart assembly:
  `<local-blutter-out>/asm/handy_link/nfc/nfc_protocol.dart`,
  `nfc_chiphandler.dart`, `nfc_chiphandler_fm_single.dart`,
  `nfc_chiphandler_fm_double.dart`, `nfc_chiphandler_gs.dart`,
  `nfc_models.dart`, and
  `<local-blutter-out>/asm/nfc_manager/src/nfc_manager/nfc_ndef.dart`.
  A persistent local copy is in local decompiled Dart output *(excluded)* (ignored by
  git).
- Constants/strings: `<local-blutter-out>/pp.txt` (old) and
  `<local-blutter-out-v3>/pp.txt` (new).
- APK extraction/decompile runbook: local APK analysis notes *(excluded)*.
