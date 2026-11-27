#include "battery.h"

#include "config.h"

static BatteryState state;
static uint32_t last_ms = 0;
static float filtered = 0;

// resting LiPo voltage -> state of charge (rough, good enough for a status icon)
static const uint16_t CURVE[][2] = {
    {4200, 100}, {4150, 95}, {4110, 90}, {4080, 85}, {4020, 80}, {3980, 75}, {3950, 70},
    {3910, 65},  {3870, 60}, {3850, 55}, {3840, 50}, {3820, 45}, {3800, 40}, {3790, 35},
    {3770, 30},  {3750, 25}, {3730, 20}, {3710, 15}, {3690, 10}, {3610, 5},  {3300, 0}};

static uint8_t percent(uint16_t mv) {
  if (mv >= CURVE[0][0]) return 100;
  for (size_t i = 1; i < sizeof CURVE / sizeof CURVE[0]; i++) {
    if (mv >= CURVE[i][0]) {
      uint16_t v0 = CURVE[i][0], v1 = CURVE[i - 1][0], p0 = CURVE[i][1], p1 = CURVE[i - 1][1];
      return p0 + (uint32_t)(mv - v0) * (p1 - p0) / (v1 - v0);
    }
  }
  return 0;
}

void battery_update() {
  if (last_ms && millis() - last_ms < 5000) return;
  last_ms = millis();
  static int8_t pin = -2;
  static float ratio = 2.0f;
  static uint32_t gen = 0;
  if (gen != g_cfg_gen) {
    gen = g_cfg_gen;
    Config c = config_get();
    if (c.bat_pin != pin) filtered = 0;
    pin = c.bat_pin;
    ratio = c.bat_ratio;
    if (pin >= 0) analogSetPinAttenuation(pin, ADC_11db);
  }
  if (pin < 0) {
    state = BatteryState();
    return;
  }
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) sum += analogReadMilliVolts(pin);
  float mv = sum / 16.0f * ratio;
  filtered = filtered == 0 ? mv : filtered * 0.7f + mv * 0.3f;
  BatteryState s;
  s.mv = (uint16_t)filtered;
  s.present = s.mv >= 2500;   // below that: no battery / divider not fitted
  s.pct = s.present ? percent(s.mv) : 0;
  state = s;
}

BatteryState battery_get() { return state; }

void battery_json(JsonObject o) {
  BatteryState s = state;
  o["present"] = s.present;
  o["mv"] = s.mv;
  if (s.present) o["pct"] = s.pct;
}
