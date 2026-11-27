#include "events.h"

#include <Preferences.h>

#include <deque>

volatile uint32_t g_last_event_ms = 0;

static constexpr size_t MAX_PENDING = 500;
static constexpr size_t MAX_HISTORY = 30;

static SemaphoreHandle_t mtx;
static std::deque<Event> pending;
static std::deque<Event> history;   // copies without the MeOS record
static uint32_t next_seq = 1;
static uint32_t boot = 0;
static TaskHandle_t listener = nullptr;

const char* ev_type_name(EvType t) {
  switch (t) {
    case EvType::Card: return "card";
    case EvType::Punch: return "punch";
    default: return "fail";
  }
}

static const char* state_name(EvState s) {
  switch (s) {
    case EvState::Pending: return "pending";
    case EvState::Sent: return "sent";
    case EvState::Rejected: return "rejected";
    case EvState::Dropped: return "dropped";
    default: return "local";
  }
}

void events_begin() {
  mtx = xSemaphoreCreateMutex();
  // boot counter: (device, boot, seq) is unique, so the server can de-duplicate retries
  Preferences p;
  p.begin("sibridge", false);
  boot = p.getUInt("boot", 0) + 1;
  p.putUInt("boot", boot);
  p.end();
}

void events_set_listener(TaskHandle_t task) { listener = task; }

uint32_t events_boot() { return boot; }

static void set_history_state(uint32_t seq, EvState st, const String& err) {
  for (auto& h : history)
    if (h.seq == seq) {
      h.state = st;
      if (!err.isEmpty()) h.error = err;
    }
}

void events_push(Event e, bool deliver) {
  e.ms = millis();
  time_t now = time(nullptr);
  e.ts = now > 1700000000 ? now : 0;
  e.state = deliver ? EvState::Pending : EvState::Local;
  xSemaphoreTake(mtx, portMAX_DELAY);
  e.seq = next_seq++;
  Event h = e;
  h.record.clear();
  h.record.shrink_to_fit();
  history.push_front(h);
  if (history.size() > MAX_HISTORY) history.pop_back();
  if (deliver) {
    if (pending.size() >= MAX_PENDING) {
      set_history_state(pending.front().seq, EvState::Dropped, "queue full");
      pending.pop_front();
    }
    pending.push_back(std::move(e));
  }
  xSemaphoreGive(mtx);
  g_last_event_ms = millis();
  if (deliver && listener) xTaskNotifyGive(listener);
}

bool events_front(Event& out) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  bool ok = !pending.empty();
  if (ok) out = pending.front();
  xSemaphoreGive(mtx);
  return ok;
}

void events_done(uint32_t seq, EvState st, const String& err) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (!pending.empty() && pending.front().seq == seq) pending.pop_front();
  set_history_state(seq, st, err);
  xSemaphoreGive(mtx);
}

size_t events_pending() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  size_t n = pending.size();
  xSemaphoreGive(mtx);
  return n;
}

void events_clear_pending() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  for (auto& e : pending) set_history_state(e.seq, EvState::Dropped, "mode changed");
  pending.clear();
  xSemaphoreGive(mtx);
}

void events_history_json(JsonArray arr) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  uint32_t now = millis();
  for (auto& e : history) {
    JsonObject o = arr.add<JsonObject>();
    o["seq"] = e.seq;
    o["type"] = ev_type_name(e.type);
    o["state"] = state_name(e.state);
    o["card"] = e.card;
    if (!e.kind.isEmpty()) o["kind"] = e.kind;
    if (e.type == EvType::Punch) {
      o["code"] = e.code;
      o["punch_time"] = e.punch_time;
    }
    if (e.punches || !e.start.isEmpty()) {
      o["punches"] = e.punches;
      o["start"] = e.start;
      o["finish"] = e.finish;
    }
    if (!e.error.isEmpty()) o["error"] = e.error;
    if (e.ts) {
      struct tm tm;
      localtime_r(&e.ts, &tm);
      char buf[12];
      strftime(buf, sizeof buf, "%H:%M:%S", &tm);
      o["time"] = buf;
    }
    o["age_s"] = (now - e.ms) / 1000;
    if (e.sim) o["simulated"] = true;
  }
  xSemaphoreGive(mtx);
}
