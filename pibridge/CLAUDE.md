# pibridge – project context

Raspberry Pi (Pi Zero 2 W / Pi OS trixie (Debian 13, Python 3.13); host epsonprinter2) bridge for:
(**ObTisk2 = ESP32-S3 readout unit, `obtisk2.local` / 192.168.25.98** – OTA: `esp32s3/build.sh ota 192.168.25.98`;
**ObTisk4** = ESP32-S3 192.168.25.23, I2S 15/16/17, 18 V Li-ion 5S tool battery, divider on GPIO6 (`battery.cpp`);
WS2812 LED GPIO48 copies the LCD colour + start-up white/orange/yellow/green with beeps (`led.cpp`);
**ObTisk3** = ESP32-C6 192.168.25.99 (`esp32/build.sh ota 192.168.25.99`), BLE receipt printer YHK-149B).
Git repo root is the parent folder `ObTisk/` (README.md overview + .gitignore there; `konfigy` holds a WireGuard key - ignored).
1. **Epson TM-T88V (USB, Printer class → /dev/tm88)** – `pi/tm88_bridge.py`, one process owns the printer,
   one serialized queue fed by: raw TCP 9100, polling of web job endpoint (GET next → print → POST ack),
   HTTP UI/API on :8080 (`pi/web/index.html`).
   CUPS shared queue `TM88` (IPP/AirPrint) → `pi/cups/rastertotm88` → socket://127.0.0.1:9100 (the bridge).
2. **SportIdent BSM7/8 (USB CP210x 10c4:800a, or RS232 via Prolific PL2303 067b:23a3 → /dev/sportident)** – ser2net raw TCP 10001 at 38400 8N1,
   on Mac connected to MeOS under Wine via `mac/si_connect.sh` (socat → `~/.wine/dosdevices/comN`).
   Alternative: `pi/si_bridge.py` (:8081) reads cards itself and connects to MeOS TCP input
   (15-byte SIOnlinePunch records, see `pi/si_protocol.py`); shares the station with ser2net via UUCP lock.
   Reads all SI devices at once (`/dev/sportident-ttyUSBn`, e.g. BSM + SRR dongles; no-handshake = listen only,
   radio duplicates dropped). Announcements `POST :8081/api/announce` (`pi/announce.py`: ok/place/disq/rental/
   unknown/text) → LCD overlay, `/display` page (WebAudio) and `aplay` sound (I2S amp via `AUDIO=max98357a`).
3. **3.2" SPI LCD (Waveshare 3.2 B clone, fbtft `waveshare32b`, 320x240 RGB565 /dev/fb0)** – `pi/lcd_status.py`
   draws status / readout screens with console PSF fonts (Uni2-Terminus), button K1 = GPIO23 active low
   via python3-libgpiod (K2 not wired). Reads the local :8080 / :8081 APIs only.
   Alternative LCD: 2.0" GMT020-02 (ST7789V, no backlight pin), `LCD=st7789v` in setup.sh,
   DC=GPIO25 RST=GPIO27 CS=CE0, rotate=90 → same 320x240 fb (epsonprinter1).
4. **ESP32-C6 SI bridge (`esp32/`, Seeed XIAO ESP32C6 + MAX3232 → BSM7-RS232, battery)** – Arduino core 3.x
   + ArduinoJson 7, `esp32/build.sh` (bundled arduino-cli). Modes from the web UI: `announce` (POST JSON
   with card number to a URL) / `meos` (full readout → MeOS TCP input). `si_protocol.cpp` ports
   `pi/si_protocol.py` – keep in sync. Up to 5 Wi-Fi networks + fallback AP. Station mode/code/beacon/clock set from the web UI;
   autosend punches served to MeOS remote input (`/roc`, `/mip`, MeOS polls; `punchlog.cpp`). See `esp32/README.md`.
   BLE receipt printer (`ble_printer.cpp` YHK protocol: raster only, one GS v 0 per row; `si_receipt.cpp`
   layout) + readout log in the `spiffs` partition (`readlog.cpp`, raw 1 KB slots) - all in pibridge_common.
   C6 flash is ~96 % full (1.89 of 1.97 MB app slot) - little room for more features.
5. **ESP32-S3 bridge (`esp32s3/`, N8R8 DevKitC clone, native USB = host via hub)** – TM-T88V USB printer
   class → raw TCP 9100 + Pi-compatible print API, SI via USB-serial (PL2303 HXN tested) in raw TCP 10001 /
   meos / announce mode, WireGuard. SRR dongle without handshake = state `listening` (autosend punches only),
   radio repeats dropped. Announcement board `POST /api/announce` (`notice.cpp`, same API as the Pi) → LCD
   overlay, `/display` (`display_html.h` generated from `pi/web/display.html` by `tools/mkdisplay.sh`),
   I2S sound (`sound.cpp`, MAX98357A, config `sound`/`snd_*`). Passive mode `pull.cpp` (long-poll `pull_url`, spec `../docs/pull-protocol.md`,
   mock `mac/mock_pull_server.py`). Crash diagnostics without serial: status `reset_reason`, `GET /api/coredump(.elf)`. Shared code (si_protocol, si_station + station_web + /station.js UI, punchlog ROC/MIP, WireGuard,
   events) in
   `esp32/lib/pibridge_common/`, both build.sh pass it as `--library`. See `esp32s3/README.md`.

6. **Pull protocol (passive mode)** – `docs/pull-protocol.md` (repo root). Pi: `pi/pull.py` (used by si_bridge,
   print jobs → tm88_bridge `POST /api/print/raw?wait=1`), S3: `esp32s3/pibridge_s3/pull.cpp`
   (announce → `notice_post_ex`, print → `printer_print_job`). Test server: `mac/mock_pull_server.py`.
   `/api/announce` GET returns `display_recent` (last 6 for /display, server list wins).

## Conventions
- Conversation in Czech; **all code, comments, log messages and identifiers in English**.
- Python 3.11 + aiohttp from apt on the Pi (no pip on the Pi). Keep stdlib + aiohttp only
  (exception: python3-libgpiod from apt for the LCD button).
- Text on the LCD is Czech (end users at the event); web UI, code and logs in English.
- Czech text on the printer: ESC t 18 (PC852), 42 chars/line font A, 512 dots width (72 mm @ 180 dpi).
- Server-side tickets are rendered as ESC/POS bytes (C# `EscPosBuilder`), Pi just forwards bytes.

## Workflow
- Local dev: `./mac/dev.sh` → mock printer writes `spool/*.bin` + `spool/*.txt` preview,
  mock job server on :8090 (`curl -d 'text' localhost:8090/enqueue`).
- Deploy: `./mac/deploy.sh pi@<ip>` (full setup) or `--quick` (code + web + restart).
- Pi logs: `ssh pi@<ip> journalctl -u tm88-bridge -f`; config `/etc/pibridge/tm88.env`.
