// Delivers queued events: mode announce -> HTTP(S) POST JSON, mode meos -> MeOS TCP input.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void uplink_begin();
void uplink_json(JsonObject o);
bool uplink_ok();   // target reachable recently (for the LED)
