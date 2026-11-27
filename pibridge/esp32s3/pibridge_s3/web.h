// HTTP UI + JSON API on port 80, firmware update (OTA) at POST /update.
#pragma once
#include <ArduinoJson.h>
#include <WebServer.h>

#include <functional>

using StatusHook = void (*)(JsonDocument& d);

void web_begin();
void web_loop();
void status_json(JsonDocument& d);    // same document as GET /api/status
void web_add_status(StatusHook hook); // modules add their part of /api/status
// extra routes from other modules; the handler gets the server and an auth() check
void web_on(const char* path, std::function<void(WebServer&, bool (*)())> handler, bool post);
