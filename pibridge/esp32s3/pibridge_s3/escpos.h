// ESC/POS helpers, same behaviour as pi/tm88_bridge.py (render_text / normalize_raw).
#pragma once
#include <Arduino.h>

#include <vector>

// UTF-8 -> PC852 (ESC t 18), unknown characters become '?'
std::vector<uint8_t> utf8_to_pc852(const char* s, size_t n);
// init + PC852 + text (+ double size) + feed (+ partial cut)
std::vector<uint8_t> escpos_render_text(const String& text, bool cut = true, bool big = false);
// plain UTF-8 text (only TAB/LF/CR as control bytes) is rendered like escpos_render_text;
// anything else (ESC/POS from CUPS / the server) is passed through untouched
bool escpos_is_plain_text(const uint8_t* d, size_t n);

extern const char* const ESCPOS_TEST_TEXT;
