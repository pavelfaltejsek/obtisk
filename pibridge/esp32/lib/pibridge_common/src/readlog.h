// Readout log in flash: the last ~124 complete card readouts survive a reboot / power loss and can be
// downloaded (JSON / CSV) or printed again. Ring of 1 KB slots in the data partition "spiffs" (no file
// system - it would not fit next to Wi-Fi + BLE on the C6); 4 slots share one 4 KB erase sector, so the
// oldest 4 go together when the ring wraps.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include <functional>

#include "si_protocol.h"

struct ReadlogEntry {
  uint32_t seq = 0;  // 1, 2, 3 ... over the whole life of the log
  time_t ts = 0;     // wall clock when read (0 = time not synced)
  char kind[13] = "";
  si::Card card;     // card.kind points into kind
};

bool readlog_begin();                   // false: no partition (log off)
void readlog_add(const si::Card& card);  // station task
void readlog_json(JsonObject o);        // count, capacity, last seq
// oldest first; stop early by returning false
void readlog_each(std::function<bool(const ReadlogEntry&)> fn);
// newest entry for this card number (0 = newest of all)
bool readlog_find(uint32_t card_no, ReadlogEntry& out);
void readlog_clear();
