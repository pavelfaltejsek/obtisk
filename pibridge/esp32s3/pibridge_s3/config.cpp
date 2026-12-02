#include "config.h"

#include <Preferences.h>
#include <esp_mac.h>

#include "battery.h"
#include "wg_tunnel.h"

volatile uint32_t g_cfg_gen = 1;
volatile Mode g_mode = Mode::Raw;

static Config cfg;
static SemaphoreHandle_t mtx;

const char* mode_name(Mode m) {
  switch (m) {
    case Mode::Announce: return "announce";
    case Mode::Meos: return "meos";
    case Mode::Raw: return "raw";
    default: return "off";
  }
}

static bool parse_mode(const char* s, Mode& m) {
  if (!strcmp(s, "off")) m = Mode::Off;
  else if (!strcmp(s, "announce")) m = Mode::Announce;
  else if (!strcmp(s, "meos")) m = Mode::Meos;
  else if (!strcmp(s, "raw")) m = Mode::Raw;
  else return false;
  return true;
}

static String default_device_id() {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char buf[16];
  snprintf(buf, sizeof buf, "pb-%02x%02x%02x", mac[3], mac[4], mac[5]);
  return buf;
}

void config_to_json(const Config& c, JsonObject o, bool secrets) {
  o["device_id"] = c.device_id;
  o["mode"] = mode_name(c.mode);
  o["raw_port"] = c.raw_port;
  o["baud"] = c.baud;
  o["baud_tries"] = c.baud_tries;
  o["st_no_battery"] = c.st_no_battery;
  o["url"] = c.url;
  if (secrets) o["token"] = c.token;
  else o["token_set"] = !c.token.isEmpty();
  o["heartbeat_s"] = c.heartbeat_s;
  o["meos_host"] = c.meos_host;
  o["meos_port"] = c.meos_port;
  o["units"] = c.units;
  o["printer_port"] = c.printer_port;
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
  o["lcd"] = c.lcd;
  o["lcd_sck"] = c.lcd_sck;
  o["lcd_mosi"] = c.lcd_mosi;
  o["lcd_cs"] = c.lcd_cs;
  o["lcd_dc"] = c.lcd_dc;
  o["lcd_rst"] = c.lcd_rst;
  o["lcd_bl"] = c.lcd_bl;
  o["lcd_rotation"] = c.lcd_rotation;
  o["button_pin"] = c.button_pin;
  o["sound"] = c.sound;
  o["snd_bclk"] = c.snd_bclk;
  o["snd_ws"] = c.snd_ws;
  o["snd_dout"] = c.snd_dout;
  o["snd_volume"] = c.snd_volume;
  o["led_pin"] = c.led_pin;
  o["led_brightness"] = c.led_brightness;
  o["led_beep"] = c.led_beep;
  o["bat_pin"] = c.bat_pin;
  o["bat_ratio"] = c.bat_ratio;
  o["bat_empty"] = c.bat_empty;
  o["bat_full"] = c.bat_full;
  o["pull_enabled"] = c.pull_enabled;
  o["pull_url"] = c.pull_url;
  if (secrets) o["pull_token"] = c.pull_token;
  else o["pull_token_set"] = !c.pull_token.isEmpty();
  o["pull_wait"] = c.pull_wait;
  o["pull_print"] = c.pull_print;
  o["pull_insecure"] = c.pull_insecure;
  o["tz"] = c.tz;
  o["ntp"] = c.ntp;
  o["wg_enabled"] = c.wg_enabled;
  o["wg_conf"] = secrets ? c.wg_conf : wg_redact(c.wg_conf);
}

static String port_ok(int p, const char* name) {
  return (p < 1 || p > 65535) ? String(name) + ": 1-65535" : "";
}

static String merge(Config& c, JsonObjectConst j) {
  String err;
  if (j["device_id"].is<const char*>()) {
    String id = j["device_id"].as<String>();
    id.trim();
    if (id.isEmpty() || id.length() > 24) return "device_id: 1-24 chars";
    for (char ch : id)
      if (!isalnum((unsigned char)ch) && ch != '-') return "device_id: letters, digits and '-' only";
    c.device_id = id;
  }
  if (j["mode"].is<const char*>() && !parse_mode(j["mode"], c.mode)) return "mode: off | raw | announce | meos";
  if (j["raw_port"].is<int>()) {
    if (!(err = port_ok(j["raw_port"], "raw_port")).isEmpty()) return err;
    c.raw_port = j["raw_port"];
  }
  if (j["baud_tries"].is<int>()) c.baud_tries = constrain(j["baud_tries"].as<int>(), 1, 10);
  if (j["st_no_battery"].is<bool>()) c.st_no_battery = j["st_no_battery"];
  if (j["baud"].is<int>()) {
    int b = j["baud"];
    if (b != 0 && b != 4800 && b != 9600 && b != 19200 && b != 38400 && b != 57600 && b != 115200)
      return "baud: 0 (auto), 4800, 9600, 19200, 38400, 57600 or 115200";
    c.baud = b;
  }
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
    if (!(err = port_ok(j["meos_port"], "meos_port")).isEmpty()) return err;
    c.meos_port = j["meos_port"];
  }
  if (j["units"].is<int>()) {
    int u = j["units"];
    if (u < 1 || u > 1000) return "units: 1-1000";
    c.units = u;
  }
  if (j["printer_port"].is<int>()) {
    if (!(err = port_ok(j["printer_port"], "printer_port")).isEmpty()) return err;
    c.printer_port = j["printer_port"];
  }
  if (c.printer_port == c.raw_port) return "printer_port and raw_port must differ";
  if (j["nets"].is<JsonArrayConst>()) {
    WifiNet out[MAX_NETS];
    int k = 0;
    for (JsonObjectConst n : j["nets"].as<JsonArrayConst>()) {
      String ssid = n["ssid"] | "";
      if (ssid.isEmpty()) continue;
      if (k >= MAX_NETS) return "at most 5 Wi-Fi networks";
      out[k].ssid = ssid;
      if (n["pass"].is<const char*>()) out[k].pass = n["pass"].as<String>();
      else
        for (auto& old : c.nets)
          if (old.ssid == ssid) out[k].pass = old.pass;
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
  if (j["lcd"].is<const char*>()) {
    String t = j["lcd"].as<String>();
    if (t != "none" && t != "st7789v" && t != "ili9341") return "lcd: none | st7789v | ili9341";
    c.lcd = t;
  }
  auto pin = [&](const char* k, int8_t& v) {
    if (j[k].is<int>()) v = constrain(j[k].as<int>(), -1, 48);
  };
  pin("lcd_sck", c.lcd_sck);
  pin("lcd_mosi", c.lcd_mosi);
  pin("lcd_cs", c.lcd_cs);
  pin("lcd_dc", c.lcd_dc);
  pin("lcd_rst", c.lcd_rst);
  pin("lcd_bl", c.lcd_bl);
  pin("button_pin", c.button_pin);
  pin("snd_bclk", c.snd_bclk);
  pin("snd_ws", c.snd_ws);
  pin("snd_dout", c.snd_dout);
  pin("bat_pin", c.bat_pin);
  pin("led_pin", c.led_pin);
  if (j["led_brightness"].is<int>()) c.led_brightness = constrain(j["led_brightness"].as<int>(), 0, 100);
  if (j["led_beep"].is<bool>()) c.led_beep = j["led_beep"];
  if (c.led_pin >= 0) {
    int8_t other[] = {c.lcd != "none" ? c.lcd_sck : (int8_t)-1, c.lcd != "none" ? c.lcd_mosi : (int8_t)-1,
                      c.lcd != "none" ? c.lcd_cs : (int8_t)-1,  c.lcd != "none" ? c.lcd_dc : (int8_t)-1,
                      c.lcd != "none" ? c.lcd_rst : (int8_t)-1, c.lcd != "none" ? c.lcd_bl : (int8_t)-1,
                      c.button_pin, c.bat_pin, c.sound == "i2s" ? c.snd_bclk : (int8_t)-1,
                      c.sound == "i2s" ? c.snd_ws : (int8_t)-1, c.sound == "i2s" ? c.snd_dout : (int8_t)-1,
                      19, 20, 35, 36, 37, 43, 44};
    for (int8_t u : other)
      if (u == c.led_pin) return "led: GPIO" + String(c.led_pin) + " is already used";
  }
  if (c.bat_pin >= 0 && (c.bat_pin < 1 || c.bat_pin > 10)) return "battery: use an ADC1 pin (GPIO1-10)";
  if (j["bat_ratio"].is<float>()) c.bat_ratio = constrain(j["bat_ratio"].as<float>(), 0.0f, 100.0f);
  if (j["bat_empty"].is<float>()) c.bat_empty = constrain(j["bat_empty"].as<float>(), 0.0f, 100.0f);
  if (j["bat_full"].is<float>()) c.bat_full = constrain(j["bat_full"].as<float>(), 0.0f, 100.0f);
  if (j["bat_calibrate"].is<float>()) {     // "the battery has X V now": ratio from the current reading
    float v = j["bat_calibrate"].as<float>();
    int mv = battery_pin_mv(c.bat_pin);
    if (mv < 0) return "battery: set bat_pin first";
    if (mv < 50) return "battery: no voltage on GPIO" + String(c.bat_pin);
    if (mv > 3050) return "battery: GPIO" + String(c.bat_pin) + " at the ADC limit, divider too weak";
    c.bat_ratio = v * 1000.0f / mv;
    log_i("battery: %.2f V at %d mV on GPIO%d -> ratio %.3f", v, mv, c.bat_pin, c.bat_ratio);
  }
  if (j["snd_volume"].is<int>()) c.snd_volume = constrain(j["snd_volume"].as<int>(), 0, 100);
  if (j["sound"].is<const char*>()) {
    String t = j["sound"].as<String>();
    if (t != "none" && t != "i2s") return "sound: none | i2s";
    c.sound = t;
  }
  if (c.sound == "i2s") {
    int8_t sp[3] = {c.snd_bclk, c.snd_ws, c.snd_dout};
    int8_t used[] = {c.lcd != "none" ? c.lcd_sck : (int8_t)-1, c.lcd != "none" ? c.lcd_mosi : (int8_t)-1,
                     c.lcd != "none" ? c.lcd_cs : (int8_t)-1, c.lcd != "none" ? c.lcd_dc : (int8_t)-1,
                     c.lcd != "none" ? c.lcd_rst : (int8_t)-1, c.lcd != "none" ? c.lcd_bl : (int8_t)-1,
                     c.button_pin, c.bat_pin, 19, 20, 43, 44};
    for (int a = 0; a < 3; a++) {
      if (sp[a] < 0) return "sound: set BCLK, WS and DIN pins";
      if (sp[a] >= 35 && sp[a] <= 37) return "sound: GPIO35-37 are used by the PSRAM";
      for (int b = a + 1; b < 3; b++)
        if (sp[a] == sp[b]) return "sound: BCLK, WS and DIN must differ";
      for (int8_t u : used)
        if (u >= 0 && u == sp[a]) return "sound: GPIO" + String(sp[a]) + " is already used (LCD / button / battery / USB / console)";
    }
  }
  if (j["lcd_rotation"].is<int>()) c.lcd_rotation = j["lcd_rotation"].as<int>() & 3;
  if (j["pull_url"].is<const char*>()) {
    String u = j["pull_url"].as<String>();
    u.trim();
    while (u.endsWith("/")) u.remove(u.length() - 1);
    if (!u.isEmpty() && !u.startsWith("http://") && !u.startsWith("https://"))
      return "pull_url must start with http:// or https://";
    c.pull_url = u;
  }
  if (j["pull_token"].is<const char*>()) c.pull_token = j["pull_token"].as<String>();
  if (j["pull_wait"].is<int>()) c.pull_wait = constrain(j["pull_wait"].as<int>(), 0, 50);
  if (j["pull_print"].is<bool>()) c.pull_print = j["pull_print"];
  if (j["pull_enabled"].is<bool>()) c.pull_enabled = j["pull_enabled"];
  if (j["pull_insecure"].is<bool>()) c.pull_insecure = j["pull_insecure"];
  if (j["tz"].is<const char*>()) c.tz = j["tz"].as<String>();
  if (j["ntp"].is<const char*>()) c.ntp = j["ntp"].as<String>();
  if (j["wg_conf"].is<const char*>()) {
    String t = wg_restore_secrets(j["wg_conf"].as<String>(), c.wg_conf);
    if (!t.isEmpty() && !(err = wg_validate(t)).isEmpty()) return "WireGuard: " + err;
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
  p.begin("pibridge", false);
  p.putString("cfg", s);
  p.end();
}

void config_begin() {
  mtx = xSemaphoreCreateMutex();
  Preferences p;
  String s;
  if (p.begin("pibridge", true)) {
    s = p.isKey("cfg") ? p.getString("cfg", "") : "";
    p.end();
  }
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
