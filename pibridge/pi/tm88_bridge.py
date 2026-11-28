#!/usr/bin/env python3
"""TM-T88V print bridge.

One process owns the printer; three job sources feed one serialized queue:
  * raw TCP server (default port 9100, JetDirect style)
  * polling of a web job endpoint (GET next job -> print -> POST ack)
  * small HTTP UI + API (default port 8080)

PRINTER_DEV can be a device node (/dev/tm88) or a directory. A directory is
"mock mode" for development: each job is saved as .bin plus a .txt preview.
"""
from __future__ import annotations

import asyncio
import base64
import logging
import os
import select
import threading
import time
from collections import deque
from dataclasses import dataclass, field
from pathlib import Path

from aiohttp import ClientSession, ClientTimeout, web

from escpos_preview import preview

PRINTER_DEV = os.getenv("PRINTER_DEV", "/dev/tm88")
PRINTER_ID = os.getenv("PRINTER_ID", "tm88-1")
RAW_HOST = os.getenv("RAW_HOST", "0.0.0.0")
RAW_PORT = int(os.getenv("RAW_PORT", "9100"))
RAW_IDLE_TIMEOUT = float(os.getenv("RAW_IDLE_TIMEOUT", "30"))
HTTP_PORT = int(os.getenv("HTTP_PORT", "8080"))
HTTP_TOKEN = os.getenv("HTTP_TOKEN", "")          # empty = no auth (LAN only!)
POLL_URL = os.getenv("POLL_URL", "")              # empty = polling disabled
ACK_URL = os.getenv("ACK_URL", "")                # may contain {id}
API_TOKEN = os.getenv("API_TOKEN", "")
POLL_INTERVAL = float(os.getenv("POLL_INTERVAL", "3"))
POLL_TIMEOUT = float(os.getenv("POLL_TIMEOUT", "35"))  # allows long-polling
MAX_JOB_BYTES = int(os.getenv("MAX_JOB_BYTES", str(4 * 1024 * 1024)))
RETRY_DELAY = 5.0
WEB_DIR = Path(os.getenv("WEB_DIR", str(Path(__file__).with_name("web"))))

log = logging.getLogger("tm88")

# --- ESC/POS helpers -------------------------------------------------------
ESC, GS = b"\x1b", b"\x1d"
INIT = ESC + b"@"
CP852 = ESC + b"t" + bytes([18])       # PC852 Latin-2 (Czech)
CUT = GS + b"V" + bytes([66, 0])       # feed + partial cut
DOUBLE = GS + b"!\x11"
NORMAL = GS + b"!\x00"


def render_text(text: str, cut: bool = True, big: bool = False) -> bytes:
    body = text.replace("\r\n", "\n").encode("cp852", errors="replace")
    out = INIT + CP852 + (DOUBLE if big else b"") + body + NORMAL + b"\n\n"
    return out + (CUT if cut else b"")


_TEXT_CTRL = {0x09, 0x0A, 0x0D}


def normalize_raw(data: bytes) -> bytes:
    """Plain text (e.g. `echo ... | nc`, typing into nc) gets init, PC852,
    UTF-8 -> CP852 transcoding, feed and cut. Anything with other control
    bytes (ESC/POS from CUPS or the server) is passed through untouched."""
    if any(b < 0x20 and b not in _TEXT_CTRL for b in data):
        return data
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        return data
    return render_text(text)


TEST_TEXT = (
    "TM-T88V bridge test\n"
    "Příliš žluťoučký kůň úpěl ďábelské ódy\n"
    "PŘÍLIŠ ŽLUŤOUČKÝ KŮŇ ÚPĚL ĎÁBELSKÉ ÓDY\n"
    "123456789012345678901234567890123456789012\n"
)


# --- Printer access --------------------------------------------------------
class PrinterNotReady(Exception):
    pass


class Printer:
    def __init__(self, dev: str):
        self.dev = dev
        self.mock = Path(dev).is_dir()
        self.lock = threading.Lock()
        self.seq = 0

    def write(self, data: bytes, source: str) -> None:
        with self.lock:
            if self.mock:
                self.seq += 1
                stem = Path(self.dev) / f"{time.strftime('%Y%m%d-%H%M%S')}-{self.seq:04d}-{source}"
                stem.with_suffix(".bin").write_bytes(data)
                stem.with_suffix(".txt").write_text(preview(data), encoding="utf-8")
                return
            fd = os.open(self.dev, os.O_WRONLY)
            try:
                view = memoryview(data)
                while view:
                    view = view[os.write(fd, view):]
            finally:
                os.close(fd)

    # usblp quirks: select() often reports readable while read() returns b"",
    # and replies may arrive late (even after the fd was closed and reopened).
    # So: drain until the line has been quiet for a while, poll with short
    # sleeps, ignore empty reads and accept only bytes that look like a
    # DLE EOT reply (bit0=0, bit1=1, bit4=1, bit7=0).
    @staticmethod
    def _drain(fd: int, quiet: float = 0.1, limit: float = 1.0) -> None:
        start = last = time.monotonic()
        while time.monotonic() - start < limit and time.monotonic() - last < quiet:
            if select.select([fd], [], [], 0.02)[0] and os.read(fd, 64):
                last = time.monotonic()
            else:
                time.sleep(0.01)

    @classmethod
    def _query(cls, fd: int, cmd: bytes, timeout: float = 1.0) -> int | None:
        os.write(fd, cmd)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if select.select([fd], [], [], 0.05)[0]:
                for b in os.read(fd, 64):
                    if b & 0x93 == 0x12:
                        return b
            time.sleep(0.01)
        cls._drain(fd)     # a late reply must not be taken for the next query
        return None

    def status(self) -> dict:
        if self.mock:
            return {"online": True, "paper": "ok", "mock": True}
        with self.lock:
            fd = os.open(self.dev, os.O_RDWR)
            try:
                self._drain(fd)
                online = self._query(fd, b"\x10\x04\x01")   # DLE EOT 1
                paper = self._query(fd, b"\x10\x04\x04")    # DLE EOT 4
            finally:
                os.close(fd)
        st: dict = {"online": None, "paper": None}
        if online is not None:
            st["online"] = not (online & 0x08)
        if paper is not None:
            st["paper"] = "end" if paper & 0x60 else "near_end" if paper & 0x0C else "ok"
        return st


# --- Shared state ----------------------------------------------------------
@dataclass
class Job:
    source: str
    data: bytes
    done: asyncio.Future | None = None
    created: float = field(default_factory=time.time)


class State:
    queue: asyncio.Queue
    printer: Printer
    history: deque = deque(maxlen=30)
    last_status: dict = {}
    tasks: list = []
    raw_server: asyncio.AbstractServer | None = None


async def enqueue(source: str, data: bytes, wait: bool = False) -> asyncio.Future | None:
    fut = asyncio.get_running_loop().create_future() if wait else None
    await State.queue.put(Job(source, data, fut))
    log.info("queued %s job, %d bytes (queue=%d)", source, len(data), State.queue.qsize())
    return fut


async def worker() -> None:
    loop = asyncio.get_running_loop()
    while True:
        job: Job = await State.queue.get()
        while True:
            try:
                st = await loop.run_in_executor(None, State.printer.status)
                State.last_status = st
                if st.get("paper") == "end" or st.get("online") is False:
                    raise PrinterNotReady(str(st))
                await loop.run_in_executor(None, State.printer.write, job.data, job.source)
                break
            except (PrinterNotReady, OSError) as e:
                log.warning("printer not ready (%s), retrying in %.0fs", e, RETRY_DELAY)
                State.last_status = {"error": str(e)}
                await asyncio.sleep(RETRY_DELAY)
        State.history.appendleft({
            "time": time.strftime("%H:%M:%S"), "source": job.source,
            "bytes": len(job.data), "wait_s": round(time.time() - job.created, 1),
        })
        log.info("printed %s job, %d bytes", job.source, len(job.data))
        if job.done and not job.done.done():
            job.done.set_result(True)


# --- Raw 9100 --------------------------------------------------------------
async def handle_raw(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
    peer = writer.get_extra_info("peername")
    buf = bytearray()
    try:
        while True:
            try:
                chunk = await asyncio.wait_for(reader.read(65536), RAW_IDLE_TIMEOUT)
            except asyncio.TimeoutError:
                break                      # raw protocol has no end-of-job marker
            if not chunk:
                break
            buf += chunk
            if len(buf) > MAX_JOB_BYTES:
                log.error("raw job from %s exceeds %d bytes, dropped", peer, MAX_JOB_BYTES)
                return
    finally:
        writer.close()
    if buf:
        await enqueue("raw", normalize_raw(bytes(buf)))


# --- Web job polling -------------------------------------------------------
async def poller() -> None:
    if not POLL_URL:
        log.info("web polling disabled (POLL_URL empty)")
        return
    headers = {"Authorization": f"Bearer {API_TOKEN}"} if API_TOKEN else {}
    async with ClientSession(timeout=ClientTimeout(total=POLL_TIMEOUT), headers=headers) as s:
        while True:
            try:
                async with s.get(POLL_URL, params={"printer": PRINTER_ID}) as r:
                    if r.status == 204:
                        await asyncio.sleep(POLL_INTERVAL)
                        continue
                    r.raise_for_status()
                    job = await r.json()
                data = base64.b64decode(job["data"])
                await (await enqueue(f"web-{job['id']}", data, wait=True))
                await ack(s, job["id"])
                # no sleep: fetch the next job right away
            except asyncio.CancelledError:
                raise
            except Exception as e:  # network, HTTP, bad JSON
                log.warning("poll failed: %s", e)
                await asyncio.sleep(POLL_INTERVAL)


async def ack(s: ClientSession, job_id) -> None:
    url = ACK_URL.format(id=job_id)
    for attempt in range(5):
        try:
            async with s.post(url, json={"ok": True, "printer": PRINTER_ID}) as r:
                r.raise_for_status()
                return
        except Exception as e:
            log.warning("ack %s failed (%d/5): %s", job_id, attempt + 1, e)
            await asyncio.sleep(2 ** attempt)
    log.error("ack %s gave up - server may hand out the job again", job_id)


# --- HTTP UI / API ---------------------------------------------------------
@web.middleware
async def auth(request: web.Request, handler):
    if HTTP_TOKEN and request.path.startswith("/api/"):
        token = request.headers.get("Authorization", "").removeprefix("Bearer ") or request.query.get("token", "")
        if token != HTTP_TOKEN:
            return web.json_response({"ok": False, "error": "unauthorized"}, status=401)
    return await handler(request)


async def index(_: web.Request) -> web.FileResponse:
    return web.FileResponse(WEB_DIR / "index.html")


async def api_status(_: web.Request) -> web.Response:
    return web.json_response({
        "printer_id": PRINTER_ID, "device": PRINTER_DEV, "mock": State.printer.mock,
        "queue": State.queue.qsize(), "status": State.last_status,
        "polling": bool(POLL_URL), "history": list(State.history),
    })


async def api_refresh_status(_: web.Request) -> web.Response:
    loop = asyncio.get_running_loop()
    try:
        State.last_status = await loop.run_in_executor(None, State.printer.status)
    except OSError as e:
        State.last_status = {"error": str(e)}
    return web.json_response(State.last_status)


async def api_print_text(request: web.Request) -> web.Response:
    body = await request.json()
    text = str(body.get("text", ""))
    if not text.strip():
        return web.json_response({"ok": False, "error": "empty text"}, status=400)
    copies = max(1, min(int(body.get("copies", 1)), 20))
    data = render_text(text, cut=bool(body.get("cut", True)), big=bool(body.get("big", False)))
    for _ in range(copies):
        await enqueue("http", data)
    return web.json_response({"ok": True, "queued": copies})


async def api_print_raw(request: web.Request) -> web.Response:
    if request.content_type == "application/json":
        data = base64.b64decode((await request.json())["data"])
    else:
        data = await request.read()
    if not data or len(data) > MAX_JOB_BYTES:
        return web.json_response({"ok": False, "error": "bad size"}, status=400)
    if request.query.get("normalize") in ("1", "true"):
        data = normalize_raw(data)                     # plain text -> PC852 + feed + cut, like raw 9100
    source = "http-raw"
    if request.query.get("source"):
        source = request.query["source"][:40]
    done = await enqueue(source, data, wait=request.query.get("wait") in ("1", "true"))
    if done:
        await done                                     # ?wait=1: answer after it is on paper (si_bridge pull)
    return web.json_response({"ok": True, "printed": bool(done)})


async def api_print_test(_: web.Request) -> web.Response:
    await enqueue("test", render_text(TEST_TEXT))
    return web.json_response({"ok": True})


async def on_startup(app: web.Application) -> None:
    State.queue = asyncio.Queue()
    State.printer = Printer(PRINTER_DEV)
    State.raw_server = await asyncio.start_server(handle_raw, RAW_HOST, RAW_PORT)
    State.tasks = [asyncio.create_task(worker()), asyncio.create_task(poller())]
    log.info("printer=%s%s raw=%s:%d http=:%d poll=%s",
             PRINTER_DEV, " (mock)" if State.printer.mock else "",
             RAW_HOST, RAW_PORT, HTTP_PORT, POLL_URL or "-")


async def on_cleanup(app: web.Application) -> None:
    for t in State.tasks:
        t.cancel()
    if State.raw_server:
        State.raw_server.close()


def main() -> None:
    logging.basicConfig(level=os.getenv("LOG_LEVEL", "INFO"),
                        format="%(asctime)s %(levelname)s %(message)s")
    app = web.Application(middlewares=[auth], client_max_size=MAX_JOB_BYTES + 1024)
    app.add_routes([
        web.get("/", index),
        web.get("/api/status", api_status),
        web.post("/api/status/refresh", api_refresh_status),
        web.post("/api/print/text", api_print_text),
        web.post("/api/print/raw", api_print_raw),
        web.post("/api/print/test", api_print_test),
    ])
    app.on_startup.append(on_startup)
    app.on_cleanup.append(on_cleanup)
    web.run_app(app, port=HTTP_PORT, print=None, access_log=None)


if __name__ == "__main__":
    main()
