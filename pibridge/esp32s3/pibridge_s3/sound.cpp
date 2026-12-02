#include "sound.h"

#include <ESP_I2S.h>
#include <math.h>

#include "config.h"

struct Note {
  float f0, f1, dur;  // Hz (0 = rest), Hz at the end (slide), seconds
};
struct SoundDef {
  const char* type;
  const Note* notes;
  size_t n;
};

// keep in sync with SOUNDS in pi/announce.py
static const Note S_OK[] = {{880, 880, 0.10f}, {0, 0, 0.03f}, {1319, 1319, 0.18f}};
static const Note S_PLACE[] = {{523, 523, 0.12f}, {659, 659, 0.12f}, {784, 784, 0.12f}, {0, 0, 0.04f},
                               {1047, 1047, 0.18f}, {784, 784, 0.10f}, {1047, 1047, 0.45f}};
static const Note S_DISQ[] = {{392, 392, 0.30f}, {0, 0, 0.06f}, {370, 370, 0.30f}, {0, 0, 0.06f},
                              {349, 349, 0.30f}, {0, 0, 0.06f}, {330, 300, 0.80f}};
static const Note S_RENTAL[] = {{1200, 1200, 0.14f}, {800, 800, 0.14f}, {1200, 1200, 0.14f}, {800, 800, 0.14f},
                                {1200, 1200, 0.14f}, {800, 800, 0.14f}, {1200, 1200, 0.14f}, {800, 800, 0.14f}};
static const Note S_UNKNOWN[] = {{600, 900, 0.25f}, {900, 600, 0.25f}, {0, 0, 0.08f},  {600, 900, 0.25f},
                                 {900, 600, 0.25f}, {0, 0, 0.08f},     {1000, 1000, 0.10f}, {0, 0, 0.06f},
                                 {1000, 1000, 0.10f}};
static const Note S_TEXT[] = {{1047, 1047, 0.12f}, {1568, 1568, 0.35f}};
#define DEF(t, a) {t, a, sizeof(a) / sizeof(a[0])}
static const SoundDef SOUNDS[] = {DEF("ok", S_OK),         DEF("place", S_PLACE),     DEF("disq", S_DISQ),
                                  DEF("rental", S_RENTAL), DEF("unknown", S_UNKNOWN), DEF("text", S_TEXT)};

// start-up beeps (led.cpp), not announcement types: not in the browser tables
static const Note BEEP0[] = {{660, 660, 0.05f}};
static const Note BEEP1[] = {{880, 880, 0.05f}};
static const Note BEEP2[] = {{1109, 1109, 0.05f}};
static const Note BEEP3[] = {{1319, 1319, 0.05f}, {0, 0, 0.04f}, {1760, 1760, 0.07f}};
static const SoundDef BEEPS[] = {DEF("boot0", BEEP0), DEF("boot1", BEEP1), DEF("boot2", BEEP2), DEF("boot3", BEEP3)};

static constexpr uint32_t RATE = 22050;
static I2SClass i2s;
static QueueHandle_t queue;
static volatile bool stop_req = false;
static struct {
  bool on = false;
  String error;
  uint32_t played = 0;
  int8_t bclk = -1, ws = -1, dout = -1;
} st;

static const SoundDef* find(const char* type) {
  for (auto& s : SOUNDS)
    if (!strcmp(s.type, type)) return &s;
  for (auto& s : BEEPS)
    if (!strcmp(s.type, type)) return &s;
  return nullptr;
}

static void render(const SoundDef& s, float volume) {
  static int16_t buf[256];
  float amp = constrain(volume, 0.0f, 1.0f) * 32767 / 1.45f;
  float phase = 0;
  size_t k = 0;
  auto flush = [&]() {
    if (k) i2s.write((const uint8_t*)buf, k * 2);
    k = 0;
  };
  for (size_t ni = 0; ni < s.n && !stop_req; ni++) {
    const Note& nt = s.notes[ni];
    uint32_t n = nt.dur * RATE;
    uint32_t attack = min<uint32_t>(0.008f * RATE, n / 4), release = min<uint32_t>(0.03f * RATE, n / 3);
    for (uint32_t i = 0; i < n && !stop_req; i++) {
      int16_t v = 0;
      if (nt.f0 > 0) {
        float f = nt.f0 + (nt.f1 - nt.f0) * i / (float)(n > 1 ? n - 1 : 1);
        if (nt.f0 == 330 && nt.f1 == 300) f *= 1 + 0.02f * sinf(2 * PI * 6 * i / RATE);  // trombone wobble
        phase += 2 * PI * f / RATE;
        if (phase > 2 * PI * 64) phase -= 2 * PI * 64;
        float env = 1;
        if (attack && i < attack) env = i / (float)attack;
        if (release && n - i < release) env = min(env, (n - i) / (float)release);
        v = amp * env * (sinf(phase) + 0.3f * sinf(2 * phase) + 0.15f * sinf(3 * phase));
      }
      buf[k++] = v;
      if (k == 256) flush();
    }
  }
  flush();
  memset(buf, 0, sizeof buf);  // tail of silence so the amp does not cut the end
  for (int i = 0; i < 5; i++) i2s.write((const uint8_t*)buf, sizeof buf);
}

static void sound_task(void*) {
  uint32_t gen = 0;
  for (;;) {
    if (gen != g_cfg_gen) {
      gen = g_cfg_gen;
      Config c = config_get();
      bool want = c.sound == "i2s" && c.snd_bclk >= 0 && c.snd_ws >= 0 && c.snd_dout >= 0;
      if (st.on && (!want || c.snd_bclk != st.bclk || c.snd_ws != st.ws || c.snd_dout != st.dout)) {
        i2s.end();
        st.on = false;
      }
      if (want && !st.on) {
        i2s.setPins(c.snd_bclk, c.snd_ws, c.snd_dout);
        st.on = i2s.begin(I2S_MODE_STD, RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
        st.bclk = c.snd_bclk, st.ws = c.snd_ws, st.dout = c.snd_dout;
        st.error = st.on ? "" : "I2S init failed (pins?)";
        log_i("sound: I2S BCLK %d WS %d DOUT %d %s", c.snd_bclk, c.snd_ws, c.snd_dout, st.on ? "ok" : "FAILED");
      }
      if (!want) st.error = "";
    }
    const SoundDef* s = nullptr;
    if (xQueueReceive(queue, &s, pdMS_TO_TICKS(500)) == pdTRUE && s && st.on) {
      stop_req = false;
      render(*s, config_get().snd_volume / 100.0f);
      st.played++;
    }
  }
}

void sound_begin() {
  queue = xQueueCreate(1, sizeof(const SoundDef*));
  xTaskCreate(sound_task, "sound", 4096, nullptr, 4, nullptr);
}

bool sound_play(const char* type) {
  const SoundDef* s = find(type);
  if (!s || !st.on) return false;
  stop_req = true;  // a newer announcement cuts the running sound
  xQueueOverwrite(queue, &s);
  return true;
}

void sound_stop() { stop_req = true; }

bool sound_ready() { return st.on; }

void sound_json(JsonObject o) {
  Config c = config_get();
  o["enabled"] = c.sound == "i2s";
  o["device"] = c.sound == "i2s" ? String("I2S ") + c.snd_bclk + "/" + c.snd_ws + "/" + c.snd_dout : String("none");
  o["ready"] = st.on;
  o["played"] = st.played;
  o["error"] = st.error;
}

void sound_tables_json(JsonObject o) {
  for (auto& s : SOUNDS) {
    JsonArray a = o[s.type].to<JsonArray>();
    for (size_t i = 0; i < s.n; i++) {
      JsonArray n = a.add<JsonArray>();
      n.add(s.notes[i].f0);
      n.add(s.notes[i].f1);
      n.add(s.notes[i].dur);
    }
  }
}
