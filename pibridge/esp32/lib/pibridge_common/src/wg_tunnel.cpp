#include "wg_tunnel.h"

#include <WiFi.h>
#include <esp_random.h>

#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"

extern "C" {
#include "wireguard/crypto.h"
#include "wireguard/wireguard.h"
#include "wireguard/wireguardif.h"
}

static constexpr const char* HIDDEN = "(hidden)";
static constexpr int MAX_ALLOWED = 4;
static constexpr uint32_t STALE_MS = 200000;  // no session for this long -> rebuild (re-resolve endpoint)

struct WgConf {
  String priv;             // base64, decoded by wireguardif_init
  ip4_addr_t addr{};
  uint8_t addr_prefix = 32;
  uint16_t listen_port = 0;
  String peer_pub;
  String psk;
  uint8_t psk_raw[32];
  String host;
  uint16_t port = 0;
  struct {
    ip4_addr_t ip;
    uint8_t prefix;
  } allowed[MAX_ALLOWED];
  int nallowed = 0;
  bool full = false;       // 0.0.0.0/0 -> tunnel becomes the default route
  uint16_t keepalive = 0;
};

// --- config parsing ----------------------------------------------------------
static bool parse_cidr(String s, ip4_addr_t& ip, uint8_t& prefix) {
  s.trim();
  int slash = s.indexOf('/');
  String a = slash < 0 ? s : s.substring(0, slash);
  int p = slash < 0 ? 32 : s.substring(slash + 1).toInt();
  if (a.indexOf(':') >= 0 || p < 0 || p > 32) return false;  // IPv6 is not supported
  if (!ip4addr_aton(a.c_str(), &ip)) return false;
  prefix = p;
  return true;
}

static uint32_t mask_of(uint8_t prefix) { return prefix ? lwip_htonl(0xFFFFFFFFu << (32 - prefix)) : 0; }

static bool key_ok(const String& b64, uint8_t* out = nullptr) {
  uint8_t buf[32];
  size_t len = sizeof buf;
  if (!wireguard_base64_decode(b64.c_str(), buf, &len) || len != 32) return false;
  if (out) memcpy(out, buf, 32);
  return true;
}

// calls fn(section, key_lower, value, raw_line) for every key = value line
template <typename F>
static void each_line(const String& text, F fn) {
  String section;
  int start = 0;
  while (start < (int)text.length()) {
    int nl = text.indexOf('\n', start);
    if (nl < 0) nl = text.length();
    String raw = text.substring(start, nl);
    start = nl + 1;
    String line = raw;
    int hash = line.indexOf('#');
    if (hash >= 0) line = line.substring(0, hash);
    line.trim();
    if (line.isEmpty()) {
      fn(section, String(), String(), raw);
      continue;
    }
    if (line.startsWith("[")) {
      section = line;
      section.toLowerCase();
      fn(section, String(), String(), raw);
      continue;
    }
    int eq = line.indexOf('=');
    String k = eq < 0 ? line : line.substring(0, eq);
    String v = eq < 0 ? String() : line.substring(eq + 1);
    k.trim();
    v.trim();
    k.toLowerCase();
    fn(section, k, v, raw);
  }
}

static String parse(const String& text, WgConf& c) {
  c = WgConf();
  String err;
  int peers = 0;
  bool have_addr = false;
  each_line(text, [&](const String& sec, const String& k, const String& v, const String& raw) {
    if (!err.isEmpty()) return;
    if (k.isEmpty()) {
      if (sec == "[peer]" && raw.indexOf('[') >= 0 && ++peers > 1) err = "only one [Peer] is supported";
      return;
    }
    if (sec == "[interface]") {
      if (k == "privatekey") c.priv = v;
      else if (k == "address") {
        int from = 0;
        while (!have_addr && from <= (int)v.length()) {
          int comma = v.indexOf(',', from);
          if (comma < 0) comma = v.length();
          have_addr = parse_cidr(v.substring(from, comma), c.addr, c.addr_prefix);
          from = comma + 1;
        }
      } else if (k == "listenport") c.listen_port = v.toInt();
      // DNS, MTU, Table, PostUp ... are ignored
    } else if (sec == "[peer]") {
      if (k == "publickey") c.peer_pub = v;
      else if (k == "presharedkey") c.psk = v;
      else if (k == "endpoint") {
        int colon = v.lastIndexOf(':');
        if (colon <= 0 || v.startsWith("[")) err = "Endpoint must be host:port (IPv4 or name)";
        else {
          c.host = v.substring(0, colon);
          c.port = v.substring(colon + 1).toInt();
        }
      } else if (k == "allowedips") {
        int from = 0;
        while (from <= (int)v.length()) {
          int comma = v.indexOf(',', from);
          if (comma < 0) comma = v.length();
          ip4_addr_t ip;
          uint8_t prefix;
          if (parse_cidr(v.substring(from, comma), ip, prefix)) {
            if (c.nallowed >= MAX_ALLOWED) {
              err = "at most 4 IPv4 AllowedIPs";
              return;
            }
            ip4_addr_set_u32(&ip, ip4_addr_get_u32(&ip) & mask_of(prefix));
            c.allowed[c.nallowed++] = {ip, prefix};
            if (prefix == 0) c.full = true;
          }
          from = comma + 1;
        }
      } else if (k == "persistentkeepalive") c.keepalive = v.toInt();
    } else {
      err = "'" + k + "' outside [Interface] / [Peer]";
    }
  });
  if (!err.isEmpty()) return err;
  if (!key_ok(c.priv)) return "[Interface] PrivateKey missing or invalid";
  if (!have_addr) return "[Interface] Address missing (IPv4 a.b.c.d/nn)";
  if (!peers) return "[Peer] section missing";
  if (!key_ok(c.peer_pub)) return "[Peer] PublicKey missing or invalid";
  if (!c.psk.isEmpty() && !key_ok(c.psk, c.psk_raw)) return "[Peer] PresharedKey invalid";
  if (c.host.isEmpty() || !c.port) return "[Peer] Endpoint missing (host:port)";
  if (!c.nallowed) return "[Peer] AllowedIPs missing (IPv4)";
  return "";
}

String wg_validate(const String& text) {
  WgConf c;
  return parse(text, c);
}

static bool is_secret(const String& sec, const String& k) {
  return (sec == "[interface]" && k == "privatekey") || (sec == "[peer]" && k == "presharedkey");
}

String wg_redact(const String& text) {
  String out;
  each_line(text, [&](const String& sec, const String& k, const String&, const String& raw) {
    if (is_secret(sec, k)) {
      int eq = raw.indexOf('=');
      out += raw.substring(0, eq + 1) + " " + HIDDEN + "\n";
    } else {
      out += raw + "\n";
    }
  });
  out.trim();
  return out;
}

String wg_restore_secrets(const String& text, const String& old_text) {
  String old_priv, old_psk;
  each_line(old_text, [&](const String& sec, const String& k, const String& v, const String&) {
    if (sec == "[interface]" && k == "privatekey") old_priv = v;
    if (sec == "[peer]" && k == "presharedkey") old_psk = v;
  });
  String out;
  each_line(text, [&](const String& sec, const String& k, const String& v, const String& raw) {
    if (is_secret(sec, k) && v == HIDDEN) {
      int eq = raw.indexOf('=');
      out += raw.substring(0, eq + 1) + " " + (k == "privatekey" ? old_priv : old_psk) + "\n";
    } else {
      out += raw + "\n";
    }
  });
  out.trim();
  return out;
}

static String public_key_of(const String& priv_b64) {
  uint8_t priv[32], pub[32];
  if (!key_ok(priv_b64, priv)) return "";
  wireguard_x25519(pub, priv, X25519_BASE_POINT);
  char out[64];
  size_t len = sizeof out;
  wireguard_base64_encode(pub, 32, out, &len);
  return String(out);
}

bool wg_keygen(String& private_b64, String& public_b64) {
  uint8_t priv[32];
  esp_fill_random(priv, sizeof priv);
  priv[0] &= 248;
  priv[31] = (priv[31] & 127) | 64;
  char out[64];
  size_t len = sizeof out;
  if (!wireguard_base64_encode(priv, 32, out, &len)) return false;
  private_b64 = out;
  public_b64 = public_key_of(private_b64);
  return !public_b64.isEmpty();
}

// --- tunnel ------------------------------------------------------------------
static SemaphoreHandle_t mtx;
static struct netif wg_netif_struct;
static struct netif* wg_netif = nullptr;
static struct netif* prev_default = nullptr;
static uint8_t peer_index = WIREGUARDIF_INVALID_INDEX;
static uint32_t started_ms = 0;

static struct {
  String state = "off";   // off | invalid | no wifi | waiting for time | resolving | connecting | up | error
  String error;
  String address, endpoint, public_key;
  bool full = false;
  uint32_t handshake_age_s = UINT32_MAX;
} ws;

static void set_state(const String& state, const String& err = "") {
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (ws.state != state || ws.error != err) log_i("wireguard: %s %s", state.c_str(), err.c_str());
  ws.state = state;
  ws.error = err;
  if (state != "up") ws.handshake_age_s = UINT32_MAX;
  xSemaphoreGive(mtx);
}

bool wg_up() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  bool up = ws.state == "up";
  xSemaphoreGive(mtx);
  return up;
}

void wg_json(JsonObject o) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  o["state"] = ws.state;
  if (!ws.error.isEmpty()) o["error"] = ws.error;
  if (!ws.address.isEmpty()) o["address"] = ws.address;
  if (!ws.endpoint.isEmpty()) o["endpoint"] = ws.endpoint;
  if (!ws.public_key.isEmpty()) o["public_key"] = ws.public_key;
  if (ws.full) o["full_tunnel"] = true;
  if (ws.handshake_age_s != UINT32_MAX) o["handshake_age_s"] = ws.handshake_age_s;
  xSemaphoreGive(mtx);
}

static void stop_tunnel() {
  if (!wg_netif) return;
  LOCK_TCPIP_CORE();
  if (prev_default) netif_set_default(prev_default);
  prev_default = nullptr;
  if (peer_index != WIREGUARDIF_INVALID_INDEX) {
    wireguardif_disconnect(wg_netif, peer_index);
    wireguardif_remove_peer(wg_netif, peer_index);
  }
  peer_index = WIREGUARDIF_INVALID_INDEX;
  wireguardif_shutdown(wg_netif);
  netif_remove(wg_netif);
  UNLOCK_TCPIP_CORE();
  wg_netif = nullptr;
}

static String start_tunnel(const WgConf& c) {
  IPAddress ep;
  set_state("resolving");
  if (!WiFi.hostByName(c.host.c_str(), ep) || ep == IPAddress(0, 0, 0, 0)) return "cannot resolve " + c.host;

  // netmask = Address prefix, or (for a /32 address) the AllowedIPs network that contains it
  uint8_t prefix = c.addr_prefix;
  if (prefix == 32)
    for (int i = 0; i < c.nallowed; i++)
      if (c.allowed[i].prefix &&
          (ip4_addr_get_u32(&c.addr) & mask_of(c.allowed[i].prefix)) == ip4_addr_get_u32(&c.allowed[i].ip))
        prefix = c.allowed[i].prefix;
  ip4_addr_t netmask, gw;
  ip4_addr_set_u32(&netmask, mask_of(prefix));
  ip4_addr_set_zero(&gw);

  struct wireguardif_init_data init;
  init.private_key = c.priv.c_str();
  init.listen_port = c.listen_port;
  init.bind_netif = nullptr;

  struct wireguardif_peer peer;
  wireguardif_peer_init(&peer);
  peer.public_key = c.peer_pub.c_str();
  peer.preshared_key = c.psk.isEmpty() ? nullptr : c.psk_raw;
  IP_ADDR4(&peer.endpoint_ip, ep[0], ep[1], ep[2], ep[3]);
  peer.endport_port = c.port;
  peer.keep_alive = c.keepalive;
  ip_addr_copy_from_ip4(peer.allowed_ip, c.allowed[0].ip);
  ip_addr_t m0;
  ip_addr_set_ip4_u32(&m0, mask_of(c.allowed[0].prefix));
  peer.allowed_mask = m0;

  String err;
  LOCK_TCPIP_CORE();
  memset(&wg_netif_struct, 0, sizeof wg_netif_struct);
  wg_netif = netif_add(&wg_netif_struct, &c.addr, &netmask, &gw, &init, &wireguardif_init, &ip_input);
  if (!wg_netif) {
    err = "cannot create the tunnel interface";
  } else {
    netif_set_up(wg_netif);
    if (wireguardif_add_peer(wg_netif, &peer, &peer_index) != ERR_OK || peer_index == WIREGUARDIF_INVALID_INDEX) {
      err = "cannot add the peer";
    } else {
      for (int i = 1; i < c.nallowed; i++) {
        ip_addr_t ip, m;
        ip_addr_copy_from_ip4(ip, c.allowed[i].ip);
        ip_addr_set_ip4_u32(&m, mask_of(c.allowed[i].prefix));
        wireguardif_add_allowed_ip(wg_netif, peer_index, ip, m);
      }
      wireguardif_connect(wg_netif, peer_index);
      if (c.full) {
        prev_default = netif_default;
        netif_set_default(wg_netif);
      }
    }
  }
  UNLOCK_TCPIP_CORE();
  if (!err.isEmpty()) {
    stop_tunnel();
    return err;
  }
  started_ms = millis();
  xSemaphoreTake(mtx, portMAX_DELAY);
  ws.endpoint = c.host + ":" + String(c.port) + (c.host == ep.toString() ? "" : " (" + ep.toString() + ")");
  xSemaphoreGive(mtx);
  set_state("connecting");
  return "";
}

static bool same_allowed(const WgConf& a, const WgConf& b) {
  if (a.nallowed != b.nallowed) return false;
  for (int i = 0; i < a.nallowed; i++)
    if (!ip4_addr_cmp(&a.allowed[i].ip, &b.allowed[i].ip) || a.allowed[i].prefix != b.allowed[i].prefix) return false;
  return true;
}

static WgHooks hooks;

static void wg_task(void*) {
  uint32_t gen = 0;
  bool enabled = false;
  WgConf conf;
  String conf_err;
  uint32_t retry_at = 0;
  for (;;) {
    if (gen != *hooks.gen) {
      gen = *hooks.gen;
      bool c_enabled = false;
      String c_conf;
      hooks.get(c_enabled, c_conf);
      WgConf n;
      String e = c_conf.isEmpty() ? "no config" : parse(c_conf, n);
      // compare the parsed essentials; any difference rebuilds the tunnel
      bool changed = c_enabled != enabled || e != conf_err || n.priv != conf.priv || n.peer_pub != conf.peer_pub ||
                n.psk != conf.psk || n.host != conf.host || n.port != conf.port || n.keepalive != conf.keepalive ||
                !ip4_addr_cmp(&n.addr, &conf.addr) || n.addr_prefix != conf.addr_prefix || n.nallowed != conf.nallowed ||
                !same_allowed(n, conf) || n.listen_port != conf.listen_port;
      if (changed) {
        stop_tunnel();
        enabled = c_enabled;
        conf = n;
        conf_err = e;
        retry_at = 0;
        xSemaphoreTake(mtx, portMAX_DELAY);
        ws.address = e.isEmpty() ? String(ip4addr_ntoa(&n.addr)) + "/" + String(n.addr_prefix) : "";
        ws.public_key = e.isEmpty() ? public_key_of(n.priv) : "";
        ws.full = n.full;
        ws.endpoint = "";
        xSemaphoreGive(mtx);
      }
    }

    if (!enabled) {
      set_state("off");
    } else if (!conf_err.isEmpty()) {
      set_state("invalid", conf_err);
    } else if (!hooks.net_up()) {
      if (wg_netif) stop_tunnel();  // rebuilt on reconnect (other network, maybe other route)
      set_state("no wifi");
    } else if (time(nullptr) < 1700000000) {
      set_state("waiting for time", "handshake needs NTP time");
    } else if (!wg_netif) {
      if ((int32_t)(millis() - retry_at) >= 0) {
        String e = start_tunnel(conf);
        if (!e.isEmpty()) {
          set_state("error", e);
          retry_at = millis() + 15000;
        }
      }
    } else {
      LOCK_TCPIP_CORE();
      uint32_t hs = wireguardif_peer_handshake_millis(wg_netif, peer_index);
      UNLOCK_TCPIP_CORE();
      if (hs) {
        set_state("up");
        xSemaphoreTake(mtx, portMAX_DELAY);
        ws.handshake_age_s = (wireguard_sys_now() - hs) / 1000;
        xSemaphoreGive(mtx);
      } else if (millis() - started_ms > STALE_MS) {
        stop_tunnel();  // endpoint may have a new IP - resolve again
        set_state("error", "no handshake - check keys / endpoint / server peer");
        retry_at = millis() + 5000;
      } else {
        set_state("connecting");
      }
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

void wg_begin(const WgHooks& h) {
  hooks = h;
  mtx = xSemaphoreCreateMutex();
  xTaskCreate(wg_task, "wg", 6144, nullptr, 2, nullptr);
}
