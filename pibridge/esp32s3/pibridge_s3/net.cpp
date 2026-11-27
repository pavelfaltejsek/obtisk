#include "net.h"

#include <DNSServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>

#include <algorithm>
#include <vector>

#include "config.h"

static constexpr uint32_t AP_AFTER_MS = 30000;      // offline this long -> start the AP
static constexpr uint32_t AP_IDLE_STOP_MS = 60000;  // online + nobody on the AP this long -> stop it
static constexpr uint32_t RETRY_MS = 15000;
static constexpr uint32_t CONNECT_TIMEOUT_MS = 12000;

struct ScanEntry {
  String ssid;
  int32_t rssi;
  int32_t channel;
  uint8_t bssid[6];
  bool secure;
};

static SemaphoreHandle_t mtx;
static volatile bool connected = false;
static volatile bool ap_on = false;
static volatile bool scan_req = false;
static volatile uint32_t ap_forced_until = 0;
static std::vector<ScanEntry> scan_results;
static uint32_t scan_ms = 0;
static bool scanning = false;
static String ap_ssid;
static DNSServer dns;

bool net_connected() { return connected; }
bool net_ap_active() { return ap_on; }
void net_request_scan() { scan_req = true; }

void net_force_ap(uint32_t ms) {
  uint32_t until = millis() + ms;
  ap_forced_until = until ? until : 1;
}

static bool ap_forced() { return ap_forced_until && (int32_t)(ap_forced_until - millis()) > 0; }

static void do_scan() {
  scanning = true;
  int n = WiFi.scanNetworks(false, true);
  std::vector<ScanEntry> res;
  for (int i = 0; i < n; i++) {
    ScanEntry e;
    e.ssid = WiFi.SSID(i);
    e.rssi = WiFi.RSSI(i);
    e.channel = WiFi.channel(i);
    memcpy(e.bssid, WiFi.BSSID(i), 6);
    e.secure = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    res.push_back(e);
  }
  WiFi.scanDelete();
  std::sort(res.begin(), res.end(), [](const ScanEntry& a, const ScanEntry& b) { return a.rssi > b.rssi; });
  xSemaphoreTake(mtx, portMAX_DELAY);
  scan_results = res;
  scan_ms = millis();
  scanning = false;
  xSemaphoreGive(mtx);
}

static bool wait_connected(uint32_t timeout) {
  uint32_t start = millis();
  while (millis() - start < timeout) {
    if (WiFi.status() == WL_CONNECTED) return true;
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  return false;
}

static bool try_connect(const Config& c) {
  do_scan();
  struct Cand {
    const WifiNet* net;
    const ScanEntry* seen;
  };
  std::vector<Cand> cands;
  xSemaphoreTake(mtx, portMAX_DELAY);
  std::vector<ScanEntry> res = scan_results;
  xSemaphoreGive(mtx);
  for (auto& n : c.nets) {
    if (n.ssid.isEmpty()) continue;
    const ScanEntry* best = nullptr;
    for (auto& s : res)  // sorted by RSSI: first match is the strongest AP of that SSID
      if (s.ssid == n.ssid) {
        best = &s;
        break;
      }
    cands.push_back({&n, best});
  }
  std::stable_sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
    int ra = a.seen ? a.seen->rssi : -1000, rb = b.seen ? b.seen->rssi : -1000;
    return ra > rb;
  });
  for (auto& cd : cands) {
    log_i("wifi: trying %s (%s)", cd.net->ssid.c_str(),
          cd.seen ? (String(cd.seen->rssi) + " dBm").c_str() : "not seen, maybe hidden");
    const char* pass = cd.net->pass.isEmpty() ? nullptr : cd.net->pass.c_str();
    if (cd.seen)
      WiFi.begin(cd.net->ssid.c_str(), pass, cd.seen->channel, cd.seen->bssid);
    else
      WiFi.begin(cd.net->ssid.c_str(), pass);
    if (wait_connected(CONNECT_TIMEOUT_MS)) return true;
    WiFi.disconnect(false, false);
    vTaskDelay(pdMS_TO_TICKS(200));
  }
  return false;
}

static void start_ap(const Config& c) {
  ap_ssid = c.device_id;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(ap_ssid.c_str(), c.ap_pass.length() >= 8 ? c.ap_pass.c_str() : nullptr);
  // captive portal DNS: AsyncUDP based (processNextRequest is a no-op in core 3), so it is
  // started here in the net task - starting it from loop() raced with softAP on the dual-core S3
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", WiFi.softAPIP());
  ap_on = true;
  log_i("wifi: AP %s up at %s", ap_ssid.c_str(), WiFi.softAPIP().toString().c_str());
}

static void stop_ap() {
  ap_on = false;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  log_i("wifi: AP stopped");
}

static void on_connected(const Config& c) {
  log_i("wifi: connected to %s, ip %s, rssi %d", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(),
        WiFi.RSSI());
  static bool ntp_started = false;
  if (!ntp_started) {
    configTzTime(c.tz.c_str(), c.ntp.c_str());
    ntp_started = true;
  }
  MDNS.end();
  if (MDNS.begin(c.device_id.c_str())) MDNS.addService("http", "tcp", 80);
}

static void net_task(void*) {
  Config c = config_get();
  WiFi.persistent(false);
  WiFi.setHostname(c.device_id.c_str());
  WiFi.mode(WIFI_STA);
  // wait for STA_START before touching Wi-Fi again: on the dual-core S3 the next calls (AP_STA,
  // setSleep ...) raced with the driver start-up and crashed it
  for (int i = 0; i < 60 && !WiFi.STA.started(); i++) vTaskDelay(pdMS_TO_TICKS(50));
  WiFi.setAutoReconnect(false);  // reconnects are done here (strongest known network)
  WiFi.setSleep(c.power_save);

  uint32_t gen = g_cfg_gen;
  uint32_t offline_since = millis();
  uint32_t last_attempt = 0;
  uint32_t ap_idle_since = 0;
  bool attempt_now = true;

  for (;;) {
    if (gen != g_cfg_gen) {
      gen = g_cfg_gen;
      Config n = config_get();
      bool nets_changed = false;
      for (int i = 0; i < MAX_NETS; i++)
        if (n.nets[i].ssid != c.nets[i].ssid || n.nets[i].pass != c.nets[i].pass) nets_changed = true;
      if (n.power_save != c.power_save && !ap_on) WiFi.setSleep(n.power_save);
      if (n.ap_pass != c.ap_pass || n.device_id != c.device_id) {
        if (ap_on) {
          stop_ap();
          start_ap(n);
        }
      }
      if (n.device_id != c.device_id && connected) {
        MDNS.end();
        if (MDNS.begin(n.device_id.c_str())) MDNS.addService("http", "tcp", 80);
      }
      c = n;
      if (nets_changed) {
        // still on a network that remains in the list -> stay, otherwise reconnect
        bool keep = false;
        if (connected)
          for (auto& w : c.nets)
            if (!w.ssid.isEmpty() && w.ssid == WiFi.SSID()) keep = true;
        if (!keep && connected) WiFi.disconnect(false, false);
        attempt_now = !keep;
      }
    }

    bool wl = WiFi.status() == WL_CONNECTED;
    if (wl && !connected) {
      connected = true;
      on_connected(c);
    } else if (!wl && connected) {
      connected = false;
      offline_since = millis();
      log_w("wifi: connection lost");
    }

    bool have_nets = false;
    for (auto& w : c.nets)
      if (!w.ssid.isEmpty()) have_nets = true;

    // access point
    bool want_ap = ap_forced() || !have_nets || (!connected && millis() - offline_since > AP_AFTER_MS);
    if (want_ap && !ap_on) {
      start_ap(c);
      ap_idle_since = millis();
    } else if (ap_on && !want_ap) {
      if (WiFi.softAPgetStationNum() > 0) ap_idle_since = millis();
      else if (millis() - ap_idle_since > AP_IDLE_STOP_MS) stop_ap();
    }
    bool ap_busy = ap_on && WiFi.softAPgetStationNum() > 0;

    if (scan_req) {
      scan_req = false;
      do_scan();
    }

    // (re)connect; not while someone is on the AP - a scan / channel change would drop them,
    // unless they just saved new settings
    if (!connected && have_nets && (attempt_now || (!ap_busy && millis() - last_attempt > RETRY_MS))) {
      attempt_now = false;
      if (try_connect(c)) {
        connected = true;
        on_connected(c);
      }
      last_attempt = millis();
    }
    vTaskDelay(pdMS_TO_TICKS(250));
  }
}

void net_begin() {
  mtx = xSemaphoreCreateMutex();
  xTaskCreatePinnedToCore(net_task, "net", 12288, nullptr, 2, nullptr, ARDUINO_RUNNING_CORE);
}

void net_loop() {}  // kept for the API; the captive portal DNS runs on its own (AsyncUDP)

void net_json(JsonObject o) {
  o["connected"] = (bool)connected;
  if (connected) {
    o["ssid"] = WiFi.SSID();
    o["ip"] = WiFi.localIP().toString();
    o["rssi"] = WiFi.RSSI();
    o["channel"] = WiFi.channel();
    o["bssid"] = WiFi.BSSIDstr();
  }
  o["mac"] = WiFi.macAddress();
  o["hostname"] = String(WiFi.getHostname()) + ".local";
  JsonObject ap = o["ap"].to<JsonObject>();
  ap["on"] = (bool)ap_on;
  if (ap_on) {
    ap["ssid"] = ap_ssid;
    ap["ip"] = WiFi.softAPIP().toString();
    ap["clients"] = WiFi.softAPgetStationNum();
    ap["forced"] = ap_forced();
  }
  time_t now = time(nullptr);
  o["time_synced"] = now > 1700000000;
}

void net_scan_json(JsonObject o) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  o["running"] = scanning || scan_req;
  if (scan_ms) o["age_s"] = (millis() - scan_ms) / 1000;
  JsonArray arr = o["networks"].to<JsonArray>();
  std::vector<String> seen;
  for (auto& s : scan_results) {
    if (s.ssid.isEmpty() || std::find(seen.begin(), seen.end(), s.ssid) != seen.end()) continue;
    seen.push_back(s.ssid);
    JsonObject j = arr.add<JsonObject>();
    j["ssid"] = s.ssid;
    j["rssi"] = s.rssi;
    j["channel"] = s.channel;
    j["secure"] = s.secure;
  }
  xSemaphoreGive(mtx);
}
