# Persistent serial device names (udev)

`99-hangsha.rules` gives the bench adapters stable names under `/dev/hangsha/`
so they don't shuffle (`ttyUSB0/1/2/3`) when you replug.

## Install

```sh
sudo cp tools/udev/99-hangsha.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger --subsystem-match=tty
ls -l /dev/hangsha/          # -> violet  yellow  blue  nfc
```

Then point tools at the stable name, e.g.:

```sh
tools/esp_sws.py --port /dev/hangsha/blue --tag 1 flashid --attach
tools/tagid.py read --port /dev/hangsha/violet
```

## How each device is matched

| name | device | matched by | follows the... |
|---|---|---|---|
| `violet` | FT232R `A101KVGM` | **unique serial** | device, any port |
| `yellow` | CP2102 ESP | hub slot `5-2.1` | **slot** |
| `blue`   | CP2102 ESP | hub slot `5-2.2` | **slot** |
| `nfc`    | CP2102 ESP (PN532) | hub slot `5-2.3.2` | **slot** |

The three CP2102 boards all report the **same USB serial `0001`**, so they can only
be distinguished by **which hub slot** they're in. Keep each board in the same slot.
If the whole **hub** moves to a different PC USB port, the `5-2.x` prefix changes and
the slot rules stop matching — re-run `tools/list_ports.py` to read the new
`KERNELS`/`ID_PATH` and update the three slot lines.

## Optional: make CP2102 names follow the board (any slot)

Give each CP2102 a **unique serial**, then match on serial instead of slot:

```sh
# genuine Silicon Labs CP2102 only; clones may not accept writes
sudo cp210x-cfg -S yellow      # writes the EEPROM serial (one board at a time)
```

Then replace the slot line with an `ATTRS{serial}=="yellow"` match. This is an EEPROM
write to the adapter (low risk on genuine chips, may fail on clones) — only worth it
if you shuffle boards between slots a lot.

## Zero-setup fallback (works now, no sudo)

`/dev/serial/by-path/` already gives stable per-slot names, and
`/dev/serial/by-id/` names the FT232R by its serial — both usable as `--port` today.
