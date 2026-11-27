// SPI LCD (ST7789V e.g. GMT020-02 2.0" 240x320, or ILI9341) with a full-frame RGB565 canvas in PSRAM.
// The status / readout screens (lcd_ui.cpp) follow pi/lcd_status.py, Czech text, Terminus fonts.
#pragma once
#include <Arduino.h>

#include "lcd_fonts.h"

constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

class Canvas {
 public:
  bool begin(int w, int h);
  int w = 0, h = 0;
  void fill(int x, int y, int w, int h, uint16_t color);
  // UTF-8 text; scale 2 doubles the glyph size; returns the x after the text
  int text(int x, int y, const char* s, const LcdFont& f, uint16_t fg, uint16_t bg, int scale = 1);
  void ctext(int y, const char* s, const LcdFont& f, uint16_t fg, uint16_t bg, int scale = 1);  // centred
  static int text_len(const char* s);  // characters (UTF-8 code points)
  void dot(int cx, int cy, int r, uint16_t color);
  uint16_t* pixels() { return buf; }   // big-endian RGB565, ready for the panel

 private:
  uint16_t* buf = nullptr;
};

// panel driver; type "st7789v" | "ili9341"; rotation 0-3 (1/3 = landscape 320x240)
bool lcd_begin(const String& type, int sck, int mosi, int cs, int dc, int rst, int bl, int rotation, int& w, int& h);
void lcd_push(const Canvas& c);
void lcd_end();

// UI task (starts / stops itself according to the config)
void lcd_ui_begin();
