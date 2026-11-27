"""Announcements for the readout desk: what the LCD / display page show and which sound plays.

Pure functions only (no I/O except writing WAV files) so it can be tested anywhere.

An announcement is posted to si-bridge (POST /api/announce) by the results system or from the
web page, e.g. {"type": "place", "place": 7, "card": 8123456, "name": "Jan Novák"}.
"""
from __future__ import annotations

import math
import struct
import wave
from pathlib import Path

# type -> default seconds on screen
TYPES = {
    "ok": 8,         # punching OK
    "place": 12,     # n-th place
    "disq": 15,      # disqualified
    "rental": 20,    # rental card - return it
    "unknown": 20,   # card not in the start list - go to IT
    "text": 10,      # free text
}
ALIASES = {
    "razeni_ok": "ok", "razeni": "ok", "punch_ok": "ok",
    "misto": "place", "rank": "place", "position": "place",
    "dsq": "disq", "disk": "disq", "mp": "disq", "dnf": "disq",
    "pujceny": "rental", "pujceny_cip": "rental", "vrat": "rental", "vrat_cip": "rental", "hire": "rental",
    "neznamy": "unknown", "neznamy_cip": "unknown", "it": "unknown",
    "info": "text", "custom": "text",
}
MAX_SECONDS = 300


def normalize(body: dict) -> dict:
    """Validate a posted announcement (JSON or form fields, all strings allowed) -> clean dict.

    Raises ValueError with a message for the caller.
    """
    def opt_str(key: str, limit: int) -> str:
        v = body.get(key)
        return "" if v is None else " ".join(str(v).split())[:limit]

    def opt_int(key: str) -> int | None:
        v = body.get(key)
        if v is None or v == "":
            return None
        try:
            return int(str(v).strip().rstrip("."))
        except ValueError:
            raise ValueError(f"{key} must be a number") from None

    kind = opt_str("type", 20).lower().replace("-", "_").replace(" ", "_")
    kind = ALIASES.get(kind, kind)
    place = opt_int("place")
    if not kind:
        kind = "place" if place is not None else "text" if body.get("text") else ""
    if kind not in TYPES:
        raise ValueError(f"type must be one of {', '.join(TYPES)}")
    if kind == "place" and (place is None or not 1 <= place <= 9999):
        raise ValueError("place needs a number 1..9999")
    card = opt_int("card")
    if card is not None and card < 0:
        raise ValueError("card must be positive")
    seconds = opt_int("seconds")
    if seconds is not None and not 1 <= seconds <= MAX_SECONDS:
        raise ValueError(f"seconds must be 1..{MAX_SECONDS}")
    text, title = opt_str("text", 80), opt_str("title", 20)
    if kind == "text" and not (text or title):
        raise ValueError("type text needs text or title")
    sound = body.get("sound", True)
    if isinstance(sound, str):
        sound = sound.strip().lower() not in ("0", "false", "no", "off", "")
    return {
        "type": kind,
        "place": place if kind == "place" else None,
        "card": card,
        "name": opt_str("name", 40),
        "club": opt_str("club", 40),
        "time": opt_str("time", 12),          # e.g. running time "45:12"
        "title": title,
        "text": text,
        "seconds": seconds or TYPES[kind],
        "sound": bool(sound),
    }


def headline(a: dict) -> str:
    """Big text (fits 10 characters on the 320 px LCD)."""
    if a.get("title"):
        return a["title"]
    return {
        "ok": "OK",
        "place": f"{a.get('place')}. MÍSTO",
        "disq": "DISQ :(",
        "rental": "VRAŤ ČIP",
        "unknown": "BĚŽ DO IT",
        "text": "INFO",
    }[a["type"]]


def subline(a: dict) -> str:
    """Default explanation under the headline (Czech, for competitors)."""
    return {
        "ok": "ražení OK",
        "place": "gratulujeme!",
        "disq": "diskvalifikace",
        "rental": "půjčený čip - vrať ho",
        "unknown": "neznámý čip",
        "text": "",
    }[a["type"]]


# --- sounds ------------------------------------------------------------------
# Each sound is a list of notes (start Hz, end Hz, seconds); 0 Hz = rest. The browser display
# page plays the same tables with WebAudio (served in GET /api/announce).
SOUNDS: dict[str, list[tuple[float, float, float]]] = {
    "ok": [(880, 880, 0.10), (0, 0, 0.03), (1319, 1319, 0.18)],
    "place": [(523, 523, 0.12), (659, 659, 0.12), (784, 784, 0.12), (0, 0, 0.04),
              (1047, 1047, 0.18), (784, 784, 0.10), (1047, 1047, 0.45)],
    "disq": [(392, 392, 0.30), (0, 0, 0.06), (370, 370, 0.30), (0, 0, 0.06),
             (349, 349, 0.30), (0, 0, 0.06), (330, 300, 0.80)],
    "rental": [(1200, 1200, 0.14), (800, 800, 0.14)] * 4,
    "unknown": [(600, 900, 0.25), (900, 600, 0.25), (0, 0, 0.08), (600, 900, 0.25), (900, 600, 0.25),
                (0, 0, 0.08), (1000, 1000, 0.10), (0, 0, 0.06), (1000, 1000, 0.10)],
    "text": [(1047, 1047, 0.12), (1568, 1568, 0.35)],
}
SAMPLE_RATE = 22050


def synth(notes: list[tuple[float, float, float]], volume: float = 0.7, rate: int = SAMPLE_RATE) -> bytes:
    """Mono 16-bit PCM. Sine + a bit of 2nd/3rd harmonic so small speakers carry it."""
    out = bytearray()
    phase = 0.0
    amp = max(0.0, min(volume, 1.0)) * 32767 / 1.45
    for f0, f1, dur in notes:
        n = int(dur * rate)
        attack, release = min(int(0.008 * rate), n // 4), min(int(0.03 * rate), n // 3)
        for i in range(n):
            if f0 <= 0:
                out += b"\x00\x00"
                continue
            f = f0 + (f1 - f0) * i / max(n - 1, 1)
            if f0 == 330 and f1 == 300:                       # sad trombone wobble
                f *= 1 + 0.02 * math.sin(2 * math.pi * 6 * i / rate)
            phase += 2 * math.pi * f / rate
            env = min(1.0, i / attack if attack else 1.0, (n - i) / release if release else 1.0)
            s = math.sin(phase) + 0.3 * math.sin(2 * phase) + 0.15 * math.sin(3 * phase)
            out += struct.pack("<h", int(amp * env * s))
    out += b"\x00\x00" * int(0.05 * rate)                    # tail so I2S amps do not clip the end
    return bytes(out)


def write_wav(path: Path, notes, volume: float = 0.7) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".tmp")
    with wave.open(str(tmp), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SAMPLE_RATE)
        w.writeframes(synth(notes, volume))
    tmp.replace(path)
