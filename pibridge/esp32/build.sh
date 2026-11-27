#!/usr/bin/env bash
# Build / flash the SI bridge firmware for the Seeed XIAO ESP32C6.
#   esp32/build.sh                      compile only
#   esp32/build.sh flash [port]         compile + upload over USB (port auto-detected)
#   esp32/build.sh monitor [port]       serial log
#   esp32/build.sh ota <ip> [password]  compile + upload over Wi-Fi (web UI /update)
# Needs arduino-cli (the one bundled with Arduino IDE 2 is used if none is on PATH),
# the esp32 core 3.x and the ArduinoJson 7 library.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
SKETCH="$ROOT/si_esp32"
BUILD="$ROOT/build"
FQBN="esp32:esp32:XIAO_ESP32C6:DebugLevel=info"
CLI="${ARDUINO_CLI:-$(command -v arduino-cli || echo "/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli")}"
CMD="${1:-build}"

port() { echo "${1:-$(ls /dev/cu.usbmodem* 2>/dev/null | head -1)}"; }

compile() {
  # partitions.csv in the sketch folder is picked up by the core; raise the size limit to match
  "$CLI" compile --fqbn "$FQBN" --build-path "$BUILD" \
    --library "$ROOT/lib/pibridge_common" \
    --build-property "upload.maximum_size=1966080" \
    --warnings default "$SKETCH"
}

case "$CMD" in
  build) compile ;;
  flash)
    P="$(port "${2:-}")"; [[ -n "$P" ]] || { echo "no /dev/cu.usbmodem* - is the board plugged in?"; exit 1; }
    compile
    "$CLI" upload --fqbn "$FQBN" --input-dir "$BUILD" -p "$P" "$SKETCH" ;;
  monitor)
    P="$(port "${2:-}")"
    "$CLI" monitor -p "$P" -c baudrate=115200 ;;
  ota)
    IP="${2:?usage: build.sh ota <ip> [admin-password]}"
    compile
    AUTH=(); [[ -n "${3:-}" ]] && AUTH=(-u "admin:$3")
    curl -sS --fail-with-body ${AUTH[@]+"${AUTH[@]}"} -F "firmware=@$BUILD/si_esp32.ino.bin" "http://$IP/update" ;;
  *) sed -n '2,8p' "$0"; exit 1 ;;
esac
