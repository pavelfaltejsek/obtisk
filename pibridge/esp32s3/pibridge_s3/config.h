// Persistent configuration (NVS, stored as one JSON string) shared by all tasks.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#define FW_VERSION "0.1.0"

constexpr int MAX_NETS = 5;

// SportIdent station on the USB-serial adapter:
//   raw      - bytes bridged to TCP 10001 (like ser2net; MeOS reads the station itself)
//   announce - card number POSTed as JSON to a URL
//   meos     - full readout sent to MeOS TCP input
enum class Mode : uint8_t { Off = 0, Announce = 1, Meos = 2, Raw = 3 };

struct WifiNet {
  String ssid;
  String pass;
};

struct Config {
  String device_id;                 // hostname (<id>.local) and AP SSID
  // SportIdent
  Mode mode = Mode::Raw;
  uint16_t raw_port = 10001;
  uint32_t baud = 38400;            // station baud rate (0 = auto 38400/4800 in announce/meos)
  uint8_t baud_tries = 3;           // auto: handshake attempts at 38400 before 4800
  bool st_no_battery = false;       // station has no backup battery: set its clock after every (re)connect
  String url;                       // announce
  String token;
  uint16_t heartbeat_s = 300;
  String meos_host;                 // meos
  uint16_t meos_port = 10000;
  uint16_t units = 10;
  // printer
  uint16_t printer_port = 9100;
  // Wi-Fi
  WifiNet nets[MAX_NETS];
  String ap_pass = "sportident";
  String admin_pass;
  bool power_save = false;          // mains powered: keep latency low
  // LCD (SPI): type "none" | "st7789v" | "ili9341"
  String lcd = "none";
  int8_t lcd_sck = 12, lcd_mosi = 11, lcd_cs = 10, lcd_dc = 9, lcd_rst = 8, lcd_bl = -1;
  uint8_t lcd_rotation = 1;
  int8_t button_pin = 0;            // BOOT button: next screen / hold = AP
  // announcement sound: "none" | "i2s" (MAX98357A / PCM5102A: BCLK, LRC/WS, DIN)
  String sound = "none";
  int8_t snd_bclk = 4, snd_ws = 5, snd_dout = 6;
  uint8_t snd_volume = 70;          // 0-100
  // on-board RGB LED (led.cpp)
  int8_t led_pin = 48;              // WS2812 on the DevKitC (v1.1: 38), -1 = off
  uint8_t led_brightness = 15;      // 0-100 %; full power gets the LED warm
  bool led_beep = true;             // short beeps with the start-up colours
  // main battery through a resistor divider on an ADC1 pin (battery.cpp)
  int8_t bat_pin = -1;              // -1 = off
  float bat_ratio = 0;              // battery volts / pin volts; 0 = not calibrated
  float bat_empty = 0, bat_full = 0;  // volts for 0 / 100 % (both 0 = no percent)
  // passive mode: long-poll a server for announcements + print jobs (docs/pull-protocol.md)
  bool pull_enabled = true;
  String pull_url;                  // e.g. https://server/api/obtisk/v1, empty = off
  String pull_token;
  uint8_t pull_wait = 25;           // long-poll seconds
  bool pull_print = true;           // take print jobs too (off: announcements only)
  bool pull_insecure = false;       // skip the TLS certificate check (self-signed test servers only)
  // time
  String tz = "CET-1CEST,M3.5.0,M10.5.0/3";
  String ntp = "pool.ntp.org";
  // WireGuard
  bool wg_enabled = false;
  String wg_conf;
};

extern volatile uint32_t g_cfg_gen;
extern volatile Mode g_mode;

void config_begin();
Config config_get();
void config_to_json(const Config& c, JsonObject o, bool secrets);
String config_apply_json(const String& body);
const char* mode_name(Mode m);
