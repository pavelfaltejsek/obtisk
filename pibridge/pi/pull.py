"""ObTisk pull protocol v1 client ("passive mode"), see docs/pull-protocol.md.

The device long-polls POST <PULL_URL>/pull and receives announcements, clear commands and
print jobs. Announcements go through the same path as a local POST /api/announce; print jobs
are forwarded to the local printer bridge (tm88_bridge.py, POST /api/print/raw?wait=1).

Pure helpers (announce_timing, pick_display_recent, Cursor) are kept free of I/O for testing.
"""
from __future__ import annotations

import asyncio
import base64
import hashlib
import json
import logging
import random
import time
from collections import deque
from pathlib import Path
from typing import Awaitable, Callable

from aiohttp import ClientError, ClientSession, ClientTimeout

PROTO = 1
SOUND_MAX_AGE_MS = 5000          # older announcements are shown silently
DISPLAY_RECENT = 6
PRINTED_IDS_KEEP = 32
BACKOFF_STEPS = (1, 2, 4, 8, 16, 30)

log = logging.getLogger("pull")


# --- pure helpers ------------------------------------------------------------
def announce_timing(created_ms: int | None, server_time_ms: int | None, seconds: int) -> tuple[float, bool]:
    """-> (seconds left on screen, play sound). 0 seconds = only add to the recent list."""
    if not created_ms or not server_time_ms:
        return float(seconds), True
    age_ms = max(0, server_time_ms - created_ms)
    left = seconds - age_ms / 1000
    return (round(left, 1) if left >= 1 else 0.0), age_ms < SOUND_MAX_AGE_MS


def pick_display_recent(server: dict | None, local: list[dict], current_id: str | None,
                        n: int = DISPLAY_RECENT) -> tuple[list[dict], str]:
    """The last n announcements for /display, newest first, without the one on screen.

    server = last `display` object from /pull (authoritative when present), local = the device's
    own history (newest first). current_id = remote or local id of the announcement on screen.
    """
    if server is not None:                            # skip only what is really on screen here
        items = [i for i in server.get("recent", []) if current_id is None or i.get("id") != current_id]
        return items[:n], "server"
    items = [i for i in local if current_id is None or (i.get("rid") or i.get("id")) != current_id]
    return items[:n], "device"


class Cursor:
    """Delivery cursor: the highest seq the device has taken over (handled, or queued for printing).

    Print completion is not tracked by the cursor but by the ack + the server's lease; after a
    restart the device starts with cursor 0 and the server offers every unacked job again.
    """

    def __init__(self) -> None:
        self.value = 0

    def reset(self) -> None:
        self.value = 0

    def is_new(self, seq: int) -> bool:
        return seq > self.value

    def take(self, seq: int) -> None:
        self.value = max(self.value, seq)

    def advance(self, server_cursor: int) -> int:
        """After a response: the server's cursor may be ahead (noop gaps, fresh start)."""
        self.value = max(self.value, server_cursor)
        return self.value


# --- client ------------------------------------------------------------------
class PullClient:
    def __init__(self, *, base_url: str, token: str, device: str, fw: str, wait: int,
                 state_dir: Path,
                 on_announce: Callable[[dict, str, int | None, int | None], dict],
                 on_clear: Callable[[], None],
                 print_job: Callable[[str, bytes, int], Awaitable[None]] | None,
                 printer_status: Callable[[], Awaitable[dict]] | None) -> None:
        self.base = base_url.rstrip("/")
        self.headers = {"Authorization": f"Bearer {token}"} if token else {}
        self.device, self.fw, self.wait = device, fw, max(0, min(wait, 60))
        self.on_announce, self.on_clear = on_announce, on_clear
        self.print_job, self.printer_status = print_job, printer_status
        self.cursor = Cursor()
        self.display: dict | None = None               # last server `display` object
        self.state: dict = {"state": "starting"}
        self.jobs: asyncio.Queue = asyncio.Queue()
        self.in_progress: set[str] = set()
        self.ids_file = state_dir / "pull_printed.json"
        self.printed: deque = deque(self._load_printed(), maxlen=PRINTED_IDS_KEEP)
        self.last_job = ""
        self.stats = {"pulls": 0, "events": 0, "printed": 0, "failed": 0}

    # -- persistence of printed job ids (no double print after a restart)
    def _load_printed(self) -> list[str]:
        try:
            ids = json.loads(self.ids_file.read_text())
            return [str(i) for i in ids][-PRINTED_IDS_KEEP:]
        except (OSError, ValueError, TypeError):
            return []

    def _save_printed(self) -> None:
        try:
            tmp = self.ids_file.with_suffix(".tmp")
            tmp.write_text(json.dumps(list(self.printed)))
            tmp.replace(self.ids_file)
        except OSError as e:
            log.warning("cannot save printed ids: %s", e)

    def status_json(self) -> dict:
        return {**self.state, "url": self.base, "cursor": self.cursor.value, "queue": self.jobs.qsize(),
                "last_job": self.last_job, **self.stats}

    # -- main loop
    async def run(self) -> None:
        timeout = ClientTimeout(total=None, sock_connect=10)
        async with ClientSession(timeout=timeout, headers=self.headers) as s:
            self.session = s
            printer_task = asyncio.create_task(self._print_worker()) if self.print_job else None
            failures = 0
            try:
                while True:
                    try:
                        delay = await self._pull_once(s)
                        failures = 0
                    except PullAuthError as e:
                        self.state = {"state": "auth error", "error": str(e)}
                        delay = 60
                    except (ClientError, asyncio.TimeoutError, ValueError, KeyError, TypeError) as e:
                        step = BACKOFF_STEPS[min(failures, len(BACKOFF_STEPS) - 1)]
                        failures += 1
                        delay = step * random.uniform(0.8, 1.2)
                        self.state = {"state": "error", "error": str(e) or type(e).__name__,
                                      "since": self.state.get("since") if self.state.get("state") == "error"
                                      else time.strftime("%H:%M:%S")}
                        log.warning("pull failed (%s), retry in %.0f s", self.state["error"], delay)
                    if delay:
                        await asyncio.sleep(delay)
            finally:
                if printer_task:
                    printer_task.cancel()

    async def _pull_once(self, s: ClientSession) -> float:
        status = {"uptime_s": int(time.monotonic()), "queue": self.jobs.qsize() + len(self.in_progress),
                  "last_job": self.last_job}
        if self.printer_status:
            status.update(await self.printer_status())
        else:
            status["printer"] = "none"
        caps = ["announce", "display", "sound"] + (["print"] if self.print_job else [])
        body = {"device": self.device, "fw": self.fw, "proto": PROTO, "cursor": self.cursor.value,
                "caps": caps, "max_bytes": 65536, "inline_max": 65536, "status": status}
        async with s.post(f"{self.base}/pull", params={"wait": str(self.wait)}, json=body,
                          timeout=ClientTimeout(total=self.wait + 10, sock_connect=10)) as r:
            if r.status == 401:
                raise PullAuthError("401 unauthorized - check PULL_TOKEN")
            if r.status == 204:
                self._online()
                return 0
            if r.status != 200:
                raise ClientError(f"HTTP {r.status}: {(await r.text())[:120]}")
            data = await r.json(content_type=None)
        self.stats["pulls"] += 1
        self._online()
        server_cursor = int(data.get("cursor", 0))
        if server_cursor < self.cursor.value:            # server lost its log: start over
            log.warning("server cursor %d < ours %d - fresh start", server_cursor, self.cursor.value)
            self.cursor.reset()
        now_ms = data.get("server_time")
        for ev in data.get("events") or []:
            seq = int(ev["seq"])
            if not self.cursor.is_new(seq):
                continue
            self.stats["events"] += 1
            self._handle(ev, now_ms)
            self.cursor.take(seq)
        if "display" in data and data["display"] is not None:
            self.display = data["display"]
        self.cursor.advance(server_cursor)
        if data.get("more"):
            return 0
        return max(0, int(data.get("next_poll_ms") or 0)) / 1000

    def _online(self) -> None:
        if self.state.get("state") != "online":
            log.info("pull: online (%s)", self.base)
            self.state = {"state": "online", "since": time.strftime("%H:%M:%S")}

    def _handle(self, ev: dict, now_ms: int | None) -> None:
        kind = ev.get("kind")
        if kind == "announce":
            try:
                self.on_announce(dict(ev.get("announce") or {}), str(ev.get("id", "")),
                                 ev.get("created"), now_ms)
            except ValueError as e:
                log.warning("pull: bad announcement %s: %s", ev.get("id"), e)
        elif kind == "clear":
            self.on_clear()
        elif kind == "print" and self.print_job:
            job_id = str(ev.get("id", ""))
            if job_id in self.in_progress:               # re-offered (lease expired) while still queued here
                return
            self.in_progress.add(job_id)
            self.jobs.put_nowait((job_id, ev.get("print") or {}))
        # noop / unknown kind: nothing

    # -- printing
    async def _print_worker(self) -> None:
        while True:
            job_id, p = await self.jobs.get()
            try:
                status, error = await self._print_one(job_id, p)
            except Exception as e:                       # never let the worker die
                log.exception("print job %s", job_id)
                status, error = "failed", str(e)
            self.in_progress.discard(job_id)
            self.last_job = job_id
            self.stats["printed" if status == "printed" else "failed"] += 1
            asyncio.create_task(self._ack(job_id, status, error))

    async def _print_one(self, job_id: str, p: dict) -> tuple[str, str]:
        if job_id in self.printed:
            log.info("job %s already printed - ack only", job_id)
            return "printed", ""
        if p.get("data_b64"):
            try:
                data = base64.b64decode(p["data_b64"], validate=True)
            except ValueError:
                return "rejected", "bad base64"
        else:
            try:
                async with self.session.get(f"{self.base}/jobs/{job_id}/data",
                                            timeout=ClientTimeout(total=120, sock_connect=10)) as r:
                    if r.status != 200:
                        return "failed", f"download HTTP {r.status}"
                    data = await r.read()
            except (ClientError, asyncio.TimeoutError) as e:
                return "failed", f"download: {e}"
        if not data:
            return "rejected", "empty job"
        if p.get("bytes") and int(p["bytes"]) != len(data):
            return "failed", f"download: {len(data)} of {p['bytes']} bytes"
        if p.get("sha256") and hashlib.sha256(data).hexdigest() != str(p["sha256"]).lower():
            return "failed", "download: sha256 mismatch"
        copies = max(1, min(int(p.get("copies") or 1), 20))
        try:
            await self.print_job(job_id, data, copies)
        except PrintRejected as e:
            return "rejected", str(e)
        except (ClientError, OSError, asyncio.TimeoutError) as e:
            return "failed", f"printer: {e}"
        self.printed.append(job_id)
        self._save_printed()
        log.info("pull job %s printed, %d bytes x%d", job_id, len(data), copies)
        return "printed", ""

    async def _ack(self, job_id: str, status: str, error: str) -> None:
        body = {"status": status, "device": self.device}
        if error:
            body["error"] = error
        if self.printer_status:
            body["printer"] = (await self.printer_status()).get("printer", "")
        for attempt in range(5):
            try:
                async with self.session.post(f"{self.base}/jobs/{job_id}/ack", json=body,
                                             timeout=ClientTimeout(total=15)) as r:
                    if r.status < 500 and r.status != 429:
                        return
                    raise ClientError(f"HTTP {r.status}")
            except (ClientError, asyncio.TimeoutError) as e:
                log.warning("ack %s failed (%d/5): %s", job_id, attempt + 1, e)
                await asyncio.sleep(2 ** attempt)
        log.error("ack %s gave up - the server will offer the job again after its lease", job_id)


class PullAuthError(Exception):
    pass


class PrintRejected(Exception):
    """The printer bridge refused the job for good (bad size ...)."""
