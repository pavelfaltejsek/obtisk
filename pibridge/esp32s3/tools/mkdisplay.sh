#!/usr/bin/env bash
# Regenerate pibridge_s3/display_html.h from pi/web/display.html (one page for the Pi and the S3).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$ROOT/esp32s3/pibridge_s3/display_html.h"
{ echo '// Full-screen announcement page served at /display. GENERATED from pi/web/display.html by'
  echo '// esp32s3/tools/mkdisplay.sh - edit the Pi file and re-run, do not edit here.'
  echo '#pragma once'
  echo '#include <pgmspace.h>'
  echo ''
  printf 'static const char DISPLAY_HTML[] PROGMEM = R"HTML('
  cat "$ROOT/pi/web/display.html"
  echo ')HTML";'; } > "$OUT"
echo "wrote $OUT"
