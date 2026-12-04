#include "config.h"

#include <Preferences.h>
#include <esp_mac.h>

#include "wg_tunnel.h"

volatile uint32_t g_cfg_gen = 1;
volatile Mode g_mode = Mode::Announce;

static Config cfg;
static SemaphoreHandle_t mtx;

const char* mode_name(Mode m) {
  switch (m) {
    case Mode::Announce: return "announce";
    case Mode::Meos: return "meos";
    default: return "off";
  }
}

static bool parse_mode(const char* s, Mode& m) {
  if (!strcmp(s, "off")) m = Mode::Off;
  else if (!strcmp(s, "announce")) m = Mode::Announce;
  else if (!strcmp(s, "meos")) m = Mode::Meos;
  else return false;
  return true;
}

static String default_device_id() {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);  // works before Wi-Fi is started
  char buf[16];
  snprintf(buf, sizeof buf, "si-%02x%02x%02x", mac[3], mac[4], mac[5]);
  return buf;
}

void config_to_json(const Config& c, JsonObject o, bool secrets) {
  o["device_id"] = c.device_id;
  o["mode"] = mode_name(c.mode);
  o["url"] = c.url;
  if (secrets) o["token"] = c.token;
  else o["token_set"] = !c.token.isEmpty();
  o["heartbeat_s"] = c.heartbeat_s;
  o["meos_host"] = c.meos_host;
  o["meos_port"] = c.meos_port;
  o["units"] = c.units;
  JsonArray nets = o["nets"].to<JsonArray>();
  for (auto& n : c.nets) {
    if (n.ssid.isEmpty()) continue;
    JsonObject j = nets.add<JsonObject>();
    j["ssid"] = n.ssid;
    if (secrets) j["pass"] = n.pass;
    else j["pass_set"] = !n.pass.isEmpty();
  }
  if (secrets) {
    o["ap_pass"] = c.ap_pass;
    o["admin_pass"] = c.admin_pass;
  } else {
    o["ap_pass_set"] = !c.ap_pass.isEmpty();
    o["admin_pass_set"] = !c.admin_pass.isEmpty();
  }
  o["power_save"] = c.power_save;
  o["ext_antenna"] = c.ext_antenna;
  o["baud"] = c.baud;
  o["baud_tries"] = c.baud_tries;
  o["rx_pin"] = c.rx_pin;
  o["tx_pin"] = c.tx_pin;
  o["st_no_battery"] = c.st_no_battery;
  o["bat_pin"] = c.bat_pin;
  o["bat_ratio"] = c.bat_ratio;
  o["prn_enabled"] = c.prn_enabled;
  o["prn_name"] = c.prn_name;
  o["prn_flip"] = c.prn_flip;
  o["tz"] = c.tz;
  o["ntp"] = c.ntp;
  o["wg_enabled"] = c.wg_enabled;
  o["wg_conf"] = secrets ? c.wg_conf : wg_redact(c.wg_conf);
}

// Merge keys present in j into c. Missing keys keep their value; for secrets an
// absent/null value keeps the old one (the UI never receives them back).
static String merge(Config& c, JsonObjectConst j) {
  if (j["device_id"].is<const char*>()) {
    String id = j["device_id"].as<String>();
    id.trim();
    if (id.isEmpty() || id.length() > 24) return "device_id: 1-24 chars";
    for (char ch : id)
      if (!isalnum((unsigned char)ch) && ch != '-') return "device_id: letters, digits and '-' only";
    c.device_id = id;
  }
  if (j["mode"].is<const char*>() && !parse_mode(j["mode"], c.mode)) return "mode: off | announce | meos";
  if (j["url"].is<const char*>()) {
    String u = j["url"].as<String>();
    u.trim();
    if (!u.isEmpty() && !u.startsWith("http://") && !u.startsWith("https://")) return "url must start with http:// or https://";
    c.url = u;
  }
  if (j["token"].is<const char*>()) c.token = j["token"].as<String>();
  if (j["heartbeat_s"].is<int>()) c.heartbeat_s = constrain(j["heartbeat_s"].as<int>(), 0, 86400);
  if (j["meos_host"].is<const char*>()) {
    c.meos_host = j["meos_host"].as<String>();
    c.meos_host.trim();
  }
  if (j["meos_port"].is<int>()) {
    int p = j["meos_port"];
    if (p < 1 || p > 65535) return "meos_port: 1-65535";
    c.meos_port = p;
  }
  if (j["units"].is<int>()) {
    int u = j["units"];
    if (u < 1 || u > 1000) return "units: 1-1000";
    c.units = u;
  }
  if (j["nets"].is<JsonArrayConst>()) {
    WifiNet out[MAX_NETS];
    int k = 0;
    for (JsonObjectConst n : j["nets"].as<JsonArrayConst>()) {
      String ssid = n["ssid"] | "";
      if (ssid.isEmpty()) continue;
      if (k >= MAX_NETS) return "at most 5 Wi-Fi networks";
      out[k].ssid = ssid;
      if (n["pass"].is<const char*>()) {
        out[k].pass = n["pass"].as<String>();
      } else {
        for (auto& old : c.nets)
          if (old.ssid == ssid) out[k].pass = old.pass;
      }
      if (!out[k].pass.isEmpty() && (out[k].pass.length() < 8 || out[k].pass.length() > 63))
        return "Wi-Fi password for '" + ssid + "': 8-63 chars";
      k++;
    }
    for (int i = 0; i < MAX_NETS; i++) c.nets[i] = out[i];
  }
  if (j["ap_pass"].is<const char*>()) {
    String p = j["ap_pass"].as<String>();
    if (!p.isEmpty() && (p.length() < 8 || p.length() > 63)) return "AP password: empty (open) or 8-63 chars";
    c.ap_pass = p;
  }
  if (j["admin_pass"].is<const char*>()) c.admin_pass = j["admin_pass"].as<String>();
  if (j["power_save"].is<bool>()) c.power_save = j["power_save"];
  if (j["ext_antenna"].is<bool>()) c.ext_antenna = j["ext_antenna"];
  if (j["baud"].is<int>()) {
    int b = j["baud"];
    if (b != 0 && b != 4800 && b != 38400) return "baud: 0 (auto), 4800 or 38400";
    c.baud = b;
  }
  if (j["baud_tries"].is<int>()) c.baud_tries = constrain(j["baud_tries"].as<int>(), 1, 10);
  if (j["rx_pin"].is<int>()) c.rx_pin = constrain(j["rx_pin"].as<int>(), -1, 30);
  if (j["tx_pin"].is<int>()) c.tx_pin = constrain(j["tx_pin"].as<int>(), -1, 30);
  if (j["st_no_battery"].is<bool>()) c.st_no_battery = j["st_no_battery"];
  if (j["bat_pin"].is<int>()) {
    int p = j["bat_pin"];
    if (p > 6) return "bat_pin: ADC pins are GPIO0-6 (-1 = none)";
    c.bat_pin = constrain(p, -1, 6);
  }
  if (j["bat_ratio"].is<float>()) c.bat_ratio = constrain(j["bat_ratio"].as<float>(), 1.0f, 10.0f);
  if (j["prn_enabled"].is<bool>()) c.prn_enabled = j["prn_enabled"];
  if (j["prn_name"].is<const char*>()) {
    c.prn_name = j["prn_name"].as<String>();
    c.prn_name.trim();
    if (c.prn_name.length() > 32) return "prn_name: up to 32 chars";
  }
  if (j["prn_flip"].is<bool>()) c.prn_flip = j["prn_flip"];
  if (j["tz"].is<const char*>()) c.tz = j["tz"].as<String>();
  if (j["ntp"].is<const char*>()) c.ntp = j["ntp"].as<String>();
  if (j["wg_conf"].is<const char*>()) {
    String t = wg_restore_secrets(j["wg_conf"].as<String>(), c.wg_conf);
    if (!t.isEmpty()) {
      String err = wg_validate(t);
      if (!err.isEmpty()) return "WireGuard: " + err;
    }
    c.wg_conf = t;
  }
  if (j["wg_enabled"].is<bool>()) c.wg_enabled = j["wg_enabled"];
  if (c.wg_enabled && c.wg_conf.isEmpty()) return "WireGuard: paste a config first";
  return "";
}

static void save(const Config& c) {
  JsonDocument doc;
  config_to_json(c, doc.to<JsonObject>(), true);
  String s;
  serializeJson(doc, s);
  Preferences p;
  p.begin("sibridge", false);
  p.putString("cfg", s);
  p.end();
}

void config_begin() {
  mtx = xSemaphoreCreateMutex();
  Preferences p;
  p.begin("sibridge", true);
  String s = p.isKey("cfg") ? p.getString("cfg", "") : "";
  p.end();
  cfg.device_id = default_device_id();
  if (!s.isEmpty()) {
    JsonDocument doc;
    if (!deserializeJson(doc, s)) {
      String err = merge(cfg, doc.as<JsonObjectConst>());
      if (!err.isEmpty()) log_w("stored config: %s", err.c_str());
    }
  }
  g_mode = cfg.mode;
}

Config config_get() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  Config c = cfg;
  xSemaphoreGive(mtx);
  return c;
}

String config_apply_json(const String& body) {
  JsonDocument doc;
  if (deserializeJson(doc, body) || !doc.is<JsonObject>()) return "invalid JSON";
  xSemaphoreTake(mtx, portMAX_DELAY);
  Config c = cfg;
  String err = merge(c, doc.as<JsonObjectConst>());
  if (err.isEmpty()) {
    cfg = c;
    g_mode = c.mode;
    g_cfg_gen = g_cfg_gen + 1;
  }
  xSemaphoreGive(mtx);
  if (err.isEmpty()) save(c);
  return err;
}
