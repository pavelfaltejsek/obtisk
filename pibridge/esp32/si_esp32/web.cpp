#include "web.h"

#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>

#include "battery.h"
#include "config.h"
#include "events.h"
#include "net.h"
#include "punchlog.h"
#include "station.h"
#include "station_web.h"
#include "uplink.h"
#include "web_ui.h"
#include "wg_tunnel.h"

static WebServer server(80);
static bool upload_authed = false;
static uint32_t reboot_at = 0;

static bool auth() {
  Config c = config_get();
  if (c.admin_pass.isEmpty() || server.authenticate("admin", c.admin_pass.c_str())) return true;
  server.requestAuthentication(BASIC_AUTH, "SI bridge");
  return false;
}

static void send_json(JsonDocument& d, int code = 200) {
  String s;
  serializeJson(d, s);
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", s);
}

static void send_error(int code, const String& msg) {
  JsonDocument d;
  d["error"] = msg;
  send_json(d, code);
}

void status_json(JsonDocument& d) {
  Config c = config_get();
  d["device"] = c.device_id;
  d["fw"] = FW_VERSION;
  d["uptime_s"] = millis() / 1000;
  d["boot"] = events_boot();
  d["mode"] = mode_name(c.mode);
  time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[24];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tm);
    d["time"] = buf;
  }
  d["free_heap"] = ESP.getFreeHeap();
  net_json(d["wifi"].to<JsonObject>());
  battery_json(d["battery"].to<JsonObject>());
  station_json(d["station"].to<JsonObject>());
  punchlog_json(d["remote_input"].to<JsonObject>());
  uplink_json(d["uplink"].to<JsonObject>());
  wg_json(d["wireguard"].to<JsonObject>());
  events_history_json(d["history"].to<JsonArray>());
}

static void api_status() {
  if (!auth()) return;
  JsonDocument d;
  status_json(d);
  send_json(d);
}

static void api_config_get() {
  if (!auth()) return;
  JsonDocument d;
  config_to_json(config_get(), d.to<JsonObject>(), false);
  send_json(d);
}

static void api_config_post() {
  if (!auth()) return;
  String err = config_apply_json(server.arg("plain"));
  if (!err.isEmpty()) return send_error(400, err);
  api_config_get();
}

static void api_scan() {
  if (!auth()) return;
  if (server.method() == HTTP_POST) net_request_scan();
  JsonDocument d;
  net_scan_json(d.to<JsonObject>());
  send_json(d);
}

static void api_simulate() {
  if (!auth()) return;
  JsonDocument in;
  deserializeJson(in, server.arg("plain"));
  uint32_t card = in["card"] | 8123456;
  uint16_t code = in["code"] | 0;
  station_simulate(card, code);
  JsonDocument d;
  d["ok"] = true;
  send_json(d);
}

static void api_reboot() {
  if (!auth()) return;
  JsonDocument d;
  d["ok"] = true;
  send_json(d);
  reboot_at = millis() + 500;
}

static void api_wg_keygen() {
  if (!auth()) return;
  JsonDocument d;
  String priv, pub;
  if (!wg_keygen(priv, pub)) return send_error(500, "key generation failed");
  d["private_key"] = priv;
  d["public_key"] = pub;
  send_json(d);
}

static void api_ap() {
  if (!auth()) return;
  net_force_ap(15 * 60 * 1000UL);
  JsonDocument d;
  d["ok"] = true;
  send_json(d);
}

// --- OTA ---------------------------------------------------------------------
static void update_done() {
  if (!upload_authed) return;  // auth() already answered 401 in the upload handler
  bool ok = !Update.hasError();
  server.sendHeader("Connection", "close");
  server.send(ok ? 200 : 500, "text/plain", ok ? "OK - rebooting\n" : String("FAILED: ") + Update.errorString() + "\n");
  if (ok) reboot_at = millis() + 800;
}

static void update_upload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    upload_authed = auth();
    if (!upload_authed) return;
    log_i("OTA: %s", up.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
  } else if (!upload_authed) {
    return;
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.write(up.buf, up.currentSize) != up.currentSize) Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_END) {
    if (Update.end(true)) log_i("OTA: %u bytes OK", up.totalSize);
    else Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
  }
}

// --- captive portal ----------------------------------------------------------
static bool captive_redirect() {
  if (!net_ap_active()) return false;
  String host = server.hostHeader();
  IPAddress ip;
  if (ip.fromString(host) || host.endsWith(".local")) return false;
  server.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
  server.send(302, "text/plain", "");
  return true;
}

static void page() {
  if (captive_redirect()) return;
  if (!auth()) return;
  server.sendHeader("Cache-Control", "no-store");
  server.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
}

void web_begin() {
  server.on("/", HTTP_GET, page);
  server.on("/api/status", HTTP_GET, api_status);
  server.on("/api/config", HTTP_GET, api_config_get);
  server.on("/api/config", HTTP_POST, api_config_post);
  server.on("/api/scan", api_scan);
  server.on("/api/simulate", HTTP_POST, api_simulate);
  server.on("/api/reboot", HTTP_POST, api_reboot);
  server.on("/api/ap", HTTP_POST, api_ap);
  server.on("/api/wg/keygen", HTTP_POST, api_wg_keygen);
  server.on("/update", HTTP_POST, update_done, update_upload);
  station_web_begin(server, auth, [] { return config_get().admin_pass; });
  server.onNotFound([]() {
    if (captive_redirect()) return;
    server.send(404, "text/plain", "not found\n");
  });
  server.begin();
}

void web_loop() {
  server.handleClient();
  if (reboot_at && (int32_t)(millis() - reboot_at) >= 0) ESP.restart();
}
