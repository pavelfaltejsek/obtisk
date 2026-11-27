// Punch log served to MeOS "Remote input" (MeOS polls us):
//   ROC: GET /roc?unitId=..&lastId=N&date=YYYY-MM-DD&time=HH:MM:SS
//        -> one line per punch "id;code;card;YYYY-MM-DD HH:MM:SS"
//   MIP: GET /mip, HTTP headers competition / lastid / pwd
//        -> <MIPData lastid="N"><p><code/><card/><time/>[<type/>]</p>...</MIPData>
// Punch ids are boot * 100000 + n, so they keep growing across reboots (MeOS remembers lastId).
// RAM only: punches not fetched before a reboot are lost (the station keeps its backup memory).
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void punchlog_begin();  // idempotent; station_begin() calls it
// t = tenths of a second since midnight; station_mode = si mode id of the station (start/finish/check -> MIP type)
void punchlog_add(uint16_t code, uint32_t card, int32_t t, uint8_t station_mode);
// remote = client address for the status; returns the HTTP body
String punchlog_roc(uint32_t last_id, const String& date, const String& zero_time, const String& remote);
String punchlog_mip(uint32_t last_id, const String& remote);
void punchlog_json(JsonObject o);
