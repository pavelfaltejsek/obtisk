// Bluetooth LE mini thermal printer ("YHK-xxxx", 58 mm, 384 dots; app QuickPrint), shared by the C6 and the S3.
// Graphics only: receipts are drawn into a 1-bit bitmap (Receipt) and sent row by row.
//
// Protocol (read out of QuickPrint, ISSC transparent UART service 49535343-fe7d-...):
//   1B 40 (init), 0.5 s, 1B 37 07 A0 02 (heating), 0.2 s, 1D 49 F0 19 (start), 0.5 s,
//   per raster row: 1D 76 30 00 30 00 01 00 + 48 bytes (MSB = left dot, 1 = black), then 0A x 8.
//   One GS v 0 with the full height only feeds blank paper over BLE - it has to be one command per row.
//   1E 47 03 -> "HV=H1.0,SV=V1.01,VOLT=7600mv,DPI=384," (notify).
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include <functional>
#include <vector>

#include "lcd_fonts.h"

// 384 x N bitmap, rows of 48 bytes, MSB = left, 1 = black
class Receipt {
 public:
  static constexpr int W = 384, BPR = W / 8;
  enum Align : uint8_t { Left, Center, Right };
  std::vector<uint8_t> rows;

  int height() const { return rows.size() / BPR; }
  void feed(int px);                        // empty rows
  void rule(int thickness = 2, int gap = 6);  // horizontal line with space around it
  // one line of UTF-8 text (cut at the paper width), scale 1-3 makes the glyphs bigger
  void text(const char* s, const LcdFont& f, Align a = Left, int scale = 1);
  // left text and right text on one line (right one wins when they overlap)
  void text_lr(const char* left, const char* right, const LcdFont& f);
  static int chars_per_line(const LcdFont& f, int scale = 1) { return W / (f.w * scale); }

 private:
  void glyphs(uint8_t* band, int x, const char* s, const LcdFont& f, int scale);
};

struct BlePrinterSettings {
  bool enabled = false;
  String target;     // advertised name prefix or MAC (aa:bb:cc:dd:ee:ff); empty = first "YHK-" printer
  bool flip = false; // print upside down (bitmap rotated 180 degrees)
};

// settings() is read again whenever gen() changes
void ble_printer_begin(std::function<BlePrinterSettings()> settings, std::function<uint32_t()> gen);
// queue a receipt (max 4 waiting); false + err if the printer is off or the queue is full
bool ble_printer_print(Receipt&& r, String& err);
void ble_printer_json(JsonObject o);
