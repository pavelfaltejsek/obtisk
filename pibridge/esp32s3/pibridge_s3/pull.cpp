#include "pull.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <WiFi.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha256.h>

#include <deque>

#include "config.h"
#include "net.h"
#include "notice.h"
#include "printer_server.h"
#include "usb_printer.h"

static constexpr int PROTO = 1;
static constexpr size_t MAX_RESPONSE = 64 * 1024;       // we tell the server; PSRAM holds it
static constexpr size_t INLINE_MAX = 16 * 1024;         // bigger jobs are downloaded separately
static constexpr size_t MAX_JOB_BYTES = 4 * 1024 * 1024;
static constexpr size_t PRINTED_KEEP = 32;
static constexpr uint32_t BACKOFF_MS[] = {1000, 2000, 4000, 8000, 16000, 30000};
static constexpr uint32_t AUTH_RETRY_MS = 60000;

// Mozilla root CA bundle compiled into the core's mbedtls (CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_FULL)
extern const uint8_t crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

struct PrintJob {
  String id;
  String b64;          // inline data, empty = download /jobs/{id}/data
  size_t bytes = 0;    // 0 = unknown
  String sha256;
  uint8_t copies = 1;
};

static SemaphoreHandle_t mtx;          // st, display, in_progress, printed
static QueueHandle_t jobq;             // PrintJob*
static TaskHandle_t pull_handle;

static struct {
  String state = "off";                // off | no wifi | online | error | auth error
  String error;
  String url;
  uint32_t since_ms = 0;
  uint32_t last_ok_ms = 0;
  uint64_t cursor = 0;
  uint32_t pulls = 0, events = 0, printed = 0, failed = 0;
  uint32_t acks = 0, ack_failed = 0;   // acks the server answered 2xx / gave up on
  String last_job;
  String last_ack;                     // "<id> <status> -> HTTP <code> <reply>" of the last ack attempt
  String printer = "none";             // last printer state sent to the server
} st;

static JsonDocument display_doc;       // last server `display` object
static bool has_display = false;
static std::deque<String> in_progress; // job ids queued / printing
static std::deque<String> printed;     // ids of the last printed jobs (NVS: no double print after reboot)

static void set_state(const String& state, const String& err = "") {
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (st.state != state) st.since_ms = millis();
  st.state = state;
  st.error = err;
  if (state == "online") st.last_ok_ms = millis();
  xSemaphoreGive(mtx);
}

static bool contains(const std::deque<String>& q, const String& id) {
  for (auto& x : q)
    if (x == id) return true;
  return false;
}

static void load_printed() {
  Preferences p;
  if (!p.begin("pull", true)) return;
  String s = p.isKey("ids") ? p.getString("ids", "") : "";
  p.end();
  int from = 0;
  while (from < (int)s.length()) {
    int to = s.indexOf('\n', from);
    if (to < 0) to = s.length();
    if (to > from) printed.push_back(s.substring(from, to));
    from = to + 1;
  }
  while (printed.size() > PRINTED_KEEP) printed.pop_front();
}

static void save_printed() {
  String s;
  xSemaphoreTake(mtx, portMAX_DELAY);
  for (auto& id : printed) s += id + "\n";
  xSemaphoreGive(mtx);
  Preferences p;
  if (!p.begin("pull", false)) return;
  p.putString("ids", s);
  p.end();
}

// printer state for the heartbeat: ok | paper_near_end | offline | error | none
static String printer_state() {
  JsonDocument d;
  JsonObject o = d.to<JsonObject>();
  usb_printer_json(o);
  if (!(o["present"] | false)) return "none";
  if (o["error"] | false) return "error";
  if (o["online"].is<bool>() && !o["online"].as<bool>()) return "offline";
  if (o["paper_low"] | false) return "paper_near_end";
  return "ok";
}

// --- HTTP --------------------------------------------------------------------
struct Conn {
  NetworkClient plain;
  NetworkClientSecure tls;
  void stop() {
    plain.stop();
    tls.stop();
  }
};

static bool begin(HTTPClient& http, Conn& conn, const String& url, const String& token, uint32_t timeout_ms,
                  bool insecure) {
  bool https = url.startsWith("https://");
  if (https) {
    // public HTTPS server: verify against the root CA bundle (no date check before NTP: mbedtls is
    // built without MBEDTLS_HAVE_TIME_DATE); pull_insecure only for self-signed test servers
    if (insecure) conn.tls.setInsecure();
    else conn.tls.setCACertBundle(crt_bundle_start, crt_bundle_end - crt_bundle_start);
  }
  if (!(https ? http.begin(conn.tls, url) : http.begin(conn.plain, url))) return false;
  http.setConnectTimeout(5000);
  http.setTimeout((uint16_t)min<uint32_t>(timeout_ms, 60000));
  http.setReuse(true);                 // keep-alive: one TLS handshake, not one per poll
  if (!token.isEmpty()) http.addHeader("Authorization", "Bearer " + token);
  return true;
}

static int post_json(Conn& conn, const String& url, const String& token, const String& body,
                     uint32_t timeout_ms, bool insecure, String& reply) {
  HTTPClient http;
  if (!begin(http, conn, url, token, timeout_ms, insecure)) return -100;
  http.addHeader("Content-Type", "application/json");
  int code = http.POST(body);
  if (code > 0) {
    int len = http.getSize();
    if (len > (int)MAX_RESPONSE) {
      http.end();
      conn.stop();
      reply = "response too big";
      return -101;
    }
    reply = http.getString();
  } else {
    reply = HTTPClient::errorToString(code);
    conn.stop();
  }
  http.end();
  return code;
}

// --- print worker --------------------------------------------------------------
static Conn job_conn;

static String hex(const uint8_t* d, size_t n) {
  static const char* H = "0123456789abcdef";
  String s;
  s.reserve(n * 2);
  for (size_t i = 0; i < n; i++) {
    s += H[d[i] >> 4];
    s += H[d[i] & 15];
  }
  return s;
}

static uint8_t* download(const Config& c, const String& id, size_t& len, String& err) {
  HTTPClient http;
  if (!begin(http, job_conn, c.pull_url + "/jobs/" + id + "/data", c.pull_token, 20000, c.pull_insecure)) {
    err = "download: bad url";
    return nullptr;
  }
  int code = http.GET();
  if (code != 200) {
    err = "download: " + (code > 0 ? "HTTP " + String(code) : HTTPClient::errorToString(code));
    http.end();
    job_conn.stop();
    return nullptr;
  }
  int size = http.getSize();
  if (size == 0 || size > (int)MAX_JOB_BYTES) {
    err = size ? "download: job too big" : "download: empty";
    http.end();
    job_conn.stop();
    return nullptr;
  }
  size_t cap = size > 0 ? size : 64 * 1024;
  uint8_t* buf = (uint8_t*)ps_malloc(cap);
  NetworkClient* s = http.getStreamPtr();
  len = 0;
  uint32_t last = millis();
  while (buf && (size < 0 || len < (size_t)size) && millis() - last < 15000) {
    if (size < 0 && len == cap) {      // chunked / no length: grow
      if (cap >= MAX_JOB_BYTES) break;
      uint8_t* nb = (uint8_t*)ps_realloc(buf, cap * 2);
      if (!nb) break;
      buf = nb;
      cap *= 2;
    }
    int avail = s->available();
    if (avail <= 0) {
      if (!s->connected() && size < 0) break;
      delay(5);
      continue;
    }
    int n = s->read(buf + len, min<size_t>(avail, cap - len));
    if (n > 0) {
      len += n;
      last = millis();
    }
  }
  http.end();
  if (!buf) err = "out of memory";
  else if (size > 0 && len != (size_t)size) err = "download: " + String(len) + " of " + String(size) + " bytes";
  if (!err.isEmpty()) {
    free(buf);
    job_conn.stop();
    return nullptr;
  }
  return buf;
}

// -> "printed" | "failed" | "rejected"
static const char* print_one(const Config& c, const PrintJob& j, String& err) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  bool done = contains(printed, j.id);
  xSemaphoreGive(mtx);
  if (done) {
    log_i("pull: job %s already printed - ack only", j.id.c_str());
    return "printed";
  }
  uint8_t* buf = nullptr;
  size_t len = 0;
  if (!j.b64.isEmpty()) {
    size_t need = 0;
    mbedtls_base64_decode(nullptr, 0, &need, (const uint8_t*)j.b64.c_str(), j.b64.length());
    buf = (uint8_t*)ps_malloc(need ? need : 1);
    if (!buf) {
      err = "out of memory";
      return "failed";
    }
    if (mbedtls_base64_decode(buf, need, &len, (const uint8_t*)j.b64.c_str(), j.b64.length()) != 0) {
      free(buf);
      err = "bad base64";
      return "rejected";
    }
  } else {
    buf = download(c, j.id, len, err);
    if (!buf) return "failed";
  }
  const char* result = "printed";
  if (!len) {
    err = "empty job";
    result = "rejected";
  } else if (j.bytes && j.bytes != len) {
    err = "download: " + String(len) + " of " + String(j.bytes) + " bytes";
    result = "failed";
  } else if (!j.sha256.isEmpty()) {
    uint8_t sum[32];
    mbedtls_sha256(buf, len, sum, 0);
    if (!j.sha256.equalsIgnoreCase(hex(sum, 32))) {
      err = "download: sha256 mismatch";
      result = "failed";
    }
  }
  for (int i = 0; !strcmp(result, "printed") && i < j.copies; i++)
    if (!printer_print_job(buf, len, err)) result = "failed";
  free(buf);
  if (!strcmp(result, "printed")) {
    xSemaphoreTake(mtx, portMAX_DELAY);
    printed.push_back(j.id);
    while (printed.size() > PRINTED_KEEP) printed.pop_front();
    xSemaphoreGive(mtx);
    save_printed();
    log_i("pull: job %s printed, %u bytes x%u", j.id.c_str(), (unsigned)len, j.copies);
  } else {
    log_w("pull: job %s %s: %s", j.id.c_str(), result, err.c_str());
  }
  return result;
}

static void ack(const Config& c, const String& id, const char* status, const String& err) {
  JsonDocument d;
  d["status"] = status;
  d["device"] = c.device_id;
  if (!err.isEmpty()) d["error"] = err;
  d["printer"] = printer_state();
  String body, reply;
  serializeJson(d, body);
  auto note = [&](int code, bool ok) {  // visible in /api/status pull.last_ack (no serial needed)
    String r = reply.substring(0, 120);
    r.replace("\n", " ");
    xSemaphoreTake(mtx, portMAX_DELAY);
    st.last_ack = id + " " + status + " -> " + (code > 0 ? "HTTP " + String(code) : String(code)) + " " + r;
    if (ok) st.acks++;
    else st.ack_failed++;
    xSemaphoreGive(mtx);
  };
  for (int attempt = 0; attempt < 5; attempt++) {
    int code = post_json(job_conn, c.pull_url + "/jobs/" + id + "/ack", c.pull_token, body, 15000,
                         c.pull_insecure, reply);
    if (code >= 200 && code < 300) {   // spec: 200 {"ok":true}, also for unknown / finished jobs
      note(code, true);
      log_i("pull: ack %s %s -> %d", id.c_str(), status, code);
      return;
    }
    if (code >= 400 && code < 500 && code != 408 && code != 429) {
      // the server refuses this ack (bad path / body / token): retrying will not help
      note(code, false);
      log_e("pull: ack %s refused: %d %s", id.c_str(), code, reply.c_str());
      return;
    }
    log_w("pull: ack %s failed (%d/5): %d %s", id.c_str(), attempt + 1, code, reply.c_str());
    if (attempt == 4) note(code, false);
    else delay(1000UL << attempt);
  }
  log_e("pull: ack %s gave up - the server offers the job again after its lease", id.c_str());
}

static void print_task(void*) {
  String conn_key;                     // url + token the open job_conn was made for
  for (;;) {
    PrintJob* j = nullptr;
    if (xQueueReceive(jobq, &j, portMAX_DELAY) != pdTRUE || !j) continue;
    Config c = config_get();
    String key = c.pull_url + "\n" + c.pull_token + (c.pull_insecure ? "\n1" : "\n0");
    if (key != conn_key) {             // another server: no keep-alive reuse
      job_conn.stop();
      conn_key = key;
    }
    String err;
    const char* status = print_one(c, *j, err);
    xSemaphoreTake(mtx, portMAX_DELAY);
    for (auto it = in_progress.begin(); it != in_progress.end(); ++it)
      if (*it == j->id) {
        in_progress.erase(it);
        break;
      }
    st.last_job = j->id;
    if (!strcmp(status, "printed")) st.printed++;
    else st.failed++;
    xSemaphoreGive(mtx);
    if (!c.pull_url.isEmpty() && c.pull_enabled) ack(c, j->id, status, err);
    delete j;
  }
}

// --- long poll -----------------------------------------------------------------
static Conn poll_conn;

static void handle_event(const Config& c, JsonObjectConst ev, int64_t server_ms) {
  String kind = ev["kind"] | "";
  String id = ev["id"] | "";
  if (kind == "announce") {
    int64_t created = ev["created"] | (int64_t)0;
    uint32_t age_ms = 0;
    if (created > 0 && server_ms > created) age_ms = (uint32_t)min<int64_t>(server_ms - created, 3600000);
    JsonDocument out;
    String err = notice_post_ex(ev["announce"].as<JsonObjectConst>(), out.to<JsonObject>(), id, age_ms);
    if (!err.isEmpty()) log_w("pull: bad announcement %s: %s", id.c_str(), err.c_str());
  } else if (kind == "clear") {
    notice_clear();
  } else if (kind == "print" && c.pull_print) {
    JsonObjectConst p = ev["print"];
    xSemaphoreTake(mtx, portMAX_DELAY);
    bool busy = contains(in_progress, id);   // re-offered (lease expired) while still queued here
    xSemaphoreGive(mtx);
    if (busy || id.isEmpty()) return;
    PrintJob* j = new PrintJob();
    j->id = id;
    j->b64 = p["data_b64"] | "";
    j->bytes = p["bytes"] | 0;
    j->sha256 = p["sha256"] | "";
    j->copies = constrain(p["copies"] | 1, 1, 20);
    if (xQueueSend(jobq, &j, 0) != pdTRUE) {  // full: the server offers it again after the lease
      log_w("pull: print queue full, job %s left for later", id.c_str());
      delete j;
      return;
    }
    xSemaphoreTake(mtx, portMAX_DELAY);
    in_progress.push_back(id);
    xSemaphoreGive(mtx);
  }
  // noop / unknown kind: nothing
}

// one long poll; returns ms to wait before the next one
static uint32_t pull_once(const Config& c, uint8_t& failures) {
  JsonDocument req;
  req["device"] = c.device_id;
  req["fw"] = String("pibridge-s3 ") + FW_VERSION;
  req["proto"] = PROTO;
  xSemaphoreTake(mtx, portMAX_DELAY);
  req["cursor"] = st.cursor;
  size_t queued = in_progress.size();
  String last_job = st.last_job;
  xSemaphoreGive(mtx);
  JsonArray caps = req["caps"].to<JsonArray>();
  for (const char* cap : {"announce", "display", "sound"}) caps.add(cap);
  if (c.pull_print) caps.add("print");
  req["max_bytes"] = MAX_RESPONSE;
  req["inline_max"] = INLINE_MAX;
  JsonObject s = req["status"].to<JsonObject>();
  s["uptime_s"] = millis() / 1000;
  s["rssi"] = WiFi.RSSI();
  String pst = c.pull_print ? printer_state() : String("none");
  s["printer"] = pst;
  s["queue"] = queued;
  s["last_job"] = last_job;
  s["free_heap"] = ESP.getFreeHeap();
  String body, reply;
  serializeJson(req, body);

  uint32_t wait_s = c.pull_wait;
  int code = post_json(poll_conn, c.pull_url + "/pull?wait=" + String(wait_s), c.pull_token, body,
                       (wait_s + 10) * 1000, c.pull_insecure, reply);
  if (code == 401) {
    set_state("auth error", "401 - check the pull token");
    failures = 0;
    return AUTH_RETRY_MS;
  }
  JsonDocument d;
  if (code == 200 && deserializeJson(d, reply)) code = -102;
  if (code != 200 && code != 204) {
    String err = code == -102 ? "invalid JSON from server"
               : code > 0     ? "HTTP " + String(code) + " " + reply.substring(0, 80)
                              : reply;
    uint32_t ms = BACKOFF_MS[min<size_t>(failures, sizeof BACKOFF_MS / sizeof BACKOFF_MS[0] - 1)];
    failures = min<uint8_t>(failures + 1, 100);
    set_state("error", err);
    log_w("pull: %s, retry in %u ms", err.c_str(), (unsigned)ms);
    return ms * (80 + esp_random() % 41) / 100;   // ±20 % jitter
  }
  failures = 0;
  xSemaphoreTake(mtx, portMAX_DELAY);
  st.pulls++;
  st.printer = pst;
  xSemaphoreGive(mtx);
  set_state("online");
  if (code == 204) return 0;

  uint64_t server_cursor = d["cursor"] | (uint64_t)0;
  int64_t server_ms = d["server_time"] | (int64_t)0;
  xSemaphoreTake(mtx, portMAX_DELAY);
  uint64_t cursor = st.cursor;
  xSemaphoreGive(mtx);
  if (server_cursor < cursor) {        // server lost its log: start over
    log_w("pull: server cursor %llu < ours %llu - fresh start", server_cursor, cursor);
    cursor = 0;
  }
  uint32_t n = 0;
  for (JsonObjectConst ev : d["events"].as<JsonArrayConst>()) {
    uint64_t seq = ev["seq"] | (uint64_t)0;
    if (seq <= cursor) continue;
    handle_event(c, ev, server_ms);
    cursor = max(cursor, seq);
    n++;
  }
  cursor = max(cursor, server_cursor);
  xSemaphoreTake(mtx, portMAX_DELAY);
  st.cursor = cursor;
  st.events += n;
  if (d["display"].is<JsonObjectConst>()) {
    display_doc.set(d["display"]);
    has_display = true;
  }
  xSemaphoreGive(mtx);
  if (d["more"] | false) return 0;
  return min<uint32_t>(d["next_poll_ms"] | 0, 60000);
}

static void pull_task(void*) {
  uint32_t gen = 0;
  Config c;
  uint8_t failures = 0;
  for (;;) {
    if (gen != g_cfg_gen) {
      gen = g_cfg_gen;
      Config n = config_get();
      if (n.pull_url != c.pull_url || n.pull_token != c.pull_token || n.pull_enabled != c.pull_enabled ||
          n.pull_insecure != c.pull_insecure) {
        poll_conn.stop();              // job_conn belongs to print_task: it drops it itself
        failures = 0;
        xSemaphoreTake(mtx, portMAX_DELAY);
        st.cursor = 0;                 // another server: fresh start
        st.url = n.pull_url;
        has_display = false;
        xSemaphoreGive(mtx);
      }
      c = n;
    }
    uint32_t wait_ms;
    if (c.pull_url.isEmpty() || !c.pull_enabled) {
      poll_conn.stop();
      set_state("off");
      wait_ms = 2000;
    } else if (!net_connected()) {
      poll_conn.stop();
      set_state("no wifi");
      wait_ms = 1000;
    } else {
      wait_ms = pull_once(c, failures);
    }
    uint32_t start = millis();
    while (millis() - start < wait_ms && gen == g_cfg_gen) delay(min<uint32_t>(wait_ms, 250));
  }
}

// --- public ----------------------------------------------------------------------
void pull_begin() {
  mtx = xSemaphoreCreateMutex();
  jobq = xQueueCreate(32, sizeof(PrintJob*));
  load_printed();
  xTaskCreate(pull_task, "pull", 12288, nullptr, 3, &pull_handle);
  xTaskCreate(print_task, "pullprint", 10240, nullptr, 3, nullptr);
}

void pull_json(JsonObject o) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  o["state"] = st.state;
  if (!st.error.isEmpty()) o["error"] = st.error;
  o["url"] = st.url;
  o["since_s"] = (millis() - st.since_ms) / 1000;
  if (st.last_ok_ms) o["last_ok_s"] = (millis() - st.last_ok_ms) / 1000;
  o["cursor"] = st.cursor;
  o["pulls"] = st.pulls;
  o["events"] = st.events;
  o["queue"] = in_progress.size();
  o["printed"] = st.printed;
  o["failed"] = st.failed;
  o["last_job"] = st.last_job;
  o["acks"] = st.acks;
  o["ack_failed"] = st.ack_failed;
  if (!st.last_ack.isEmpty()) o["last_ack"] = st.last_ack;
  o["display_from_server"] = has_display;
  xSemaphoreGive(mtx);
}

bool pull_display_recent(JsonArray out, const String& skip_id, size_t n) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (!has_display) {
    xSemaphoreGive(mtx);
    return false;
  }
  for (JsonObjectConst i : display_doc["recent"].as<JsonArrayConst>()) {
    if (out.size() >= n) break;
    String id = i["id"] | "";
    if (!skip_id.isEmpty() && id == skip_id) continue;   // only what is really on screen here
    JsonObject o = out.add<JsonObject>();
    for (JsonPairConst kv : i) o[kv.key()] = kv.value();
    if (i["at"].is<int64_t>()) {       // Unix ms (or s) -> local HH:MM (TZ from the config)
      int64_t v = i["at"].as<int64_t>();
      time_t t = (time_t)(v > 100000000000LL ? v / 1000 : v);
      struct tm tm;
      localtime_r(&t, &tm);
      char b[8];
      strftime(b, sizeof b, "%H:%M", &tm);
      o["at"] = b;
    } else if (i["at"].is<const char*>()) {   // ISO 8601 "2026-11-28T10:15:00+01:00" or "10:15:00"
      String a = i["at"].as<String>();
      int t = a.indexOf('T');
      o["at"] = a.substring(t >= 0 ? t + 1 : 0, (t >= 0 ? t + 1 : 0) + 5);
    }
    notice_fill_texts(o);              // the server may leave headline / subline to the device
  }
  xSemaphoreGive(mtx);
  return true;
}
