// On-board RGB LED (WS2812 "NeoPixel", DevKitC GPIO48 / v1.1 GPIO38), config led_pin / led_brightness.
// Start-up: white -> orange (no Wi-Fi) -> yellow (Wi-Fi, WireGuard not up) -> green (all up) -> off,
// each step with a short beep (config led_beep). Afterwards it copies the colour of the LCD screen
// (announcements, card readouts) and shows orange / yellow while Wi-Fi / WireGuard are down.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

void led_begin();
void led_screen(uint16_t rgb565);   // colour of the current LCD screen, 0 = status screen (no colour)
void led_json(JsonObject o);
