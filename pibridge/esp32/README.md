# SI bridge – ESP32-C6

> Part of **ObTisk** – overview of all variants: [../../README.md](../../README.md).

Battery powered SportIdent station → Wi-Fi bridge on a **Seeed XIAO ESP32C6** with a MAX3232
RS232 converter. Everything is set up in the web UI (`http://<device>.local/` or the IP).

Modes:

| mode       | what happens on a card                                             | station setup              |
|------------|--------------------------------------------------------------------|----------------------------|
| `announce` | card number from the "card detected" frame, beep, `POST` JSON to a URL | readout, extended, handshake |
| `meos`     | full readout (like `pi/si_bridge.py`), sent to MeOS TCP input      | readout, extended, handshake |
| `off`      | only shown in the web UI                                           |                            |

Autosend punches from control / start / finish stations are forwarded in both modes.

## Station setup from the web UI

Section **SI station**: operating mode (readout / control / start / finish / clear / check), code
(1-511) and beacon (SIAC Air+, only readout / control / start / finish) are written into the station
(`0x71` mode, `0x72` code, `0x73` bits 6-7 code high bits, `0x74` protocol). Readout gets autosend off
+ handshake on, every other mode autosend on so punches are forwarded.

Serial speed: in auto mode the bridge tries 38400 `baud_tries` times (default 3) before 4800; the
status shows what happened at each rate (`station.link`, e.g. `38400: no answer x3; 4800: OK` - no
noise bytes at 38400 usually means the station itself is set to 4800). "Switch station to 38400 / 4800"
sends `0xFE` to the station, verifies the new rate and asks the station to go back if it does not answer.

Station clock: the status shows its offset against NTP (checked every 10 min). "Set station clock now"
writes the device time. With **station has no backup battery** (`st_no_battery`) the clock is set
automatically after every (re)connect to the station, as soon as NTP time is known.

## Receipt printer (Bluetooth LE)

A 58 mm Bluetooth mini thermal printer prints a receipt for every readout: card number, read time, start,
every punch (`n. code HH:MM:SS` + split), finish, total time and the number of controls, in a big font
(Terminus 16x32, 24 chars per line; cards with more than 40 punches get the 10x20 font for the punch rows).
Web UI → *Receipt printer*: `prn_enabled`, `prn_name` (name prefix or MAC, empty = first `YHK-xxxx` in
range), `prn_flip` (upside down), *Test print* (`POST /api/printer/test`). Status: `printer{}` with the
printer's battery voltage.

- With the printer on, the station reads every card **completely** also in mode `announce` / `off`
  (station in readout mode with handshake); the announce POST still carries just the card number.
- The unit connects when a receipt is due and lets go 60 s after the last one, so the phone app can
  have the printer in between. Receipts wait in a queue of 4.
- Tested printer: **YHK-149B** ("X3", app *QuickPrint*). It is graphics only (ESC/POS text is ignored)
  and needs one `GS v 0` command per dot row over BLE - protocol notes in
  `lib/pibridge_common/src/ble_printer.h`.

## Stored readouts

The last **124 complete readouts** (printer on, or mode `meos`) are kept in the flash partition
`spiffs` (128 slots of 1 KB, up to 163 punches each; no file system) and survive a reboot or a flat
battery. The oldest are overwritten four at a time.

| endpoint | |
|---|---|
| `GET /api/readouts` | JSON array, oldest first: `seq`, `read`, `card`, `kind`, `start`, `finish`, `check`, `punches: [[code, time], ...]` |
| `GET /api/readouts?format=csv` | one line per card: `seq;read;card;kind;start;finish;check;punches;code;time;...` |
| `POST /api/readouts/print` `{"card": n}` | print the newest stored readout of card n again (0 = the last one), marked "DOTISK" |
| `POST /api/readouts/clear` | delete all |

Status `readouts{count, capacity, last_seq}`. Web UI → *Stored readouts* has the download links and the reprint.

## MeOS remote input (ROC / MIP)

Punches from stations in control / start / finish / clear / check mode (autosend) are kept in RAM
(last 3000) and MeOS polls them itself: **Services → Remote input**, URL `http://<device>/mip`
(type MIP) or `http://<device>/roc` (type ROC, `/getpunches.asp` works too). LAN, AP or WireGuard
address all work. MIP marks start / finish / check punches (`<type>`), ROC only sends the code.

- ROC: `GET /roc?unitId=&lastId=N&date=YYYY-MM-DD&time=HH:MM:SS` → `id;code;card;YYYY-MM-DD HH:MM:SS`
  per line; punches from another date or before the zero time are skipped.
- MIP: `GET /mip` with headers `competition`, `lastid`, `pwd` → `<MIPData lastid="N"><p><code/><card/>
  <time/>(tenths since midnight)[<type/>]</p></MIPData>`. With an admin password set, `pwd` must match it.
- Punch id = `boot * 100000 + n`, so ids keep growing over reboots (MeOS remembers the last id).
  Unfetched punches are lost on a reboot - the station keeps them in its backup memory.
- These endpoints need no basic auth (MeOS cannot send it).

The MeOS TCP input (mode `meos`) carries no SIAC battery voltage - its card record has only the card
number and punches; MeOS gets the voltage only when it reads the card itself.

## Wiring

```
XIAO ESP32C6            MAX3232 module (3.3 V)          BSM7-RS232 (own battery)
3V3  ------------------ VCC
GND  ------------------ GND --------------------------- DB9 pin 5
D6 / GPIO16 (TX) ------ TXD (T1IN)    T1OUT ----------- DB9 pin 2 (station RX)
D7 / GPIO17 (RX) ------ RXD (R1OUT)   R1IN  ----------- DB9 pin 3 (station TX)
```

Module labels differ; if the station does not answer, swap TX/RX on the TTL side or use a
null-modem adapter on the DB9 side. Pins and baud rate (auto = 38400, then 4800) are configurable.

**Loopback test without a station:** short DB9 pins 2+3 (or D6+D7). The status then shows
`loopback – converter wiring OK, no station`.

**Battery voltage:** the XIAO charges a LiPo (BAT+/BAT- pads underneath) but has no voltage
sense on board. Add a divider BAT+ – 220k – A0 – 220k – GND (ratio 2.0, ~10 µA). Without it the
UI shows "not measured"; set the battery GPIO to -1 to hide it.

## Wi-Fi

- Up to 5 networks; the strongest visible one wins, unseen (hidden) ones are tried last.
- No network for 30 s (or none configured) → access point `<device id>` (password
  `sportident` by default) with a captive portal at `192.168.4.1`. It stops by itself once the
  device is online and nobody is connected to it for a minute.
- Hold **BOOT** for 2 s → access point for 15 minutes.
- LED: one blip every 3 s = OK, two blips = no Wi-Fi / station / uplink, fast blink = AP on,
  solid flash = card.

## Announce JSON

`POST <url>`, `Content-Type: application/json`, optional `Authorization: Bearer <token>`.
Any 2xx = delivered. No network / 5xx / timeout → retried with backoff (queue of 500 in RAM);
4xx except 408/429 → that event is dropped. `(device, boot, seq)` is unique, use it to ignore
duplicates. `time` is `null` until NTP has synced; `age_s` = seconds between the card and the POST.

```json
{"type":"card", "seq":12, "card":8123456, "kind":"SI8+", "station":1,
 "time":"2026-11-22T14:05:31+01:00", "age_s":0,
 "device":"si-11cbb0", "boot":7, "battery":{"mv":3980,"pct":75}, "rssi":-58, "queued":0}

{"type":"punch", "seq":13, "card":8123456, "station":31, "code":31, "punch_time":"14:05:40", ...}

{"type":"status", "fw":"0.1.0", "uptime_s":3600, "time":"...",
 "sistation":{"state":"ready","code":1,"mode":"readout", ...}, "device":"...", "battery":..., ...}
```

`kind` is `SI5`, `SI6` or `SI8+` (SI8/9/10/11/SIAC/pCard – the detect frame does not tell more).
`battery` is `null` when not measured. `status` is sent every `heartbeat_s` (default 300, 0 = off).

## Build / flash

```
esp32/build.sh                 # compile (arduino-cli from Arduino IDE 2, esp32 core 3.x, ArduinoJson 7)
esp32/build.sh flash           # USB upload (first time), port auto-detected
esp32/build.sh monitor         # serial log
esp32/build.sh ota <ip> [pw]   # upload over Wi-Fi
```

`si_esp32/partitions.csv` gives two 1.9 MB OTA slots (the default scheme is too small).

USB serial console (115200), one command per line: `status`, `config`,
`config {"nets":[{"ssid":"x","pass":"y"}],"mode":"announce","url":"http://..."}`, `station time`,
`station <mode> <code> [beacon]`, `reboot`.

`si_esp32/si_protocol.*` is a port of `pi/si_protocol.py` – keep both in sync.

API: `GET /api/status`, `GET|POST /api/config`, `GET|POST /api/scan`, `POST /api/simulate`
`{"card":123,"code":31?}`, `POST /api/station/time`, `POST /api/station/program`
`{"mode":"control","code":31,"beacon":false}`, `POST /api/station/baud` `{"baud":38400}`, `GET /roc`, `GET /mip`, `POST /api/ap`, `POST /api/reboot`, `POST /update` (multipart firmware).
With an admin password set, everything needs HTTP basic auth (user `admin`).
