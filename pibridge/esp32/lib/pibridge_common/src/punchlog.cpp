#include "punchlog.h"

#include <deque>

#include "events.h"
#include "si_protocol.h"

static constexpr size_t MAX_PUNCHES = 3000;
static constexpr size_t MAX_PER_POLL = 500;

struct LoggedPunch {
  uint32_t id;
  uint32_t card;
  int32_t time;      // tenths since midnight
  uint32_t date;     // YYYYMMDD from the device clock, 0 = clock not synced
  uint16_t code;
  uint8_t mode;      // station mode id
};

static SemaphoreHandle_t mtx;
static std::deque<LoggedPunch> log_;
static uint32_t next_n = 1;
static struct {
  uint32_t ms = 0;
  const char* proto = "";
  String from;
  uint32_t last_id = 0;  // lastId MeOS asked with
  uint32_t returned = 0;
} last_poll;

void punchlog_begin() {
  if (!mtx) mtx = xSemaphoreCreateMutex();
}

void punchlog_add(uint16_t code, uint32_t card, int32_t t, uint8_t station_mode) {
  if (!code || !card || t < 0) return;
  time_t now = time(nullptr);
  uint32_t date = 0;
  if (now > 1700000000) {
    struct tm tm;
    localtime_r(&now, &tm);
    date = (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
  }
  xSemaphoreTake(mtx, portMAX_DELAY);
  LoggedPunch p{events_boot() * 100000 + next_n++, card, t, date, code, station_mode};
  log_.push_back(p);
  if (log_.size() > MAX_PUNCHES) log_.pop_front();
  xSemaphoreGive(mtx);
}

static void note_poll(const char* proto, uint32_t last_id, uint32_t n, const String& remote) {
  last_poll.ms = millis();
  last_poll.proto = proto;
  last_poll.from = remote;
  last_poll.last_id = last_id;
  last_poll.returned = n;
}

static String date_str(uint32_t d) {
  char b[12];
  if (!d) return "2000-01-01";
  snprintf(b, sizeof b, "%04u-%02u-%02u", (unsigned)(d / 10000), (unsigned)(d / 100 % 100), (unsigned)(d % 100));
  return b;
}

static String hms(int32_t t) {
  char b[12];
  int32_t s = t / si::UNITS;
  snprintf(b, sizeof b, "%02d:%02d:%02d", (int)(s / 3600 % 24), (int)(s / 60 % 60), (int)(s % 60));
  return b;
}

String punchlog_roc(uint32_t last_id, const String& date, const String& zero_time, const String& remote) {
  // MeOS sends the competition date and zero time; skip punches from other days / before the start
  uint32_t want_date = 0;
  int y, m, d;
  if (sscanf(date.c_str(), "%d-%d-%d", &y, &m, &d) == 3) want_date = y * 10000 + m * 100 + d;
  int32_t zero = -1;
  int hh, mm, ss = 0;
  if (sscanf(zero_time.c_str(), "%d:%d:%d", &hh, &mm, &ss) >= 2) zero = (hh * 3600 + mm * 60 + ss) * si::UNITS;

  String out;
  uint32_t n = 0;
  xSemaphoreTake(mtx, portMAX_DELAY);
  for (auto& p : log_) {
    if (p.id <= last_id) continue;
    if (want_date && p.date && p.date != want_date) continue;
    if (zero >= 0 && p.time < zero) continue;
    out += String(p.id) + ";" + p.code + ";" + p.card + ";" + date_str(p.date) + " " + hms(p.time) + "\r\n";
    if (++n >= MAX_PER_POLL) break;
  }
  note_poll("ROC", last_id, n, remote);
  xSemaphoreGive(mtx);
  return out;
}

String punchlog_mip(uint32_t last_id, const String& remote) {
  String body;
  uint32_t n = 0, top = last_id;
  xSemaphoreTake(mtx, portMAX_DELAY);
  for (auto& p : log_) {
    if (p.id <= last_id) continue;
    body += "<p><code>" + String(p.code) + "</code><card>" + String(p.card) + "</card><time>" + String(p.time) +
            "</time>";
    switch (p.mode & 0x0F) {
      case si::MODE_START: body += "<type>start</type>"; break;
      case si::MODE_FINISH: body += "<type>finish</type>"; break;
      case si::MODE_CHECK: body += "<type>check</type>"; break;
    }
    body += "</p>\n";
    top = p.id;
    if (++n >= MAX_PER_POLL) break;
  }
  note_poll("MIP", last_id, n, remote);
  xSemaphoreGive(mtx);
  return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<MIPData lastid=\"" + String(top) + "\">\n" + body +
         "</MIPData>\n";
}

void punchlog_json(JsonObject o) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  o["stored"] = log_.size();
  if (!log_.empty()) o["last_id"] = log_.back().id;
  if (last_poll.ms) {
    o["poll_ago_s"] = (millis() - last_poll.ms) / 1000;
    o["poll_proto"] = last_poll.proto;
    o["poll_from"] = last_poll.from;
    o["poll_last_id"] = last_poll.last_id;
    o["poll_returned"] = last_poll.returned;
  }
  xSemaphoreGive(mtx);
}
