// Status / readout screens for the SPI LCD, a port of pi/lcd_status.py (Czech text for the event
// staff). Data: the same JSON as GET /api/status. Button (BOOT by default): short press = next
// screen / close the card or announcement screen, hold 3 s = access point for 15 minutes.
// Announcements (notice.cpp: n. MÍSTO, DISQ, BĚŽ DO IT, ...) replace the card screen while active.
#include <ArduinoJson.h>

#include "config.h"
#include "lcd.h"
#include "led.h"
#include "net.h"
#include "notice.h"
#include "web.h"

static constexpr uint16_t BLACK = rgb565(0, 0, 0), WHITE = rgb565(255, 255, 255);
static constexpr uint16_t GRAY = rgb565(120, 120, 120), DIM = rgb565(170, 170, 170);
static constexpr uint16_t GREEN = rgb565(40, 200, 40), DARK_GREEN = rgb565(0, 120, 0);
static constexpr uint16_t ORANGE = rgb565(255, 160, 0), DARK_ORANGE = rgb565(200, 100, 0);
static constexpr uint16_t RED = rgb565(230, 30, 30), DARK_RED = rgb565(170, 0, 0);
static constexpr uint16_t BLUE = rgb565(30, 90, 200), HEADER = rgb565(30, 40, 70);
static constexpr uint16_t GOLD = rgb565(240, 190, 20), PURPLE = rgb565(110, 40, 160);
static constexpr uint32_t EVENT_MS = 6000, ALERT_MS = 15000, LONG_PRESS_MS = 3000;

enum class St { Ok, Warn, Err, Off };
static uint16_t st_color(St s) { return s == St::Ok ? GREEN : s == St::Warn ? ORANGE : s == St::Err ? RED : GRAY; }

static Canvas c;

static String fmt(const char* f, ...) {
  char buf[96];
  va_list ap;
  va_start(ap, f);
  vsnprintf(buf, sizeof buf, f, ap);
  va_end(ap);
  return buf;
}

// --- building blocks (same layout as the Pi) ------------------------------------------
static void header(const String& title) {
  c.fill(0, 0, c.w, 28, HEADER);
  c.text(6, 4, title.substring(0, 22).c_str(), font20, WHITE, HEADER);
  time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm tm;
    localtime_r(&now, &tm);
    char clock[8];
    strftime(clock, sizeof clock, "%H:%M", &tm);
    c.text(c.w - 6 - 5 * font20.w, 4, clock, font20, WHITE, HEADER);
  }
}

static void footer(uint32_t held_ms, bool ap_on) {
  int y = c.h - 18;
  c.fill(0, y, c.w, 18, BLACK);
  if (held_ms > 400) {
    float frac = min(held_ms / (float)LONG_PRESS_MS, 1.0f);
    c.fill(0, y + 2, (int)(c.w * frac), 14, BLUE);
    c.text(6, y + 1, frac < 1 ? "zapínám AP…" : "AP zapnuto", font16, WHITE, c.w * frac > 120 ? BLUE : BLACK);
  } else {
    c.text(4, y + 1, ap_on ? "AP 192.168.4.1 · BOOT další" : "BOOT další · držet 3 s: AP", font16, GRAY, BLACK);
  }
}

static void row(int y, St s, const char* label, const String& value) {
  c.dot(12, y + 10, 6, st_color(s));
  c.text(26, y, label, font20, DIM, BLACK);
  c.text(76, y, value.c_str(), font20, WHITE, BLACK);
}

static void big_screen(uint16_t bg, uint16_t fg, const char* big, const String& card, const String& l1, const String& l2) {
  c.fill(0, 0, c.w, c.h, bg);
  c.ctext(20, big, font32, fg, bg, 2);
  if (!card.isEmpty()) c.ctext(100, card.c_str(), font32, fg, bg);
  c.ctext(150, l1.c_str(), font20, fg, bg);
  c.ctext(180, l2.c_str(), font20, fg, bg);
}

// --- screens ---------------------------------------------------------------------------
static void status_screen(JsonDocument& d, uint32_t held) {
  c.fill(0, 0, c.w, c.h, BLACK);
  header(d["device"].as<String>());
  int y = 34, step = 26;

  JsonObject w = d["wifi"];
  if (w["connected"]) {
    String ssid = w["ssid"].as<String>();
    String ip = w["ip"].as<String>();
    ssid = ssid.substring(0, max(4, 24 - (int)ip.length() - 6));
    row(y, (int)w["rssi"] > -75 ? St::Ok : St::Warn, "WiFi", ssid + " " + String((int)w["rssi"]) + " " + ip);
  } else if (w["ap"]["on"]) {
    row(y, St::Warn, "WiFi", "AP " + w["ap"]["ssid"].as<String>() + " " + w["ap"]["ip"].as<String>());
  } else {
    row(y, St::Err, "WiFi", "odpojeno");
  }
  y += step;

  JsonObject g = d["wireguard"];
  String gs = g["state"] | "off";
  String addr = g["address"] | "";
  addr = addr.substring(0, addr.indexOf('/'));
  if (gs == "off") row(y, St::Off, "WG", "vypnuto");
  else if (gs == "up") row(y, St::Ok, "WG", addr);
  else if (gs == "invalid" || gs == "error") row(y, St::Err, "WG", addr + " bez spojení");
  else row(y, St::Warn, "WG", addr + " " + (gs == "connecting" ? "připojuji" : gs == "no wifi" ? "bez WiFi" : "čekám"));
  y += step;

  String mode = d["mode"] | "off";
  JsonObject u = d["uplink"];
  String us = u["state"] | "";
  int pending = u["pending"] | 0;
  String q = pending ? fmt(" fronta %d", pending) : "";
  if (mode == "raw") {
    JsonObject r = d["raw"];
    if (r["client"].is<const char*>()) row(y, St::Ok, "TCP", fmt("%u ", (unsigned)r["port"]) + r["client"].as<String>());
    else row(y, St::Warn, "TCP", fmt("%u čeká na MeOS", (unsigned)(r["port"] | 10001)));
  } else if (mode == "off") {
    row(y, St::Off, "Režim", "vypnuto (jen displej)");
  } else {
    const char* label = mode == "meos" ? "MeOS" : "Web";
    if (us == "connected" || us == "idle" || us == "sending") row(y, St::Ok, label, (mode == "meos" ? u["target"].as<String>() : String("OK")) + q);
    else if (us == "connecting") row(y, St::Warn, label, "připojuji" + q);
    else if (us == "no target") row(y, St::Warn, label, "není nastaven cíl");
    else if (us == "no wifi") row(y, St::Err, label, "bez WiFi" + q);
    else row(y, St::Err, label, "chyba" + q);
  }
  y += step;

  JsonObject se = d["serial"], st = d["station"];
  String ss = st["state"] | "";
  if (!se["present"]) row(y, St::Err, "SI", "převodník odpojen");
  else if (!se["ready"]) row(y, St::Err, "SI", "převodník chyba");
  else if (mode == "raw") row(y, St::Ok, "SI", se["chip"].as<String>() + fmt(" %u", (unsigned)se["baud"]));
  else if (ss == "ready") row(y, st["warning"].as<String>().isEmpty() ? St::Ok : St::Warn, "SI", fmt("připravena, kód %u", (unsigned)st["code"]));
  else if (ss == "listening")
    row(y, (int)(st["punches"] | 0) ? St::Ok : St::Warn, "SI",
        (int)(st["punches"] | 0) ? fmt("SRR/autosend, %u ražení", (unsigned)st["punches"]) : String("jen poslech (SRR?)"));
  else if (ss == "connecting") row(y, St::Warn, "SI", "připojuji");
  else if (ss == "loopback") row(y, St::Warn, "SI", "smyčka TX-RX, bez stanice");
  else row(y, St::Err, "SI", "stanice neodpovídá");
  y += step;

  JsonObject p = d["printer"];
  if (!p["present"]) row(y, St::Err, "Tisk", "odpojena");
  else if (p["error"]) row(y, St::Err, "Tisk", "chyba tiskárny");
  else if (p["online"].is<bool>() && !p["online"]) row(y, St::Err, "Tisk", "offline");
  else if (d["print_server"]["busy"]) row(y, St::Ok, "Tisk", "tisknu…");
  else if (p["paper_low"]) row(y, St::Warn, "Tisk", "dochází papír");
  else row(y, St::Ok, "Tisk", "připravena");
  y += step;

  int cards = 0;
  JsonObject last;
  for (JsonObject e : d["history"].as<JsonArray>())
    if (strcmp(e["type"] | "", "card") == 0) {
      if (!cards) last = e;
      cards++;
    }
  if (cards) {
    String t = last["time"] | "";
    row(y, strcmp(last["state"] | "", "sent") == 0 || mode == "off" ? St::Ok : St::Warn, "Čipy",
        fmt("%d× posl. %u ", cards, (unsigned)last["card"]) + t.substring(0, 5));
  } else {
    row(y, St::Off, "Čipy", mode == "raw" ? "čte MeOS přes TCP" : "zatím nic");
  }

  JsonObject b = d["battery"];                // 7th row, only with a battery pin set
  if ((int)(b["pin"] | -1) >= 0) {
    y += step;
    if (b["voltage"].is<float>()) {
      float v = b["voltage"];
      String t = fmt("%.1f V", v);
      int pct = b["percent"] | -1;
      if (pct >= 0) t += fmt("  %d %%", pct);
      row(y, pct < 0 || pct > 30 ? St::Ok : pct > 10 ? St::Warn : St::Err, "Bat", t);
    } else {
      row(y, St::Warn, "Bat", "nezkalibrováno");
    }
  }
}

static void readouts_screen(JsonDocument& d) {
  c.fill(0, 0, c.w, c.h, BLACK);
  header("Vyčtené čipy");
  JsonArray hist = d["history"];
  if (hist.size() == 0) c.ctext(100, "zatím nic", font20, GRAY, BLACK);
  int y = 34, n = 0;
  for (JsonObject e : hist) {
    if (n++ >= 8) break;
    String type = e["type"] | "", state = e["state"] | "";
    uint16_t color;
    String card = String((unsigned)e["card"]), what;
    if (type == "fail") color = RED, card = "—", what = "chyba čtení";
    else if (e["error"].is<const char*>()) color = ORANGE, what = "zadat ručně";
    else {
      if (type == "punch") card += "/" + String((unsigned)e["code"]);
      bool ok = state == "sent" || state == "local";
      color = ok ? GREEN : state == "rejected" || state == "dropped" ? RED : ORANGE;
      what = state == "sent" ? "OK" : state == "local" ? "přečteno" : state == "pending" ? "čeká" : "neodesláno";
    }
    String t = e["time"] | "--:--:--";
    c.text(6, y, fmt("%-8s %9s ", t.c_str(), card.c_str()).c_str(), font20, color, BLACK);
    c.text(6 + 19 * font20.w, y, what.c_str(), font20, color, BLACK);
    y += 22;
  }
}

// background of the card readout screen (also the LED colour)
static uint16_t event_bg(JsonObject e) {
  if (strcmp(e["type"] | "", "fail") == 0) return DARK_RED;
  if (e["error"].is<const char*>()) return DARK_ORANGE;
  return DARK_GREEN;
}

static void event_screen(JsonObject e, JsonDocument& d) {
  String mode = d["mode"] | "off", state = e["state"] | "", type = e["type"] | "";
  JsonObject u = d["uplink"];
  String where = mode == "meos" ? "do MeOS" : "na server";
  String sent;
  if (mode == "off" || state == "local") sent = "";
  else if (state == "sent") sent = "odesláno " + where;
  else if (state == "rejected") sent = "server odmítl";
  else if (state == "dropped") sent = "neodesláno (fronta plná)";
  else if (strcmp(u["state"] | "", "connected") == 0 || strcmp(u["state"] | "", "sending") == 0) sent = "odesílám…";
  else sent = fmt("čeká %s (fronta %d)", where.c_str(), (int)(u["pending"] | 0));
  String card = e["card"] ? String((unsigned)e["card"]) : "";
  if (type == "fail") big_screen(DARK_RED, WHITE, "ZNOVU", "", "čtení selhalo", "vlož čip znovu");
  else if (e["error"].is<const char*>()) big_screen(DARK_ORANGE, WHITE, "CHYBA", card, "méně než 2 ražení", "zadej ručně v MeOS");
  else if (type == "punch") big_screen(DARK_GREEN, WHITE, "OK", card, fmt("ražení %u ", (unsigned)e["code"]) + (e["punch_time"] | ""), sent);
  else if (e["punches"].is<int>())
    big_screen(DARK_GREEN, WHITE, "OK", card, "vyčteno · " + (e["kind"] | String("")) + fmt(" · %d ražení", (int)e["punches"]), sent);
  else big_screen(DARK_GREEN, WHITE, "OK", card, String("čip ") + (e["kind"] | ""), sent);
}

// background of the announcement screen (also the LED colour)
static uint16_t notice_bg(const String& type, bool blink) {
  if (type == "ok") return DARK_GREEN;
  if (type == "place") return GOLD;
  if (type == "disq") return DARK_RED;
  if (type == "rental") return blink ? RED : WHITE;
  if (type == "unknown") return PURPLE;
  return HEADER;
}

static void notice_screen(JsonObject a, bool blink) {
  String type = a["type"] | "", big = a["headline"] | "INFO";
  String card = a["card"].is<long long>() ? String((long long)a["card"]) : "";
  String name = a["name"] | "", t = a["time"] | "", sub = a["subline"] | "", text = a["text"] | "", club = a["club"] | "";
  String who = name + (!name.isEmpty() && !t.isEmpty() ? " " : "") + t;
  String l1 = who.isEmpty() ? sub : who;
  String l2 = !text.isEmpty() ? text : (!who.isEmpty() ? sub : club);
  uint16_t bg = notice_bg(type, blink), fg = WHITE;
  if (type == "place") fg = BLACK;
  else if (type == "rental") fg = blink ? WHITE : RED;
  else if (type == "unknown") l1 = "neznámý čip", l2 = who.isEmpty() ? text : who;
  big_screen(bg, fg, big.c_str(), card, l1, l2);
}

// --- task ---------------------------------------------------------------------------------
static void lcd_task(void*) {
  uint32_t gen = 0;
  bool active = false;
  int8_t button = -1;
  int screen = 0;
  uint32_t last_seq = 0, overlay_seq = 0, overlay_until = 0, last_render = 0, notice_id = 0;
  bool notice_on = false;
  bool have_seq = false;
  uint32_t down_since = 0;
  bool long_fired = false;
  for (;;) {
    if (gen != g_cfg_gen) {
      gen = g_cfg_gen;
      Config cfg = config_get();
      static String sig;
      String s = cfg.lcd + fmt(",%d,%d,%d,%d,%d,%d,%d", cfg.lcd_sck, cfg.lcd_mosi, cfg.lcd_cs, cfg.lcd_dc,
                               cfg.lcd_rst, cfg.lcd_bl, cfg.lcd_rotation);
      if (s != sig) {
        sig = s;
        int w = 0, h = 0;
        active = cfg.lcd != "none" && lcd_begin(cfg.lcd, cfg.lcd_sck, cfg.lcd_mosi, cfg.lcd_cs, cfg.lcd_dc, cfg.lcd_rst,
                                                cfg.lcd_bl, cfg.lcd_rotation, w, h) && c.begin(w, h);
        if (!active) lcd_end();
        else {
          big_screen(HEADER, WHITE, "pibridge", "", "startuji…", "");
          lcd_push(c);
        }
      }
      if (cfg.button_pin != button) {
        button = cfg.button_pin;
        if (button >= 0) pinMode(button, INPUT_PULLUP);
      }
    }
    // button: short = next screen / close overlay, hold = AP for 15 minutes
    bool action = false;
    uint32_t held = 0;
    if (button >= 0) {
      bool down = digitalRead(button) == LOW;
      if (down) {
        if (!down_since) down_since = millis();
        held = millis() - down_since;
        if (!long_fired && held >= LONG_PRESS_MS) {
          long_fired = true;
          net_force_ap(15 * 60 * 1000UL);
          log_i("lcd: button held - AP for 15 min");
        }
      } else if (down_since) {
        if (!long_fired && millis() - down_since > 30) {
          if (notice_on) notice_clear(), notice_on = false;
          else if (overlay_until) overlay_until = 0;
          else screen = (screen + 1) % 2;
          action = true;
        }
        down_since = 0;
        long_fired = false;
      }
    }
    // the screen logic runs without an LCD too: the RGB LED copies the screen colour
    if (action || held || millis() - last_render > 500) {
      last_render = millis();
      JsonDocument d;
      status_json(d);
      JsonArray hist = d["history"];
      uint32_t top = hist.size() ? (uint32_t)hist[0]["seq"] : 0;
      if (!have_seq || top < last_seq) {
        have_seq = true;
        last_seq = top;
      } else if (top > last_seq) {
        last_seq = top;
        JsonObject e = hist[0];
        bool alert = strcmp(e["type"] | "", "fail") == 0 || e["error"].is<const char*>();
        overlay_seq = top;
        overlay_until = millis() + (alert ? ALERT_MS : EVENT_MS);
      }
      if (overlay_until && (int32_t)(millis() - overlay_until) > 0) overlay_until = 0;
      // announcement: shown while active; a newer card readout takes over until the next one
      JsonObject an = d["announce"];
      uint32_t aid = an.isNull() ? 0 : (uint32_t)an["id"];
      if (aid && aid != notice_id) notice_on = true, overlay_until = 0;
      if (!aid) notice_on = false;
      notice_id = aid ? aid : notice_id;
      if (overlay_until) notice_on = false;
      JsonObject ev;
      if (overlay_until)
        for (JsonObject e : hist)
          if ((uint32_t)e["seq"] == overlay_seq) ev = e;
      bool blink = (millis() / 500) % 2;
      led_screen(notice_on ? notice_bg(an["type"] | "", blink) : !ev.isNull() ? event_bg(ev) : 0);
      if (!active) {
        vTaskDelay(pdMS_TO_TICKS(50));
        continue;
      }
      if (notice_on) notice_screen(an, blink);
      else if (!ev.isNull()) event_screen(ev, d);
      else if (screen == 1) readouts_screen(d);
      else status_screen(d, held);
      if (ev.isNull() && !notice_on) footer(held, d["wifi"]["ap"]["on"]);
      lcd_push(c);
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

void lcd_ui_begin() { xTaskCreate(lcd_task, "lcd", 8192, nullptr, 1, nullptr); }
