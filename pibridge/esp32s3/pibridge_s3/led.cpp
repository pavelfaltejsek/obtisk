#include "led.h"

#include "config.h"
#include "net.h"
#include "sound.h"
#include "wg_tunnel.h"

static constexpr uint32_t WHITE_MIN_MS = 800;     // white stays at least this long after power-on
static constexpr uint32_t GREEN_MS = 2000;        // "all up" green, then off
static constexpr uint32_t BOOT_MAX_MS = 120000;   // start-up beeps end here even without WireGuard

enum Phase : uint8_t { START, NO_WIFI, NO_WG, ALL_UP };
static const char* PHASE_NAMES[] = {"start", "no wifi", "wifi, no wireguard", "all up"};
static const uint32_t PHASE_RGB[] = {0xFFFFFF, 0xFF5A00, 0xFFC800, 0x00FF00};

static volatile uint16_t screen = 0;
static struct {
  Phase phase = START;
  bool boot_done = false;
  uint32_t rgb = 0;                 // colour shown (before brightness)
  int8_t pin = -1;
} st;

void led_screen(uint16_t rgb565) { screen = rgb565; }

// RGB565 -> RGB888 with the strongest channel at 255: the LCD's dark backgrounds
// (DARK_GREEN, DARK_RED) are full colours on the LED; brightness is set separately
static uint32_t from565(uint16_t c) {
  uint32_t r = (c >> 11) * 255 / 31, g = ((c >> 5) & 63) * 255 / 63, b = (c & 31) * 255 / 31;
  uint32_t m = max(r, max(g, b));
  if (!m) return 0;
  return (r * 255 / m) << 16 | (g * 255 / m) << 8 | (b * 255 / m);
}

static void write(int8_t pin, uint32_t rgb, uint8_t brightness) {
  // gamma 2: the low settings stay usable; 100 % = full current (~50 mA, the LED gets warm)
  uint32_t k = (uint32_t)brightness * brightness * 255 / 10000;
  rgbLedWrite(pin, ((rgb >> 16) & 255) * k / 255, ((rgb >> 8) & 255) * k / 255, (rgb & 255) * k / 255);
}

static void led_task(void*) {
  uint32_t gen = 0, start = millis(), green_until = 0, shown = 0xFFFFFFFF;
  uint8_t shown_bri = 0;
  Config c;
  // wait (max 2 s) for the I2S amp so the first beep is not lost
  while (!sound_ready() && millis() - start < 2000 && config_get().sound != "none") delay(50);
  Phase last = START;
  if (config_get().led_beep) sound_play("boot0");
  for (;;) {
    if (gen != g_cfg_gen) {
      gen = g_cfg_gen;
      Config n = config_get();
      if (n.led_pin != c.led_pin && c.led_pin >= 0) rgbLedWrite(c.led_pin, 0, 0, 0);   // old pin off
      c = n;
      shown = 0xFFFFFFFF;
    }
    bool wifi = net_connected();
    Phase p = !wifi ? NO_WIFI : (c.wg_enabled && !wg_up()) ? NO_WG : ALL_UP;
    if (!st.boot_done && millis() - start < WHITE_MIN_MS) p = START;
    if (p != last) {
      if (p == ALL_UP) green_until = millis() + GREEN_MS;
      if (!st.boot_done && c.led_beep) sound_play(p == NO_WIFI ? "boot1" : p == NO_WG ? "boot2" : "boot3");
      if (p == ALL_UP) st.boot_done = true;
      last = p;
    }
    if (!st.boot_done && millis() - start > BOOT_MAX_MS) st.boot_done = true;

    uint32_t rgb;
    uint16_t scr = screen;
    if (scr) rgb = from565(scr);                       // announcement / readout: like the LCD
    else if (p == ALL_UP) rgb = green_until && (int32_t)(millis() - green_until) < 0 ? PHASE_RGB[ALL_UP] : 0;
    else rgb = PHASE_RGB[p];                           // start, or Wi-Fi / WireGuard down
    st.phase = p;
    st.rgb = rgb;
    st.pin = c.led_pin;
    if (c.led_pin >= 0 && (rgb != shown || c.led_brightness != shown_bri)) {
      write(c.led_pin, rgb, c.led_brightness);
      shown = rgb;
      shown_bri = c.led_brightness;
    }
    delay(50);
  }
}

void led_begin() { xTaskCreate(led_task, "led", 3072, nullptr, 2, nullptr); }

void led_json(JsonObject o) {
  char b[8];
  snprintf(b, sizeof b, "#%06lx", (unsigned long)st.rgb);
  o["pin"] = st.pin;
  o["color"] = b;
  o["phase"] = PHASE_NAMES[st.phase];
  o["boot_done"] = st.boot_done;
}
