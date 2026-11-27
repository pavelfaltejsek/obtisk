// LiPo voltage via an ADC pin behind a resistor divider (the XIAO ESP32C6 has none on board).
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

struct BatteryState {
  bool present = false;
  uint16_t mv = 0;
  uint8_t pct = 0;
};

void battery_update();           // call from loop(); samples every few seconds
BatteryState battery_get();
void battery_json(JsonObject o); // {"mv":..,"pct":..} or {"present":false}
