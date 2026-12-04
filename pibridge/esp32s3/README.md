# pibridge-s3 – ESP32-S3

> Part of **ObTisk** – overview and the shared announcement API: [../../README.md](../../README.md).
> Unit in use: **ObTisk2** (`http://obtisk2.local/`, 192.168.25.98).

The Raspberry Pi bridge on an **ESP32-S3** (N8R8 DevKitC-1 clone / YD-ESP32-S3: CH343 "COM" port +
native "USB" port). The native port is a **USB host**; a hub carries the TM-T88V printer and the
SportIdent USB-serial adapter. Web UI on port 80 (`http://<device>.local/`, default id `pb-xxxxxx`).

| function | port | notes |
|---|---|---|
| TM-T88V raw print | TCP 9100 | like `pi/tm88_bridge.py`: job read whole (PSRAM, 4 MB max, 30 s idle end); plain UTF-8 text → PC852 + feed + cut, ESC/POS untouched |
| print API | HTTP | `POST /api/print/text {"text","big","cut","copies"}`, `/api/print/raw` (body or `{"data":base64}`), `/api/print/test` |
| SportIdent `raw` | TCP 10001 | like ser2net – `mac/si_connect.sh <ip>`; new client replaces the old one |
| SportIdent `meos` / `announce` / `off` | – | same as `esp32/` (C6): full readout to MeOS TCP input / POST JSON with the card number |
| WireGuard | – | wg-quick config pasted in the UI (shared code with `esp32/`) |
| SPI LCD | – | ST7789V (GMT020-02) / ILI9341, screens like `pi/lcd_status.py` (Czech, Terminus fonts); BOOT = next screen, hold 3 s = AP |

## SI station, SRR dongle, MeOS remote input

The station logic is shared with the C6 (`esp32/lib/pibridge_common/src/si_station.*`), the S3 only
supplies the USB-serial port (`station_port.cpp`). So everything from `esp32/README.md` works here too:
station programming (mode / code / beacon), station clock (incl. "no backup battery"), 38400 tries +
station speed switch, and **MeOS remote input** - MeOS polls `http://<device>/mip` or `/roc`.

- **SRR dongle** (or any station with autosend) in the hub: mode `off`, `announce` or `meos`; every
  received punch goes to the ROC / MIP log (and to announce / MeOS TCP if that mode is on).
  A dongle that does not answer the handshake is kept open in state **listening** (autosend punches
  only, handshake retried every 30 s while quiet). The same punch (card + code + time) again within
  10 min is a radio repeat and is dropped (counted as `duplicates`). The dongle must use the extended
  protocol (SI-Config+).
- **Normal control station** over USB + WireGuard: program it as control NN in the web UI, MeOS reads
  its punches through the tunnel (`http://10.10.10.x/mip`).
- In `raw` mode the station task is off (MeOS owns the station through TCP 10001) - no ROC / MIP then.

## Announcements (LCD + /display + I2S sound)

Same API as `pi/si_bridge.py`, so the results system talks to the Pi and the S3 the same way.
Or the other way round – **passive mode** (`pull.cpp`): with a *Pull server* URL set (web UI →
Announcement) the unit long-polls the server for announcements and print jobs
([../../docs/pull-protocol.md](../../docs/pull-protocol.md)).

```
curl -d type=place -d place=7 -d card=8123456 -d name='Jan Novák' http://<device>/api/announce
curl -H 'Content-Type: application/json' -d '{"type":"unknown","card":2001234}' http://<device>/api/announce
```

| type | LCD / display | sound |
|---|---|---|
| `ok` | green **OK** "ražení OK" | two rising beeps |
| `place` + `place` | gold **7. MÍSTO** | fanfare |
| `disq` | red **DISQ :(** | sad trombone |
| `rental` | blinking **VRAŤ ČIP** | alarm |
| `unknown` | purple **BĚŽ DO IT** "neznámý čip" | siren |
| `text` + `text`/`title` | blue, free text | chime |

Optional: `card`, `name`, `club`, `time`, `text`, `title`, `seconds`, `sound`. JSON, form fields or query
string; CORS open; Basic auth `admin:<password>` when an admin password is set. `GET /api/announce`,
`POST /api/announce/clear`, `POST /api/announce/sound type=…` (speaker test). Web UI: *Announcement*
buttons; `/display` = full-screen page for a monitor/tablet (WebAudio, click once to enable sound).
On an iPad (iOS 12+ tested syntax-wise): Safari → `http://<device>.local/display` → Share → *Add to Home
Screen* gives a full-screen app named after `device_id` with its own icon (`tools/mkicon.py`). Set
Auto-Lock to *Never* (iOS 12 web apps cannot keep the screen on); tap *zapnout zvuk* once after start.

### Passive mode (pull server)

Web UI → Announcement → *Pull server*: URL (e.g. `https://server/api/obtisk/v1`), Bearer token, long-poll
time (default 25 s), *print jobs* (off = announcements only), *skip TLS check* (self-signed test servers only).
Empty URL = off. Status row *Pull server*: `off` · `no wifi` · `online` · `error` · `auth error`, events,
printed / failed jobs.

- One long poll `POST <url>/pull` on a kept-alive connection; HTTPS is checked against the root CA
  bundle built into the core. Errors back off 1 → 30 s (±20 %), `401` waits 60 s.
- Print jobs come inline (base64, ≤ 16 kB) or are downloaded from `/jobs/{id}/data` (≤ 4 MB, PSRAM),
  checked against `bytes` / `sha256`, printed like a 9100 job (plain text → PC852 + cut) and acked
  (`printed` / `failed` / `rejected`, up to 6 tries, sent before the next poll; status `pull.last_ack`
  shows the server's answer). Poll, download and ack share one connection – one TLS session only, a second
  one does not fit in internal RAM next to WireGuard. The ids of the last 32 printed jobs are kept in NVS,
  so a job re-offered after a reboot or a lost ack is only acked, not printed twice.
- A late announcement (server `created` vs. `server_time`) gets the rest of its screen time and no
  sound after 5 s; one older than its `seconds` only goes to the history.
- `/display` shows the server's `display.recent` list (last 6) when it sends one, otherwise the unit's own.
- Test against the mock: `python3 pibridge/mac/mock_pull_server.py` (port 8091), URL
  `http://<mac-ip>:8091/api/obtisk/v1`, then
  `curl -d type=place -d place=7 localhost:8091/api/obtisk/v1/devices/ObTisk2/announce` (device id is case-sensitive).

**Sound:** I2S amp MAX98357A (or PCM5102A DAC), web UI *Display → Sound*: output `I2S`, default pins
BCLK GPIO4, WS/LRC GPIO5, DIN GPIO6, VIN 5 V, GND; volume 0-100. Tones are synthesised on the fly
(`sound.cpp`, tables shared with `pi/announce.py`).

## RGB LED (on-board WS2812)

`led.cpp`, web UI *Display → RGB LED*: `led_pin` (DevKitC GPIO48, v1.1 boards GPIO38, -1 = off),
`led_brightness` 0-100 % (default 15, gamma-corrected; at 100 % the LED draws ~50 mA and gets warm),
`led_beep`.

- Start-up: **white** → **orange** (no Wi-Fi) → **yellow** (Wi-Fi, WireGuard enabled but not up) →
  **green** for 2 s (everything up) → off. Each step with a short rising beep on the I2S amp
  (beeps only during start-up, at most 2 min).
- Then it copies the LCD screen colour: announcements (OK green, place gold, DISQ red, rental blinking
  red/white, unknown purple, text blue) and card readouts (OK green, error orange, failed read red).
  The colour logic runs without an LCD too.
- Idle: off; orange / yellow while Wi-Fi / WireGuard are down, green for 2 s when they come back.
- Status `led` (`pin`, `color`, `phase`, `boot_done`).

## Main battery (ADC)

Battery voltage through a resistor divider to an **ADC1** pin (GPIO1-10; ADC2 does not work with Wi-Fi),
at most ~3.1 V on the pin (11 dB attenuation, eFuse-calibrated mV, 16 samples, smoothed).
Web UI *Display → Battery*: pin, then measure the battery with a multimeter, enter the volts and press
*Calibrate* (`POST /api/config {"bat_calibrate": 24.0}` → `bat_ratio` = battery V / pin V).
Optional `bat_empty` / `bat_full` (volts for 0 / 100 %) add a percentage. Status `battery`
(`voltage`, `adc_mv`, `percent`), LCD row *Bat*, uplink heartbeat `battery`.
ObTisk4: 18 V tool battery (Parkside X20V / Makita LXT, Li-ion 5S: `bat_empty` 15.0, `bat_full` 21.0),
10:1 divider on GPIO6, ratio 11.29 (calibrated with a 24.0 V supply: 2125 mV on the pin).

## Hardware notes

- **VBUS:** the native USB port only powers devices with the **USB-OTG** solder jumper closed.
  Never connect the native port to a computer while the board is powered from the COM port then.
  A powered hub is still recommended. Use an OTG adapter (C plug → A socket), not a C–C cable.
- Flash / console go through the **COM (CH343)** port; opening it resets the board (DTR/RTS).
  If esptool fails with "Failed to write to target RAM (Checksum error)" / "format of the received
  message is invalid", the CH343 link corrupts bulk data: plug it straight into the Mac (no hub / dock),
  or flash through the native USB port (USB-Serial/JTAG) with nothing else connected to it.
- **8 host channels only:** every claimed endpoint keeps one (hub 2, printer 2, PL2303 3 = 7, one
  left for enumeration). Unused endpoints (printer bulk IN, USB-serial interrupt IN) are hidden in
  the cached config descriptor before claiming (`usb_hide_unused_endpoints`).
- USB-serial drivers: PL2303 HXN/GT (067b:23a3, tested) and legacy HX, CP210x, CH340/CH341, FTDI,
  CDC-ACM (written after the Linux drivers, untested).

**LCD wiring (defaults):** VCC→3V3, GND, SCL→GPIO12, SDA→GPIO11, CS→GPIO10, DC→GPIO9, RES→GPIO8
(GPIO10-12 are the native FSPI pins). Avoid GPIO35-37 (octal PSRAM), 19/20 (USB), 0/3/45/46
(strapping), 43/44 (console). Fonts: `tools/mkfont.py` → `../esp32/lib/pibridge_common/src/lcd_fonts.h` (Terminus from
Debian console-setup-linux, the same fonts as on the Pi).

## Build / flash

```
esp32s3/build.sh                 # compile (arduino-cli from Arduino IDE 2, esp32 core 3.3.x, ArduinoJson 7)
esp32s3/build.sh flash           # upload over the COM port
esp32s3/build.sh monitor         # serial log
esp32s3/build.sh ota <ip> [pw]   # upload over Wi-Fi
```

Shared code (SI protocol, WireGuard, event queue) is in `esp32/lib/pibridge_common/`.
Serial console (115200): `status`, `config`, `config {json}`, `print <text>`, `reboot`.
`tools/serlog.py <port> <seconds> [--reset] [line]` reads the log / sends one console line.

## Diagnostics

- `GET /api/status` → `boot` (boot counter in NVS), `reset_reason` (`power on`, `software restart` =
  reboot / OTA, `panic (crash)`, `task watchdog`, `interrupt watchdog`, `brownout (power)`, …), `free_heap`.
- `GET /api/coredump` → summary of the last crash from the `coredump` flash partition (the core writes it
  on every panic): task, PC, exception cause / address, backtrace. `present: false` = no crash stored.
- `GET /api/coredump.elf` → the full ELF core dump; decode on the Mac with the build's ELF:
  `esp-coredump info_corefile -c obtisk2.core pibridge/esp32s3/build/pibridge_s3.ino.elf`
  (or `xtensa-esp32s3-elf-addr2line -e <elf> <pc> <backtrace…>` for the summary addresses).
  Decode with the ELF of the firmware that crashed – reflashing changes the addresses.
- `POST /api/coredump/erase` clears it. All of these need the admin password when one is set.

## Not done yet

Web job polling of the Pi bridge, CUPS/AirPrint (not planned).
