#!/usr/bin/env bash
# Deploy to the Raspberry Pi.
#   mac/deploy.sh [user@host]          full setup (packages, udev, ser2net, systemd)
#   mac/deploy.sh [user@host] --quick  only copy bridge + web and restart the services
#   LCD=1|st7789v mac/deploy.sh [user@host]  full setup + enable the 3.2" / 2.0" ST7789V SPI LCD overlay
#   AUDIO=max98357a mac/deploy.sh [user@host] full setup + I2S amplifier overlay (sound for announcements)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PI_HOST="${1:-${PI_HOST:-pi@pibridge.local}}"
MODE="${2:-full}"

rsync -az --delete "$ROOT/pi/" "$PI_HOST:/tmp/pibridge/"

if [[ "$MODE" == "--quick" ]]; then
  ssh "$PI_HOST" 'sudo install -m 0755 /tmp/pibridge/tm88_bridge.py /opt/pibridge/ &&
    sudo install -m 0644 /tmp/pibridge/escpos_preview.py /tmp/pibridge/si_protocol.py /tmp/pibridge/announce.py /tmp/pibridge/pull.py /opt/pibridge/ &&
    sudo install -m 0755 /tmp/pibridge/si_bridge.py /tmp/pibridge/lcd_status.py /opt/pibridge/ &&
    sudo install -m 0644 /tmp/pibridge/web/* /opt/pibridge/web/ &&
    sudo systemctl restart tm88-bridge si-bridge &&
    { ! systemctl is-enabled -q lcd-status 2>/dev/null || sudo systemctl restart lcd-status; } &&
    systemctl is-active tm88-bridge si-bridge'
else
  ssh -t "$PI_HOST" "sudo LCD=${LCD:-} AUDIO=${AUDIO:-} bash /tmp/pibridge/setup.sh"
fi
