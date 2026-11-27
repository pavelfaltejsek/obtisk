// Mode "raw": the station's serial line on TCP (default 10001), like ser2net on the Pi -
// MeOS on the Mac reads the station itself via mac/si_connect.sh. One client; a new
// connection replaces the old one (ser2net kickolduser).
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void raw_bridge_begin();
void raw_bridge_json(JsonObject o);
