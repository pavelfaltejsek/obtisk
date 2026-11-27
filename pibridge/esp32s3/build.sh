#!/usr/bin/env bash
# Build / flash pibridge-s3 (ESP32-S3 N8R8 DevKitC-1 clone: CH343 UART port + native USB as host).
#   esp32s3/build.sh                      compile only
#   esp32s3/build.sh flash [port]         compile + upload over the UART (CH343) port
#   esp32s3/build.sh monitor [port]       serial log (UART0)
#   esp32s3/build.sh ota <ip> [password]  compile + upload over Wi-Fi
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
SKETCH="$ROOT/pibridge_s3"
BUILD="$ROOT/build"
# USBMode=default: the PHY belongs to the OTG controller (USB host), console stays on UART0
FQBN="esp32:esp32:esp32s3:PSRAM=opi,FlashSize=8M,PartitionScheme=default_8MB,USBMode=default,CDCOnBoot=default,DebugLevel=info"
CLI="${ARDUINO_CLI:-$(command -v arduino-cli || echo "/Applications/Arduino IDE.app/Contents/Resources/app/lib/backend/resources/arduino-cli")}"
CMD="${1:-build}"

port() { echo "${1:-$(ls /dev/cu.wchusbserial* /dev/cu.usbserial* 2>/dev/null | head -1)}"; }

compile() {
  "$CLI" compile --fqbn "$FQBN" --build-path "$BUILD" --warnings default \
    --library "$ROOT/../esp32/lib/pibridge_common" "$SKETCH"
}

case "$CMD" in
  build) compile ;;
  flash)
    P="$(port "${2:-}")"; [[ -n "$P" ]] || { echo "no UART port (/dev/cu.wchusbserial*) found"; exit 1; }
    compile
    "$CLI" upload --fqbn "$FQBN" --input-dir "$BUILD" -p "$P" "$SKETCH" ;;
  monitor)
    "$CLI" monitor -p "$(port "${2:-}")" -c baudrate=115200 ;;
  ota)
    IP="${2:?usage: build.sh ota <ip> [admin-password]}"
    compile
    AUTH=(); [[ -n "${3:-}" ]] && AUTH=(-u "admin:$3")
    curl -sS --fail-with-body ${AUTH[@]+"${AUTH[@]}"} -F "firmware=@$BUILD/pibridge_s3.ino.bin" "http://$IP/update" ;;
  *) sed -n '2,6p' "$0"; exit 1 ;;
esac
