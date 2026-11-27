"""SportIdent extended protocol (BSM7/8 station) and MeOS "TCP input" records.

Pure functions only (no I/O) so it can be unit-tested anywhere.
Card layouts and time handling follow MeOS (code/SportIdent.cpp).

Internal time unit: tenths of a second since midnight (same as MeOS 4.x).
"""
from __future__ import annotations

import struct
from dataclasses import dataclass, field

STX, ETX, ACK, NAK, WAKEUP = 0x02, 0x03, 0x06, 0x15, 0xFF

CMD_SET_MS = 0xF0          # set master/slave mode (0x4D = direct)
CMD_GET_SYS = 0x83         # read system (backup) memory
CMD_SI5_DETECTED = 0xE5
CMD_SI6_DETECTED = 0xE6
CMD_SI9_DETECTED = 0xE8    # SI8/9/10/11, SIAC, pCard, tCard
CMD_CARD_REMOVED = 0xE7
CMD_PUNCH = 0xD3           # autosend punch (control/start/finish station)
CMD_READ_SI5 = 0xB1
CMD_READ_SI6 = 0xE1
CMD_READ_SI9 = 0xEF

UNITS = 10                 # time units per second
HALF_DAY = 12 * 3600 * UNITS
SI6_BLOCKS = (0, 6, 7, 2, 3, 4, 5)

# MeOS special punch codes inside a card record
CODE_START, CODE_FINISH, CODE_CHECK = 1, 2, 3

STATION_MODES = {
    1: "SIAC special", 2: "control", 3: "start", 4: "finish", 5: "readout", 6: "clear (old)",
    7: "clear", 10: "check", 11: "printout", 12: "start trig", 13: "finish trig",
    0x12: "beacon control", 0x13: "beacon start", 0x14: "beacon finish", 0x15: "beacon readout",
}


# --- framing ---------------------------------------------------------------
def crc16(data: bytes) -> int:
    """SportIdent CRC (polynomial 0x8005, processed in 16-bit words)."""
    if len(data) < 2:
        return 0
    crc = (data[0] << 8) | data[1]
    if len(data) == 2:
        return crc
    idx = 2
    for k in range(len(data) >> 1, 0, -1):
        if k > 1:
            value = (data[idx] << 8) | data[idx + 1]
            idx += 2
        else:
            value = (data[idx] << 8) if len(data) & 1 else 0
        for _ in range(16):
            carry = crc & 0x8000
            crc = ((crc << 1) & 0xFFFF) | (1 if value & 0x8000 else 0)
            if carry:
                crc ^= 0x8005
            value = (value << 1) & 0xFFFF
    return crc


def frame(cmd: int, data: bytes = b"") -> bytes:
    body = bytes([cmd, len(data)]) + data
    crc = crc16(body)
    return bytes([STX]) + body + bytes([crc >> 8, crc & 0xFF, ETX])


class FrameParser:
    """Extracts extended-protocol frames STX CMD LEN DATA CRC CRC ETX from a byte stream."""

    def __init__(self) -> None:
        self.buf = bytearray()

    def feed(self, data: bytes) -> list[tuple[int, bytes]]:
        self.buf += data
        out = []
        buf = self.buf
        while True:
            start = buf.find(STX)
            if start < 0:
                buf.clear()
                break
            del buf[:start]
            if len(buf) >= 2 and buf[1] == STX:      # STX STX preamble
                del buf[0]
                continue
            if len(buf) < 3:
                break
            cmd, length = buf[1], buf[2]
            if cmd < 0x80:                           # legacy (non-extended) frame: unsupported
                del buf[0]
                continue
            total = 3 + length + 3
            if len(buf) < total:
                break
            body = bytes(buf[1:3 + length])
            crc = (buf[3 + length] << 8) | buf[4 + length]
            if buf[total - 1] == ETX and crc16(body) == crc:
                out.append((cmd, body[2:]))
                del buf[:total]
            else:
                del buf[0]                           # resync on the next STX
        return out


# --- station ---------------------------------------------------------------
def parse_system_data(payload: bytes) -> dict:
    """Payload of the CMD_GET_SYS reply asked for address 0x00, 0x80 bytes."""
    mem = payload[3:]
    if len(mem) < 0x75:
        raise ValueError("short system data")
    mode = mem[0x71] & 0x1F                       # bit 4 = beacon (SIAC Air+)
    proto = mem[0x74]
    return {
        "code": ((payload[0] << 8) | payload[1]) & 511,
        "serial": int.from_bytes(mem[0:4], "big"),
        "firmware": mem[5:8].decode("ascii", "replace"),
        "mode": STATION_MODES.get(mode, str(mode)),
        "mode_id": mode,
        "extended": bool(proto & 0x01),
        "autosend": bool(proto & 0x02),
        "handshake": bool(proto & 0x04),
    }


# --- cards -----------------------------------------------------------------
@dataclass
class Card:
    number: int
    kind: str
    punches: list = field(default_factory=list)   # [(code, time|None)]
    start: int | None = None
    finish: int | None = None
    check: int | None = None
    twelve_hour: bool = False                      # SI5: times are 0..12h, resolve later

    def resolve_half_day(self, now: int) -> None:
        """SI5 has no AM/PM: take the latest of t / t+12h that is not in the future."""
        if not self.twelve_hour:
            return
        def fix(t):
            if t is None:
                return None
            ok = [c for c in (t, t + HALF_DAY) if c <= now + 10 * 60 * UNITS]
            return max(ok) if ok else t
        self.start, self.finish, self.check = fix(self.start), fix(self.finish), fix(self.check)
        self.punches = [(c, fix(t)) for c, t in self.punches]
        self.twelve_hour = False

    def as_dict(self) -> dict:
        return {"card": self.number, "kind": self.kind, "start": self.start,
                "finish": self.finish, "check": self.check,
                "punches": [[c, t] for c, t in self.punches]}


def _word(b: bytes, i: int) -> int:
    return (b[i] << 8) | b[i + 1]


def _punch4(b: bytes, off: int) -> tuple[int, int] | None:
    """4-byte punch record PTD CN PTH PTL (SI6/8/9/10/11/SIAC/pCard)."""
    rec = b[off:off + 4]
    if len(rec) < 4 or rec in (b"\xee\xee\xee\xee", b"\x00\x00\x00\x00"):
        return None
    ptd, cn = rec[0], rec[1]
    t = _word(rec, 2) * UNITS + HALF_DAY * (ptd & 0x01)
    if ptd & 0x80 and off + 153 < len(b):          # beacon start/finish: code stored in block 1
        cn = b[off + 153]
    return cn + 256 * ((ptd >> 6) & 0x01), t


def _time_only(p):
    return p[1] if p else None


def _si5_time(b: bytes, off: int) -> int | None:
    w = _word(b, off)
    return None if w == 0xEEEE else w * UNITS


def parse_si5(d: bytes) -> Card:
    number = _word(d, 4)
    series = d[6]
    if series != 1:
        number += 100000 * series
    card = Card(number, "SI5", twelve_hour=True,
                start=_si5_time(d, 19), finish=_si5_time(d, 21), check=_si5_time(d, 25))
    n = max(0, min(d[23] - 1, 36))
    for k in range(n):
        if k < 30:
            bp = 32 + 3 * (k % 5) + 1 + (k // 5) * 16
            card.punches.append((d[bp], _si5_time(d, bp + 1)))
        else:
            card.punches.append((d[32 + (k - 30) * 16], None))   # punches 31-36 have no time
    return card


def parse_si6(b: bytes) -> Card:
    """b = blocks in SI6_BLOCKS order, 128 bytes each (as many as were read)."""
    number = (_word(b, 10) << 16) | _word(b, 12)
    card = Card(number, "SI6", start=_time_only(_punch4(b, 24)),
                finish=_time_only(_punch4(b, 20)), check=_time_only(_punch4(b, 28)))
    for k in range(min(b[18], 192)):
        p = _punch4(b, 128 + 4 * k)
        if p:
            card.punches.append(p)
    return card


def si9_blocks(block0: bytes) -> list[int]:
    """Which blocks to read for SI8/9/10/11/SIAC/pCard/tCard, given block 0."""
    if block0[24] & 0x0F == 15:                    # SI10/11/SIAC
        n = min(block0[22], 128)
        return [0, 1, 4, 5, 6, 7][:min(2 + (n + 31) // 32, 6)]
    return [0, 1]


SI9_SERIES = {1: ("SI9", 56, 50), 2: ("SI8", 136, 30), 4: ("pCard", 176, 20),
              6: ("tCard", 56, 25), 15: ("SI10/11/SIAC", 256, 128)}


def parse_si9(b: bytes) -> Card:
    """b = blocks from si9_blocks(), concatenated."""
    number = (b[25] << 16) | (b[26] << 8) | b[27]
    series = b[24] & 0x0F
    if series not in SI9_SERIES:
        raise ValueError(f"unknown card series {series}")
    kind, base, limit = SI9_SERIES[series]
    card = Card(number, kind, start=_time_only(_punch4(b, 12)),
                finish=_time_only(_punch4(b, 16)), check=_time_only(_punch4(b, 8)))
    n = min(b[22], limit)
    for k in range(n):
        if series == 6:                            # tCard: 8-byte records CN .. .. .. DT0 PTH PTL ..
            off = base + 8 * k
            if b[off:off + 4] == b"\xee\xee\xee\xee":
                continue
            t = _word(b, off + 5) * UNITS + HALF_DAY * (b[off + 4] & 0x01)
            card.punches.append((b[off], t))
        else:
            p = _punch4(b, base + 4 * k)
            if p:
                card.punches.append(p)
    return card


def parse_punch(d: bytes) -> dict:
    """CMD_PUNCH payload: CN1 CN0 SI3 SI2 SI1 SI0 TD TH TL TSS MEM2 MEM1 MEM0."""
    series = d[2]
    card = int.from_bytes(d[2:6], "big") & 0x00FFFFFF
    if 1 <= series <= 4:
        card = _word(d, 4) + 100000 * series
    tenth = ((100 * d[9]) // 256 + 4) // 10
    t = HALF_DAY * (d[6] & 0x01) + _word(d, 7) * UNITS + tenth
    return {"code": _word(d, 0) & 511, "card": card, "time": t}


# --- MeOS TCP input --------------------------------------------------------
# struct SIOnlinePunch { BYTE Type; WORD CodeNo; DWORD SICardNo; DWORD CodeDay; DWORD CodeTime; }
# packed, little endian. Type 0 = punch. Type 64 + CodeNo=n (2..192) + CodeTime=0 = card
# followed by n x { DWORD Code; DWORD Time; } (start=1, finish=2, check=3).
_REC = struct.Struct("<BHIII")
_PUNCH = struct.Struct("<II")


def _scale(t: int | None, units_per_second: int) -> int:
    if t is None:
        return 0
    return t if units_per_second == UNITS else t * units_per_second // UNITS


def meos_punch(code: int, card: int, t: int, units_per_second: int = UNITS) -> bytes:
    return _REC.pack(0, code & 0xFFFF, card, 0, _scale(t, units_per_second))


def meos_card(card: Card, units_per_second: int = UNITS) -> bytes | None:
    """None if the card has fewer than 2 punches (MeOS cannot take such a card record)."""
    pts = []
    if card.check is not None:
        pts.append((CODE_CHECK, card.check))
    if card.start is not None:
        pts.append((CODE_START, card.start))
    pts.extend(card.punches)
    if card.finish is not None:
        pts.append((CODE_FINISH, card.finish))
    pts = pts[:192]
    if len(pts) < 2:
        return None
    out = bytearray(_REC.pack(64, len(pts), card.number, 0, 0))
    for code, t in pts:
        out += _PUNCH.pack(code, _scale(t, units_per_second))
    return bytes(out)


def fmt_time(t: int | None) -> str:
    if t is None:
        return "-"
    s, d = divmod(t, UNITS)
    return f"{s // 3600:02d}:{s // 60 % 60:02d}:{s % 60:02d}" + (f".{d}" if d else "")
