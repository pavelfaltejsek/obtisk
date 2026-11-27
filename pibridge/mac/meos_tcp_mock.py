#!/usr/bin/env python3
"""Fake MeOS "TCP input": listens like MeOS and prints the records si-bridge sends.
   python3 mac/meos_tcp_mock.py [port]        (default 10000; MeOS 4.x time unit = 1/10 s)
"""
import socket
import struct
import sys

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 10000
REC = struct.Struct("<BHIII")
NAMES = {1: "start", 2: "finish", 3: "check"}


def fmt(t: int) -> str:
    s, d = divmod(t, 10)
    return f"{s // 3600:02d}:{s // 60 % 60:02d}:{s % 60:02d}.{d}"


def recv_exact(conn, n):
    buf = b""
    while len(buf) < n:
        chunk = conn.recv(n - len(buf))
        if not chunk:
            raise ConnectionError
        buf += chunk
    return buf


srv = socket.create_server(("", PORT))
print(f"MeOS TCP mock listening on :{PORT}")
while True:
    conn, peer = srv.accept()
    print(f"connection from {peer[0]}")
    try:
        while True:
            typ, code, card, _day, t = REC.unpack(recv_exact(conn, 15))
            if typ == 64 and 1 < code <= 192 and t == 0:
                punches = [struct.unpack("<II", recv_exact(conn, 8)) for _ in range(code)]
                print(f"CARD {card}: " + ", ".join(f"{NAMES.get(c, c)} {fmt(pt)}" for c, pt in punches))
            else:
                print(f"PUNCH card {card} code {code} at {fmt(t)}")
    except ConnectionError:
        print("connection closed")
    finally:
        conn.close()
