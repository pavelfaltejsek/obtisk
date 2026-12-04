// SportIdent station (RS232 via MAX3232) -> Wi-Fi bridge on a Seeed XIAO ESP32C6.
// Modes (web UI): announce card number to an HTTP API, or full readout to MeOS TCP input.
// See ../README.md for wiring and the announce JSON format.
#include <Arduino.h>

#include "battery.h"
#include "ble_printer.h"
#include "config.h"
#include "events.h"
#include "net.h"
#include "punchlog.h"
#include "readlog.h"
#include "si_receipt.h"
#include "station.h"
#include "uplink.h"
#include "web.h"
#include "wg_tunnel.h"

static constexpr uint8_t LED_PIN = LED_BUILTIN;  // GPIO15, active low
static constexpr uint8_t BUTTON_PIN = 9;         // BOOT button, active low

// LED: solid briefly on a card, fast blink with the AP on, one blip every 3 s = all OK,
// two blips = something is wrong (no Wi-Fi / station / uplink)
static void led_update() {
  uint32_t now = millis();
  bool on;
  if (now - g_last_event_ms < 300 && g_last_event_ms) {
    on = true;
  } else if (net_ap_active()) {
    on = now % 500 < 100;
  } else {
    bool ok = net_connected() && station_ready() && (g_mode == Mode::Off || uplink_ok());
    uint32_t t = now % 3000;
    on = t < 30 || (!ok && t >= 200 && t < 230);
  }
  digitalWrite(LED_PIN, on ? LOW : HIGH);
}

// BOOT button held 2 s -> access point for 15 minutes
static void button_update() {
  static uint32_t down_since = 0;
  static bool fired = false;
  if (digitalRead(BUTTON_PIN) == LOW) {
    if (!down_since) down_since = millis();
    if (!fired && millis() - down_since > 2000) {
      fired = true;
      log_i("button: AP for 15 min");
      net_force_ap(15 * 60 * 1000UL);
    }
  } else {
    down_since = 0;
    fired = false;
  }
}

// USB serial console (115200), one command per line:
//   status            status JSON (same as GET /api/status)
//   config            current config (passwords hidden)
//   config {json}     merge settings, e.g. config {"nets":[{"ssid":"x","pass":"y"}]}
//   reboot
static void console_update() {
  static String line;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch != '\n' && ch != '\r') {
      if (line.length() < 4096) line += ch;
      continue;
    }
    line.trim();
    if (line.isEmpty()) continue;
    JsonDocument d;
    if (line == "status") {
      status_json(d);
    } else if (line == "config") {
      config_to_json(config_get(), d.to<JsonObject>(), false);
    } else if (line.startsWith("config ")) {
      String err = config_apply_json(line.substring(7));
      if (err.isEmpty()) config_to_json(config_get(), d.to<JsonObject>(), false);
      else d["error"] = err;
    } else if (line == "station time") {
      String info, err = station_sync_time(info);
      if (err.isEmpty()) d["info"] = info;
      else d["error"] = err;
    } else if (line.startsWith("station ")) {  // station <mode> <code> [beacon]
      char name[16] = "", b[16] = "";
      int code = 0;
      sscanf(line.c_str() + 8, "%15s %d %15s", name, &code, b);
      uint8_t id;
      String info, err = station_mode_id(name, !strcmp(b, "beacon"), id);
      if (err.isEmpty() && (code < 1 || code > 511)) err = "code: 1-511";
      if (err.isEmpty()) err = station_program(id, code, info);
      if (err.isEmpty()) d["info"] = info;
      else d["error"] = err;
    } else if (line == "reboot") {
      Serial.println("rebooting");
      Serial.flush();
      ESP.restart();
    } else {
      d["error"] = "commands: status | config | config {json} | station time | station <mode> <code> [beacon] | reboot";
    }
    serializeJson(d, Serial);
    Serial.println();
    line = "";
  }
}

void setup() {
  Serial.setRxBufferSize(4096);  // console lines (e.g. a WireGuard config) are longer than the 256 B default
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  config_begin();
  Config c = config_get();
  digitalWrite(WIFI_ANT_CONFIG, c.ext_antenna ? HIGH : LOW);
  log_i("SI bridge %s, fw %s, mode %s", c.device_id.c_str(), FW_VERSION, mode_name(c.mode));
  events_begin();
  punchlog_begin();
  ble_printer_begin(
      [] {
        Config c = config_get();
        BlePrinterSettings s;
        s.enabled = c.prn_enabled;
        s.target = c.prn_name;
        s.flip = c.prn_flip;
        return s;
      },
      [] { return (uint32_t)g_cfg_gen; });
  readlog_begin();
  station_on_card([](const si::Card& card) {  // every complete readout: flash log + receipt
    readlog_add(card);
    Config c = config_get();
    if (!c.prn_enabled) return;
    Receipt r;
    si_receipt(card, c.device_id.c_str(), r);
    String err;
    if (!ble_printer_print(std::move(r), err)) log_w("receipt: %s", err.c_str());
  });
  station_port_begin();
  uplink_begin();
  net_begin();
  wg_begin({&g_cfg_gen,
            [](bool& enabled, String& conf) {
              Config c = config_get();
              enabled = c.wg_enabled;
              conf = c.wg_conf;
            },
            net_connected});
  web_begin();
}

void loop() {
  web_loop();
  net_loop();
  battery_update();
  led_update();
  button_update();
  console_update();
  static uint32_t ant_gen = 0;
  if (ant_gen != g_cfg_gen) {
    ant_gen = g_cfg_gen;
    digitalWrite(WIFI_ANT_CONFIG, config_get().ext_antenna ? HIGH : LOW);
  }
  delay(2);
}
