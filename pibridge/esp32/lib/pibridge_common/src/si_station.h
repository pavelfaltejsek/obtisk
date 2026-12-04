// SportIdent station task, shared by the C6 (UART + RS232 converter) and the S3 (USB-serial adapter).
// The sketch supplies the serial port and its settings through StationPort.
// out announce/off: card number from the "detected" frame, ACK (beep), no readout.
// out meos:         full card readout like pi/si_bridge.py, MeOS record attached.
// Autosend punches (control / start / finish / clear / check stations, SRR dongle) are forwarded in
// every mode and kept for MeOS remote input (punchlog: ROC / MIP).
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include <functional>

#include "si_protocol.h"

enum class StationOut : uint8_t { Off = 0, Announce = 1, Meos = 2 };

struct StationSettings {
  bool enabled = true;           // false: the station task leaves the port alone (e.g. S3 raw TCP mode)
  String disabled_reason;
  StationOut out = StationOut::Off;
  uint32_t baud = 0;             // 0 = auto (38400 baud_tries times, then 4800)
  int baud_tries = 3;
  bool no_battery = false;       // set the station clock after every (re)connect
  uint16_t units = 10;           // MeOS time units per second
  bool full_readout = false;     // read the whole card also in announce / off (receipt printer)
};

// All callbacks run in the station task.
struct StationPort {
  std::function<uint32_t()> gen;                        // changes on any config / port change
  std::function<uint32_t()> key;                        // changes when the port must be reopened (pins, adapter)
  std::function<StationSettings()> settings;
  std::function<bool(String& why)> ready;               // false: adapter missing etc. (state "off", why)
  std::function<void(uint32_t baud)> open;              // (re)open at this rate, input flushed
  std::function<void()> close;                          // optional
  std::function<int(uint8_t*, size_t, uint32_t)> read;  // bytes read, 0 = timeout, <0 = no port
  std::function<void(const uint8_t*, size_t)> write;
  std::function<void(uint32_t baud)> save_baud;         // optional: store a fixed baud after a speed switch
};

void station_begin(const StationPort& port);
// called in the station task after every complete card readout (also simulated ones), e.g. to print it
void station_on_card(std::function<void(const si::Card&)> cb);
void station_json(JsonObject o);
bool station_ready();
uint16_t station_code();
// build a fake event as if a card had been read (web UI test button)
void station_simulate(uint32_t card, uint16_t punch_code);

// Commands executed by the station task (it owns the serial port). Block until done (or the
// station is not ready); return "" or an error, info = human readable result.
String station_sync_time(String& info);             // station clock from the device time (needs NTP)
// operating mode (si::MODE_*, + MODE_BEACON_OFFSET) and code; also extended protocol, autosend off +
// handshake on (readout) or autosend on (others)
String station_program(uint8_t mode_id, uint16_t code, String& info);
// station serial speed 38400 / 4800, verified; switched back if the line cannot carry it
String station_set_baud(uint32_t baud, String& info);
// "readout|control|start|finish|clear|check" (+ beacon) -> mode id; "" or an error
String station_mode_id(const char* name, bool beacon, uint8_t& mode_id);
