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

**Sound:** I2S amp MAX98357A (or PCM5102A DAC), web UI *Display → Sound*: output `I2S`, default pins
BCLK GPIO4, WS/LRC GPIO5, DIN GPIO6, VIN 5 V, GND; volume 0-100. Tones are synthesised on the fly
(`sound.cpp`, tables shared with `pi/announce.py`).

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
(strapping), 43/44 (console). Fonts: `tools/mkfont.py` → `pibridge_s3/lcd_fonts.h` (Terminus from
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

## Not done yet

Web job polling of the Pi bridge, CUPS/AirPrint (not planned).
