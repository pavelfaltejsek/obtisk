// HTTP UI + JSON API on port 80, firmware update (OTA) at POST /update.
#pragma once
#include <ArduinoJson.h>

void web_begin();
void web_loop();
void status_json(JsonDocument& d);   // same document as GET /api/status
