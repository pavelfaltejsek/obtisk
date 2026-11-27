#!/usr/bin/env python3
"""Mock web job server for local development of the print bridge.

  GET  /api/print/next?printer=ID  -> 204 or {"id", "data"}
  POST /api/print/{id}/ack         -> marks job done
  POST /enqueue                    -> body = plain text (or JSON {"text", "printer"})
  GET  /jobs                       -> list of jobs and their state
"""
import base64
import itertools
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "pi"))
from aiohttp import web  # noqa: E402

from tm88_bridge import render_text  # noqa: E402

PORT = int(os.getenv("MOCK_PORT", "8090"))
jobs: dict[int, dict] = {}
ids = itertools.count(1)


async def next_job(request: web.Request) -> web.Response:
    printer = request.query.get("printer", "")
    for job in jobs.values():
        if job["state"] == "pending" and job["printer"] in ("", printer):
            job["state"] = "sent"
            return web.json_response({"id": job["id"], "data": job["data"]})
    return web.Response(status=204)


async def ack_job(request: web.Request) -> web.Response:
    job = jobs.get(int(request.match_info["id"]))
    if not job:
        return web.json_response({"ok": False}, status=404)
    job["state"], job["acked"] = "printed", time.strftime("%H:%M:%S")
    print(f"ack job {job['id']}: {await request.json()}")
    return web.json_response({"ok": True})


async def enqueue(request: web.Request) -> web.Response:
    if request.content_type == "application/json":
        body = await request.json()
        text, printer = body["text"], body.get("printer", "")
    else:
        text, printer = await request.text(), ""
    job_id = next(ids)
    jobs[job_id] = {"id": job_id, "printer": printer, "state": "pending", "text": text[:40],
                    "data": base64.b64encode(render_text(text)).decode()}
    return web.json_response({"ok": True, "id": job_id})


async def list_jobs(_: web.Request) -> web.Response:
    return web.json_response([{k: v for k, v in j.items() if k != "data"} for j in jobs.values()])


app = web.Application()
app.add_routes([
    web.get("/api/print/next", next_job),
    web.post("/api/print/{id}/ack", ack_job),
    web.post("/enqueue", enqueue),
    web.get("/jobs", list_jobs),
])

if __name__ == "__main__":
    web.run_app(app, port=PORT, print=lambda *_: print(f"mock job server on :{PORT}"))
