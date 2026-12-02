// Main battery voltage through a resistor divider on an ADC1 pin (config bat_pin, bat_ratio).
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void battery_begin();
void battery_json(JsonObject o);       // status: pin, adc_mv, voltage, percent (if range set)
// averaged voltage on the pin right now (mV, ESP32 eFuse-calibrated), -1 = pin not usable
int battery_pin_mv(int pin);
float battery_voltage();               // last battery voltage, NAN = off / not calibrated
