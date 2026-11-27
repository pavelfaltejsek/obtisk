#include "si_protocol.h"

#include <algorithm>

namespace si {

// --- framing ---------------------------------------------------------------
uint16_t crc16(const uint8_t* d, size_t n) {
  // SportIdent CRC (polynomial 0x8005, processed in 16-bit words)
  if (n < 2) return 0;
  uint16_t crc = (d[0] << 8) | d[1];
  if (n == 2) return crc;
  size_t idx = 2;
  for (size_t k = n >> 1; k > 0; k--) {
    uint16_t value;
    if (k > 1) {
      value = (d[idx] << 8) | d[idx + 1];
      idx += 2;
    } else {
      value = (n & 1) ? (d[idx] << 8) : 0;
    }
    for (int i = 0; i < 16; i++) {
      bool carry = crc & 0x8000;
      crc = (uint16_t)((crc << 1) | ((value & 0x8000) ? 1 : 0));
      if (carry) crc ^= 0x8005;
      value = (uint16_t)(value << 1);
    }
  }
  return crc;
}

std::vector<uint8_t> frame(uint8_t cmd, const uint8_t* data, size_t n) {
  std::vector<uint8_t> out;
  out.reserve(n + 6);
  out.push_back(STX);
  out.push_back(cmd);
  out.push_back((uint8_t)n);
  if (n) out.insert(out.end(), data, data + n);
  uint16_t crc = crc16(out.data() + 1, n + 2);
  out.push_back(crc >> 8);
  out.push_back(crc & 0xFF);
  out.push_back(ETX);
  return out;
}

void FrameParser::feed(const uint8_t* data, size_t n, std::vector<Frame>& out) {
  buf.insert(buf.end(), data, data + n);
  if (buf.size() > 2048) buf.erase(buf.begin(), buf.end() - 512);  // garbage on the line
  for (;;) {
    auto it = std::find(buf.begin(), buf.end(), STX);
    if (it == buf.end()) {
      buf.clear();
      break;
    }
    buf.erase(buf.begin(), it);
    if (buf.size() >= 2 && buf[1] == STX) {  // STX STX preamble
      buf.erase(buf.begin());
      continue;
    }
    if (buf.size() < 3) break;
    uint8_t cmd = buf[1], len = buf[2];
    if (cmd < 0x80) {  // legacy (non-extended) frame: unsupported
      buf.erase(buf.begin());
      continue;
    }
    size_t total = 3 + len + 3;
    if (buf.size() < total) break;
    uint16_t crc = (buf[3 + len] << 8) | buf[4 + len];
    if (buf[total - 1] == ETX && crc16(&buf[1], 2 + len) == crc) {
      out.push_back({cmd, std::vector<uint8_t>(buf.begin() + 3, buf.begin() + 3 + len)});
      buf.erase(buf.begin(), buf.begin() + total);
    } else {
      buf.erase(buf.begin());  // resync on the next STX
    }
  }
}

// --- station ---------------------------------------------------------------
const char* mode_name(uint8_t m) {
  switch (m) {
    case 1: return "SIAC special";
    case 2: return "control";
    case 3: return "start";
    case 4: return "finish";
    case 5: return "readout";
    case 6: return "clear (old)";
    case 7: return "clear";
    case 10: return "check";
    case 11: return "printout";
    case 12: return "start trig";
    case 13: return "finish trig";
    case 0x12: return "beacon control";
    case 0x13: return "beacon start";
    case 0x14: return "beacon finish";
    case 0x15: return "beacon readout";
    default: return "unknown";
  }
}

void time_payload(const struct tm& tm, uint32_t usec, uint8_t out[7]) {
  uint32_t secs = (tm.tm_hour % 12) * 3600 + tm.tm_min * 60 + tm.tm_sec;  // within the half day
  out[0] = tm.tm_year % 100;
  out[1] = tm.tm_mon + 1;
  out[2] = tm.tm_mday;
  out[3] = (tm.tm_wday << 1) | (tm.tm_hour >= 12 ? 1 : 0);  // bits 1-3 weekday (Sunday = 0), bit 0 PM
  out[4] = secs >> 8;
  out[5] = secs & 0xFF;
  out[6] = (uint8_t)std::min<uint32_t>(255, usec * 256 / 1000000);
}

bool parse_time(const std::vector<uint8_t>& p, struct tm& tm, uint8_t& tss) {
  if (p.size() < 2 + 7) return false;
  const uint8_t* d = p.data() + 2;
  uint32_t secs = (d[4] << 8) | d[5];
  if (d[1] < 1 || d[1] > 12 || d[2] < 1 || d[2] > 31 || secs >= 12 * 3600) return false;
  tm = {};
  tm.tm_year = 100 + d[0];
  tm.tm_mon = d[1] - 1;
  tm.tm_mday = d[2];
  tm.tm_hour = secs / 3600 + (d[3] & 1 ? 12 : 0);
  tm.tm_min = secs / 60 % 60;
  tm.tm_sec = secs % 60;
  tm.tm_isdst = -1;
  tss = d[6];
  return true;
}

bool parse_system_data(const std::vector<uint8_t>& p, StationInfo& out) {
  if (p.size() < 3 + 0x75) return false;
  const uint8_t* mem = p.data() + 3;
  out.code = ((p[0] << 8) | p[1]) & 511;
  out.serial = ((uint32_t)mem[0] << 24) | ((uint32_t)mem[1] << 16) | (mem[2] << 8) | mem[3];
  for (int i = 0; i < 3; i++) out.firmware[i] = (mem[5 + i] >= 0x20 && mem[5 + i] < 0x7F) ? mem[5 + i] : '?';
  out.firmware[3] = 0;
  out.mode_id = mem[0x71] & 0x1F;  // bit 4 = beacon (SIAC Air+)
  uint8_t proto = mem[0x74];
  out.extended = proto & 0x01;
  out.autosend = proto & 0x02;
  out.handshake = proto & 0x04;
  return true;
}

// --- cards -----------------------------------------------------------------
static inline uint16_t word(const uint8_t* b, size_t i) { return (b[i] << 8) | b[i + 1]; }

void Card::resolve_half_day(int32_t now) {
  if (!twelve_hour) return;
  auto fix = [now](int32_t t) {
    if (t == NO_TIME) return t;
    int32_t best = NO_TIME;
    for (int32_t c : {t, t + HALF_DAY})
      if (c <= now + 10 * 60 * UNITS) best = std::max(best, c);
    return best == NO_TIME ? t : best;
  };
  start = fix(start);
  finish = fix(finish);
  check = fix(check);
  for (auto& p : punches) p.time = fix(p.time);
  twelve_hour = false;
}

// 4-byte punch record PTD CN PTH PTL (SI6/8/9/10/11/SIAC/pCard)
static bool punch4(const uint8_t* b, size_t n, size_t off, Punch& p) {
  if (off + 4 > n) return false;
  const uint8_t* r = b + off;
  bool ee = r[0] == 0xEE && r[1] == 0xEE && r[2] == 0xEE && r[3] == 0xEE;
  bool zero = !r[0] && !r[1] && !r[2] && !r[3];
  if (ee || zero) return false;
  uint8_t ptd = r[0];
  uint16_t cn = r[1];
  p.time = word(r, 2) * UNITS + HALF_DAY * (ptd & 0x01);
  if ((ptd & 0x80) && off + 153 < n) cn = b[off + 153];  // beacon start/finish: code stored in block 1
  p.code = cn + 256 * ((ptd >> 6) & 0x01);
  return true;
}

static int32_t time_only(const uint8_t* b, size_t n, size_t off) {
  Punch p;
  return punch4(b, n, off, p) ? p.time : NO_TIME;
}

static int32_t si5_time(const uint8_t* b, size_t off) {
  uint16_t w = word(b, off);
  return w == 0xEEEE ? NO_TIME : w * UNITS;
}

bool parse_si5(const uint8_t* d, size_t n, Card& card) {
  if (n < 128) return false;
  card = Card();
  uint32_t number = word(d, 4);
  uint8_t series = d[6];
  if (series != 1) number += 100000u * series;
  card.number = number;
  card.kind = "SI5";
  card.twelve_hour = true;
  card.start = si5_time(d, 19);
  card.finish = si5_time(d, 21);
  card.check = si5_time(d, 25);
  int cnt = std::max(0, std::min((int)d[23] - 1, 36));
  for (int k = 0; k < cnt; k++) {
    if (k < 30) {
      size_t bp = 32 + 3 * (k % 5) + 1 + (k / 5) * 16;
      card.punches.push_back({d[bp], si5_time(d, bp + 1)});
    } else {
      card.punches.push_back({d[32 + (k - 30) * 16], NO_TIME});  // punches 31-36 have no time
    }
  }
  return true;
}

bool parse_si6(const uint8_t* b, size_t n, Card& card) {
  if (n < 128) return false;
  card = Card();
  card.number = ((uint32_t)word(b, 10) << 16) | word(b, 12);
  card.kind = "SI6";
  card.start = time_only(b, n, 24);
  card.finish = time_only(b, n, 20);
  card.check = time_only(b, n, 28);
  int cnt = std::min((int)b[18], 192);
  for (int k = 0; k < cnt; k++) {
    Punch p;
    if (punch4(b, n, 128 + 4 * k, p)) card.punches.push_back(p);
  }
  return true;
}

void si9_blocks(const uint8_t* block0, std::vector<uint8_t>& blocks) {
  blocks.clear();
  if ((block0[24] & 0x0F) == 15) {  // SI10/11/SIAC
    static const uint8_t all[] = {0, 1, 4, 5, 6, 7};
    int cnt = std::min((int)block0[22], 128);
    int nb = std::min(2 + (cnt + 31) / 32, 6);
    blocks.assign(all, all + nb);
  } else {
    blocks = {0, 1};
  }
}

bool parse_si9(const uint8_t* b, size_t n, Card& card) {
  if (n < 128) return false;
  card = Card();
  card.number = ((uint32_t)b[25] << 16) | (b[26] << 8) | b[27];
  uint8_t series = b[24] & 0x0F;
  size_t base;
  int limit;
  switch (series) {
    case 1: card.kind = "SI9"; base = 56; limit = 50; break;
    case 2: card.kind = "SI8"; base = 136; limit = 30; break;
    case 4: card.kind = "pCard"; base = 176; limit = 20; break;
    case 6: card.kind = "tCard"; base = 56; limit = 25; break;
    case 15: card.kind = "SI10/11/SIAC"; base = 256; limit = 128; break;
    default: return false;
  }
  card.start = time_only(b, n, 12);
  card.finish = time_only(b, n, 16);
  card.check = time_only(b, n, 8);
  int cnt = std::min((int)b[22], limit);
  for (int k = 0; k < cnt; k++) {
    if (series == 6) {  // tCard: 8-byte records CN .. .. .. DT0 PTH PTL ..
      size_t off = base + 8 * k;
      if (off + 8 > n) break;
      if (b[off] == 0xEE && b[off + 1] == 0xEE && b[off + 2] == 0xEE && b[off + 3] == 0xEE) continue;
      card.punches.push_back({b[off], (int32_t)(word(b, off + 5) * UNITS + HALF_DAY * (b[off + 4] & 0x01))});
    } else {
      Punch p;
      if (punch4(b, n, base + 4 * k, p)) card.punches.push_back(p);
    }
  }
  return true;
}

bool parse_punch(const uint8_t* d, size_t n, PunchRecord& out) {
  if (n < 10) return false;
  uint8_t series = d[2];
  uint32_t card = (((uint32_t)d[2] << 24) | ((uint32_t)d[3] << 16) | (d[4] << 8) | d[5]) & 0x00FFFFFF;
  if (series >= 1 && series <= 4) card = word(d, 4) + 100000u * series;
  int32_t tenth = ((100 * d[9]) / 256 + 4) / 10;
  out.code = word(d, 0) & 511;
  out.card = card;
  out.time = HALF_DAY * (d[6] & 0x01) + word(d, 7) * UNITS + tenth;
  return true;
}

uint32_t detected_card_number(uint8_t cmd, const uint8_t* d, size_t n) {
  if (n < 6) return 0;
  if (cmd == CMD_SI5_DETECTED) {  // SI2 = card series (CNS), SI1 SI0 = number; same rule as parse_si5
    uint32_t number = word(d, 4);
    uint8_t series = d[3];
    return series > 1 ? number + 100000u * series : number;
  }
  return ((uint32_t)d[3] << 16) | (d[4] << 8) | d[5];
}

const char* detected_kind(uint8_t cmd) {
  switch (cmd) {
    case CMD_SI5_DETECTED: return "SI5";
    case CMD_SI6_DETECTED: return "SI6";
    case CMD_SI9_DETECTED: return "SI8+";
    default: return "";
  }
}

// --- MeOS TCP input --------------------------------------------------------
static uint32_t scale(int32_t t, int units) {
  if (t == NO_TIME) return 0;
  return units == UNITS ? (uint32_t)t : (uint32_t)((int64_t)t * units / UNITS);
}

static void put16(std::vector<uint8_t>& v, uint16_t x) {
  v.push_back(x & 0xFF);
  v.push_back(x >> 8);
}

static void put32(std::vector<uint8_t>& v, uint32_t x) {
  for (int i = 0; i < 4; i++) v.push_back((x >> (8 * i)) & 0xFF);
}

static void rec(std::vector<uint8_t>& v, uint8_t type, uint16_t code, uint32_t card, uint32_t day, uint32_t t) {
  v.push_back(type);
  put16(v, code);
  put32(v, card);
  put32(v, day);
  put32(v, t);
}

std::vector<uint8_t> meos_punch(uint16_t code, uint32_t card, int32_t t, int units) {
  std::vector<uint8_t> v;
  rec(v, 0, code, card, 0, scale(t, units));
  return v;
}

bool meos_card(const Card& card, int units, std::vector<uint8_t>& out) {
  std::vector<Punch> pts;
  if (card.check != NO_TIME) pts.push_back({CODE_CHECK, card.check});
  if (card.start != NO_TIME) pts.push_back({CODE_START, card.start});
  pts.insert(pts.end(), card.punches.begin(), card.punches.end());
  if (card.finish != NO_TIME) pts.push_back({CODE_FINISH, card.finish});
  if (pts.size() > 192) pts.resize(192);
  if (pts.size() < 2) return false;
  out.clear();
  rec(out, 64, (uint16_t)pts.size(), card.number, 0, 0);
  for (auto& p : pts) {
    put32(out, p.code);
    put32(out, scale(p.time, units));
  }
  return true;
}

String fmt_time(int32_t t) {
  if (t == NO_TIME) return "-";
  int32_t s = t / UNITS, d = t % UNITS;
  char buf[16];
  if (d)
    snprintf(buf, sizeof buf, "%02ld:%02ld:%02ld.%ld", (long)(s / 3600), (long)(s / 60 % 60), (long)(s % 60), (long)d);
  else
    snprintf(buf, sizeof buf, "%02ld:%02ld:%02ld", (long)(s / 3600), (long)(s / 60 % 60), (long)(s % 60));
  return buf;
}

}  // namespace si
