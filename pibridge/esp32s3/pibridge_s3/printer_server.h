// Raw TCP print server (port 9100, "socket://" / JetDirect): every connection is one job.
// Like pi/tm88_bridge.py: plain UTF-8 text gets PC852 + feed + cut, ESC/POS passes through.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void printer_server_begin();
void printer_server_json(JsonObject o);
// queue-free direct print (web UI test page); false if busy / no printer
bool printer_print(const uint8_t* data, size_t len);
// one job from the pull server: waits for the printer like a 9100 job, plain text -> PC852 + cut;
// false + err ("offline", ...) if it could not be printed
bool printer_print_job(const uint8_t* data, size_t len, String& err);
