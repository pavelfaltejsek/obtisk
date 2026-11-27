#!/usr/bin/env bash
# Connect the SportIdent station on the Pi (ser2net TCP 10001) to a virtual COM port
# for MeOS running under Wine. Reconnects automatically.
#   mac/si_connect.sh <pi-ip> [com-number]
# In MeOS: SportIdent -> select COM<n> (default COM5).
# Requires: brew install socat
set -euo pipefail
PI="${1:?usage: si_connect.sh <pi-ip> [com-number]}"
COM="${2:-5}"
WINEPREFIX="${WINEPREFIX:-$HOME/.wine}"
LINK="$WINEPREFIX/dosdevices/com$COM"

command -v socat >/dev/null || { echo "socat missing: brew install socat"; exit 1; }
echo "COM$COM -> $PI:10001 (Ctrl+C to stop)"
while true; do
  rm -f "$LINK"
  socat -d pty,raw,echo=0,link="$LINK" "tcp:$PI:10001,keepalive,nodelay" || true
  echo "connection lost, retrying in 2 s..."
  sleep 2
done
