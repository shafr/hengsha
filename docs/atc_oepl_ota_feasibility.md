# Can we flash gerard780/nebular-pro-qn-atc-oepl via the stock OTA updater?

**Short answer: not with the released binary, on this hardware, through the
stock *app-level* OTA path.** Three independent blockers, each proven from the
dumps. A wired full-image install (the method the ATC repo itself verifies) is
feasible but is *not* "OTA from base firmware," and even then the **display will
not work** because this is a different tag model. Details and the realistic
paths below.

All evidence is from `stock_full.bin` *(local capture, excluded)* (SHA256 `2aace6f5…4aa2a37`) and a
read-only inspection of the released firmware
(`EXPERIMENTAL_ATC_Nebular_154Q_266Q_Unified.bin`, SHA256 `be9fedc8…e083c`,
129,588 B). No hardware was touched.

---

## 1. What the ATC binary actually is

Header (first 0x20 bytes of the `.bin`):

```
0000: 58 80 00 00 00 00 5d 02  4b 4e 4c 54  f0 02 88 00
0010: 06 81 41 11 00 01 00 00  34 fa 01 00  00 00 00 00
```

* `KNLT` (Telink `TLNK`) magic at **+0x08** — standard Telink flat image.
* run-from-SRAM address at +0x0C = **`0x008802f0`**.
* `bin_size` at **+0x18** = `0x0001fa34` = **129,588** (whole file).
* Telink-style CRC in the tail (`…b146 e91d`).

This is a **monolithic image meant to live at flash `0x0`**. ATC's own
`uartFlashWrite` (per the repo's `docs/FLASHING.md`) erases **`0x00000 …
0x20000`** (32 × 4 KiB sectors) and writes the file starting at **`0x0`**. It
therefore **replaces the stock Telink bootloader** (`0x0…0xab6c`) *and* the
stock app in one shot. There is no "stock-bootloader + ATC-app" split.

Compare our stock dump:

| image | lives at | run addr (+0x0C) | size (+0x18) |
|---|---|---|---|
| stock **bootloader** | `0x0` | `0x00880b00` | `0xab6c` (43,884) |
| stock **app** | `0xd000` | `0x008802f0` | app carve `0xd000…0x27000` |
| **ATC unified** | `0x0` | `0x008802f0` | `0x1fa34` (129,588) |

ATC's SRAM run address equals the stock *app's*, but its flash target is `0x0`
and its size (0x1fa34) is larger than the entire stock app carve (0x1a000). It
is not an app-region image.

## 2. Blocker A — target address (the stock OTA can't overwrite its own bootloader)

The stock OTA path we reverse-engineered (`docs/ota_app_path.md`,
`docs/ota_descriptor.md`) **keeps the bootloader at `0x0` resident** and copies
a staged payload `src → dst`, where `dst` is an *app* region
(`meta[0..3]`, normally the `0xd000` app carve). The bootloader's finalize
(`0x82f8`) erases the `dst` sectors and copies into them.

To run ATC you would have to set `dst = 0x0` and copy a 129,588-byte image over
the bootloader **while executing the bootloader from `0x0`**. The stock
bootloader was built to update the app and preserve itself; it is not a
self-replacing loader. `dst=0x0` means the running loader erases itself
mid-operation, and its own failure path ("verify failed → boot old app",
`0x55667788`) no longer has an old app to fall back to. This is a brick risk,
not a supported operation.

## 3. Blocker B — image format (the app-level OTA gate rejects a raw .bin)

The stock **app-level** OTA (RF/BLE class `0x20` → manifest at `0x40000` →
`0x1105c`) does not accept a raw flash image. It requires a wrapper
(`docs/ota_app_path.md` §2):

1. a **16-byte MD5** over `0x40010 … end` at `0x40000` (`0x1d36c`), and
2. at least one **compatibility tag** matching the config-derived value, and
   `header[19] != 0x24` (`0x110bc…0x11128`).

The config seed is at flash `0xc216` = **`0x56a24ba0`** (confirmed in this
dump), giving `E1=0x56a24000`, `E2=0x56024ba0`, `E3=0x56000000`. The released
ATC `.bin` carries no MD5 header, no compatibility tag, and no 14-byte meta
block, so the app's OTA handler jumps to cleanup and **writes no descriptor**.

The *bootloader-level* descriptor at `0x7C000` has **no crypto gate** (proven in
Step 3, `progress/2026-12-19.md`), so we *can* hand-build any descriptor with
`tools/ota_desc.py` and bypass this app gate — but that only changes Blocker B,
not Blocker A or C.

## 4. Blocker C — wrong tag model (no display even if it boots)

The firmware supports only **Nebular Pro-154Q-N** and **Pro-266Q-N** (plus an
experimental 437Q-N). `detect_model()` compares **92 bytes at flash `0x7e000`**
against three accepted product records (`manifest.json`
`accepted_product_records`). An unknown record selects **disabled-display
preset 0**.

Our tag is a **Nebular 350R-N**, and our `0x7e000` is **all `0xFF`** (we keep
identity at `0xc000`/`0xc100`, config at `0xc200`; the Q-N layout is different).
So `detect_model()` reads `0xFF…` → no match → **no display driver**. The
350R-N panel geometry/driver is not one of the two ATC configurations either.
Best case the MCU boots and does BLE/OEPL radio; the screen stays blank.

(Separately, whether ATC's exact Telink CPU/peripheral base even boots on the
350R-N silicon is unverified — the repo targets the Q-N parts.)

## 5. What the ATC repo itself says

* The only **verified** install is **ATC's wired browser UART flasher**, writing
  flash `0x0` at 921600 baud — the same operation as our `tools/flashwrite.py`.
* `manifest.json`: `"ble_ota_installation": "Unverified"`,
  `"Wired installation only; OTA not validated"`.

So even upstream, "OTA" is not a validated path for this binary.

## 6. Realistic paths to "run our own firmware" (ranked)

1. **Wired full-image install (recommended first step).** Treat the ATC `.bin`
   like our proven `flashwrite 0x0` path (back up board, write `0x0…0x1fa34`,
   read back, verify). This is exactly ATC's verified method. It does **not**
   use the stock OTA, and on the 350R-N the display will not light (Blocker C),
   but it establishes whether the ATC base even boots on our silicon and gives a
   BLE/OEPL radio platform. Fully reversible from `stock_full.bin`.
2. **Full self-replace through a hand-built bootloader descriptor** (the only
   path that genuinely uses "the base firmware's installer"). Stage the whole
   129,588-byte image in the OTA slot, hand-build a `0x7C000` descriptor with
   `src=stage, dst=0x0, size=0x1fa34`, reboot, let the stock bootloader
   CRC-check and copy over itself. **Highest brick risk** (Blocker A); only
   worth attempting on a sacrificial board with a known-good wired recovery
   proven first.
3. **Port/recompile ATC-OEPL for *this* tag.** Add the 350R-N panel
   driver + product record, and (if OTA delivery is wanted) build it as an
   app-region image wrapped in the stock manifest (MD5 + a matching compat tag +
   meta, `dst` = app carve). This is the correct long-term answer but is a
   firmware project, not a flash of the released `.bin`.

## 7. Bottom line

The released `nebular-pro-qn-atc-oepl` binary **cannot be delivered by the stock
OTA updater** on our 350R-N: it is a flash-`0x0` whole-chip image (Blocker A),
unwrapped for the app OTA gate (Blocker B), and built for a different panel that
our tag's `0x7e000` record won't select (Blocker C). The honest way to "run
custom firmware" here is the **wired** install (path 1), with path 3 as the real
route to an OTA-updatable, display-working build. Decide the target board and
accept the recovery plan before any write.
