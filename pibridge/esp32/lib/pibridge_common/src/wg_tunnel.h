// WireGuard client tunnel from a standard wg-quick config ([Interface] + one [Peer]).
// Only AllowedIPs go through the tunnel (0.0.0.0/0 = everything); the rest stays on Wi-Fi.
// Outgoing connections reach the subnet of Address (e.g. 10.10.10.0/24); replies to incoming
// connections go back through the tunnel for every AllowedIPs network.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// the firmware tells the tunnel where its settings live
struct WgHooks {
  volatile uint32_t* gen;                    // bumped whenever the settings may have changed
  void (*get)(bool& enabled, String& conf);  // current settings
  bool (*net_up)();                          // Wi-Fi connected
};

void wg_begin(const WgHooks& hooks);
void wg_json(JsonObject o);
bool wg_up();
// config helpers (used by config.cpp / web UI)
String wg_validate(const String& text);                        // "" = OK
String wg_redact(const String& text);                          // keys -> (hidden)
String wg_restore_secrets(const String& text, const String& old_text);
bool wg_keygen(String& private_b64, String& public_b64);
