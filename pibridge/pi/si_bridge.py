#!/usr/bin/env python3
"""SportIdent -> MeOS TCP input bridge + announcement board.

Reads every SportIdent device found (SI_DEVS globs: a BSM7/8 readout station and/or
SRR radio dongles / autosend control stations), decodes card readouts
(SI5/6/8/9/10/11/SIAC/pCard/tCard) and autosend punches and pushes them to MeOS
"TCP input": MeOS listens, this service connects to it. Radio punches received
twice (two SRR dongles, red + blue channel) are forwarded once.

Announcements (POST /api/announce: punching OK, n-th place, DISQ, rental card,
unknown card, free text) are shown on the LCD and /display and play a sound
through ALSA (aplay; e.g. an I2S amplifier).

Target host/port and on/off are set on the web page (SI_HTTP_PORT, default 8081)
and stored in STATE_DIR/config.json. While forwarding is off the serial port is
released, so ser2net (raw TCP 10001) can use the station instead. Both sides
honour the UUCP lock files in /run/lock.
"""
from __future__ import annotations

import asyncio
import errno
import glob
import html
import json
import logging
import os
import select
import socket
import termios
import threading
import time
from collections import deque
from pathlib import Path

from aiohttp import web

import announce as ann
import si_protocol as si

SI_DEV = os.getenv("SI_DEV", "/dev/sportident")
# every match is read; udev links each station/dongle as /dev/sportident-ttyUSBn (+ /dev/sportident)
SI_DEVS = os.getenv("SI_DEVS", "/dev/sportident-* " + SI_DEV).split()
HTTP_PORT = int(os.getenv("SI_HTTP_PORT", "8081"))
HTTP_TOKEN = os.getenv("HTTP_TOKEN", "")
STATE_DIR = Path(os.getenv("STATE_DIRECTORY", os.getenv("SI_STATE_DIR", "./si-state")))
WEB_DIR = Path(os.getenv("WEB_DIR", str(Path(__file__).with_name("web"))))
LOCK_DIR = Path(os.getenv("SI_LOCK_DIR", "/run/lock"))
RECONNECT_DELAY = 5.0
MAX_PENDING = 5000
SOUND = os.getenv("SOUND", "1") not in ("0", "false", "no", "off")
SOUND_DEVICE = os.getenv("SOUND_DEVICE", "")        # aplay -D, empty = ALSA default
SOUND_VOLUME = int(os.getenv("SOUND_VOLUME", "70"))  # 0..100, baked into the generated WAVs
SOUND_DIR = Path(os.getenv("SOUND_DIR", "/etc/pibridge/sounds"))  # <type>.wav overrides the built-in
DEVICE_NAME = html.escape(os.getenv("DEVICE_NAME", socket.gethostname()))  # home-screen app name
DEDUP_SECONDS = 600                                  # same card+code+time again = radio duplicate

DEFAULT_CONFIG = {"enabled": False, "host": "", "port": 10000, "units_per_second": 10,
                  "rental_cards": ""}
LINK_KEYS = ("enabled", "host", "port", "units_per_second")

log = logging.getLogger("si")


# --- config ----------------------------------------------------------------
def load_config() -> dict:
    try:
        cfg = json.loads((STATE_DIR / "config.json").read_text())
    except (OSError, ValueError):
        cfg = {}
    return {**DEFAULT_CONFIG, **{k: v for k, v in cfg.items() if k in DEFAULT_CONFIG}}


def parse_card_set(text: str) -> list[tuple[int, int]]:
    """'8001, 8005-8010' (commas, spaces or newlines) -> [(8001, 8001), (8005, 8010)]."""
    ranges = []
    for item in text.replace(",", " ").split():
        lo, _, hi = item.partition("-")
        lo_n, hi_n = int(lo), int(hi or lo)
        if lo_n <= 0 or hi_n < lo_n:
            raise ValueError(f"bad card number or range: {item}")
        ranges.append((lo_n, hi_n))
    return ranges


def is_rental(card: int) -> bool:
    try:
        return any(lo <= card <= hi for lo, hi in parse_card_set(State.config.get("rental_cards", "")))
    except ValueError:
        return False


def save_config(cfg: dict) -> None:
    STATE_DIR.mkdir(parents=True, exist_ok=True)
    tmp = STATE_DIR / "config.json.tmp"
    tmp.write_text(json.dumps(cfg, indent=2))
    tmp.replace(STATE_DIR / "config.json")


# --- UUCP lock (same files as ser2net/gensio) ------------------------------
class SerialLock:
    def __init__(self, dev: str):
        st = os.stat(dev)
        self.paths = [LOCK_DIR / f"LCK..{Path(dev).name}",
                      LOCK_DIR / f"LCK.{os.major(st.st_rdev):03d}.{os.minor(st.st_rdev):03d}"]
        self.held = False

    @staticmethod
    def _owner(path: Path) -> int | None:
        try:
            pid = int(path.read_text().strip() or 0)
        except (OSError, ValueError):
            return None
        if pid <= 0:
            return None
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return None
        except PermissionError:
            pass
        return pid

    def acquire(self) -> None:
        for p in self.paths:
            pid = self._owner(p)
            if pid and pid != os.getpid():
                raise OSError(errno.EBUSY, f"station in use by pid {pid} (ser2net client connected?)")
            if p.exists():
                try:
                    p.unlink()                        # stale lock
                except OSError:
                    pass
        content = f"{os.getpid():10d}\n"
        fd = os.open(self.paths[0], os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
        with os.fdopen(fd, "w") as f:
            f.write(content)
        try:
            os.link(self.paths[0], self.paths[1])
        except OSError:
            self.paths[1].write_text(content)
        self.held = True

    def release(self) -> None:
        if self.held:
            for p in self.paths:
                try:
                    p.unlink()
                except OSError:
                    pass
            self.held = False


# --- shared state ----------------------------------------------------------
class State:
    loop: asyncio.AbstractEventLoop
    config: dict = {}
    link: dict = {"state": "off"}
    pending: deque = deque(maxlen=MAX_PENDING)
    history: deque = deque(maxlen=50)
    seq = 0
    wake: asyncio.Event
    readers: dict = {}                               # device -> StationReader
    recent_punches: dict = {}                        # (card, code, time) -> monotonic
    duplicates = 0
    announcement: dict | None = None
    ann_history: deque = deque(maxlen=20)
    ann_seq = 0
    sound: dict = {"enabled": SOUND, "device": SOUND_DEVICE or "default", "error": ""}
    player: "asyncio.subprocess.Process | None" = None


def submit(event: dict) -> None:
    """Called from the station thread through call_soon_threadsafe."""
    if event["type"] == "punch":
        now = time.monotonic()
        key = (event["card"], event["code"], event["time"])
        if len(State.recent_punches) > 2000:
            State.recent_punches = {k: t for k, t in State.recent_punches.items() if now - t < DEDUP_SECONDS}
        seen = State.recent_punches.get(key)
        State.recent_punches[key] = now
        if seen is not None and now - seen < DEDUP_SECONDS:
            State.duplicates += 1
            log.info("duplicate punch card %d at %d (%s) from %s - ignored",
                     event["card"], event["code"], event["time"], event.get("device", "?"))
            return
    State.seq += 1
    event["id"] = State.seq
    event["read_at"] = time.strftime("%H:%M:%S")
    event["sent"] = False
    if event["type"] == "card":
        event["rental"] = is_rental(event["card"])
    State.history.appendleft(event)
    if event.get("rental"):
        play_sound("rental")
    if event.get("record"):
        State.pending.append(event)
    State.wake.set()
    try:
        with open(STATE_DIR / "readouts.jsonl", "a") as f:
            f.write(json.dumps({k: v for k, v in event.items() if k != "record"} |
                               {"date": time.strftime("%Y-%m-%d")}) + "\n")
    except OSError as e:
        log.warning("cannot write backup log: %s", e)


# --- station (blocking, own thread) ----------------------------------------
class CardRemoved(Exception):
    pass


class StationReader(threading.Thread):
    def __init__(self, dev: str, units_per_second: int):
        super().__init__(daemon=True, name=f"station {Path(dev).name}")
        self.dev = dev
        self.status: dict = {"state": "starting"}
        self.units = units_per_second
        self.stop_event = threading.Event()
        self.fd = -1
        self.parser = si.FrameParser()
        self.backlog: list = []

    def set_status(self, replace: bool = False, **kw) -> None:
        def apply():
            if replace:
                self.status = dict(kw)
            else:
                self.status.update(kw)
        State.loop.call_soon_threadsafe(apply)

    # serial I/O
    def open(self) -> None:
        self.fd = os.open(self.dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        a = termios.tcgetattr(self.fd)
        a[0] = 0                                       # iflag: raw
        a[1] = 0                                       # oflag
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        a[3] = 0                                       # lflag
        a[4] = a[5] = termios.B38400
        a[6][termios.VMIN] = 0
        a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        termios.tcflush(self.fd, termios.TCIOFLUSH)

    def close(self) -> None:
        if self.fd >= 0:
            os.close(self.fd)
            self.fd = -1

    def write(self, data: bytes) -> None:
        os.write(self.fd, data)

    def read_frames(self, timeout: float) -> list:
        if self.backlog:
            out, self.backlog = self.backlog, []
            return out
        if select.select([self.fd], [], [], timeout)[0]:
            data = os.read(self.fd, 1024)
            if not data:
                raise OSError(errno.EIO, "serial port closed")
            return self.parser.feed(data)
        return []

    def request(self, cmd: int, data: bytes = b"", timeout: float = 1.5) -> bytes:
        self.write(si.frame(cmd, data))
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            frames = self.read_frames(0.1)
            for i, (c, payload) in enumerate(frames):
                if c == cmd:
                    self.backlog.extend(frames[i + 1:])
                    return payload
                if c == si.CMD_CARD_REMOVED:
                    raise CardRemoved()
        raise TimeoutError(f"no reply to 0x{cmd:02X}")

    # protocol
    def handshake(self) -> dict:
        self.write(bytes([si.WAKEUP]) + si.frame(si.CMD_SET_MS, b"\x4d"))
        end = time.monotonic() + 2
        while time.monotonic() < end:
            if any(c == si.CMD_SET_MS for c, _ in self.read_frames(0.2)):
                break
        else:
            raise TimeoutError("station does not answer (38400 baud, extended protocol?)")
        info = si.parse_system_data(self.request(si.CMD_GET_SYS, b"\x00\x80"))
        warn = []
        if not info["extended"]:
            warn.append("extended protocol is off")
        if info["mode_id"] == 5 and info["autosend"]:
            warn.append("readout station with AUTOSEND - switch autosend off")
        if info["mode_id"] == 5 and not info["handshake"]:
            warn.append("handshake is off")
        if info["mode_id"] != 5 and not info["autosend"]:
            warn.append("autosend is off - punches are not forwarded")
        info["warning"] = "; ".join(warn)
        return info

    def read_blocks(self, cmd: int, blocks) -> bytes:
        out = bytearray()
        for blk in blocks:
            payload = self.request(cmd, bytes([blk]))
            out += payload[3:3 + 128]                   # CN1 CN0 BN + 128 bytes
        return bytes(out)

    def read_card(self, cmd: int) -> si.Card:
        if cmd == si.CMD_SI5_DETECTED:
            payload = self.request(si.CMD_READ_SI5)
            return si.parse_si5(payload[2:2 + 128])
        if cmd == si.CMD_SI6_DETECTED:
            data = bytearray()
            for blk in si.SI6_BLOCKS:
                chunk = self.read_blocks(si.CMD_READ_SI6, [blk])
                data += chunk
                if chunk[124:128] == b"\xee\xee\xee\xee":
                    break
            return si.parse_si6(bytes(data))
        block0 = self.read_blocks(si.CMD_READ_SI9, [0])
        rest = si.si9_blocks(block0)[1:]
        return si.parse_si9(block0 + self.read_blocks(si.CMD_READ_SI9, rest))

    def now_units(self) -> int:
        t = time.localtime()
        return (t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec) * si.UNITS

    def handle(self, cmd: int, payload: bytes) -> None:
        if cmd == si.CMD_PUNCH:
            p = si.parse_punch(payload)
            log.info("punch: card %d at %d, %s", p["card"], p["code"], si.fmt_time(p["time"]))
            ev = {"type": "punch", "card": p["card"], "code": p["code"], "time": si.fmt_time(p["time"]),
                  "device": Path(self.dev).name,
                  "record": si.meos_punch(p["code"], p["card"], p["time"], self.units)}
            if self.status.get("state") == "listening":
                self.set_status(state="ready", mode="autosend (no handshake)", warning="")
            State.loop.call_soon_threadsafe(submit, ev)
            return
        if cmd not in (si.CMD_SI5_DETECTED, si.CMD_SI6_DETECTED, si.CMD_SI9_DETECTED):
            return
        try:
            card = self.read_card(cmd)
        except CardRemoved:
            log.warning("card removed during readout")
            State.loop.call_soon_threadsafe(submit, {"type": "fail", "card": 0, "kind": "",
                                                     "error": "card removed too early - insert again"})
            return
        except (TimeoutError, ValueError, IndexError) as e:
            log.warning("readout failed: %s", e)
            State.loop.call_soon_threadsafe(submit, {"type": "fail", "card": 0, "kind": "",
                                                     "error": f"readout failed ({e}) - insert again"})
            return
        self.write(bytes([si.ACK]))                     # station beeps: read OK
        card.resolve_half_day(self.now_units())
        record = si.meos_card(card, self.units)
        log.info("card %d (%s): %d punches, start %s, finish %s", card.number, card.kind,
                 len(card.punches), si.fmt_time(card.start), si.fmt_time(card.finish))
        ev = {"type": "card", "card": card.number, "kind": card.kind,
              "punches": len(card.punches), "start": si.fmt_time(card.start),
              "finish": si.fmt_time(card.finish), "detail": card.as_dict(), "record": record}
        if record is None:
            ev["error"] = "fewer than 2 punches - MeOS TCP input cannot take it"
        State.loop.call_soon_threadsafe(submit, ev)

    def try_handshake(self) -> dict | None:
        """Station info, or None: then only autosend punches are listened for (SRR dongle)."""
        try:
            info = self.handshake()
        except (TimeoutError, ValueError, IndexError) as e:
            if self.status.get("state") not in ("listening", "ready"):
                log.warning("%s: %s - listening for autosend punches only", self.dev, e)
                self.set_status(replace=True, state="listening", mode="no handshake",
                                warning=f"{e} - listening for autosend / SRR punches only")
            return None
        self.set_status(replace=True, state="ready", error="", **info)
        log.info("%s: station %d ready: %s, extended=%s handshake=%s autosend=%s", self.dev,
                 info["code"], info["mode"], info["extended"], info["handshake"], info["autosend"])
        return info

    def run(self) -> None:
        while not self.stop_event.is_set():
            lock = None
            try:
                lock = SerialLock(self.dev)
                lock.acquire()
                self.open()
                self.set_status(replace=True, state="connecting")
                info = self.try_handshake()
                last_rx = last_try = time.monotonic()
                while not self.stop_event.is_set():
                    frames = self.read_frames(0.5)
                    now = time.monotonic()
                    for cmd, payload in frames:
                        last_rx = now
                        self.handle(cmd, payload)
                    # no handshake yet (SRR dongle that does not answer, station just plugged in):
                    # ask again now and then, but only while the line is quiet
                    if info is None and now - last_try > 30 and now - last_rx > 5:
                        last_try = now
                        info = self.try_handshake()
            except (OSError, TimeoutError, ValueError) as e:
                log.warning("%s: %s", self.dev, e)
                self.set_status(replace=True, state="error", error=str(e))
                self.stop_event.wait(3)
            finally:
                self.close()
                if lock:
                    lock.release()
        self.set_status(replace=True, state="off")


def si_devices() -> list[str]:
    """SportIdent devices present, one path per physical port (symlinks deduplicated)."""
    seen, out = set(), []
    for pattern in SI_DEVS:
        for path in sorted(glob.glob(pattern)):
            real = os.path.realpath(path)
            if real not in seen and os.path.exists(real):
                seen.add(real)
                out.append(path)
    return out


_reconcile_lock = threading.Lock()


def apply_station() -> None:
    """Start / stop one station thread per device according to the config (blocking)."""
    with _reconcile_lock:
        cfg = State.config
        devs = si_devices() if cfg["enabled"] else []
        for dev, r in list(State.readers.items()):
            if dev not in devs or r.units != cfg["units_per_second"] or not r.is_alive():
                r.stop_event.set()
                r.join(timeout=5)
                del State.readers[dev]
                log.info("station thread for %s stopped", dev)
        for dev in devs:
            if dev not in State.readers:
                log.info("station thread for %s started", dev)
                State.readers[dev] = StationReader(dev, cfg["units_per_second"])
                State.readers[dev].start()


async def stations_task() -> None:
    """Pick up plugged / unplugged stations and dongles."""
    loop = asyncio.get_running_loop()
    while True:
        await loop.run_in_executor(None, apply_station)
        await asyncio.sleep(3)


def stations_status() -> tuple[dict, list]:
    """(summary of the main station for the LCD / old clients, all stations)."""
    sts = [{**r.status, "device": dev} for dev, r in sorted(State.readers.items())]
    if not State.config.get("enabled"):
        return {"state": "off"}, sts
    if not sts:
        return {"state": "error", "error": "no SportIdent device found"}, sts
    ready = [s for s in sts if s.get("state") == "ready"]
    main = next((s for s in ready if s.get("mode_id") == 5), None) or (ready or sts)[0]
    return {**main, "count": len(sts), "ready": len(ready)}, sts


# --- announcements ---------------------------------------------------------
def current_announcement() -> dict | None:
    a = State.announcement
    if a and time.time() < a["until"]:
        return {**a, "remaining": round(a["until"] - time.time(), 1)}
    return None


def post_announcement(body: dict) -> dict:
    a = ann.normalize(body)
    State.ann_seq += 1
    a.update(id=State.ann_seq, at=time.strftime("%H:%M:%S"), until=time.time() + a["seconds"],
             headline=ann.headline(a), subline=ann.subline(a))
    if a["card"] is not None and a["type"] != "rental" and is_rental(a["card"]):
        a["rental"] = True                           # results system did not know: remind anyway
    State.announcement = a
    State.ann_history.appendleft(a)
    log.info("announce #%d %s %s card=%s %s", a["id"], a["type"], a["headline"], a["card"], a["name"])
    if a["sound"]:
        play_sound(a["type"])
    return a


def sound_file(kind: str) -> Path:
    custom = SOUND_DIR / f"{kind}.wav"
    return custom if custom.is_file() else STATE_DIR / "sounds" / f"{kind}.wav"


def prepare_sounds() -> None:
    for kind, notes in ann.SOUNDS.items():
        try:
            ann.write_wav(STATE_DIR / "sounds" / f"{kind}.wav", notes, SOUND_VOLUME / 100)
        except OSError as e:
            log.warning("cannot write sound %s: %s", kind, e)


def play_sound(kind: str) -> None:
    if State.sound["enabled"]:
        asyncio.get_running_loop().create_task(_play(kind))


async def _play(kind: str) -> None:
    if State.player and State.player.returncode is None:
        State.player.kill()                          # newer announcement wins
    cmd = ["aplay", "-q"] + (["-D", SOUND_DEVICE] if SOUND_DEVICE else []) + [str(sound_file(kind))]
    try:
        State.player = p = await asyncio.create_subprocess_exec(
            *cmd, stdout=asyncio.subprocess.DEVNULL, stderr=asyncio.subprocess.PIPE)
        _, err = await p.communicate()
    except OSError as e:
        State.sound["error"] = f"aplay: {e}"
        log.warning("sound: %s", State.sound["error"])
        return
    if p.returncode == 0:
        State.sound["error"] = ""
    elif p.returncode > 0:                           # < 0: killed by a newer sound
        State.sound["error"] = err.decode(errors="replace").strip()[-200:] or f"aplay exit {p.returncode}"
        log.warning("sound: %s", State.sound["error"])


# --- MeOS link -------------------------------------------------------------
async def sender() -> None:
    while True:
        cfg = State.config
        if not (cfg["enabled"] and cfg["host"]):
            State.link = {"state": "off" if not cfg["enabled"] else "no target"}
            State.wake.clear()
            await State.wake.wait()
            continue
        target = (cfg["host"], int(cfg["port"]))
        State.link = {"state": "connecting", "target": f"{target[0]}:{target[1]}"}
        try:
            reader, writer = await asyncio.wait_for(asyncio.open_connection(*target), 5)
        except (OSError, asyncio.TimeoutError) as e:
            State.link.update(state="error", error=str(e) or "timeout")
            await wait_or_wake(RECONNECT_DELAY)
            continue
        log.info("connected to MeOS %s:%d", *target)
        State.link = {"state": "connected", "target": f"{target[0]}:{target[1]}", "since": time.strftime("%H:%M:%S")}
        eof = asyncio.create_task(reader.read(1))      # MeOS never sends; this completes on close
        try:
            while State.config is cfg:
                while State.pending:
                    ev = State.pending[0]
                    writer.write(ev["record"])
                    await writer.drain()
                    State.pending.popleft()
                    ev["sent"] = True
                    log.info("sent %s %d to MeOS", ev["type"], ev["card"])
                State.wake.clear()
                waiter = asyncio.create_task(State.wake.wait())
                done, _ = await asyncio.wait({waiter, eof}, return_when=asyncio.FIRST_COMPLETED)
                waiter.cancel()
                if eof in done:
                    raise ConnectionError("MeOS closed the connection")
        except (OSError, ConnectionError) as e:
            log.warning("MeOS link: %s", e)
            State.link.update(state="error", error=str(e))
            await wait_or_wake(RECONNECT_DELAY)
        finally:
            eof.cancel()
            writer.close()


async def wait_or_wake(delay: float) -> None:
    State.wake.clear()
    try:
        await asyncio.wait_for(State.wake.wait(), delay)
    except asyncio.TimeoutError:
        pass


# --- HTTP ------------------------------------------------------------------
CORS = {"Access-Control-Allow-Origin": "*", "Access-Control-Allow-Methods": "GET, POST, OPTIONS",
        "Access-Control-Allow-Headers": "Authorization, Content-Type"}


@web.middleware
async def auth(request: web.Request, handler):
    cors = request.path.startswith("/api/announce")       # results web apps post from the browser
    if request.method == "OPTIONS" and cors:
        return web.Response(status=204, headers=CORS)
    if HTTP_TOKEN and request.path.startswith("/api/"):
        token = request.headers.get("Authorization", "").removeprefix("Bearer ") or request.query.get("token", "")
        if token != HTTP_TOKEN:
            return web.json_response({"ok": False, "error": "unauthorized"}, status=401,
                                     headers=CORS if cors else None)
    resp = await handler(request)
    if cors:
        resp.headers.update(CORS)
    return resp


async def index(_: web.Request) -> web.FileResponse:
    return web.FileResponse(WEB_DIR / "si.html")


async def display(_: web.Request) -> web.Response:
    page = (WEB_DIR / "display.html").read_text().replace("{{NAME}}", DEVICE_NAME)
    return web.Response(text=page, content_type="text/html", headers={"Cache-Control": "no-store"})


async def icon(_: web.Request) -> web.FileResponse:
    return web.FileResponse(WEB_DIR / "icon.png", headers={"Cache-Control": "max-age=86400"})


async def manifest(_: web.Request) -> web.Response:
    return web.json_response({"name": DEVICE_NAME, "short_name": DEVICE_NAME, "start_url": "/display",
                              "scope": "/", "display": "fullscreen", "background_color": "#11151f",
                              "theme_color": "#11151f", "icons": [{"src": "/apple-touch-icon.png",
                                                                   "sizes": "180x180", "type": "image/png"}]},
                             content_type="application/manifest+json")


async def api_status(_: web.Request) -> web.Response:
    hist = [{k: v for k, v in e.items() if k not in ("record", "detail")} for e in State.history]
    station, stations = stations_status()
    return web.json_response({"config": State.config, "station": station, "stations": stations,
                              "link": State.link, "pending": len(State.pending),
                              "device": ", ".join(s["device"] for s in stations) or " ".join(SI_DEVS),
                              "duplicates": State.duplicates, "history": hist,
                              "announce": current_announcement(), "sound": State.sound})


async def request_fields(request: web.Request) -> dict:
    """JSON body, form fields or query string - whatever the caller found easiest."""
    fields = dict(request.query)
    fields.pop("token", None)
    if request.can_read_body:
        if request.content_type == "application/json":
            try:
                body = await request.json()
            except ValueError:
                raise ValueError("invalid JSON") from None
            if not isinstance(body, dict):
                raise ValueError("JSON object expected")
            fields.update(body)
        else:
            fields.update(await request.post())
    return fields


async def api_announce_post(request: web.Request) -> web.Response:
    try:
        a = post_announcement(await request_fields(request))
    except ValueError as e:
        return web.json_response({"ok": False, "error": str(e), "types": list(ann.TYPES)}, status=400)
    return web.json_response({"ok": True, "announcement": a})


async def api_announce_get(_: web.Request) -> web.Response:
    return web.json_response({"current": current_announcement(), "recent": list(State.ann_history),
                              "types": ann.TYPES, "sounds": ann.SOUNDS, "sound": State.sound})


async def api_announce_clear(_: web.Request) -> web.Response:
    State.announcement = None
    if State.player and State.player.returncode is None:
        State.player.kill()
    return web.json_response({"ok": True})


async def api_announce_test_sound(request: web.Request) -> web.Response:
    try:
        kind = (await request_fields(request)).get("type", "ok")
    except ValueError as e:
        return web.json_response({"ok": False, "error": str(e)}, status=400)
    if kind not in ann.SOUNDS:
        return web.json_response({"ok": False, "error": "unknown sound"}, status=400)
    if not State.sound["enabled"]:
        return web.json_response({"ok": False, "error": "sound disabled (SOUND=0)"}, status=409)
    play_sound(kind)
    return web.json_response({"ok": True})


async def api_config(request: web.Request) -> web.Response:
    body = await request.json()
    cfg = dict(State.config)
    try:
        if "enabled" in body:
            cfg["enabled"] = bool(body["enabled"])
        if "host" in body:
            cfg["host"] = str(body["host"]).strip()
        if "port" in body:
            cfg["port"] = int(body["port"])
            if not 1 <= cfg["port"] <= 65535:
                raise ValueError("port out of range")
        if "units_per_second" in body:
            cfg["units_per_second"] = int(body["units_per_second"])
            if cfg["units_per_second"] not in (1, 10):
                raise ValueError("units_per_second must be 1 or 10")
        if "rental_cards" in body:
            ranges = parse_card_set(str(body["rental_cards"]))
            cfg["rental_cards"] = " ".join(f"{lo}" if lo == hi else f"{lo}-{hi}" for lo, hi in ranges)
    except (TypeError, ValueError) as e:
        return web.json_response({"ok": False, "error": str(e)}, status=400)
    save_config(cfg)
    if any(cfg[k] != State.config[k] for k in LINK_KEYS):
        State.config = cfg                              # new object -> sender reconnects
    else:
        State.config.update(cfg)                        # e.g. rental list only: keep the link
    await asyncio.get_running_loop().run_in_executor(None, apply_station)
    State.wake.set()
    log.info("config: %s", cfg)
    return web.json_response({"ok": True, "config": cfg})


async def api_resend(request: web.Request) -> web.Response:
    ev_id = int((await request.json()).get("id", 0))
    for ev in State.history:
        if ev["id"] == ev_id and ev.get("record"):
            if ev not in State.pending:
                ev["sent"] = False
                State.pending.append(ev)
                State.wake.set()
            return web.json_response({"ok": True})
    return web.json_response({"ok": False, "error": "not found"}, status=404)


async def on_startup(app: web.Application) -> None:
    State.loop = asyncio.get_running_loop()
    State.wake = asyncio.Event()
    STATE_DIR.mkdir(parents=True, exist_ok=True)
    State.config = load_config()
    if SOUND:
        await asyncio.get_running_loop().run_in_executor(None, prepare_sounds)
    app["stations"] = asyncio.create_task(stations_task())
    app["sender"] = asyncio.create_task(sender())
    log.info("si-bridge: devs=%s http=:%d sound=%s config=%s", SI_DEVS, HTTP_PORT,
             (SOUND_DEVICE or "default") if SOUND else "off", State.config)


async def on_cleanup(app: web.Application) -> None:
    app["sender"].cancel()
    app["stations"].cancel()
    for r in State.readers.values():
        r.stop_event.set()
    for r in State.readers.values():
        r.join(timeout=3)


def main() -> None:
    logging.basicConfig(level=os.getenv("LOG_LEVEL", "INFO"),
                        format="%(asctime)s %(levelname)s %(message)s")
    app = web.Application(middlewares=[auth])
    app.add_routes([
        web.get("/", index),
        web.get("/api/status", api_status),
        web.post("/api/config", api_config),
        web.post("/api/resend", api_resend),
        web.get("/display", display),
        web.get("/apple-touch-icon.png", icon),
        web.get("/apple-touch-icon-precomposed.png", icon),
        web.get("/manifest.json", manifest),
        web.post("/api/announce", api_announce_post),
        web.get("/api/announce", api_announce_get),
        web.post("/api/announce/clear", api_announce_clear),
        web.post("/api/announce/sound", api_announce_test_sound),
    ])
    app.on_startup.append(on_startup)
    app.on_cleanup.append(on_cleanup)
    web.run_app(app, port=HTTP_PORT, print=None, access_log=None)


if __name__ == "__main__":
    main()
