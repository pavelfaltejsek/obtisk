#!/usr/bin/env bash
# Local development on the Mac: bridge with a mock printer (./spool) + mock job server.
#   UI:        http://localhost:8080/
#   Raw:       printf 'Hello\n\n\n\x1dV\x01' | nc -w1 localhost 9100
#   Web job:   curl -d 'Ahoj z webu' localhost:8090/enqueue
#   Output:    spool/*.txt (preview) and spool/*.bin (raw bytes)
# Real printer instead of the mock: PRINTER_DEV=/dev/... is Linux only - test on the Pi.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

[[ -d .venv ]] || python3 -m venv .venv
.venv/bin/pip install -q aiohttp
mkdir -p spool

.venv/bin/python mac/mock_server.py &
MOCK_PID=$!
trap 'kill $MOCK_PID 2>/dev/null' EXIT

export PRINTER_DEV="$ROOT/spool"
export RAW_PORT="${RAW_PORT:-9100}" HTTP_PORT="${HTTP_PORT:-8080}"
export POLL_URL="${POLL_URL:-http://127.0.0.1:8090/api/print/next}"
export ACK_URL="${ACK_URL:-http://127.0.0.1:8090/api/print/{id}/ack}"
export POLL_INTERVAL=1 LOG_LEVEL=INFO
.venv/bin/python pi/tm88_bridge.py
