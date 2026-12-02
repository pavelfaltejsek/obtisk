#include "battery.h"

#include <math.h>

#include "config.h"

static constexpr uint32_t SAMPLE_MS = 1000;
static constexpr int SAMPLES = 16;           // averaged per reading (ADC noise)
static constexpr float SMOOTH = 0.3f;        // exponential smoothing of the readings

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static int8_t cur_pin = -1;
static int adc_mv = -1;
static float volts = NAN;

// ESP32-S3: only ADC1 (GPIO1-10) works together with Wi-Fi
static bool adc1_pin(int pin) { return pin >= 1 && pin <= 10; }

int battery_pin_mv(int pin) {
  if (!adc1_pin(pin)) return -1;
  analogSetPinAttenuation(pin, ADC_11db);    // 0 .. ~3.1 V on the pin
  uint32_t sum = 0;
  for (int i = 0; i < SAMPLES; i++) sum += analogReadMilliVolts(pin);
  return sum / SAMPLES;
}

static void battery_task(void*) {
  for (;;) {
    Config c = config_get();
    int mv = battery_pin_mv(c.bat_pin);
    float v = NAN;
    if (mv >= 0 && c.bat_ratio > 0) v = mv * c.bat_ratio / 1000.0f;
    portENTER_CRITICAL(&mux);
    if (c.bat_pin != cur_pin) volts = NAN;   // another pin: start over
    cur_pin = c.bat_pin;
    adc_mv = mv;
    volts = isnan(v) ? NAN : isnan(volts) ? v : volts + SMOOTH * (v - volts);
    portEXIT_CRITICAL(&mux);
    delay(SAMPLE_MS);
  }
}

void battery_begin() { xTaskCreate(battery_task, "battery", 3072, nullptr, 1, nullptr); }

float battery_voltage() {
  portENTER_CRITICAL(&mux);
  float v = volts;
  portEXIT_CRITICAL(&mux);
  return v;
}

void battery_json(JsonObject o) {
  Config c = config_get();
  portENTER_CRITICAL(&mux);
  int mv = adc_mv;
  float v = volts;
  portEXIT_CRITICAL(&mux);
  o["pin"] = c.bat_pin;
  if (c.bat_pin < 0) return;
  if (!adc1_pin(c.bat_pin)) {
    o["error"] = "use an ADC1 pin (GPIO1-10)";
    return;
  }
  o["adc_mv"] = mv;
  o["ratio"] = c.bat_ratio;
  if (mv > 3000) o["warning"] = "pin voltage near the ADC limit (3.1 V) - divider too weak";
  if (isnan(v)) {
    o["error"] = "not calibrated (set bat_ratio or bat_calibrate)";
    return;
  }
  o["voltage"] = roundf(v * 100) / 100;
  if (c.bat_full > c.bat_empty && c.bat_empty > 0)
    o["percent"] = (int)roundf(constrain((v - c.bat_empty) / (c.bat_full - c.bat_empty), 0.0f, 1.0f) * 100);
}
