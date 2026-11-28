#include "web.h"

#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <mbedtls/base64.h>

#include "config.h"
#include "events.h"
#include "raw_bridge.h"
#include "punchlog.h"
#include "station.h"
#include "station_web.h"
#include "uplink.h"
#include "usb_serial.h"
#include "escpos.h"
#include "net.h"
#include "notice.h"
#include "pull.h"
#include "printer_server.h"
#include "sound.h"
#include "usb_bus.h"
#include "usb_printer.h"
#include "web_ui.h"
#include "wg_tunnel.h"

static WebServer server(80);
static bool upload_authed = false;
static uint32_t reboot_at = 0;
static std::vector<StatusHook> status_hooks;

void web_add_status(StatusHook hook) { status_hooks.push_back(hook); }

static bool auth() {
  Config c = config_get();
  if (c.admin_pass.isEmpty() || server.authenticate("admin", c.admin_pass.c_str())) return true;
  server.requestAuthentication(BASIC_AUTH, "pibridge");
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
  d["ok"] = false;
  d["error"] = msg;
  send_json(d, code);
}

static void send_ok() {
  JsonDocument d;
  d["ok"] = true;
  send_json(d);
}

void status_json(JsonDocument& d) {
  Config c = config_get();
  d["device"] = c.device_id;
  d["fw"] = FW_VERSION;
  d["uptime_s"] = millis() / 1000;
  time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[24];
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tm);
    d["time"] = buf;
  }
  d["free_heap"] = ESP.getFreeHeap();
  d["free_psram"] = ESP.getFreePsram();
  net_json(d["wifi"].to<JsonObject>());
  usb_printer_json(d["printer"].to<JsonObject>());
  printer_server_json(d["print_server"].to<JsonObject>());
  usb_bus_json(d["usb"].to<JsonArray>());
  wg_json(d["wireguard"].to<JsonObject>());
  d["mode"] = mode_name(c.mode);
  d["boot"] = events_boot();
  usb_serial_json(d["serial"].to<JsonObject>());
  station_json(d["station"].to<JsonObject>());
  punchlog_json(d["remote_input"].to<JsonObject>());
  uplink_json(d["uplink"].to<JsonObject>());
  raw_bridge_json(d["raw"].to<JsonObject>());
  events_history_json(d["history"].to<JsonArray>());
  notice_current_json(d);
  pull_json(d["pull"].to<JsonObject>());
  sound_json(d["sound"].to<JsonObject>());
  for (auto& h : status_hooks) h(d);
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

// --- printing (same API as pi/tm88_bridge.py) -------------------------------------
static void print_bytes(const std::vector<uint8_t>& data, int copies = 1) {
  if (!usb_printer_present()) return send_error(503, "no printer");
  for (int i = 0; i < copies; i++)
    if (!printer_print(data.data(), data.size())) return send_error(503, "printer busy or not accepting data");
  send_ok();
}

static void api_print_text() {
  if (!auth()) return;
  JsonDocument in;
  if (deserializeJson(in, server.arg("plain"))) return send_error(400, "invalid JSON");
  String text = in["text"] | "";
  String trimmed = text;
  trimmed.trim();
  if (trimmed.isEmpty()) return send_error(400, "empty text");
  int copies = constrain((int)(in["copies"] | 1), 1, 20);
  print_bytes(escpos_render_text(text, in["cut"] | true, in["big"] | false), copies);
}

static void api_print_raw() {
  if (!auth()) return;
  String body = server.arg("plain");
  std::vector<uint8_t> data;
  if (server.header("Content-Type").startsWith("application/json")) {
    JsonDocument in;
    if (deserializeJson(in, body)) return send_error(400, "invalid JSON");
    String b64 = in["data"] | "";
    size_t n = 0;
    data.resize(b64.length() * 3 / 4 + 4);
    if (mbedtls_base64_decode(data.data(), data.size(), &n, (const uint8_t*)b64.c_str(), b64.length()))
      return send_error(400, "bad base64");
    data.resize(n);
  } else {
    data.assign(body.begin(), body.end());
  }
  if (data.empty()) return send_error(400, "bad size");
  print_bytes(data);
}

static void api_print_test() {
  if (!auth()) return;
  print_bytes(escpos_render_text(ESCPOS_TEST_TEXT));
}

static void api_simulate() {
  if (!auth()) return;
  JsonDocument in;
  deserializeJson(in, server.arg("plain"));
  station_simulate(in["card"] | 8123456, in["code"] | 0);
  send_ok();
}

static void api_reboot() {
  if (!auth()) return;
  send_ok();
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
  send_ok();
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

void web_on(const char* path, std::function<void(WebServer&, bool (*)())> handler, bool post) {
  server.on(path, post ? HTTP_POST : HTTP_GET, [handler]() { handler(server, auth); });
}

void web_begin() {
  server.on("/", HTTP_GET, page);
  server.on("/api/status", HTTP_GET, api_status);
  server.on("/api/config", HTTP_GET, api_config_get);
  server.on("/api/config", HTTP_POST, api_config_post);
  server.on("/api/scan", api_scan);
  server.on("/api/print/text", HTTP_POST, api_print_text);
  server.on("/api/print/raw", HTTP_POST, api_print_raw);
  server.on("/api/print/test", HTTP_POST, api_print_test);
  server.on("/api/simulate", HTTP_POST, api_simulate);
  server.on("/api/reboot", HTTP_POST, api_reboot);
  server.on("/api/ap", HTTP_POST, api_ap);
  server.on("/api/wg/keygen", HTTP_POST, api_wg_keygen);
  server.on("/update", HTTP_POST, update_done, update_upload);
  station_web_begin(server, auth, [] { return config_get().admin_pass; });
  notice_web_begin(server, auth);
  // collectHeaders() replaces the list - one call with everything (station_web sets its own)
  const char* headers[] = {"Content-Type", "competition", "lastid", "pwd"};
  server.collectHeaders(headers, 4);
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
