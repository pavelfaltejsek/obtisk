#include "lcd.h"

#include <SPI.h>

#include <math.h>

static SPIClass spi(FSPI);
static int pin_cs = -1, pin_dc = -1, pin_bl = -1;
static bool up = false;
static constexpr uint32_t SPI_HZ = 40000000;

// --- canvas ----------------------------------------------------------------------
static inline uint16_t swap16(uint16_t c) { return (c >> 8) | (c << 8); }

bool Canvas::begin(int width, int height) {
  if (buf && (w != width || h != height)) {
    free(buf);
    buf = nullptr;
  }
  w = width;
  h = height;
  if (!buf) buf = (uint16_t*)ps_malloc(w * h * 2);
  return buf != nullptr;
}

void Canvas::fill(int x, int y, int fw, int fh, uint16_t color) {
  if (x < 0) fw += x, x = 0;
  if (y < 0) fh += y, y = 0;
  fw = min(fw, w - x);
  fh = min(fh, h - y);
  if (fw <= 0 || fh <= 0) return;
  uint16_t c = swap16(color);
  for (int yy = y; yy < y + fh; yy++) {
    uint16_t* p = buf + yy * w + x;
    for (int i = 0; i < fw; i++) p[i] = c;
  }
}

static uint32_t next_cp(const char*& s) {
  uint8_t c = *s++;
  if (c < 0x80) return c;
  int n = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0;
  uint32_t cp = c & (0x3F >> n);
  for (int i = 0; i < n && (*s & 0xC0) == 0x80; i++) cp = (cp << 6) | (*s++ & 0x3F);
  return cp;
}

int Canvas::text_len(const char* s) {
  int n = 0;
  while (*s) {
    next_cp(s);
    n++;
  }
  return n;
}

static int glyph_index(const LcdFont& f, uint32_t cp) {
  int lo = 0, hi = f.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (f.codepoints[mid] == cp) return mid;
    if (f.codepoints[mid] < cp) lo = mid + 1;
    else hi = mid - 1;
  }
  return cp == '?' ? 0 : glyph_index(f, '?');
}

int Canvas::text(int x, int y, const char* s, const LcdFont& f, uint16_t fg, uint16_t bg, int scale) {
  uint16_t cf = swap16(fg), cb = swap16(bg);
  int gw = f.w * scale, gh = f.h * scale;
  while (*s) {
    uint32_t cp = next_cp(s);
    if (x + gw > w) break;
    if (y >= 0 && y + gh <= h && x >= 0) {
      const uint8_t* g = f.bitmaps + glyph_index(f, cp) * f.h * f.bytes_per_row;
      for (int r = 0; r < f.h; r++) {
        uint32_t bits = 0;
        for (int b = 0; b < f.bytes_per_row; b++) bits = (bits << 8) | g[r * f.bytes_per_row + b];
        int top = f.bytes_per_row * 8 - 1;
        for (int sy = 0; sy < scale; sy++) {
          uint16_t* p = buf + (y + r * scale + sy) * w + x;
          for (int col = 0; col < f.w; col++) {
            uint16_t c = (bits >> (top - col)) & 1 ? cf : cb;
            for (int sx = 0; sx < scale; sx++) *p++ = c;
          }
        }
      }
    }
    x += gw;
  }
  return x;
}

void Canvas::ctext(int y, const char* s, const LcdFont& f, uint16_t fg, uint16_t bg, int scale) {
  int len = text_len(s), gw = f.w * scale;
  int max_chars = w / gw;
  String cut;
  if (len > max_chars) {  // shorten to what fits (code point aware)
    const char* p = s;
    for (int i = 0; i < max_chars; i++) next_cp(p);
    cut = String(s).substring(0, p - s);
    s = cut.c_str();
    len = max_chars;
  }
  text((w - len * gw) / 2, y, s, f, fg, bg, scale);
}

void Canvas::dot(int cx, int cy, int r, uint16_t color) {
  for (int dy = -r; dy <= r; dy++) {
    int dx = (int)(sqrtf(r * r - dy * dy) + 0.5f);
    fill(cx - dx, cy + dy, 2 * dx + 1, 1, color);
  }
}

// --- panel -----------------------------------------------------------------------
static void cmd(uint8_t c, const uint8_t* data = nullptr, size_t n = 0) {
  spi.beginTransaction(SPISettings(SPI_HZ, MSBFIRST, SPI_MODE0));
  digitalWrite(pin_cs, LOW);
  digitalWrite(pin_dc, LOW);
  spi.write(c);
  if (n) {
    digitalWrite(pin_dc, HIGH);
    spi.writeBytes(data, n);
  }
  digitalWrite(pin_cs, HIGH);
  spi.endTransaction();
}

static void cmd1(uint8_t c, uint8_t d) { cmd(c, &d, 1); }

bool lcd_begin(const String& type, int sck, int mosi, int cs, int dc, int rst, int bl, int rotation, int& w, int& h) {
  if (sck < 0 || mosi < 0 || cs < 0 || dc < 0) return false;
  lcd_end();
  pin_cs = cs;
  pin_dc = dc;
  pin_bl = bl;
  pinMode(cs, OUTPUT);
  digitalWrite(cs, HIGH);
  pinMode(dc, OUTPUT);
  spi.begin(sck, -1, mosi, -1);
  if (rst >= 0) {
    pinMode(rst, OUTPUT);
    digitalWrite(rst, HIGH);
    delay(5);
    digitalWrite(rst, LOW);
    delay(20);
    digitalWrite(rst, HIGH);
    delay(150);
  }
  bool ili = type == "ili9341";
  cmd(0x01);  // software reset
  delay(150);
  cmd(0x11);  // sleep out
  delay(120);
  cmd1(0x3A, 0x55);  // 16 bit/pixel
  static const uint8_t madctl[4] = {0x00, 0x60, 0xC0, 0xA0};  // MX/MY/MV per rotation
  cmd1(0x36, madctl[rotation & 3] | (ili ? 0x08 : 0x00));     // ILI9341 panels are BGR
  if (!ili) cmd(0x21);  // ST7789V IPS: inversion on (as the Pi's fbtft driver does)
  cmd(0x13);            // normal display mode
  cmd(0x29);            // display on
  delay(20);
  if (bl >= 0) {
    pinMode(bl, OUTPUT);
    digitalWrite(bl, HIGH);
  }
  w = (rotation & 1) ? 320 : 240;
  h = (rotation & 1) ? 240 : 320;
  up = true;
  log_i("lcd: %s %dx%d (rotation %d) on SCK %d MOSI %d CS %d DC %d RST %d", type.c_str(), w, h, rotation, sck,
        mosi, cs, dc, rst);
  return true;
}

void lcd_push(const Canvas& c) {
  if (!up) return;
  uint8_t ca[4] = {0, 0, (uint8_t)((c.w - 1) >> 8), (uint8_t)((c.w - 1) & 0xFF)};
  uint8_t ra[4] = {0, 0, (uint8_t)((c.h - 1) >> 8), (uint8_t)((c.h - 1) & 0xFF)};
  cmd(0x2A, ca, 4);
  cmd(0x2B, ra, 4);
  spi.beginTransaction(SPISettings(SPI_HZ, MSBFIRST, SPI_MODE0));
  digitalWrite(pin_cs, LOW);
  digitalWrite(pin_dc, LOW);
  spi.write(0x2C);  // memory write
  digitalWrite(pin_dc, HIGH);
  spi.writeBytes((const uint8_t*)const_cast<Canvas&>(c).pixels(), c.w * c.h * 2);
  digitalWrite(pin_cs, HIGH);
  spi.endTransaction();
}

void lcd_end() {
  if (!up) return;
  cmd(0x28);  // display off
  spi.end();
  up = false;
}
