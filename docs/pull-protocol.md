# ObTisk Pull Protocol v1 ("passive mode")

Status: draft v1 · audience: implementer of the **server side** (results system / web app) and of the
ObTisk firmware (ESP32-C3/C6/S3, Pi). Language of this document and of all code: English.
Competitor-facing texts (headline, subline, name) stay Czech.

## 1. Why

The existing *active* API (`POST http://<device>/api/announce`, raw 9100, `POST /api/print/*`)
only works when the sender can reach the device. At events the device usually sits behind NAT,
on a phone hotspot or a different Wi-Fi, so the server cannot reach it.

In **passive mode** the device opens the connection: it long-polls one server endpoint and takes from it

1. **print jobs** – ESC/POS bytes it forwards to the TM-T88V,
2. **announcements** – what to show on its LCD, on its `/display` page and which sound to play,
3. optionally the **display state** – the current announcement plus the **last 6** announcements,
   computed by the server (the device can also compute it itself, see §6).

Active mode stays as it is. Both modes feed the same internal pipeline on the device
(an announcement received by pull behaves exactly like a local `POST /api/announce`).

## 2. Overview

```
 device                                         server
   │  POST /pull {device, cursor, status}  ───────►│  hold up to `wait` s until something is queued
   │◄──────── 200 {cursor, events[], display?}     │
   │  (print event) GET /jobs/{id}/data   ────────►│  application/octet-stream (ESC/POS)
   │  ...writes bytes to the printer...            │
   │  POST /jobs/{id}/ack {status}        ────────►│  job done / failed
   │  POST /pull {cursor: <new>} ...               │  immediately again
```

- One long-poll loop, one TCP/TLS connection kept alive (HTTP/1.1 keep-alive).
- Latency: an event queued on the server reaches the device in well under 1 s while the long poll is open.
- No WebSocket, no MQTT: plain HTTP is the cheapest thing for a tiny ESP32 and passes every proxy.

## 3. Transport, base URL, auth

- Base URL configured on the device, e.g. `https://vysledky.example.cz/api/obtisk/v1`
  (all paths below are relative to it). HTTP is allowed on a LAN / WireGuard.
- Auth: `Authorization: Bearer <device-token>` on every request. One token per device;
  the server derives the device identity from the token (the `device` field is informational / for logs).
  `401` = bad token → device shows "auth error", retries every 60 s.
- All JSON is UTF-8. Timestamps are Unix **milliseconds** (integers). The device has no RTC, so every
  response carries `server_time` and the device works with *ages*, never with absolute wall clock.
- Server must answer `Content-Length` (no chunked encoding needed, but allowed) and keep responses of
  `/pull` **≤ 8 KB** (tiny ESP32 parses them in RAM; see `max_bytes`).

## 4. `POST /pull` – long poll

### Request

```http
POST /pull?wait=25 HTTP/1.1
Authorization: Bearer 9f2c...
Content-Type: application/json
```

```json
{
  "device": "obtisk2",
  "fw": "pibridge-s3 1.4.0",
  "proto": 1,
  "cursor": 1842,
  "caps": ["announce", "print", "display", "sound"],
  "max_bytes": 8192,
  "inline_max": 2048,
  "status": {
    "uptime_s": 5321,
    "rssi": -61,
    "printer": "ok",
    "printer_detail": "",
    "queue": 0,
    "last_job": "j-20261128-0042"
  }
}
```

| field | meaning |
|---|---|
| `wait` (query) | max seconds the server may hold the request. Device default 25. Server may cap it lower (proxies with 30 s timeouts). |
| `cursor` | highest event `seq` the device has **taken over** (handled, or queued for printing); `0` (or missing) = fresh start, see §4.3. Print completion is not part of the cursor – it is the ack (§5.2) |
| `caps` | what the device can do; a device without a printer omits `print`, the server then never sends it print events |
| `max_bytes` | the device will not accept a larger response body |
| `inline_max` | print jobs up to this size may be sent inline (base64) in the event, larger ones only by reference |
| `status.printer` | `ok` · `paper_out` · `paper_near_end` · `cover_open` · `offline` · `none` (no printer attached) · `error` |
| `status.queue` | print jobs received but not printed yet |

The status is a heartbeat: the server shows "device online / last seen / printer state" from it.
A device that has not pulled for 60 s is offline.

### Response

`200` with JSON. Returned **as soon as** there is at least one event newer than `cursor`, otherwise after
`wait` seconds with an empty `events` array.

```json
{
  "proto": 1,
  "server_time": 1764319512345,
  "cursor": 1845,
  "more": false,
  "next_poll_ms": 0,
  "events": [
    { "seq": 1843, "kind": "announce", "id": "a-981", "created": 1764319511900,
      "announce": { "type": "place", "place": 7, "card": 8123456,
                    "name": "Jan Novák", "club": "OK Kamenice", "time": "45:12",
                    "seconds": 12, "sound": true } },
    { "seq": 1844, "kind": "print", "id": "j-20261128-0043", "created": 1764319512001,
      "print": { "bytes": 1873, "sha256": "4be1…", "copies": 1,
                 "data_b64": "G0AbdBI…" } },
    { "seq": 1845, "kind": "print", "id": "j-20261128-0044", "created": 1764319512200,
      "print": { "bytes": 61234, "sha256": "a01f…", "copies": 1 } }
  ],
  "display": {
    "current": "a-981",
    "recent": [
      { "id": "a-981", "at": 1764319511900, "type": "place", "headline": "7. MÍSTO",
        "subline": "gratulujeme!", "card": 8123456, "name": "Jan Novák", "club": "OK Kamenice", "time": "45:12" },
      { "id": "a-980", "at": 1764319490000, "type": "ok", "headline": "OK", "subline": "ražení OK",
        "card": 2004567, "name": "Eva Malá", "club": "", "time": "" }
    ]
  }
}
```

| field | meaning |
|---|---|
| `cursor` | new cursor; the device sends it in the next `/pull` after it has taken over the events |
| `more` | `true` = more events are waiting (response was cut by count / `max_bytes`); device pulls again at once |
| `next_poll_ms` | `0` = pull again immediately (normal long poll). A server that does not implement long polling answers right away and sets e.g. `1000`; the device then sleeps that long. Also used for throttling. |
| `events` | ordered by `seq`, strictly increasing, max 10 per response |
| `display` | optional, see §6 |

Other status codes: `204` = same as 200 with no events (allowed for simple servers), `401` auth, `409`
proto not supported (body `{"error":"…","proto":[1]}`), `429`/`5xx` → backoff (§8).

### 4.1 Sequence numbers and cursor

- The server keeps **one event log per device** (or per channel that the device is assigned to – a
  printer channel and a display channel; routing is the server's business).
- `seq` is a monotonic integer per log. It never goes back. If the server loses its log (restart with
  in-memory store), it must start `seq` higher than before (e.g. seed with `server_time`), otherwise
  the device would ignore new events.
- Device rule: an event with `seq <= cursor` is ignored. A gap in `seq` is fine.
- If the device sends a `cursor` greater than the server's newest `seq` (server was reset), the server
  treats it as `cursor = 0` (§4.3).

### 4.2 Event kinds

| kind | payload | device action |
|---|---|---|
| `announce` | `announce` object = exactly the fields of `POST /api/announce` (`type`, `place`, `card`, `name`, `club`, `time`, `title`, `text`, `seconds`, `sound`) | validate with the same rules (`announce.normalize`), show on LCD + `/display`, play sound |
| `clear` | – | like `POST /api/announce/clear` |
| `print` | `print` object, see §5 | print, then ack |
| `noop` | – | nothing (server may use it to advance the cursor) |

Unknown `kind` → ignore it but advance the cursor (forward compatibility).

**Staleness of announcements.** Age = `server_time - created`. The device:
- plays the sound only if age < 5 s,
- shows the announcement only if age < its `seconds`, and shortens the time on screen by the age,
- otherwise only adds it to its recent list (§6) silently.

So a device that was offline for 3 minutes does not replay 40 fanfares when it comes back.

### 4.3 Fresh start (`cursor = 0`)

The server does **not** replay the whole log. It answers with:
- all **unfinished print jobs** for this device (not acked as `printed`),
- no `announce` events, **but** a `display` object, so the `/display` page and the LCD history are filled at once,
- `cursor` = current newest `seq`.

## 5. Print jobs

### 5.1 Payload

```json
"print": { "bytes": 61234, "sha256": "a01f…", "copies": 1, "data_b64": "…optional…", "title": "Lístek 123 Novák" }
```

- Content is **ready ESC/POS bytes** (server renders tickets with `EscPosBuilder`: ESC t 18 = PC852,
  42 chars/line font A, 512 dots width, including feed + cut). The device does not interpret them.
  Plain UTF-8 text is also accepted (same rule as raw 9100: no ESC/GS byte → PC852 + feed + cut).
- `data_b64` only if `bytes <= inline_max` from the request. Otherwise the device downloads:

```http
GET /jobs/{id}/data
Authorization: Bearer …
→ 200 application/octet-stream, Content-Length: 61234
```

  The device **streams** the body to the printer in chunks (a C3/C6 without PSRAM cannot hold 60 KB).
  `Range` support is optional; if the download breaks, the device acks `failed` with
  `"error":"download"` and the server re-offers the job.
- `sha256` is optional; a device with PSRAM may verify before printing, a streaming device cannot
  (it would already be on paper) and ignores it.
- `copies` > 1 = device sends the bytes N times.
- Max job size 4 MB (same as the active API).

### 5.2 Ack

```http
POST /jobs/{id}/ack
{ "status": "printed", "device": "obtisk2", "printer": "ok" }
```

| status | meaning | server |
|---|---|---|
| `printed` | bytes were written to the printer successfully | job done, never offer again |
| `failed` | could not print (`error`: `paper_out`, `offline`, `download`, `usb`, …) | re-offer after `retry_s` (default 10 s) as a **new event with a new seq, same `id`** |
| `rejected` | job is invalid (too big, bad base64) | job done with error, do not re-offer |

Ack answer `200 {"ok":true}`; ack for an unknown or already finished job also `200` (idempotent).
The device sends pending acks before its next `/pull` on the same connection (while a job is printing it
polls with `wait=1`, so the ack follows the print within ~1–2 s) and tries each ack up to 6× with backoff.
Only a `2xx` answer counts as acked; a `4xx` is logged on the device and not retried.

### 5.3 Exactly-once printing (as far as possible)

Delivery is at-least-once. To avoid a double print:
- **Device** remembers the ids of the last 32 printed jobs (RAM ring, plus NVS on S3) and acks
  `printed` without printing again when the same `id` comes back.
- **Server** gives each job a lease: after it was handed out in `/pull`, it is not offered again for
  `lease_s` = 120 s unless acked `failed`. After the lease expires without an ack it is offered again.
- Jobs are printed in `seq` order, one at a time, by a separate worker. The device keeps pulling while
  a job prints (announcements must not wait for a 2 m long ticket or for paper to be refilled).
- The cursor moves past a print event as soon as the job is queued on the device. **The server must not
  send a handed-out (leased) job again on the next pulls** – only after the lease expired without an ack,
  or `retry_s` after a `failed` ack, each time as a new event (new `seq`, same `id`). Otherwise every
  pull returns at once and the long poll turns into a busy loop.
- After a device restart it pulls with `cursor = 0` and the server offers every unacked job again
  (§4.3); the printed-id memory on the device prevents a second print of a job that was printed but
  whose ack got lost.

### 5.4 Compatibility with the existing printer polling

`pi/tm88_bridge.py` already polls `GET POLL_URL?printer=<id>` → `204` / `200 {"id","data":base64}` and
`POST ACK_URL`. Servers may keep offering that endpoint; new firmware uses `/pull`. Mapping:
legacy `200 {"id","data"}` = one `print` event with `data_b64`.

## 6. Display state – the last 6

`/display` (and the LCD idle screen) show the **current** announcement big and below it the **last 6**
announcements as a compact list (time · headline · card · name). The newest first; the current one is
not repeated in the list.

Two sources, the device uses whichever it has:

1. **Server-computed** (`display` in a `/pull` response) – preferred when present. The server is the
   one who knows the corrected names / clubs / results; it can also put in announcements the device
   never got (posted to another device). The list is authoritative: the device **replaces** its list with
   `display.recent` (max 6 items are used, server should send 6–7 so that after removing `current` 6 remain).
   The server sends `display` on fresh start and whenever the list changed; omitting it = no change.
   `display.current` = id of the announcement the server considers on screen now (or `null`) – informational;
   the device skips only the announcement that is **really** on its screen, so after it expires it
   appears in the list.
2. **Device-computed** – a ring of the last 20 announcements it processed, from both sources (pull and
   local `POST /api/announce`). Used when the server never sends `display` (and in active mode).

Item fields (`display.recent[]`): `id`, `at` (Unix ms; ISO 8601 also accepted), `type`, `headline`, `subline`, `card`, `name`, `club`,
`time`, optional `place`, `text`. `headline`/`subline` follow `announce.py` (`7. MÍSTO`, `ražení OK`, …)
– if the server omits them the device computes them from `type`.

### 6.1 Device local API change

`GET http://<device>/api/announce` (read by `display.html` every 700 ms) gets one more field:

```json
{ "current": {…} , "recent": [ …20… ], "display_recent": [ …6… ], "source": "server" | "device",
  "sounds": {…}, "sound": {…} }
```

`display_recent` = the 6 items to render, already chosen by the rule above (`at` already as local
`HH:MM`), `source` = where they came from. `display.html` renders that list and needs no logic of
its own (ES2017, iOS 12 safe).

## 7. Server-side queueing API (for the results system itself)

How the results app creates events is internal, but a recommended shape (same fields as the device API,
so existing callers just change the URL):

```
POST /devices/{device}/announce      body = /api/announce fields          → event kind announce
POST /devices/{device}/announce/clear                                     → event kind clear
POST /devices/{device}/print         body = raw ESC/POS (octet-stream)
                                     or {"data": base64, "copies": 1, "title": "…"}  → event kind print
GET  /devices                        online state, last seen, printer state, queue, last 6
```

An announcement may be addressed to several devices (finish LCD + tablet unit) – one event per device
log, same `id`.

## 8. Device behaviour summary (firmware)

```
cursor = 0
loop:
  r = POST /pull?wait=25 {cursor, status}          # HTTP timeout = wait + 10 s
  on network error / 5xx / 429: sleep backoff (1,2,4,8,16,30 s, ±20 % jitter), continue
  on 401: show "auth", sleep 60 s, continue
  if r.cursor < cursor: cursor = 0                     # server lost its log
  for e in r.events (ordered): if e.seq > cursor: handle(e); cursor = e.seq
                                                       # print: queue for the print worker
  cursor = max(cursor, r.cursor)
  if r.display: replace display_recent
  if r.more: continue immediately
  sleep r.next_poll_ms
```

- print worker (own task): only writes the bytes to the printer. Download and `POST /jobs/{id}/ack` run in
  the poll task over the same connection (ESP32: one TLS session – a second one does not fit in internal RAM).
- ESP32-S3 config (web UI → Announcement → *Pull server*, or `POST /api/config`): `pull_url`,
  `pull_token`, `pull_wait` (25), `pull_enabled`, `pull_print` (take print jobs), `pull_insecure`. Jobs ≤ 16 KB inline, bigger ones
  downloaded into PSRAM (sha256 checked), printed ids kept in NVS.
- Raspberry Pi (`/etc/pibridge/si.env`): `PULL_ENABLED`, `PULL_URL`, `PULL_TOKEN`, `PULL_WAIT`, `PULL_DEVICE`,
  `PULL_PRINT`; si_bridge pulls and hands print jobs to tm88_bridge (`PRINT_URL`,
  `POST /api/print/raw?wait=1`), printed ids kept in the state dir.
- Wi-Fi power save off while pulling (otherwise +100–300 ms latency).
- TLS: one persistent client per task, server certificate verified against the Mozilla root CA bundle
  built into the ESP32 core (`x509_crt_bundle`, no date check before NTP); `pull_insecure` only for
  self-signed test servers. Pi: system CA store (aiohttp). Reconnect the session only on error.
- Watchdog: no successful pull for 5 min → restart Wi-Fi; LCD shows `SERVER ?`.

## 9. Server checklist

- [ ] per-device event log with monotonic `seq` (persistent, or seeded from time after restart)
- [ ] `POST /pull`: return immediately when events exist, else hold ≤ `wait` s (async wait on a signal, not a busy loop)
- [ ] max 10 events and ≤ `max_bytes` per response, set `more`
- [ ] `cursor = 0` → unfinished print jobs + `display`, no announce replay
- [ ] cursor greater than newest seq → treat as 0
- [ ] `created` and `server_time` in ms on every event / response
- [ ] print: inline ≤ `inline_max`, otherwise `GET /jobs/{id}/data` streaming with `Content-Length`
- [ ] ack: `printed` / `failed` (re-offer after `retry_s`, new seq, same id) / `rejected`; idempotent
- [ ] lease 120 s for handed-out unacked jobs; a leased job is **not** re-sent before the lease expires
- [ ] store device `status` as heartbeat; offline after 60 s
- [ ] `display.recent` (6–7 items, newest first) on fresh start and on change
- [ ] Bearer token per device; never log tokens
- [ ] validate announcements with the same rules as `pibridge/pi/announce.py` (types, aliases, limits:
      name/club 40, time 12, title 20, text 80, seconds 1..300, place 1..9999)

## 10. Example session (curl, for testing the server)

```bash
T='Authorization: Bearer devtoken'
B=https://server/api/obtisk/v1
# device: fresh start
curl -s -H "$T" -H 'Content-Type: application/json' -d '{"device":"obtisk2","proto":1,"cursor":0,"caps":["announce","print","display"],"inline_max":2048}' "$B/pull?wait=25"
# results system: queue an announcement and a ticket
curl -s -H "$T" -d type=place -d place=7 -d card=8123456 -d name='Jan Novák' "$B/devices/obtisk2/announce"
curl -s -H "$T" -H 'Content-Type: application/octet-stream' --data-binary @ticket.bin "$B/devices/obtisk2/print"
# device: the pending long poll returns; download + ack the job
curl -s -H "$T" "$B/jobs/j-20261128-0044/data" -o job.bin
curl -s -H "$T" -H 'Content-Type: application/json' -d '{"status":"printed"}' "$B/jobs/j-20261128-0044/ack"
```

## 11. Reference implementation

`pibridge/mac/mock_pull_server.py` (Python + aiohttp, ~250 lines) implements the whole server side of
this document: per-device log with time-seeded `seq`, long poll, fresh start, `max_bytes` / `more`,
print jobs with lease, ack, re-offer and inline/download, `display` with the last 7, and the
results-system endpoints of §7. Use it as the executable spec and to test units:

```bash
MOCK_TOKEN=devtoken python3 pibridge/mac/mock_pull_server.py          # :8091
# ESP32-S3 web UI: pull URL http://<mac>:8091/api/obtisk/v1, token devtoken
# Pi: PULL_URL=http://<mac>:8091/api/obtisk/v1 PULL_TOKEN=devtoken in /etc/pibridge/si.env
curl -H 'Authorization: Bearer devtoken' -d type=place -d place=3 -d name='Jan Novák' \
     http://localhost:8091/api/obtisk/v1/devices/obtisk2/announce
curl -H 'Authorization: Bearer devtoken' http://localhost:8091/api/obtisk/v1/devices
```
