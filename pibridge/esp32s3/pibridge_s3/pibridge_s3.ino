// pibridge on an ESP32-S3: TM-T88V printer (raw TCP 9100) + SportIdent station on the USB host
// port (through a hub), optional SPI LCD, WireGuard. See ../README.md.
#include <Arduino.h>
#include <ArduinoJson.h>

#include "battery.h"
#include "config.h"
#include "led.h"
#include "events.h"
#include "lcd.h"
#include "net.h"
#include "printer_server.h"
#include "pull.h"
#include "raw_bridge.h"
#include "sound.h"
#include "station.h"
#include "uplink.h"
#include "usb_bus.h"
#include "usb_printer.h"
#include "web.h"
#include "wg_tunnel.h"

// UART0 console (CH343 port, 115200), one command per line:
//   status            status JSON (same as GET /api/status)
//   config            current config (passwords hidden)
//   config {json}     merge settings, e.g. config {"nets":[{"ssid":"x","pass":"y"}]}
//   print <text>      print a line of text (UTF-8, PC852 on the printer)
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
    } else if (line.startsWith("print ")) {
      d["printed"] = printer_print((const uint8_t*)line.c_str() + 6, line.length() - 6);
    } else if (line == "reboot") {
      Serial.println("rebooting");
      Serial.flush();
      ESP.restart();
    } else {
      d["error"] = "commands: status | config | config {json} | print <text> | reboot";
    }
    serializeJson(d, Serial);
    Serial.println();
    line = "";
  }
}

void setup() {
  Serial.setRxBufferSize(4096);
  Serial.begin(115200);  // UART0 via the CH343 port (the native USB port is the host port)
  config_begin();
  Config c = config_get();
  log_i("pibridge-s3 %s, fw %s, PSRAM %u bytes", c.device_id.c_str(), FW_VERSION, (unsigned)ESP.getPsramSize());
  events_begin();
  usb_bus_begin();
  station_port_begin();
  uplink_begin();
  net_begin();
  printer_server_begin();
  raw_bridge_begin();
  wg_begin({&g_cfg_gen,
            [](bool& enabled, String& conf) {
              Config c = config_get();
              enabled = c.wg_enabled;
              conf = c.wg_conf;
            },
            net_connected});
  web_begin();
  sound_begin();
  battery_begin();
  led_begin();
  pull_begin();
  lcd_ui_begin();
}

void loop() {
  web_loop();
  net_loop();
  console_update();
  delay(2);
}
