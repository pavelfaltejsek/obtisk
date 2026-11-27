// Card / punch events: a pending queue for the uplink plus a short history for the UI.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include <vector>

enum class EvType : uint8_t { Card, Punch, Fail };
enum class EvState : uint8_t { Local, Pending, Sent, Rejected, Dropped };

struct Event {
  uint32_t seq = 0;
  EvType type = EvType::Card;
  EvState state = EvState::Local;
  uint32_t card = 0;
  uint16_t code = 0;        // punch: control code
  uint16_t station = 0;     // station code number
  uint16_t punches = 0;     // full readout: number of punches
  String kind;              // SI5 / SI6 / SI8+ / SI10/11/SIAC ...
  String start, finish;     // full readout
  String punch_time;        // punch: time stored by the station
  String error;
  time_t ts = 0;            // wall clock (0 = not synced yet)
  uint32_t ms = 0;          // millis() when it happened
  bool sim = false;         // injected from the web UI
  std::vector<uint8_t> record;  // MeOS TCP input bytes (mode meos)
};

extern volatile uint32_t g_last_event_ms;

void events_begin();
void events_set_listener(TaskHandle_t task);   // notified on every new pending event
// deliver=true queues it for the uplink, false only records it in the history
void events_push(Event e, bool deliver);
bool events_front(Event& out);
void events_done(uint32_t seq, EvState st, const String& err = "");
size_t events_pending();
void events_clear_pending();
uint32_t events_boot();
void events_history_json(JsonArray arr);
const char* ev_type_name(EvType t);
