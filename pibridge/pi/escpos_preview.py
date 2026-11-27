"""Best-effort ESC/POS -> plain text preview (used in mock mode for debugging)."""
from __future__ import annotations

CODEPAGES = {0: "cp437", 2: "cp850", 16: "cp1252", 18: "cp852", 45: "cp1250"}

# ESC commands with a fixed number of parameter bytes
ESC_PARAMS = {0x20: 1, 0x21: 1, 0x2D: 1, 0x33: 1, 0x45: 1, 0x47: 1, 0x4A: 1,
              0x4D: 1, 0x52: 1, 0x61: 1, 0x63: 2, 0x7B: 1, 0x70: 3, 0x40: 0, 0x32: 0}
GS_PARAMS = {0x21: 1, 0x42: 1, 0x48: 1, 0x66: 1, 0x68: 1, 0x77: 1, 0x62: 1,
             0x4C: 2, 0x57: 2, 0x49: 1, 0x61: 1}


def preview(data: bytes, codepage: str = "cp437") -> str:
    parts: list[str] = []
    text = bytearray()
    i, n = 0, len(data)

    def flush() -> None:
        if text:
            parts.append(text.decode(codepage, errors="replace"))
            text.clear()

    while i < n:
        b = data[i]
        if b == 0x1B and i + 1 < n:                      # ESC
            c = data[i + 1]
            if c == 0x74 and i + 2 < n:                  # ESC t n - code page
                flush()
                codepage = CODEPAGES.get(data[i + 2], codepage)
                i += 3
            elif c == 0x64 and i + 2 < n:                # ESC d n - feed n lines
                text += b"\n" * data[i + 2]
                i += 3
            else:
                i += 2 + ESC_PARAMS.get(c, 0)
        elif b == 0x1D and i + 1 < n:                    # GS
            c = data[i + 1]
            if c == 0x56:                                # GS V - cut
                m = data[i + 2] if i + 2 < n else 0
                flush()
                parts.append("\n----------- cut -----------\n")
                i += 4 if m in (65, 66) else 3
            elif c == 0x76 and i + 7 < n:                # GS v 0 - raster image
                w = data[i + 4] | data[i + 5] << 8
                h = data[i + 6] | data[i + 7] << 8
                flush()
                parts.append(f"[raster {w * 8}x{h} dots]\n")
                i += 8 + w * h
            elif c == 0x28 and i + 4 < n:                # GS ( k ... - 2D codes etc.
                plen = data[i + 3] | data[i + 4] << 8
                payload = data[i + 5:i + 5 + plen]
                if data[i + 2] == 0x6B and payload[:2] == b"\x31\x50":   # QR store data
                    flush()
                    parts.append(f"[QR: {payload[3:].decode('latin-1')}]\n")
                i += 5 + plen
            elif c == 0x6B and i + 2 < n:                # GS k - barcode
                m = data[i + 2]
                if m <= 6:
                    end = data.find(b"\x00", i + 3)
                    end = n if end < 0 else end
                    code, i = data[i + 3:end], end + 1
                else:
                    ln = data[i + 3] if i + 3 < n else 0
                    code, i = data[i + 4:i + 4 + ln], i + 4 + ln
                flush()
                parts.append(f"[barcode: {code.decode('latin-1')}]\n")
            else:
                i += 2 + GS_PARAMS.get(c, 0)
        elif b == 0x10 and i + 2 < n and data[i + 1] == 0x04:   # DLE EOT n
            i += 3
        elif b in (0x0A, 0x09) or b >= 0x20:
            text.append(b)
            i += 1
        else:                                            # CR and other controls
            i += 1
    flush()
    return "".join(parts)
