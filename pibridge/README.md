# pibridge – Raspberry Pi: TM-T88V + SportIdent

> Part of **ObTisk** – overview of all variants (Pi, ESP32-S3, ESP32-C6), the shared announcement API
> and build/deploy commands: [../README.md](../README.md).

```
pi/                    -> goes to the Pi
  setup.sh             full idempotent setup (sudo bash setup.sh)
  tm88_bridge.py       raw 9100 + web job polling + HTTP UI, one queue
  escpos_preview.py    ESC/POS -> text (mock mode)
  web/index.html       UI on :8080
  tm88.env.example     -> /etc/pibridge/tm88.env
  tm88-bridge.service  systemd
  cups/rastertotm88    CUPS filter: raster -> ESC/POS (GS v 0), trims blank paper, cuts
  cups/tm88v.ppd       PPD for the shared CUPS queue TM88 (72 mm = 512 dots @ 180 dpi)
  ser2net.yaml         SportIdent /dev/sportident -> TCP 10001
  si_bridge.py         SportIdent -> MeOS TCP input (Pi connects to MeOS), web config on :8081
  si_protocol.py       SI extended protocol + card parsing + MeOS records (pure, testable)
  announce.py          announcement types, validation, sound tables + WAV synth (pure, testable)
  web/display.html     full-screen announcement page for a monitor / tablet (:8081/display)
  si-bridge.service    systemd (state in /var/lib/pibridge-si: config.json, readouts.jsonl)
  lcd_status.py        3.2" SPI LCD status screen + button K1 (reads the local :8080/:8081 APIs)
  lcd-status.service   systemd (exits quietly when no LCD framebuffer is present)
mac/
  dev.sh               local run: mock printer (./spool) + mock job server
  mock_server.py       fake web endpoint (/api/print/next, /ack, /enqueue)
  deploy.sh            rsync + setup on the Pi (--quick = just code + restart)
  si_connect.sh        Pi:10001 -> Wine COMn for MeOS (socat)
  meos_tcp_mock.py     fake MeOS TCP input, prints what si-bridge sends
  wg_deploy.sh         WireGuard client config -> Pi, auto-start (config in ~/.config/pibridge/)
```

## Ports on the Pi

| Port  | What |
|-------|------|
| 9100  | raw TM-T88V: ESC/POS passes through, plain UTF-8 text gets PC852 + cut |
| 631   | CUPS, shared queue `TM88` (IPP / AirPrint), prints through the bridge on 127.0.0.1:9100 |
| 8080  | web UI + API (`/api/status`, `/api/print/text`, `/api/print/raw`, `/api/print/test`) |
| 10001 | SportIdent BSM7/8 serial over TCP (ser2net, 38400 8N1) |
| 8081  | SportIdent → MeOS TCP: web config + status (`/api/status`, `/api/config`, `/api/resend`), announcements (`/api/announce`, `/display`) |

## Web job contract

- `GET POLL_URL?printer=<PRINTER_ID>` → `204` nothing / `200 {"id": 123, "data": "<base64 ESC/POS>"}`
- after printing: `POST ACK_URL` (`{id}` substituted) with `{"ok": true, "printer": "tm88-1"}`
- a job the server handed out but never got an ack for should be re-issued after a timeout

## Quick start

```bash
# Mac – develop
./mac/dev.sh                      # UI http://localhost:8080, output in spool/
curl -d 'Ahoj' localhost:8090/enqueue
printf 'Hello\n\n\n\x1dV\x01' | nc -w1 localhost 9100

# Pi – first install, then quick updates
./mac/deploy.sh pi@10.10.10.50
./mac/deploy.sh pi@10.10.10.50 --quick

# MeOS under Wine
brew install socat
./mac/si_connect.sh 10.10.10.50 5   # MeOS -> SportIdent -> COM5
```

## Printing from Mac / Windows (CUPS on the Pi)

The Pi renders everything (PDF, images, text) itself, so clients need no Epson driver.

- **Mac / iPhone:** System Settings → Printers → Add → pick *Epson TM-T88V @ epsonprinter2*
  (AirPrint). In the print dialog choose paper *Roll 80 mm* and *Scale to fit*.
- **Windows 10/11:** Add printer → "The printer that I want isn't listed" → *Select a shared
  printer by name* → `http://<PI>:631/printers/TM88` → driver *Microsoft IPP Class Driver*
  (usually picked automatically).
- **With the Epson driver** (APD on Windows, TM CUPS driver on Mac): Standard TCP/IP port
  `<PI>` 9100, RAW – bypasses CUPS, bytes go straight to the bridge.
- Queue options: `CutMode` (Page/Job/None), `TrimBlank` (removes blank paper above/below).
- CUPS web UI: `http://<PI>:631/` (admin only from the Pi itself).
- The udev rule of `system-config-printer-udev` is masked; a direct `usb://` queue would steal
  the printer from the bridge.

## SportIdent → MeOS TCP input (Pi connects out)

Two ways to get the station into MeOS – only one at a time (UUCP lock in /run/lock):
1. **ser2net / COM port:** MeOS reads the station itself (`mac/si_connect.sh`, port 10001).
2. **MeOS TCP input:** the Pi reads cards and pushes them to MeOS. In MeOS open the TCP input
   on a port (SportIdent page), then on `http://<PI>:8081/` enter MeOS host + port and tick
   *Forward to MeOS*. The MeOS computer must accept incoming TCP on that port (firewall).
   - station: readout mode, extended protocol, handshake on, autosend off (shown on the page)
   - cards: SI5/6/8/9/10/11, SIAC, pCard, tCard; autosend punches (control station) as punches
   - SI5 has 12 h times: resolved against the Pi clock (latest of t / t+12 h not in the future)
   - MeOS ≥ 4 uses tenths of a second, older versions seconds (setting on the page)
   - a card with fewer than 2 punches cannot be sent (MeOS protocol limit), shown as error
   - unsent records are queued while MeOS is unreachable; every readout is also appended to
     `/var/lib/pibridge-si/readouts.jsonl`; *Resend* re-sends a record
   - test without MeOS: `python3 mac/meos_tcp_mock.py 10000` and point the Pi at it
   - rental cards (numbers / ranges on the page) are flagged; the LCD shows VRAŤ ČIP

## SRR radio dongles (several SI devices at once)

si-bridge reads **every** SportIdent device: udev links each CP210x / PL2303 tty as
`/dev/sportident-ttyUSBn` (`/dev/sportident` stays for ser2net), si-bridge globs `SI_DEVS`
(default `/dev/sportident-* /dev/sportident`) every 3 s, one thread per device, hot-plug works.
- SRR USB dongle (SIAC radio punches): autosend 0xD3 frames → MeOS single punches.
  A device that does not answer the handshake is put in *listening* (autosend only) and turns
  *ready* with its first punch; the handshake is retried every 30 s while the line is quiet.
- the same punch (card + code + time) from two dongles (red + blue channel) within 10 min is
  forwarded once; dropped duplicates are counted on the page.
- control stations with autosend off get a warning (punches would not arrive).

## Announcements (LCD + /display + sound)

`POST http://<PI>:8081/api/announce` – JSON, form fields or query string, CORS open, `HTTP_TOKEN` applies.

| type | LCD / display | sound |
|------|---------------|-------|
| `ok` | green **OK**, "ražení OK" | two rising beeps |
| `place` (+ `place`) | gold **7. MÍSTO** | fanfare |
| `disq` | red **DISQ :(** | sad trombone |
| `rental` | blinking **VRAŤ ČIP** | alarm |
| `unknown` | purple **BĚŽ DO IT**, "neznámý čip" | warning siren |
| `text` (+ `text` / `title`) | blue, free text | chime |

Optional fields: `card`, `name`, `club`, `time`, `text`, `title` (big text override), `seconds`,
`sound` (false = silent). Czech aliases work (`misto`, `disk`, `pujceny`, `neznamy`, …).
A card on the rental list gets an extra "VRAŤ PŮJČENÝ ČIP" strip. K1 / *Clear* dismisses.

```bash
curl -d type=place -d place=7 -d card=8123456 -d name='Jan Novák' http://<PI>:8081/api/announce
curl -H 'Content-Type: application/json' -d '{"type":"unknown","card":2001234}' http://<PI>:8081/api/announce
curl -d type=disq http://<PI>:8081/api/announce/sound      # test the speaker only
```

Sound: si-bridge synthesises WAVs at start (`/var/lib/pibridge-si/sounds`) and plays them with
`aplay` (ALSA default device). Own files: `/etc/pibridge/sounds/<type>.wav`. Options in
`/etc/pibridge/si.env`: `SOUND=0`, `SOUND_DEVICE=hw:0`, `SOUND_VOLUME=70`.
Pi Zero has no analog audio – add an I2S amp: `AUDIO=max98357a ./mac/deploy.sh pi@<PI>` (or
`hifiberry-dac` for a PCM5102A), reboot. Wiring: BCLK GPIO18 (pin 12), LRCLK GPIO19 (pin 35),
DIN GPIO21 (pin 40), 5 V + GND; MAX98357A SD pin floating/high = on (L+R mix).
Pin 12 sits under the 26-pin LCD header – check that the LCD clone leaves it unconnected.

## LCD 3.2" (Waveshare 3.2 B clone, 26-pin, ILI9340 + XPT2046)

`LCD=1 ./mac/deploy.sh pi@<PI>` adds to `/boot/firmware/config.txt` (then reboot):
`dtparam=spi=on` + `dtoverlay=fbtft,spi0-0,waveshare32b,dc_pin=22,reset_pin=27,rotate=270,speed=16000000`.
Boot messages show on the LCD until `lcd-status` takes the framebuffer over.

- status screen: LAN / Wi-Fi (SSID, signal, IP) / WireGuard (green = handshake < 3 min) /
  MeOS link / SI station / printer / last card
- after a readout (6 s, alerts 15 s): **OK** green, **VRAŤ ČIP** blinking red (rental card),
  **CHYBA** orange (< 2 punches), **ZNOVU** red (readout failed – insert again)
- announcements (see above) replace the readout screen for their `seconds`
- button **K1 = GPIO23** (active low, the only one wired; K2 is not connected to any GPIO):
  short = status ↔ last readouts / close the readout screen, hold 3 s = resend last card
- other rotation: `rotate=90`; options in `/etc/pibridge/lcd.env` (`LCD_BUTTON_GPIO`,
  `LCD_SI_TOKEN`, `LCD_PRINTER_TOKEN` when HTTP_TOKEN is set)

## Notes

- TM-T88V USB must be in **Printer class** mode (not Vendor-defined), else `/dev/usb/lp0` won't appear.
- Raw 9100 doesn't answer status queries (DLE EOT); drivers that wait for a reply should have bidirectional/SNMP status off.
- ser2net runs at a fixed 38400 baud; MeOS baud switching doesn't propagate over TCP, so keep the station in high-speed mode.
