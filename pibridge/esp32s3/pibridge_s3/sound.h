// Announcement sounds on an I2S amplifier (MAX98357A) or DAC (PCM5102A). Tones are synthesised on
// the fly from the same note tables as pi/announce.py (also served to the /display page).
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void sound_begin();                 // starts the sound task (follows the config: sound, pins, volume)
bool sound_play(const char* type);  // queue a sound ("ok", "place", ...); false = unknown / sound off
void sound_stop();
bool sound_ready();                 // I2S amp initialised
void sound_json(JsonObject o);      // status
void sound_tables_json(JsonObject o);  // {type: [[f0, f1, seconds], ...]} for the browser
