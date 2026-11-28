#include "notice.h"

#include <deque>

#include "config.h"
#include "display_html.h"
#include "icon_png.h"
#include "pull.h"
#include "sound.h"

static constexpr uint32_t SOUND_MAX_AGE_MS = 5000;  // older pulled announcements are shown silently
static constexpr size_t DISPLAY_RECENT = 6;

struct Notice {
  uint32_t id = 0;
  String rid;         // id on the pull server, empty = posted locally
  String type, headline, subline, name, club, time, title, text, at;
  int64_t card = -1;  // -1 = none
  int place = 0;
  uint16_t seconds = 0;
  bool sound = true;
  uint32_t start_ms = 0;
};

static SemaphoreHandle_t mtx;
static Notice cur;          // id 0 = none
static bool cur_on = false;
static std::deque<Notice> recent;
static uint32_t next_id = 1;
static WebServer* srv;
static bool (*auth_fn)();

// type -> default seconds; keep in sync with TYPES in pi/announce.py
static const struct {
  const char* type;
  uint16_t seconds;
  const char* headline;
  const char* subline;
} TYPES[] = {{"ok", 8, "OK", "ražení OK"},
             {"place", 12, nullptr, "gratulujeme!"},
             {"disq", 15, "DISQ :(", "diskvalifikace"},
             {"rental", 20, "VRAŤ ČIP", "půjčený čip - vrať ho"},
             {"unknown", 20, "BĚŽ DO IT", "neznámý čip"},
             {"text", 10, "INFO", ""}};
static const struct {
  const char* alias;
  const char* type;
} ALIASES[] = {{"razeni_ok", "ok"},  {"razeni", "ok"},      {"punch_ok", "ok"},       {"misto", "place"},
               {"rank", "place"},    {"position", "place"}, {"dsq", "disq"},          {"disk", "disq"},
               {"mp", "disq"},       {"dnf", "disq"},       {"pujceny", "rental"},    {"pujceny_cip", "rental"},
               {"vrat", "rental"},   {"vrat_cip", "rental"}, {"hire", "rental"},      {"neznamy", "unknown"},
               {"neznamy_cip", "unknown"}, {"it", "unknown"}, {"info", "text"},       {"custom", "text"}};

static String clean(JsonVariantConst v, size_t limit) {
  if (v.isNull()) return "";
  String s;
  if (v.is<const char*>()) s = v.as<String>();
  else if (v.is<long long>()) s = String(v.as<long long>());
  else if (v.is<double>()) s = String(v.as<double>());
  else if (v.is<bool>()) s = v.as<bool>() ? "true" : "false";
  else serializeJson(v, s);
  s.replace('\n', ' ');
  s.replace('\r', ' ');
  s.replace('\t', ' ');
  s.trim();
  while (s.indexOf("  ") >= 0) s.replace("  ", " ");
  if (s.length() > limit) s = s.substring(0, limit);
  return s;
}

// number from JSON number or text ("7", "7."); false = not a number; absent -> has=false
static bool num(JsonVariantConst v, int64_t& out, bool& has) {
  has = false;
  if (v.isNull()) return true;
  if (v.is<long long>()) {
    out = v.as<long long>();
    has = true;
    return true;
  }
  String s = clean(v, 20);
  if (s.endsWith(".")) s.remove(s.length() - 1);
  if (s.isEmpty()) return true;
  for (size_t i = 0; i < s.length(); i++)
    if (!isdigit((unsigned char)s[i]) && !(i == 0 && s[i] == '-')) return false;
  out = atoll(s.c_str());
  has = true;
  return true;
}

static void to_json(const Notice& n, JsonObject o, bool remaining) {
  o["id"] = n.id;
  if (!n.rid.isEmpty()) o["rid"] = n.rid;
  o["type"] = n.type;
  o["headline"] = n.headline;
  o["subline"] = n.subline;
  if (n.place) o["place"] = n.place;
  if (n.card >= 0) o["card"] = n.card;
  o["name"] = n.name;
  o["club"] = n.club;
  o["time"] = n.time;
  o["title"] = n.title;
  o["text"] = n.text;
  o["seconds"] = n.seconds;
  o["sound"] = n.sound;
  o["at"] = n.at;
  if (remaining) {
    int32_t left = n.seconds * 1000 - (int32_t)(millis() - n.start_ms);
    o["remaining"] = max<int32_t>(left, 0) / 1000.0;
  }
}

static bool active_locked() {
  if (cur_on && millis() - cur.start_ms >= cur.seconds * 1000UL) cur_on = false;
  return cur_on;
}

String notice_post(JsonObjectConst in, JsonObject out) { return notice_post_ex(in, out, "", 0); }

String notice_post_ex(JsonObjectConst in, JsonObject out, const String& rid, uint32_t age_ms) {
  Notice n;
  String type = clean(in["type"], 20);
  type.toLowerCase();
  type.replace('-', '_');
  type.replace(' ', '_');
  for (auto& a : ALIASES)
    if (type == a.alias) type = a.type;
  int64_t v = 0;
  bool has_place, has_card, has_secs;
  if (!num(in["place"], v, has_place)) return "place must be a number";
  int64_t place = v;
  if (type.isEmpty()) type = has_place ? "place" : !clean(in["text"], 80).isEmpty() ? "text" : "";
  int ti = -1;
  for (size_t i = 0; i < sizeof TYPES / sizeof TYPES[0]; i++)
    if (type == TYPES[i].type) ti = i;
  if (ti < 0) return "type must be one of ok, place, disq, rental, unknown, text";
  if (type == "place" && (!has_place || place < 1 || place > 9999)) return "place needs a number 1..9999";
  if (!num(in["card"], v, has_card)) return "card must be a number";
  if (has_card && v < 0) return "card must be positive";
  n.card = has_card ? v : -1;
  if (!num(in["seconds"], v, has_secs)) return "seconds must be a number";
  if (has_secs && (v < 1 || v > 300)) return "seconds must be 1..300";
  n.type = type;
  n.place = type == "place" ? (int)place : 0;
  n.seconds = has_secs ? v : TYPES[ti].seconds;
  n.name = clean(in["name"], 40);
  n.club = clean(in["club"], 40);
  n.time = clean(in["time"], 12);
  n.title = clean(in["title"], 20);
  n.text = clean(in["text"], 80);
  if (type == "text" && n.title.isEmpty() && n.text.isEmpty()) return "type text needs text or title";
  JsonVariantConst snd = in["sound"];
  if (snd.is<bool>()) n.sound = snd.as<bool>();
  else if (!snd.isNull()) {
    String s = clean(snd, 8);
    s.toLowerCase();
    n.sound = !(s == "0" || s == "false" || s == "no" || s == "off" || s.isEmpty());
  }
  n.headline = !n.title.isEmpty() ? n.title : TYPES[ti].headline ? String(TYPES[ti].headline) : String(n.place) + ". MÍSTO";
  n.subline = TYPES[ti].subline;
  time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm tm;
    localtime_r(&now, &tm);
    char b[10];
    strftime(b, sizeof b, "%H:%M:%S", &tm);
    n.at = b;
  }
  bool show = (int32_t)(n.seconds * 1000UL) - (int32_t)age_ms >= 1000;
  n.sound = n.sound && age_ms < SOUND_MAX_AGE_MS;   // /display plays it too: same flag
  n.rid = rid;
  xSemaphoreTake(mtx, portMAX_DELAY);
  n.id = next_id++;
  n.start_ms = millis() - age_ms;                    // a late one has less time left on screen
  if (show) {
    cur = n;
    cur_on = true;
  }
  recent.push_front(n);
  if (recent.size() > 20) recent.pop_back();
  xSemaphoreGive(mtx);
  log_i("announce #%u%s %s %s card=%lld %s%s", n.id, rid.isEmpty() ? "" : (" (" + rid + ")").c_str(), n.type.c_str(),
        n.headline.c_str(), n.card, n.name.c_str(), show ? "" : " - stale, history only");
  if (n.sound && show) sound_play(n.type.c_str());
  to_json(n, out, false);
  return "";
}

void notice_fill_texts(JsonObject o) {
  String type = o["type"] | "";
  for (auto& t : TYPES) {
    if (type != t.type) continue;
    if (!o["headline"].is<const char*>() || o["headline"].as<String>().isEmpty()) {
      String title = o["title"] | "";
      o["headline"] = !title.isEmpty() ? title : t.headline ? String(t.headline) : String(o["place"] | 0) + ". MÍSTO";
    }
    if (!o["subline"].is<const char*>()) o["subline"] = t.subline;
    return;
  }
  if (!o["headline"].is<const char*>()) {
    type.toUpperCase();
    o["headline"] = type;
  }
}

void notice_current_json(JsonDocument& d) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (active_locked()) to_json(cur, d["announce"].to<JsonObject>(), true);
  else d["announce"] = nullptr;
  xSemaphoreGive(mtx);
}

void notice_clear() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  cur_on = false;
  xSemaphoreGive(mtx);
  sound_stop();
}

// --- HTTP --------------------------------------------------------------------------------
static void cors() {
  srv->sendHeader("Access-Control-Allow-Origin", "*");
  srv->sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  srv->sendHeader("Access-Control-Allow-Headers", "Authorization, Content-Type");
  srv->sendHeader("Cache-Control", "no-store");
}

static void reply(JsonDocument& d, int code = 200) {
  String s;
  serializeJson(d, s);
  cors();
  srv->send(code, "application/json", s);
}

static void error(int code, const String& msg) {
  JsonDocument d;
  d["ok"] = false;
  d["error"] = msg;
  reply(d, code);
}

static bool authed() {
  if (auth_fn()) return true;  // auth() already sent 401
  return false;
}

// JSON body, or form fields / query string - whatever the caller found easiest
static bool request_fields(JsonDocument& in) {
  String body = srv->arg("plain");
  body.trim();
  if (body.startsWith("{")) {
    if (deserializeJson(in, body) || !in.is<JsonObject>()) {
      error(400, "invalid JSON");
      return false;
    }
  } else {
    in.to<JsonObject>();
  }
  for (int i = 0; i < srv->args(); i++) {
    String k = srv->argName(i);
    if (k != "plain" && in[k].isNull()) in[k] = srv->arg(i);  // JSON wins over the query string
  }
  return true;
}

static void api_post() {
  if (!authed()) return;
  JsonDocument in, d;
  if (!request_fields(in)) return;
  String err = notice_post(in.as<JsonObjectConst>(), d["announcement"].to<JsonObject>());
  if (!err.isEmpty()) {
    JsonDocument e;
    e["ok"] = false;
    e["error"] = err;
    JsonArray t = e["types"].to<JsonArray>();
    for (auto& x : TYPES) t.add(x.type);
    return reply(e, 400);
  }
  d["ok"] = true;
  reply(d);
}

static void api_get() {
  if (!authed()) return;
  JsonDocument d;
  notice_current_json(d);
  d["current"] = d["announce"];
  d.remove("announce");
  xSemaphoreTake(mtx, portMAX_DELAY);
  JsonArray r = d["recent"].to<JsonArray>();
  for (auto& n : recent) to_json(n, r.add<JsonObject>(), false);
  bool on = active_locked();
  uint32_t cur_id = on ? cur.id : 0;
  String cur_rid = on ? cur.rid : "";
  xSemaphoreGive(mtx);
  // the 6 rows under the current announcement on /display: from the pull server if it sends them
  JsonArray dr = d["display_recent"].to<JsonArray>();
  if (pull_display_recent(dr, cur_rid, DISPLAY_RECENT)) {
    d["source"] = "server";
  } else {
    d["source"] = "device";
    xSemaphoreTake(mtx, portMAX_DELAY);
    for (auto& n : recent) {
      if (dr.size() >= DISPLAY_RECENT) break;
      if (on && n.id == cur_id) continue;
      JsonObject o = dr.add<JsonObject>();
      o["id"] = n.rid.isEmpty() ? String(n.id) : n.rid;
      o["at"] = n.at.substring(0, 5);
      o["type"] = n.type;
      o["headline"] = n.headline;
      o["subline"] = n.subline;
      if (n.card >= 0) o["card"] = n.card;
      if (n.place) o["place"] = n.place;
      o["name"] = n.name;
      o["club"] = n.club;
      o["time"] = n.time;
      o["text"] = n.text;
    }
    xSemaphoreGive(mtx);
  }
  JsonObject t = d["types"].to<JsonObject>();
  for (auto& x : TYPES) t[x.type] = x.seconds;
  sound_tables_json(d["sounds"].to<JsonObject>());
  sound_json(d["sound"].to<JsonObject>());
  reply(d);
}

static void api_clear() {
  if (!authed()) return;
  notice_clear();
  JsonDocument d;
  d["ok"] = true;
  reply(d);
}

static void api_sound() {
  if (!authed()) return;
  JsonDocument in;
  if (!request_fields(in)) return;
  String type = in["type"] | "ok";
  if (!sound_play(type.c_str())) return error(409, "unknown sound or sound off (Display → Sound)");
  JsonDocument d;
  d["ok"] = true;
  reply(d);
}

static void options() {
  cors();
  srv->send(204);
}

// device_id is letters, digits and '-' only (config.cpp) - safe inside HTML / JSON
static void display_page() {
  if (!authed()) return;
  String html = FPSTR(DISPLAY_HTML);
  html.replace("{{NAME}}", config_get().device_id);
  srv->sendHeader("Cache-Control", "no-store");
  srv->send(200, "text/html; charset=utf-8", html);
}

// icon + manifest without auth: iOS fetches them without credentials when adding to the home screen
static void icon() {
  srv->sendHeader("Cache-Control", "max-age=86400");
  srv->send_P(200, "image/png", (const char*)ICON_PNG, sizeof ICON_PNG);
}

static void manifest() {
  JsonDocument d;
  String name = config_get().device_id;
  d["name"] = name;
  d["short_name"] = name;
  d["start_url"] = "/display";
  d["scope"] = "/";
  d["display"] = "fullscreen";
  d["orientation"] = "any";
  d["background_color"] = "#11151f";
  d["theme_color"] = "#11151f";
  JsonObject i = d["icons"].add<JsonObject>();
  i["src"] = "/apple-touch-icon.png";
  i["sizes"] = "180x180";
  i["type"] = "image/png";
  String s;
  serializeJson(d, s);
  srv->send(200, "application/manifest+json", s);
}

void notice_web_begin(WebServer& server, bool (*auth)()) {
  mtx = xSemaphoreCreateMutex();
  srv = &server;
  auth_fn = auth;
  for (const char* p : {"/api/announce", "/api/notice"}) {
    server.on(p, HTTP_POST, api_post);
    server.on(p, HTTP_GET, api_get);
    server.on(p, HTTP_OPTIONS, options);
  }
  server.on("/api/announce/clear", HTTP_POST, api_clear);
  server.on("/api/announce/clear", HTTP_OPTIONS, options);
  server.on("/api/announce/sound", HTTP_POST, api_sound);
  server.on("/api/announce/sound", HTTP_OPTIONS, options);
  server.on("/display", HTTP_GET, display_page);
  server.on("/apple-touch-icon.png", HTTP_GET, icon);
  server.on("/apple-touch-icon-precomposed.png", HTTP_GET, icon);
  server.on("/favicon.ico", HTTP_GET, icon);
  server.on("/manifest.json", HTTP_GET, manifest);
}
