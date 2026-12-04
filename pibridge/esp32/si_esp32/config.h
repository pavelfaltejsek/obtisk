// Persistent configuration (NVS, stored as one JSON string) shared by all tasks.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#define FW_VERSION "0.1.0"

constexpr int MAX_NETS = 5;

enum class Mode : uint8_t { Off = 0, Announce = 1, Meos = 2 };

struct WifiNet {
  String ssid;
  String pass;
};

struct Config {
  String device_id;                 // also hostname (<id>.local) and AP SSID
  Mode mode = Mode::Announce;
  // mode "announce": POST JSON to url for every card / punch
  String url;
  String token;                     // sent as "Authorization: Bearer <token>" when set
  uint16_t heartbeat_s = 300;       // status POST to url, 0 = off
  // mode "meos": MeOS TCP input (MeOS listens, we connect)
  String meos_host;
  uint16_t meos_port = 10000;
  uint16_t units = 10;              // MeOS time units per second
  // Wi-Fi
  WifiNet nets[MAX_NETS];
  String ap_pass = "sportident";    // fallback AP, empty = open
  String admin_pass;                // web UI basic auth (user "admin"), empty = no auth
  bool power_save = true;           // Wi-Fi modem sleep
  bool ext_antenna = false;         // XIAO: external U.FL antenna instead of the ceramic one
  // SportIdent serial (RS232 converter)
  uint32_t baud = 0;                // 0 = auto (38400, then 4800)
  uint8_t baud_tries = 3;           // auto: handshake attempts at 38400 before falling back to 4800
  int8_t rx_pin = 17;               // XIAO D7
  int8_t tx_pin = 16;               // XIAO D6
  bool st_no_battery = false;       // station has no backup battery: set its clock after every (re)connect
  // battery: ADC pin behind a voltage divider, -1 = none
  int8_t bat_pin = 0;               // XIAO A0
  float bat_ratio = 2.0f;           // divider ratio (2x equal resistors = 2.0)
  // Bluetooth LE receipt printer (YHK-xxxx mini printer): every card is read out completely and printed
  bool prn_enabled = false;
  String prn_name;                  // name prefix or MAC, empty = first "YHK-" printer in range
  bool prn_flip = false;            // receipt upside down
  // time
  String tz = "CET-1CEST,M3.5.0,M10.5.0/3";
  String ntp = "pool.ntp.org";
  // WireGuard: wg-quick style config text ([Interface] + one [Peer])
  bool wg_enabled = false;
  String wg_conf;
};

extern volatile uint32_t g_cfg_gen;   // bumped on every change
extern volatile Mode g_mode;          // lock-free copy for the station task

void config_begin();
Config config_get();
// secrets=false hides passwords/token (replaced by *_set flags)
void config_to_json(const Config& c, JsonObject o, bool secrets);
// merges the given keys, validates, saves; returns "" or an error message
String config_apply_json(const String& body);
const char* mode_name(Mode m);
