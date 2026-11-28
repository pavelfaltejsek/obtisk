// Passive mode: the unit long-polls a server for announcements and print jobs
// (POST <pull_url>/pull, see docs/pull-protocol.md). Works behind NAT / on a phone hotspot,
// where the results system cannot reach POST /api/announce or raw 9100 on the unit.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void pull_begin();
void pull_json(JsonObject o);
// The last `display` list sent by the server (newest first), without the announcement on screen
// (skip_id = its remote id). false = the server sent none: use the unit's own history.
bool pull_display_recent(JsonArray out, const String& skip_id, size_t n);
