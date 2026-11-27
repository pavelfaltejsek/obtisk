// Wi-Fi: up to MAX_NETS known networks (strongest visible one wins, hidden ones tried last),
// fallback access point "<device_id>" with a captive portal at 192.168.4.1, mDNS, NTP.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void net_begin();
void net_loop();               // main loop: DNS for the captive portal
bool net_connected();
bool net_ap_active();
void net_force_ap(uint32_t ms);  // e.g. BOOT button held
void net_request_scan();
void net_json(JsonObject o);
void net_scan_json(JsonObject o);
