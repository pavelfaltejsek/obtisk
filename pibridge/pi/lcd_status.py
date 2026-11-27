#!/usr/bin/env python3
"""Status screen for a 3.2" SPI LCD (320x240, fbtft framebuffer) with one button.

Shows network addresses, WireGuard, MeOS link, SportIdent station and printer
state; after each card readout a full-screen OK / VRAT CIP / CHYBA / ZNOVU, and
announcements posted to si-bridge (n. MISTO, DISQ, BEZ DO IT, ...).
Data comes from the local HTTP APIs of si-bridge (:8081) and tm88-bridge (:8080).

Button K1 (GPIO23, active low): short press = next screen / close readout or
announcement screen, hold 3 s = resend the last card to MeOS.

Draws straight into /dev/fb0 (RGB565) with the console's PSF fonts, so it needs
nothing beyond the stdlib (+ python3-libgpiod from apt for the button).
"""
from __future__ import annotations

import gzip
import json
import logging
import math
import os
import signal
import socket
import struct
import subprocess
import threading
import time
import urllib.request
from datetime import timedelta
from pathlib import Path

FB_DEV = os.getenv("LCD_FB", "")                            # empty = find the SPI LCD
FONT_DIR = Path(os.getenv("LCD_FONT_DIR", "/usr/share/consolefonts"))
BUTTON_CHIP = os.getenv("LCD_BUTTON_CHIP", "/dev/gpiochip0")
BUTTON_GPIO = int(os.getenv("LCD_BUTTON_GPIO", "23"))       # -1 = no button
PRINTER_URL = os.getenv("LCD_PRINTER_URL", "http://127.0.0.1:8080")
SI_URL = os.getenv("LCD_SI_URL", "http://127.0.0.1:8081")
PRINTER_TOKEN = os.getenv("LCD_PRINTER_TOKEN", "")
SI_TOKEN = os.getenv("LCD_SI_TOKEN", "")
WG_IFACE = os.getenv("LCD_WG_IFACE", "wg0")
EVENT_SECONDS = 6
ALERT_SECONDS = 15          # rental card / failed readout stay longer
LONG_PRESS = 3.0

log = logging.getLogger("lcd")


def rgb(r: int, g: int, b: int) -> int:
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


BLACK, WHITE = rgb(0, 0, 0), rgb(255, 255, 255)
GRAY, DIM = rgb(120, 120, 120), rgb(170, 170, 170)
GREEN, DARK_GREEN = rgb(40, 200, 40), rgb(0, 120, 0)
ORANGE, DARK_ORANGE = rgb(255, 160, 0), rgb(200, 100, 0)
RED, DARK_RED = rgb(230, 30, 30), rgb(170, 0, 0)
BLUE, HEADER = rgb(30, 90, 200), rgb(30, 40, 70)
GOLD, PURPLE = rgb(240, 190, 20), rgb(110, 40, 160)
STATE_COLOR = {"ok": GREEN, "warn": ORANGE, "err": RED, "off": GRAY}


# --- fonts -----------------------------------------------------------------
class Font:
    """PSF1/PSF2 console font with its unicode table, optionally scaled."""

    def __init__(self, name: str, scale: int = 1):
        raw = gzip.decompress((FONT_DIR / f"{name}.psf.gz").read_bytes())
        self.map: dict[str, int] = {}
        if raw[:4] == b"\x72\xb5\x4a\x86":                      # PSF2
            hsize, flags, count, size, h, w = struct.unpack_from("<6I", raw, 8)
            self.glyphs = raw[hsize:hsize + count * size]
            if flags & 1:
                self._psf2_table(raw[hsize + count * size:])
        elif raw[:2] == b"\x36\x04":                            # PSF1
            mode, size = raw[2], raw[3]
            count, h, w = (512 if mode & 1 else 256), size, 8
            self.glyphs = raw[4:4 + count * size]
            if mode & 2:
                self._psf1_table(raw[4 + count * size:])
        else:
            raise ValueError(f"{name}: not a PSF font")
        self.size, self.gw, self.gh, self.scale = size, w, h, scale
        self.w, self.h = w * scale, h * scale
        self.cache: dict = {}

    def _psf2_table(self, table: bytes) -> None:
        for idx, entry in enumerate(table.split(b"\xff")):
            for ch in entry.split(b"\xfe")[0].decode("utf-8", "ignore"):
                self.map.setdefault(ch, idx)

    def _psf1_table(self, table: bytes) -> None:
        idx = 0
        seq = False
        for (u,) in struct.iter_unpack("<H", table[:len(table) & ~1]):
            if u == 0xFFFF:
                idx, seq = idx + 1, False
            elif u == 0xFFFE:
                seq = True
            elif not seq:
                self.map.setdefault(chr(u), idx)

    def rows(self, ch: str, fg: int, bg: int) -> list[bytes]:
        key = (ch, fg, bg)
        if key not in self.cache:
            idx = self.map.get(ch, self.map.get("?", 0))
            g = self.glyphs[idx * self.size:(idx + 1) * self.size]
            bpr = (self.gw + 7) // 8
            fb, bb = struct.pack("<H", fg) * self.scale, struct.pack("<H", bg) * self.scale
            out = []
            for r in range(self.gh):
                bits = int.from_bytes(g[r * bpr:(r + 1) * bpr], "big")
                top = bpr * 8 - 1
                row = b"".join(fb if bits >> (top - c) & 1 else bb for c in range(self.gw))
                out.extend([row] * self.scale)
            self.cache[key] = out
        return self.cache[key]


# --- drawing ---------------------------------------------------------------
class Canvas:
    def __init__(self, w: int, h: int):
        self.w, self.h = w, h
        self.buf = bytearray(w * h * 2)

    def fill(self, x: int, y: int, w: int, h: int, color: int) -> None:
        x, y = max(x, 0), max(y, 0)
        w, h = min(w, self.w - x), min(h, self.h - y)
        if w <= 0 or h <= 0:
            return
        row = struct.pack("<H", color) * w
        for yy in range(y, y + h):
            o = (yy * self.w + x) * 2
            self.buf[o:o + w * 2] = row

    def text(self, x: int, y: int, s: str, font: Font, fg: int, bg: int) -> int:
        for ch in s:
            if x + font.w > self.w:
                break
            if y + font.h <= self.h:
                for i, r in enumerate(font.rows(ch, fg, bg)):
                    o = ((y + i) * self.w + x) * 2
                    self.buf[o:o + len(r)] = r
            x += font.w
        return x

    def ctext(self, y: int, s: str, font: Font, fg: int, bg: int) -> None:
        s = s[:self.w // font.w]
        self.text((self.w - len(s) * font.w) // 2, y, s, font, fg, bg)

    def dot(self, cx: int, cy: int, r: int, color: int) -> None:
        for dy in range(-r, r + 1):
            dx = int(math.sqrt(r * r - dy * dy) + 0.5)
            self.fill(cx - dx, cy + dy, 2 * dx + 1, 1, color)


class Framebuffer:
    def __init__(self, dev: str):
        name = Path(dev).name
        sysfs = Path("/sys/class/graphics") / name
        self.w, self.h = (int(v) for v in (sysfs / "virtual_size").read_text().split(","))
        bpp = int((sysfs / "bits_per_pixel").read_text())
        if bpp != 16:
            raise RuntimeError(f"{dev}: {bpp} bpp, only RGB565 supported")
        stride_file = sysfs / "stride"
        self.stride = int(stride_file.read_text()) if stride_file.exists() else self.w * 2
        self.fd = os.open(dev, os.O_RDWR)
        self.last = b""

    def show(self, c: Canvas) -> None:
        data = bytes(c.buf)
        if data == self.last:
            return
        if self.stride == c.w * 2:
            os.pwrite(self.fd, data, 0)
        else:
            for y in range(c.h):
                os.pwrite(self.fd, data[y * c.w * 2:(y + 1) * c.w * 2], y * self.stride)
        self.last = data


# --- data sources ----------------------------------------------------------
def http_json(url: str, token: str = "", body: dict | None = None, timeout: float = 2) -> dict:
    req = urllib.request.Request(url, data=json.dumps(body).encode() if body is not None else None)
    if body is not None:
        req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.load(r)


def run(*cmd: str) -> str:
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=5).stdout
    except (OSError, subprocess.SubprocessError):
        return ""


def network_info() -> dict:
    info: dict = {"ip": {}}
    try:
        for a in json.loads(run("ip", "-j", "-4", "addr") or "[]"):
            ips = [i["local"] for i in a.get("addr_info", []) if i.get("family") == "inet"]
            if a.get("ifname") != "lo" and ips:
                info["ip"][a["ifname"]] = ips[0]
    except ValueError:
        pass
    for line in run("nmcli", "-t", "-f", "IN-USE,SSID,SIGNAL", "dev", "wifi", "list", "--rescan", "no").splitlines():
        if line.startswith("*:"):
            ssid, _, signal_ = line[2:].rpartition(":")
            info["ssid"], info["signal"] = ssid.replace("\\:", ":"), signal_
            break
    hs = run("wg", "show", WG_IFACE, "latest-handshakes")
    stamps = [int(p.split()[-1]) for p in hs.splitlines() if p.split()[-1:] and p.split()[-1].isdigit()]
    info["wg_handshake"] = max(stamps) if stamps else None
    info["wg_known"] = bool(hs)
    return info


class Collector(threading.Thread):
    """Polls the local services in the background; the UI reads snapshots."""

    def __init__(self):
        super().__init__(daemon=True, name="collector")
        self.lock = threading.Lock()
        self.changed = threading.Event()
        self.si: dict | None = None
        self.printer: dict | None = None
        self.net: dict = {"ip": {}}

    def run(self) -> None:
        tick = 0
        while True:
            si = self._get(SI_URL + "/api/status", SI_TOKEN)
            unknown = self.printer is None or not self.printer.get("status")
            if tick % 120 == 0 or (unknown and tick % 10 == 0):  # ask the printer itself once a minute
                self._get(PRINTER_URL + "/api/status/refresh", PRINTER_TOKEN, post=True)
            printer = self._get(PRINTER_URL + "/api/status", PRINTER_TOKEN) if tick % 4 == 0 else self.printer
            net = network_info() if tick % 10 == 0 else self.net
            with self.lock:
                self.si, self.printer, self.net = si, printer, net
            self.changed.set()
            tick += 1
            time.sleep(0.5)

    @staticmethod
    def _get(url: str, token: str, post: bool = False) -> dict | None:
        try:
            return http_json(url, token, {} if post else None, timeout=5 if post else 2)
        except (OSError, ValueError):
            return None

    def snapshot(self) -> tuple[dict | None, dict | None, dict]:
        with self.lock:
            return self.si, self.printer, self.net


# --- button ----------------------------------------------------------------
class Button:
    """K1 on a GPIO, active low. poll() -> 'short' | 'long' | None."""

    def __init__(self, chip: str, gpio: int):
        self.req = None
        self.gpio = gpio
        self.pressed_at: float | None = None
        self.long_fired = False
        if gpio < 0:
            return
        try:
            import gpiod
            from gpiod.line import Bias, Direction, Edge, Value
            self.inactive = Value.INACTIVE
            self.req = gpiod.request_lines(chip, consumer="lcd-status", config={
                gpio: gpiod.LineSettings(direction=Direction.INPUT, bias=Bias.PULL_UP,
                                         edge_detection=Edge.BOTH,
                                         debounce_period=timedelta(milliseconds=15))})
        except Exception as e:                                  # missing module, busy line...
            log.warning("button disabled: %s", e)
            self.req = None

    def held_for(self) -> float:
        return time.monotonic() - self.pressed_at if self.pressed_at else 0.0

    def poll(self, timeout: float) -> str | None:
        if not self.req:
            time.sleep(timeout)
            return None
        if self.req.wait_edge_events(timedelta(seconds=timeout)):
            self.req.read_edge_events()
        down = self.req.get_value(self.gpio) == self.inactive
        now = time.monotonic()
        if down and self.pressed_at is None:
            self.pressed_at, self.long_fired = now, False
        elif down and not self.long_fired and now - self.pressed_at >= LONG_PRESS:
            self.long_fired = True
            return "long"
        elif not down and self.pressed_at is not None:
            held, fired = now - self.pressed_at, self.long_fired
            self.pressed_at = None
            if not fired and held >= 0.03:
                return "short"
        return None


# --- screens ---------------------------------------------------------------
class Ui:
    def __init__(self, w: int, h: int):
        self.c = Canvas(w, h)
        self.f16 = Font("Uni2-TerminusBold16")
        self.f20 = Font("Uni2-TerminusBold20x10")
        self.f32 = Font("Uni2-TerminusBold32x16")
        self.f64 = Font("Uni2-TerminusBold32x16", scale=2)
        self.host = socket.gethostname()

    # status helpers
    @staticmethod
    def si_rows(si: dict | None) -> tuple[tuple, tuple, dict]:
        if si is None:
            return ("err", "si-bridge neběží"), ("off", "?"), {}
        cfg, st, link = si["config"], si["station"], si["link"]
        if not cfg["enabled"]:
            return ("off", "vypnuto (MeOS čte 10001)"), ("off", "vypnuto"), si
        lstate = link.get("state")
        q = f" fronta {si['pending']}" if si.get("pending") else ""
        meos = {"connected": ("ok", link.get("target", "") + q),
                "connecting": ("warn", "připojuji " + link.get("target", "")),
                "error": ("err", "chyba " + link.get("target", "") + q),
                "no target": ("warn", "není nastaven cíl")}.get(lstate, ("off", lstate or "?"))
        sstate = st.get("state")
        more = f" +{st['count'] - 1}" if st.get("count", 1) > 1 else ""
        if sstate == "ready":
            what = f"kód {st['code']}" if st.get("code") is not None else "rádio/autosend"
            station = ("warn" if st.get("warning") or st.get("ready", 1) < st.get("count", 1) else "ok",
                       f"připravena, {what}{more}")
        elif sstate == "listening":
            station = ("warn", f"jen poslech (SRR?){more}")
        elif sstate == "error":
            err = st.get("error", "")
            station = ("err", "obsazena (10001)" if "in use" in err else
                       "nepřipojena" if "no SportIdent" in err else
                       "neodpovídá" if "answer" in err else "chyba")
        else:
            station = ("warn", sstate or "?")
        return meos, station, si

    @staticmethod
    def printer_row(p: dict | None) -> tuple:
        if p is None:
            return "err", "tm88-bridge neběží"
        st = p.get("status") or {}
        if st.get("error"):
            return "err", st["error"][:24]
        if st.get("paper") == "end":
            return "err", "došel papír"
        if st.get("online") is False:
            return "err", "offline"
        if st.get("paper") == "near_end":
            return "warn", "dochází papír"
        if st.get("online"):
            return "ok", "připravena" + (f", fronta {p['queue']}" if p.get("queue") else "")
        return "off", "stav neznámý"

    def header(self, title: str) -> None:
        c = self.c
        c.fill(0, 0, c.w, 28, HEADER)
        c.text(6, 4, title[:22], self.f20, WHITE, HEADER)
        clock = time.strftime("%H:%M")
        c.text(c.w - 6 - len(clock) * self.f20.w, 4, clock, self.f20, WHITE, HEADER)

    def footer(self, held: float) -> None:
        c = self.c
        y = c.h - 18
        c.fill(0, y, c.w, 18, BLACK)
        if held > 0.4:
            frac = min(held / LONG_PRESS, 1.0)
            c.fill(0, y + 2, int(c.w * frac), 14, BLUE)
            c.text(6, y + 1, "odeslat znovu…" if frac < 1 else "odesláno", self.f16, WHITE,
                   BLUE if c.w * frac > 120 else BLACK)
        else:
            c.text(4, y + 1, "K1 další · držet 3 s: znovu odeslat", self.f16, GRAY, BLACK)

    def row(self, y: int, state: str, label: str, value: str) -> None:
        c = self.c
        c.dot(12, y + 10, 6, STATE_COLOR.get(state, GRAY))
        c.text(26, y, label, self.f20, DIM, BLACK)
        c.text(76, y, value[:24], self.f20, WHITE, BLACK)

    def status_screen(self, si: dict | None, printer: dict | None, net: dict, held: float) -> None:
        c = self.c
        c.fill(0, 0, c.w, c.h, BLACK)
        self.header(self.host)
        ips = net.get("ip", {})
        y, step = 34, 26
        eth = ips.get("eth0") or next((v for k, v in ips.items() if k.startswith(("eth", "en", "usb"))), "")
        self.row(y, "ok" if eth else "off", "LAN", eth or "odpojeno")
        y += step
        wlan = ips.get("wlan0", "")
        if net.get("ssid"):
            ssid = net["ssid"][:max(4, 24 - len(wlan) - 5)]
            self.row(y, "ok" if wlan else "warn", "WiFi", f"{ssid} {net.get('signal', '')}% {wlan}".strip())
        else:
            self.row(y, "off", "WiFi", wlan or "odpojeno")
        y += step
        wg_ip = ips.get(WG_IFACE, "")
        hs = net.get("wg_handshake")
        if not wg_ip:
            self.row(y, "off", "WG", "vypnuto")
        elif hs is None and not net.get("wg_known"):
            self.row(y, "warn", "WG", f"{wg_ip} ?")
        elif hs and time.time() - hs < 180:
            self.row(y, "ok", "WG", wg_ip)
        else:
            self.row(y, "err", "WG", f"{wg_ip} bez spojení")
        y += step
        meos, station, si = self.si_rows(si)
        self.row(y, meos[0], "MeOS", meos[1])
        y += step
        self.row(y, station[0], "SI", station[1])
        y += step
        pstate, pvalue = self.printer_row(printer)
        self.row(y, pstate, "Tisk", pvalue)
        y += step
        cards = [h for h in (si or {}).get("history", []) if h.get("type") == "card"]
        if cards:
            last = cards[0]
            self.row(y, "ok" if last.get("sent") else "warn", "Čipy",
                     f"{len(cards)}× posl. {last['card']} {last.get('read_at', '')[:5]}")
        else:
            self.row(y, "off", "Čipy", "zatím nic")
        self.footer(held)

    def readouts_screen(self, si: dict | None, held: float) -> None:
        c = self.c
        c.fill(0, 0, c.w, c.h, BLACK)
        self.header("Vyčtené čipy")
        hist = (si or {}).get("history", [])[:8]
        if not hist:
            c.ctext(100, "zatím nic", self.f20, GRAY, BLACK)
        y = 34
        for h in hist:
            if h.get("type") == "fail":
                color, card, state = RED, "—", "chyba čtení"
            elif h.get("error"):
                color, card, state = ORANGE, h["card"], "zadat ručně"
            else:
                card = h["card"] if h.get("type") == "card" else f"{h['card']}/{h.get('code')}"
                color, state = (GREEN, "OK") if h.get("sent") else (ORANGE, "čeká")
                if h.get("rental"):
                    color, state = RED, state + " PŮJČ"
            c.text(6, y, f"{h.get('read_at', '')} {str(card):>9} {state}", self.f20, color, BLACK)
            y += 22
        self.footer(held)

    def big_screen(self, bg: int, fg: int, big: str, card: str, line1: str, line2: str) -> None:
        c = self.c
        c.fill(0, 0, c.w, c.h, bg)
        c.ctext(20, big, self.f64, fg, bg)
        if card:
            c.ctext(100, card, self.f32, fg, bg)
        c.ctext(150, line1, self.f20, fg, bg)
        c.ctext(180, line2, self.f20, fg, bg)

    def event_screen(self, ev: dict, si: dict | None, blink: bool) -> None:
        link = (si or {}).get("link", {})
        if ev.get("sent"):
            sent = "odesláno do MeOS"
        elif ev.get("error"):
            sent = ""
        elif link.get("state") == "connected":
            sent = "odesílám…"
        else:
            sent = f"čeká na MeOS (fronta {(si or {}).get('pending', '?')})"
        card = str(ev.get("card") or "")
        if ev.get("type") == "fail":
            self.big_screen(DARK_RED, WHITE, "ZNOVU", "", "čtení selhalo", "vlož čip znovu")
        elif ev.get("resend"):
            self.big_screen(BLUE, WHITE, "ZNOVU", card, "odesláno znovu", sent)
        elif ev.get("rental"):
            bg, fg = (RED, WHITE) if blink else (WHITE, RED)
            self.big_screen(bg, fg, "VRAŤ ČIP", card, "půjčený čip", sent)
        elif ev.get("error"):
            self.big_screen(DARK_ORANGE, WHITE, "CHYBA", card, "méně než 2 ražení", "zadej ručně v MeOS")
        elif ev.get("type") == "punch":
            self.big_screen(DARK_GREEN, WHITE, "OK", card, f"ražení {ev.get('code')} {ev.get('time', '')}", sent)
        else:
            self.big_screen(DARK_GREEN, WHITE, "OK", card,
                            f"vyčteno · {ev.get('kind', '')} · {ev.get('punches', 0)} ražení", sent)

    def announce_screen(self, a: dict, blink: bool) -> None:
        """Announcement posted by the results system / web page."""
        kind = a.get("type")
        big = a.get("headline") or "INFO"
        card = str(a["card"]) if a.get("card") is not None else ""
        who = " ".join(x for x in (a.get("name"), a.get("time")) if x)
        line1 = who or a.get("subline", "")
        line2 = a.get("text") or (a.get("subline", "") if who else a.get("club", ""))
        if kind == "rental":
            bg, fg = (RED, WHITE) if blink else (WHITE, RED)
        else:
            bg, fg = {"ok": (DARK_GREEN, WHITE), "place": (GOLD, BLACK), "disq": (DARK_RED, WHITE),
                      "unknown": (PURPLE, WHITE)}.get(kind, (HEADER, WHITE))
        if kind == "unknown":
            line1, line2 = "neznámý čip", who or a.get("text", "")
        self.big_screen(bg, fg, big, card, line1, line2)
        if a.get("rental") and kind != "rental":          # rental card that the server did not flag
            c = self.c
            c.fill(0, c.h - 30, c.w, 30, RED if blink else WHITE)
            c.ctext(c.h - 26, "+ VRAŤ PŮJČENÝ ČIP", self.f20, WHITE if blink else RED, RED if blink else WHITE)

    def message(self, big: str, line: str, bg: int = HEADER) -> None:
        self.big_screen(bg, WHITE, big, "", line, "")


# --- main loop -------------------------------------------------------------
def find_lcd(wait: float = 30) -> str | None:
    """First framebuffer driven by fbtft (fb_ili9340 etc.), not the HDMI/KMS one."""
    end = time.monotonic() + wait
    while True:
        for fb in sorted(Path("/sys/class/graphics").glob("fb[0-9]*")):
            try:
                name = (fb / "name").read_text().strip()
            except OSError:
                continue
            if name.startswith("fb_") or "fbtft" in name:
                return f"/dev/{fb.name}"
        if time.monotonic() > end:
            return None
        time.sleep(1)


def main() -> None:
    logging.basicConfig(level=os.getenv("LOG_LEVEL", "INFO"), format="%(asctime)s %(levelname)s %(message)s")
    dev = FB_DEV or find_lcd()
    if not dev:
        log.warning("no SPI LCD framebuffer found (dtoverlay=fbtft... in config.txt?) - exiting")
        return
    fb = Framebuffer(dev)
    ui = Ui(fb.w, fb.h)
    running = True

    def stop(*_):
        nonlocal running
        running = False
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)

    ui.message("pibridge", "startuji…")
    fb.show(ui.c)
    data = Collector()
    data.start()
    button = Button(BUTTON_CHIP, BUTTON_GPIO)
    log.info("lcd-status: %dx%d on %s, button gpio %d %s", fb.w, fb.h, dev, BUTTON_GPIO,
             "ok" if button.req else "disabled")

    screen = 0                      # 0 status, 1 readouts
    overlay: dict | None = None     # {"id", "until", "resend"} readout or {"ann": {...}, "until"}
    last_id: int | None = None
    last_ann: int | None = None
    last_render = 0.0
    while running:
        action = button.poll(0.1)
        si, printer, net = data.snapshot()
        now = time.monotonic()
        hist = (si or {}).get("history", [])

        # new readouts -> overlay
        top = hist[0]["id"] if hist else 0
        if si is not None:
            if last_id is None or top < last_id:            # first data or si-bridge restarted
                last_id = top
            elif top > last_id:
                ev = hist[0]
                last_id = top
                alert = ev.get("rental") or ev.get("type") == "fail" or ev.get("error")
                overlay = {"id": ev["id"], "until": now + (ALERT_SECONDS if alert else EVENT_SECONDS)}

        # new announcement -> overlay (replaces a readout screen)
        a = (si or {}).get("announce")
        if si is not None:
            if a and a["id"] != last_ann:
                overlay = {"ann": a, "until": now + a.get("remaining", 10)}
            elif not a and overlay and "ann" in overlay:
                overlay = None                              # cleared on the web page
            last_ann = a["id"] if a else last_ann

        if action == "short":
            if overlay and "ann" in overlay:
                try:
                    http_json(SI_URL + "/api/announce/clear", SI_TOKEN, {})
                except (OSError, ValueError) as e:
                    log.warning("announce clear failed: %s", e)
                overlay = None
            elif overlay:
                overlay = None
            else:
                screen = (screen + 1) % 2
        elif action == "long":
            last = next((h for h in hist if h.get("type") in ("card", "punch") and not h.get("error")), None)
            if last:
                try:
                    http_json(SI_URL + "/api/resend", SI_TOKEN, {"id": last["id"]})
                    overlay = {"id": last["id"], "until": now + EVENT_SECONDS, "resend": True}
                    log.info("resend card %s from button", last["card"])
                except (OSError, ValueError) as e:
                    log.warning("resend failed: %s", e)

        if overlay and now > overlay["until"]:
            overlay = None

        if action or data.changed.is_set() or button.pressed_at or now - last_render > 0.5:
            data.changed.clear()
            last_render = now
            ev = next((h for h in hist if overlay and h["id"] == overlay.get("id")), None)
            if overlay and "ann" in overlay:
                ui.announce_screen(overlay["ann"], int(now * 2) % 2 == 0)
                if button.pressed_at:
                    ui.footer(button.held_for())
            elif ev:
                ui.event_screen({**ev, "resend": overlay.get("resend")}, si, int(now * 2) % 2 == 0)
                if button.pressed_at:
                    ui.footer(button.held_for())
            elif screen == 1:
                ui.readouts_screen(si, button.held_for())
            else:
                ui.status_screen(si, printer, net, button.held_for())
            fb.show(ui.c)

    ui.message("pibridge", "vypínám…", GRAY)
    fb.show(ui.c)


if __name__ == "__main__":
    main()
