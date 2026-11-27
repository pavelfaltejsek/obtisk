#include "escpos.h"

// Unicode code points of PC852 bytes 0x80..0xFF (generated from Python's cp852 codec)
static const uint16_t CP852_HIGH[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x016F, 0x0107, 0x00E7,
    0x0142, 0x00EB, 0x0150, 0x0151, 0x00EE, 0x0179, 0x00C4, 0x0106,
    0x00C9, 0x0139, 0x013A, 0x00F4, 0x00F6, 0x013D, 0x013E, 0x015A,
    0x015B, 0x00D6, 0x00DC, 0x0164, 0x0165, 0x0141, 0x00D7, 0x010D,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x0104, 0x0105, 0x017D, 0x017E,
    0x0118, 0x0119, 0x00AC, 0x017A, 0x010C, 0x015F, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x00C1, 0x00C2, 0x011A,
    0x015E, 0x2563, 0x2551, 0x2557, 0x255D, 0x017B, 0x017C, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x0102, 0x0103,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x00A4,
    0x0111, 0x0110, 0x010E, 0x00CB, 0x010F, 0x0147, 0x00CD, 0x00CE,
    0x011B, 0x2518, 0x250C, 0x2588, 0x2584, 0x0162, 0x016E, 0x2580,
    0x00D3, 0x00DF, 0x00D4, 0x0143, 0x0144, 0x0148, 0x0160, 0x0161,
    0x0154, 0x00DA, 0x0155, 0x0170, 0x00FD, 0x00DD, 0x0163, 0x00B4,
    0x00AD, 0x02DD, 0x02DB, 0x02C7, 0x02D8, 0x00A7, 0x00F7, 0x00B8,
    0x00B0, 0x00A8, 0x02D9, 0x0171, 0x0158, 0x0159, 0x25A0, 0x00A0};

const char* const ESCPOS_TEST_TEXT =
    "TM-T88V bridge test (ESP32-S3)\n"
    "Příliš žluťoučký kůň úpěl ďábelské ódy\n"
    "PŘÍLIŠ ŽLUŤOUČKÝ KŮŇ ÚPĚL ĎÁBELSKÉ ÓDY\n"
    "123456789012345678901234567890123456789012\n";

static uint8_t to_pc852(uint32_t cp) {
  if (cp < 0x80) return cp;
  for (int i = 0; i < 128; i++)
    if (CP852_HIGH[i] == cp) return 0x80 + i;
  return '?';
}

std::vector<uint8_t> utf8_to_pc852(const char* s, size_t n) {
  std::vector<uint8_t> out;
  out.reserve(n);
  for (size_t i = 0; i < n;) {
    uint8_t c = s[i];
    uint32_t cp;
    int len;
    if (c < 0x80) cp = c, len = 1;
    else if ((c & 0xE0) == 0xC0) cp = c & 0x1F, len = 2;
    else if ((c & 0xF0) == 0xE0) cp = c & 0x0F, len = 3;
    else if ((c & 0xF8) == 0xF0) cp = c & 0x07, len = 4;
    else cp = '?', len = 1;
    if (i + len > n) break;
    for (int k = 1; k < len; k++) cp = (cp << 6) | (s[i + k] & 0x3F);
    if (cp == '\r' && i + 1 < n && s[i + 1] == '\n') {  // CRLF -> LF
      i++;
      continue;
    }
    out.push_back(to_pc852(cp));
    i += len;
  }
  return out;
}

std::vector<uint8_t> escpos_render_text(const String& text, bool cut, bool big) {
  std::vector<uint8_t> out = {0x1B, '@', 0x1B, 't', 18};  // init, PC852
  if (big) out.insert(out.end(), {0x1D, '!', 0x11});
  auto body = utf8_to_pc852(text.c_str(), text.length());
  out.insert(out.end(), body.begin(), body.end());
  out.insert(out.end(), {0x1D, '!', 0x00, '\n', '\n'});
  if (cut) out.insert(out.end(), {0x1D, 'V', 66, 0});  // feed + partial cut
  return out;
}

bool escpos_is_plain_text(const uint8_t* d, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (d[i] < 0x20 && d[i] != '\t' && d[i] != '\n' && d[i] != '\r') return false;
  // must also be valid UTF-8 (like data.decode("utf-8") on the Pi)
  for (size_t i = 0; i < n;) {
    uint8_t c = d[i];
    int len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
    if (!len || i + len > n) return false;
    for (int k = 1; k < len; k++)
      if ((d[i + k] & 0xC0) != 0x80) return false;
    i += len;
  }
  return true;
}
