// Announcements for the readout desk (same API as pi/si_bridge.py): the results system or the web
// UI posts e.g. {"type":"place","place":7,"card":8123456,"name":"Jan Novák"} to /api/announce;
// the LCD shows it full screen, /display mirrors it in a browser and the I2S speaker plays a sound.
// (Not to be confused with the SI "announce" mode, which POSTs card numbers *to* a server.)
#pragma once
#include <ArduinoJson.h>
#include <WebServer.h>

void notice_web_begin(WebServer& server, bool (*auth)());
void notice_current_json(JsonDocument& d);  // status hook: d["announce"] = current or null
void notice_clear();                        // LCD button
// fields as in the API (all optional except type); "" = ok, else an error for the caller
String notice_post(JsonObjectConst in, JsonObject out);
