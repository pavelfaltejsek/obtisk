#include "uplink.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>

#include "battery.h"
#include "config.h"
#include "events.h"
#include "net.h"
#include "station.h"

static SemaphoreHandle_t mtx;
static TaskHandle_t task;

static struct {
  String state = "starting";  // off | no wifi | no target | idle | sending | connected | error
  String error;
  String target;
  uint32_t sent = 0;
  int last_http = 0;
  String last_reply;
  uint32_t last_ok_ms = 0;
  bool ok = false;
} up;

static void set(const String& state, const String& err = "", bool ok = false) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  up.state = state;
  up.error = err;
  up.ok = ok;
  if (ok) up.last_ok_ms = millis();
  xSemaphoreGive(mtx);
}

bool uplink_ok() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  bool ok = up.ok;
  xSemaphoreGive(mtx);
  return ok;
}

void uplink_json(JsonObject o) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  o["state"] = up.state;
  o["error"] = up.error;
  o["target"] = up.target;
  o["sent"] = up.sent;
  if (up.last_http) o["last_http"] = up.last_http;
  if (!up.last_reply.isEmpty()) o["last_reply"] = up.last_reply;
  if (up.last_ok_ms) o["last_ok_s"] = (millis() - up.last_ok_ms) / 1000;
  xSemaphoreGive(mtx);
  o["pending"] = events_pending();
}

static String iso_time(time_t t) {
  if (!t) return "";
  struct tm tm;
  localtime_r(&t, &tm);
  char buf[32];
  strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%S%z", &tm);  // +0100 -> make it +01:00
  size_t n = strlen(buf);
  if (n > 2) {
    memmove(buf + n - 1, buf + n - 2, 3);
    buf[n - 2] = ':';
  }
  return buf;
}

static void common_fields(JsonObject o, const Config& c) {
  o["device"] = c.device_id;
  o["boot"] = events_boot();
  BatteryState b = battery_get();
  if (b.present) {
    JsonObject bat = o["battery"].to<JsonObject>();
    bat["mv"] = b.mv;
    bat["pct"] = b.pct;
  } else {
    o["battery"] = nullptr;
  }
  o["rssi"] = WiFi.RSSI();
  o["queued"] = events_pending();
}

// --- announce (HTTP POST) ----------------------------------------------------
static NetworkClient plain;
static NetworkClientSecure tls;

static int post(const Config& c, const String& body, String& reply) {
  HTTPClient http;
  bool https = c.url.startsWith("https://");
  if (https) tls.setInsecure();  // no CA store on the device; the token is still encrypted
  if (!(https ? http.begin(tls, c.url) : http.begin(plain, c.url))) return -100;
  http.setConnectTimeout(4000);
  http.setTimeout(5000);
  http.setReuse(true);
  http.addHeader("Content-Type", "application/json");
  if (!c.token.isEmpty()) http.addHeader("Authorization", "Bearer " + c.token);
  int code = http.POST(body);
  reply = code > 0 ? http.getString().substring(0, 200) : HTTPClient::errorToString(code);
  http.end();
  return code;
}

static String event_body(const Event& e, const Config& c) {
  JsonDocument d;
  JsonObject o = d.to<JsonObject>();
  o["type"] = ev_type_name(e.type);
  o["seq"] = e.seq;
  o["card"] = e.card;
  if (!e.kind.isEmpty()) o["kind"] = e.kind;
  o["station"] = e.station;
  if (e.type == EvType::Punch) {
    o["code"] = e.code;
    o["punch_time"] = e.punch_time;
  }
  if (e.ts) o["time"] = iso_time(e.ts);
  else o["time"] = nullptr;
  o["age_s"] = (millis() - e.ms) / 1000;
  if (e.sim) o["simulated"] = true;
  common_fields(o, c);
  String s;
  serializeJson(d, s);
  return s;
}

static String status_body(const Config& c) {
  JsonDocument d;
  JsonObject o = d.to<JsonObject>();
  o["type"] = "status";
  o["fw"] = FW_VERSION;
  o["uptime_s"] = millis() / 1000;
  time_t now = time(nullptr);
  if (now > 1700000000) o["time"] = iso_time(now);
  else o["time"] = nullptr;
  station_json(o["sistation"].to<JsonObject>());
  common_fields(o, c);
  String s;
  serializeJson(d, s);
  return s;
}

static void record_http(int code, const String& reply) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  up.last_http = code;
  up.last_reply = reply;
  xSemaphoreGive(mtx);
}

// returns ms to wait before the next round
static uint32_t announce_round(const Config& c, uint32_t& backoff, uint32_t& next_heartbeat) {
  if (c.url.isEmpty()) {
    set("no target", "set the announce URL");
    return 2000;
  }
  Event e;
  if (events_front(e)) {
    set("sending");
    String reply;
    int code = post(c, event_body(e, c), reply);
    record_http(code, reply);
    if (code >= 200 && code < 300) {
      events_done(e.seq, EvState::Sent);
      xSemaphoreTake(mtx, portMAX_DELAY);
      up.sent++;
      xSemaphoreGive(mtx);
      set("idle", "", true);
      backoff = 0;
      return 0;
    }
    if (code >= 400 && code < 500 && code != 408 && code != 429) {
      // the server refused this one for good (bad token, bad data) - don't block the queue
      events_done(e.seq, EvState::Rejected, "HTTP " + String(code));
      set("error", "HTTP " + String(code) + " " + reply);
      return 1000;
    }
    backoff = backoff ? min(backoff * 2, (uint32_t)60000) : 2000;
    set("error", code > 0 ? "HTTP " + String(code) : reply);
    return backoff;
  }
  if (c.heartbeat_s && (int32_t)(millis() - next_heartbeat) >= 0) {
    next_heartbeat = millis() + c.heartbeat_s * 1000UL;
    String reply;
    int code = post(c, status_body(c), reply);
    record_http(code, reply);
    bool ok = code >= 200 && code < 300;
    set(ok ? "idle" : "error", ok ? "" : (code > 0 ? "HTTP " + String(code) : reply), ok);
    return 0;
  }
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (up.state == "starting" || up.state == "no wifi" || up.state == "no target") up.state = "idle";
  xSemaphoreGive(mtx);
  return 1000;
}

// --- MeOS TCP input ----------------------------------------------------------
static NetworkClient meos;

static uint32_t meos_round(const Config& c, uint32_t& backoff) {
  if (c.meos_host.isEmpty()) {
    set("no target", "set the MeOS host");
    return 2000;
  }
  if (!meos.connected()) {
    meos.stop();
    set("connecting");
    if (!meos.connect(c.meos_host.c_str(), c.meos_port, 4000)) {
      backoff = backoff ? min(backoff * 2, (uint32_t)30000) : 3000;
      set("error", "cannot connect to MeOS " + c.meos_host + ":" + String(c.meos_port));
      return backoff;
    }
    meos.setNoDelay(true);
    log_i("connected to MeOS %s:%u", c.meos_host.c_str(), c.meos_port);
    set("connected", "", true);
    backoff = 0;
  }
  while (meos.available()) meos.read();  // MeOS never sends anything; keep the buffer empty
  Event e;
  if (!events_front(e)) {
    set("connected", "", true);
    return 1000;
  }
  size_t n = meos.write(e.record.data(), e.record.size());
  if (n != e.record.size()) {
    meos.stop();
    set("error", "MeOS connection lost");
    return 1000;
  }
  events_done(e.seq, EvState::Sent);
  xSemaphoreTake(mtx, portMAX_DELAY);
  up.sent++;
  xSemaphoreGive(mtx);
  log_i("sent %s %u to MeOS", ev_type_name(e.type), (unsigned)e.card);
  set("connected", "", true);
  return 0;
}

// --- task --------------------------------------------------------------------
static void uplink_task(void*) {
  uint32_t gen = 0;
  Mode mode = Mode::Off;
  Config c;
  uint32_t backoff = 0, next_heartbeat = 0;
  for (;;) {
    if (gen != g_cfg_gen) {
      gen = g_cfg_gen;
      Config n = config_get();
      bool target_changed = n.mode != c.mode || n.url != c.url || n.meos_host != c.meos_host ||
                            n.meos_port != c.meos_port || n.units != c.units;
      if (n.mode != mode) events_clear_pending();   // queued items are in the old mode's format
      if (target_changed) {
        meos.stop();
        plain.stop();
        tls.stop();
        backoff = 0;
        next_heartbeat = millis() + 3000;
      }
      c = n;
      mode = c.mode;
      xSemaphoreTake(mtx, portMAX_DELAY);
      up.target = mode == Mode::Announce ? c.url
                : mode == Mode::Meos     ? c.meos_host + ":" + String(c.meos_port)
                                         : "";
      xSemaphoreGive(mtx);
    }
    uint32_t wait_ms;
    if (mode == Mode::Off) {
      meos.stop();
      set("off");
      wait_ms = 2000;
    } else if (!net_connected()) {
      if (meos.connected()) meos.stop();
      set("no wifi");
      wait_ms = 1000;
    } else if (mode == Mode::Announce) {
      wait_ms = announce_round(c, backoff, next_heartbeat);
    } else {
      wait_ms = meos_round(c, backoff);
    }
    // sleep until the timeout or a new event / config change
    if (wait_ms) {
      uint32_t start = millis();
      while (millis() - start < wait_ms && gen == g_cfg_gen) {
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(min(wait_ms, (uint32_t)250))) && backoff == 0) break;
      }
    }
  }
}

void uplink_begin() {
  mtx = xSemaphoreCreateMutex();
  xTaskCreate(uplink_task, "uplink", 12288, nullptr, 3, &task);
  events_set_listener(task);
}
