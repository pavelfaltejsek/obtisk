// UART port for the shared station task: RS232 converter (MAX3232) on the configured pins.
#include "config.h"
#include "station.h"

static HardwareSerial SIser(1);
static bool port_open = false;

static void close_port() {
  if (port_open) SIser.end();
  port_open = false;
}

void station_port_begin() {
  StationPort p;
  p.gen = [] { return (uint32_t)g_cfg_gen; };
  p.key = [] {
    Config c = config_get();
    return (uint32_t)((uint8_t)c.rx_pin << 8 | (uint8_t)c.tx_pin);
  };
  p.settings = [] {
    Config c = config_get();
    StationSettings s;
    s.enabled = c.rx_pin >= 0 && c.tx_pin >= 0;
    s.disabled_reason = "no serial pins configured";
    s.out = (StationOut)c.mode;  // Off / Announce / Meos have the same values
    s.baud = c.baud;
    s.baud_tries = c.baud_tries;
    s.no_battery = c.st_no_battery;
    s.units = c.units;
    s.full_readout = c.prn_enabled;  // the receipt needs all punches, not just the card number
    return s;
  };
  p.ready = [](String&) { return true; };
  p.open = [](uint32_t baud) {
    Config c = config_get();
    close_port();
    SIser.setRxBufferSize(1024);
    SIser.begin(baud, SERIAL_8N1, c.rx_pin, c.tx_pin);
    port_open = true;
    while (SIser.available()) SIser.read();
  };
  p.close = close_port;
  p.read = [](uint8_t* buf, size_t len, uint32_t timeout_ms) -> int {
    uint32_t start = millis();
    while (!SIser.available()) {
      if (millis() - start >= timeout_ms) return 0;
      vTaskDelay(pdMS_TO_TICKS(2));
    }
    return SIser.read(buf, min((size_t)SIser.available(), len));
  };
  p.write = [](const uint8_t* d, size_t n) { SIser.write(d, n); };
  p.save_baud = [](uint32_t baud) { config_apply_json("{\"baud\":" + String(baud) + "}"); };
  station_begin(p);
}
