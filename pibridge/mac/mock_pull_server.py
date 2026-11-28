#!/usr/bin/env python3
"""Mock server for the ObTisk pull protocol v1 (docs/pull-protocol.md).

A small reference implementation for development and for whoever writes the real server:
per-device event log with monotonic seq, long polling, fresh start, print jobs with lease,
ack and re-offer, server-computed `display` (last 6).

  device side (what the ObTisk units call):
    POST /api/obtisk/v1/pull?wait=25          long poll
    GET  /api/obtisk/v1/jobs/{id}/data        ESC/POS bytes
    POST /api/obtisk/v1/jobs/{id}/ack         {"status": "printed" | "failed" | "rejected"}
  results-system side (how events get queued):
    POST /api/obtisk/v1/devices/{device}/announce        /api/announce fields (JSON or form)
    POST /api/obtisk/v1/devices/{device}/announce/clear
    POST /api/obtisk/v1/devices/{device}/print           raw bytes, or plain text (rendered), or
                                                          JSON {"data": base64} / {"text": "..."}
    GET  /api/obtisk/v1/devices                          online state, queues, last 6

Auth: if MOCK_TOKEN is set, every request needs "Authorization: Bearer <MOCK_TOKEN>"; the device
id is taken from the pull body here (a real server derives it from a per-device token).

  python3 mac/mock_pull_server.py            # :8091
  curl -d type=place -d place=7 -d name='Jan Novák' localhost:8091/api/obtisk/v1/devices/obtisk2/announce
  curl -d 'Ahoj z webu' localhost:8091/api/obtisk/v1/devices/obtisk2/print
"""
from __future__ import annotations

import asyncio
import base64
import hashlib
import itertools
import os
import sys
import time
from dataclasses import dataclass, field

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "pi"))
from aiohttp import web  # noqa: E402

import announce as ann  # noqa: E402
from tm88_bridge import render_text  # noqa: E402

PORT = int(os.getenv("MOCK_PORT", "8091"))
TOKEN = os.getenv("MOCK_TOKEN", "")
PREFIX = "/api/obtisk/v1"
MAX_EVENTS = 10
LEASE_S = 120
RETRY_S = 10
RECENT_KEEP = 7
OFFLINE_S = 60

job_ids = itertools.count(1)


def now_ms() -> int:
    return int(time.time() * 1000)


@dataclass
class Job:
    id: str
    data: bytes
    copies: int = 1
    title: str = ""
    state: str = "pending"          # pending | leased | printed | rejected
    leased_until: float = 0.0
    tries: int = 0
    error: str = ""


@dataclass
class Device:
    name: str
    seq: int = field(default_factory=now_ms)          # seeded from time: survives a server restart
    events: list = field(default_factory=list)       # [{seq, kind, id, created, ...}]
    recent: list = field(default_factory=list)       # display items, newest first
    current: str | None = None
    current_until: float = 0.0
    display_rev: int = 0
    sent_rev: int = -1                               # display_rev last sent to the device
    status: dict = field(default_factory=dict)
    last_seen: float = 0.0
    wake: asyncio.Event = field(default_factory=asyncio.Event)

    def add(self, kind: str, ev_id: str, **payload) -> dict:
        self.seq += 1
        ev = {"seq": self.seq, "kind": kind, "id": ev_id, "created": now_ms(), **payload}
        self.events.append(ev)
        del self.events[:-500]                         # keep the log bounded
        self.wake.set()
        return ev


devices: dict[str, Device] = {}
jobs: dict[str, Job] = {}
job_owner: dict[str, str] = {}


def device(name: str) -> Device:
    if name not in devices:
        devices[name] = Device(name)
    return devices[name]


def job_event(d: Device, job: Job, inline_max: int) -> dict:
    p = {"bytes": len(job.data), "sha256": hashlib.sha256(job.data).hexdigest(), "copies": job.copies}
    if job.title:
        p["title"] = job.title
    if len(job.data) <= inline_max:
        p["data_b64"] = base64.b64encode(job.data).decode()
    return p


def display_obj(d: Device) -> dict:
    cur = d.current if time.time() < d.current_until else None
    return {"current": cur, "recent": d.recent[:RECENT_KEEP]}


def offer_expired_leases(d: Device) -> None:
    for jid, owner in job_owner.items():
        j = jobs[jid]
        if owner == d.name and j.state == "leased" and time.time() > j.leased_until:
            j.state = "pending"                      # lease expired without ack: offer again
            d.add("print", jid)


# --- auth --------------------------------------------------------------------
@web.middleware
async def auth(request: web.Request, handler):
    if TOKEN and request.headers.get("Authorization", "") != f"Bearer {TOKEN}":
        return web.json_response({"error": "unauthorized"}, status=401)
    return await handler(request)


# --- device side -------------------------------------------------------------
async def pull(request: web.Request) -> web.Response:
    body = await request.json()
    if int(body.get("proto", 1)) != 1:
        return web.json_response({"error": "unsupported proto", "proto": [1]}, status=409)
    d = device(str(body.get("device") or "unknown"))
    d.status, d.last_seen = body.get("status") or {}, time.time()
    caps = set(body.get("caps") or ["announce", "print", "display"])
    max_bytes, inline_max = int(body.get("max_bytes", 8192)), int(body.get("inline_max", 0))
    cursor = int(body.get("cursor") or 0)
    wait = max(0.0, min(float(request.query.get("wait", "25")), 25.0))
    if cursor > d.seq:
        cursor = 0                                   # device knows a newer log than ours: start over

    if cursor == 0:                                  # fresh start: open jobs + display, no replay
        events = []
        if "print" in caps:
            for jid, owner in job_owner.items():
                j = jobs[jid]
                if owner == d.name and j.state in ("pending", "leased"):
                    d.seq += 1
                    events.append({"seq": d.seq, "kind": "print", "id": jid, "created": now_ms()})
        return respond(d, events, d.seq, False, inline_max, max_bytes, with_display=True)

    deadline = time.monotonic() + wait
    while True:
        offer_expired_leases(d)
        new = [e for e in d.events if e["seq"] > cursor
               and (e["kind"] != "print" or ("print" in caps and jobs[e["id"]].state == "pending"))]
        if new or time.monotonic() >= deadline:
            break
        d.wake.clear()
        try:
            await asyncio.wait_for(d.wake.wait(), deadline - time.monotonic())
        except asyncio.TimeoutError:
            pass
    more = len(new) > MAX_EVENTS
    new = new[:MAX_EVENTS]
    top = new[-1]["seq"] if more else d.seq
    return respond(d, new, top, more, inline_max, max_bytes, with_display=d.sent_rev != d.display_rev)


def respond(d: Device, events: list, cursor: int, more: bool, inline_max: int, max_bytes: int,
            with_display: bool) -> web.Response:
    out = []
    for e in events:
        e = dict(e)
        if e["kind"] == "print":
            j = jobs[e["id"]]
            j.state, j.leased_until, j.tries = "leased", time.time() + LEASE_S, j.tries + 1
            e["print"] = job_event(d, j, inline_max)
        out.append(e)
    resp = {"proto": 1, "server_time": now_ms(), "cursor": cursor, "more": more,
            "next_poll_ms": 0, "events": out}
    if with_display:
        resp["display"] = display_obj(d)
        d.sent_rev = d.display_rev
    body = web.json_response(resp)
    if len(body.body) > max_bytes and len(out) > 1:   # too big: send fewer events
        return respond(d, events[: len(events) // 2], events[len(events) // 2 - 1]["seq"], True,
                       inline_max, max_bytes, with_display)
    return body


async def job_data(request: web.Request) -> web.Response:
    j = jobs.get(request.match_info["id"])
    if not j:
        return web.json_response({"error": "unknown job"}, status=404)
    return web.Response(body=j.data, content_type="application/octet-stream")


async def job_ack(request: web.Request) -> web.Response:
    jid = request.match_info["id"]
    j = jobs.get(jid)
    body = await request.json()
    print(f"ack {jid}: {body}")
    if not j or j.state in ("printed", "rejected"):
        return web.json_response({"ok": True})       # idempotent
    status = body.get("status")
    if status == "printed":
        j.state = "printed"
    elif status == "rejected":
        j.state, j.error = "rejected", str(body.get("error", ""))
    else:
        j.state, j.error = "pending", str(body.get("error", ""))
        d = device(job_owner[jid])
        asyncio.get_running_loop().call_later(RETRY_S, lambda: d.add("print", jid)
                                              if j.state == "pending" else None)
    return web.json_response({"ok": True})


# --- results-system side -----------------------------------------------------
async def fields(request: web.Request) -> dict:
    f = dict(request.query)
    if request.can_read_body:
        f.update(await request.json() if request.content_type == "application/json" else await request.post())
    return f


async def queue_announce(request: web.Request) -> web.Response:
    d = device(request.match_info["device"])
    try:
        a = ann.normalize(await fields(request))
    except ValueError as e:
        return web.json_response({"ok": False, "error": str(e), "types": list(ann.TYPES)}, status=400)
    ev_id = f"a-{d.seq + 1}"
    ev = d.add("announce", ev_id, announce={k: v for k, v in a.items() if v not in (None, "")})
    item = {"id": ev_id, "at": ev["created"], "type": a["type"], "headline": ann.headline(a),
            "subline": ann.subline(a), "card": a["card"], "name": a["name"], "club": a["club"],
            "time": a["time"], "place": a["place"], "text": a["text"]}
    d.recent.insert(0, item)
    del d.recent[RECENT_KEEP:]
    d.current, d.current_until = ev_id, time.time() + a["seconds"]
    d.display_rev += 1
    return web.json_response({"ok": True, "event": ev})


async def queue_clear(request: web.Request) -> web.Response:
    d = device(request.match_info["device"])
    d.current = None
    d.display_rev += 1
    return web.json_response({"ok": True, "event": d.add("clear", f"c-{d.seq + 1}")})


async def queue_print(request: web.Request) -> web.Response:
    d = device(request.match_info["device"])
    title = ""
    if request.content_type == "application/json":
        b = await request.json()
        data = base64.b64decode(b["data"]) if "data" in b else render_text(str(b.get("text", "")))
        copies, title = int(b.get("copies", 1)), str(b.get("title", ""))
    else:
        raw = await request.read()
        data = raw if b"\x1b" in raw or b"\x1d" in raw else render_text(raw.decode("utf-8", "replace"))
        copies = 1
    jid = time.strftime("j-%Y%m%d-") + f"{next(job_ids):04d}"
    jobs[jid] = Job(jid, data, copies, title)
    job_owner[jid] = d.name
    d.add("print", jid)
    return web.json_response({"ok": True, "id": jid, "bytes": len(data)})


async def list_devices(_: web.Request) -> web.Response:
    return web.json_response({
        name: {"online": time.time() - d.last_seen < OFFLINE_S,
               "last_seen_s": round(time.time() - d.last_seen, 1) if d.last_seen else None,
               "status": d.status, "seq": d.seq, "display": display_obj(d),
               "jobs": [{"id": j.id, "state": j.state, "tries": j.tries, "error": j.error, "bytes": len(j.data)}
                        for jid, j in jobs.items() if job_owner[jid] == name]}
        for name, d in devices.items()})


app = web.Application(middlewares=[auth], client_max_size=8 * 1024 * 1024)
app.add_routes([
    web.post(f"{PREFIX}/pull", pull),
    web.get(f"{PREFIX}/jobs/{{id}}/data", job_data),
    web.post(f"{PREFIX}/jobs/{{id}}/ack", job_ack),
    web.post(f"{PREFIX}/devices/{{device}}/announce", queue_announce),
    web.post(f"{PREFIX}/devices/{{device}}/announce/clear", queue_clear),
    web.post(f"{PREFIX}/devices/{{device}}/print", queue_print),
    web.get(f"{PREFIX}/devices", list_devices),
])

if __name__ == "__main__":
    web.run_app(app, port=PORT, print=lambda *_: print(f"mock pull server on :{PORT}{PREFIX}"))
