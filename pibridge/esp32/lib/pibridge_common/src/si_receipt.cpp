#include "si_receipt.h"

#include <time.h>

// time of day HH:MM:SS (tenths dropped - the printer column is narrow)
static String clock(int32_t t) {
  if (t == si::NO_TIME) return "--:--:--";
  int32_t s = t / si::UNITS;
  char b[12];
  snprintf(b, sizeof b, "%02ld:%02ld:%02ld", (long)(s / 3600 % 24), (long)(s / 60 % 60), (long)(s % 60));
  return b;
}

// duration M:SS or H:MM:SS; "" when a time is missing
static String span(int32_t from, int32_t to) {
  if (from == si::NO_TIME || to == si::NO_TIME) return "";
  int32_t d = to - from;
  if (d < 0) d += 24 * 3600 * si::UNITS;  // over midnight
  int32_t s = d / si::UNITS;
  char b[12];
  if (s >= 3600) snprintf(b, sizeof b, "%ld:%02ld:%02ld", (long)(s / 3600), (long)(s / 60 % 60), (long)(s % 60));
  else snprintf(b, sizeof b, "%ld:%02ld", (long)(s / 60), (long)(s % 60));
  return b;
}

void si_receipt(const si::Card& c, const char* footer, Receipt& r, time_t read_at, bool reprint) {
  char b[48];
  const LcdFont& big = font32;
  const LcdFont& body = c.punches.size() <= 40 ? font32 : font20;
  r.feed(8);
  snprintf(b, sizeof b, "%lu", (unsigned long)c.number);
  r.text(b, big, Receipt::Center, Receipt::chars_per_line(big, 2) >= (int)strlen(b) ? 2 : 1);
  time_t t = read_at ? read_at : time(nullptr);
  String when;
  if (t > 1700000000) {
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(b, sizeof b, "%d.%m. %H:%M", &tm);
    when = b;
  }
  r.text_lr(reprint ? "DOTISK" : "", when.c_str(), font20);
  r.rule(3, 8);

  // "nn. ccc HH:MM:SS" left, split right (24 chars with the big font)
  r.text_lr(("Start   " + clock(c.start)).c_str(), "", body);
  int32_t prev = c.start;
  int i = 0;
  for (const si::Punch& p : c.punches) {
    snprintf(b, sizeof b, "%2d.%4u %s", ++i, (unsigned)p.code, clock(p.time).c_str());
    r.text_lr(b, span(prev, p.time).c_str(), body);
    if (p.time != si::NO_TIME) prev = p.time;
  }
  r.text_lr(("Cíl     " + clock(c.finish)).c_str(), span(prev, c.finish).c_str(), body);
  r.rule(3, 8);

  String total = span(c.start, c.finish);
  if (!total.isEmpty()) r.text(total.c_str(), big, Receipt::Center, 2);
  else r.text(c.start == si::NO_TIME ? "bez startu" : "bez cíle", big, Receipt::Center);
  size_t n = c.punches.size();
  snprintf(b, sizeof b, "%u %s", (unsigned)n, n == 1 ? "kontrola" : (n >= 2 && n <= 4) ? "kontroly" : "kontrol");
  r.text(b, font20, Receipt::Center);
  if (footer && *footer) {
    r.feed(4);
    r.text(footer, font20, Receipt::Center);
  }
  r.feed(16);
}
