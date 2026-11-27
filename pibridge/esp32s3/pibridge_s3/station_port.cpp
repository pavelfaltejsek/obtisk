// USB-serial port for the shared station task. In raw mode the TCP bridge owns the adapter.
#include "config.h"
#include "station.h"
#include "usb_serial.h"

void station_port_begin() {
  StationPort p;
  p.gen = [] { return (uint32_t)g_cfg_gen ^ ((uint32_t)g_usb_serial_attach_gen << 20); };
  p.key = [] { return (uint32_t)g_usb_serial_attach_gen; };
  p.settings = [] {
    Config c = config_get();
    StationSettings s;
    s.enabled = c.mode != Mode::Raw;
    s.disabled_reason = "raw mode - the station is used through TCP";
    s.out = c.mode == Mode::Raw ? StationOut::Off : (StationOut)c.mode;
    s.baud = c.baud;
    s.baud_tries = c.baud_tries;
    s.no_battery = c.st_no_battery;
    s.units = c.units;
    return s;
  };
  p.ready = [](String& why) {
    if (usb_serial_ready()) return true;
    why = "no USB-serial adapter";
    return false;
  };
  p.open = [](uint32_t baud) {
    usb_serial_set_baud(baud);
    usb_serial_flush_input();
  };
  p.read = [](uint8_t* buf, size_t len, uint32_t timeout_ms) { return usb_serial_read(buf, len, timeout_ms); };
  p.write = [](const uint8_t* d, size_t n) { usb_serial_write(d, n); };
  p.save_baud = [](uint32_t baud) { config_apply_json("{\"baud\":" + String(baud) + "}"); };
  station_begin(p);
}
