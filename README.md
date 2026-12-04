# ObTisk – SportIdent readout, receipts and announcements for orienteering events

Small boxes for the finish / readout desk of an orienteering event. They read SportIdent cards
(station or SRR radio dongle), pass them to **MeOS**, print receipts on an **Epson TM-T88V**, and show
**announcements** for competitors (punching OK, 7th place, DISQ, rental card, unknown card → IT) on an
LCD, a tablet and a speaker.

The same job runs on three kinds of hardware with one shared HTTP API:

| variant | hardware | folder | docs |
|---|---|---|---|
| **Raspberry Pi** | Pi Zero 2 W, TM-T88V USB, BSM7/8 + SRR dongles over USB, 3.2" SPI LCD, I2S amp | `pibridge/pi/` | [pibridge/README.md](pibridge/README.md) |
| **ESP32-S3** | N8R8 DevKitC, USB host + hub (printer + SI adapter), SPI LCD, I2S amp, WireGuard | `pibridge/esp32s3/` | [pibridge/esp32s3/README.md](pibridge/esp32s3/README.md) |
| **ESP32-C6** | Seeed XIAO ESP32C6 + MAX3232 → BSM7-RS232, battery, optional BLE receipt printer | `pibridge/esp32/` | [pibridge/esp32/README.md](pibridge/esp32/README.md) |

Units in use:

| name | variant | address |
|---|---|---|
| **ObTisk2** | ESP32-S3 readout unit | `http://obtisk2.local/`, 192.168.25.98 |
| **ObTisk3** | ESP32-C6 readout unit (BSM7-RS232, battery), BLE receipt printer YHK-149B | `http://obtisk3.local/`, 192.168.25.99 |
| **ObTisk4** | ESP32-S3, LCD GMT020-02, MAX98357A (BCLK 15, LRC 16, DIN 17), 18 V Li-ion tool battery on GPIO6 | `http://obtisk4.local/`, 192.168.25.23 |
| epsonprinter2 | Raspberry Pi (printer + SI) | 192.168.25.90, WireGuard 10.10.10.12 |

## What it does

```
 SI card ──► BSM7/8 station ─┐                        ┌──► MeOS (TCP input / remote input ROC, MIP)
 SIAC ─radio─► SRR dongle ───┼──► Pi / S3 / C6 ───────┼──► results server (POST card number)
                             │                        └──► raw TCP 10001 (MeOS reads the station itself)
 results system ── POST /api/announce ──► LCD · /display on a tablet · I2S speaker
 MeOS / any PC ── raw 9100 / CUPS / HTTP ──► TM-T88V receipt printer
```

- **SportIdent**: SI5/6/8/9/10/11, SIAC, pCard, tCard readout; autosend punches from control/start/finish
  stations and **SRR dongles** (a dongle that does not answer the handshake is still listened to;
  radio repeats are dropped). Station mode / code / clock / speed can be programmed from the web UI (ESP).
- **MeOS**: readout pushed to *TCP input*, punches served for *Remote input* (`/roc`, `/mip`, ESP), or
  the station shared as a raw serial port on TCP 10001 (`pibridge/mac/si_connect.sh` for MeOS under Wine).
- **Printing**: raw TCP 9100 (ESC/POS or UTF-8 text → PC852), HTTP print API, CUPS/AirPrint on the Pi.
- **Announcements**: see below – LCD overlay, full-screen tablet page, sound.

## Announcement API (Pi and ESP32-S3)

```
POST http://<device>/api/announce          ESP32-S3: port 80   Pi: port 8081
```

JSON, form fields or query string; CORS is open so a results web app can post from the browser.
Auth: ESP32-S3 Basic `admin:<password>` when an admin password is set; Pi `Authorization: Bearer
<HTTP_TOKEN>` (or `?token=`) when `HTTP_TOKEN` is set.

| field | meaning |
|---|---|
| `type` | `ok` · `place` · `disq` · `rental` · `unknown` · `text` (Czech aliases: `misto`, `disk`, `pujceny`, `neznamy`, …) |
| `place` | number, required for `place` |
| `card` | SI card number |
| `name`, `club`, `time` | competitor, optional |
| `text` | extra line; the message for `type=text` |
| `title` | replaces the big headline (≤ 10 chars fit the LCD) |
| `seconds` | time on screen, default ok 8 · place 12 · disq 15 · rental / unknown 20 |
| `sound` | `true` / `false` |

| type | screen | sound |
|---|---|---|
| `ok` | green **OK** – "ražení OK" | two rising beeps |
| `place` | gold **7. MÍSTO** | fanfare |
| `disq` | red **DISQ :(** | sad trombone |
| `rental` | blinking **VRAŤ ČIP** | alarm |
| `unknown` | purple **BĚŽ DO IT** – "neznámý čip" | siren |
| `text` | blue, free text | chime |

```bash
curl -d type=place -d place=7 -d card=8123456 -d name='Jan Novák' http://obtisk2.local/api/announce
curl -H 'Content-Type: application/json' -d '{"type":"unknown","card":2001234}' http://obtisk2.local/api/announce
curl http://obtisk2.local/api/announce                       # current + last 20 + sound tables
curl -X POST http://obtisk2.local/api/announce/clear
curl -d type=disq http://obtisk2.local/api/announce/sound    # speaker test only
```

Answer: `{"ok": true, "announcement": {...}}`, or `400 {"ok": false, "error": "...", "types": [...]}`.

### Passive mode – the unit pulls from the server

When the results system cannot reach the unit (NAT, phone hotspot), the unit long-polls the server for
announcements **and** print jobs itself: `POST <pull_url>/pull`, ack per print job, the server may also
send the "last 6" list for `/display`. Spec for the server side: [docs/pull-protocol.md](docs/pull-protocol.md),
reference / test server: `pibridge/mac/mock_pull_server.py`.
ESP32-S3: web UI → Announcement → *Pull server*. Pi: `PULL_URL` / `PULL_TOKEN` in `/etc/pibridge/si.env`.

### Tablet display (`/display`)

Full-screen page that mirrors the current announcement, with the clock and the unit name when idle.
Below it the **last 6 announcements** (from the pull server if it sends them, otherwise the unit's own).
Works on old iPads (iOS 12 / Safari 12 – the page sticks to ES2017).
On the iPad: Safari → `http://obtisk2.local/display` → Share → **Add to Home Screen** → it becomes a
full-screen app named after the unit (ObTisk2) with its own icon. Set Auto-Lock to *Never* and tap
*zapnout zvuk* once after start (iOS only plays web audio after a tap).

### Sound

- **ESP32-S3**: I2S amp MAX98357A (or PCM5102A DAC), web UI *Display → Sound*, default BCLK GPIO4,
  WS/LRC GPIO5, DIN GPIO6, VIN 5 V; tones are synthesised on the fly.
- **Pi**: `aplay` on the ALSA default device; I2S amp with `AUDIO=max98357a ./pibridge/mac/deploy.sh …`
  (BCLK GPIO18, LRC GPIO19, DIN GPIO21); own WAVs in `/etc/pibridge/sounds/<type>.wav`.

## Other HTTP endpoints (overview)

| endpoint | Pi | ESP32-S3 | ESP32-C6 |
|---|---|---|---|
| web UI | `:8080` printer, `:8081` SI | `/` | `/` |
| `GET /api/status` | ✓ (both ports) | ✓ | ✓ |
| `POST /api/config` | `:8081` | ✓ | ✓ |
| `POST /api/print/text`, `/raw`, `/test` | `:8080` | ✓ | – |
| raw printer TCP | 9100 | 9100 | – |
| raw SI station TCP | 10001 (ser2net) | 10001 (mode `raw`) | – |
| MeOS remote input `/roc`, `/mip` | – | ✓ | ✓ |
| `/api/station/time`, `/program`, `/baud` | – | ✓ | ✓ |
| `/api/announce`, `/display` | `:8081` | ✓ | – |
| pull from a server (passive mode) | `:8081` (si.env) | ✓ | – |
| firmware update `POST /update` | – | ✓ | ✓ |
| BLE receipt printer for readouts, stored readouts `/api/readouts` | – | – | ✓ |
| crash info: `reset_reason` in status, `/api/coredump`, `/api/coredump.elf` | – | ✓ | – |

## Repository layout

```
pibridge/
  pi/            Raspberry Pi services (Python 3.11+, stdlib + aiohttp), setup.sh, systemd units, web pages
  mac/           deploy / dev tools: deploy.sh, dev.sh (mock printer), mock servers, si_connect.sh, wg_deploy.sh
  esp32/         ESP32-C6 sketch + lib/pibridge_common (shared with S3: SI protocol, station task, ROC/MIP, WireGuard)
  esp32s3/       ESP32-S3 sketch, tools/ (fonts, icon, display page generator, serial log)
  CLAUDE.md      notes for the coding assistant (conventions, hardware facts)
```

Conventions: code, comments, logs and the web UIs in English; LCD and competitor-facing screens in Czech.
Keep `pi/si_protocol.py` and `esp32/lib/pibridge_common/src/si_protocol.cpp` in sync, likewise the
announcement types / sound tables in `pi/announce.py` and `esp32s3/pibridge_s3/{notice,sound}.cpp`.

### Generated files (commit them, regenerate after editing the source)

| generated | source | command |
|---|---|---|
| `esp32s3/pibridge_s3/display_html.h` | `pi/web/display.html` | `pibridge/esp32s3/tools/mkdisplay.sh` |
| `esp32s3/pibridge_s3/icon_png.h`, `pi/web/icon.png` | `esp32s3/tools/mkicon.py` | `python3 pibridge/esp32s3/tools/mkicon.py` (Pillow) |
| `esp32/lib/pibridge_common/src/lcd_fonts.h` (S3 LCD + BLE receipts) | Terminus console fonts | `pibridge/esp32s3/tools/mkfont.py` |

## Build and deploy

```bash
# ESP32-S3 (arduino-cli from Arduino IDE 2, esp32 core 3.3.x, ArduinoJson 7)
pibridge/esp32s3/build.sh                          # compile
pibridge/esp32s3/build.sh ota obtisk2.local [pw]   # over Wi-Fi
pibridge/esp32s3/build.sh flash                    # over the COM (CH343) port

# ESP32-C6
pibridge/esp32/build.sh [flash|ota <ip> [pw]]

# Raspberry Pi
pibridge/mac/deploy.sh pi@<ip>                     # full setup (packages, udev, systemd, CUPS)
pibridge/mac/deploy.sh pi@<ip> --quick             # code + web pages + restart
LCD=1 AUDIO=max98357a pibridge/mac/deploy.sh pi@<ip>   # + LCD / I2S overlays (reboot)

# local development (Mac)
pibridge/mac/dev.sh                                # printer bridge with a mock printer (./spool)
python3 pibridge/mac/meos_tcp_mock.py 10000        # fake MeOS TCP input
```

## Secrets

Never commit keys or tokens – `.gitignore` covers the usual places:

- WireGuard configs live outside the repo (`~/.config/pibridge/` for `mac/wg_deploy.sh`, the device's
  NVS for the ESP, `/etc/wireguard/` on the Pi). The local note `konfigy` (a dumped `wg0.conf`) is ignored.
- Pi runtime config `/etc/pibridge/*.env` (tokens) is created from `pi/tm88.env.example` on the device.
- ESP passwords / tokens are set in the web UI and stored in NVS; `GET /api/config` hides them.
