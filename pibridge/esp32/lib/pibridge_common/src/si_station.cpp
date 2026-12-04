#include "si_station.h"

#include <math.h>
#include <sys/time.h>

#include <iterator>

#include "events.h"
#include "punchlog.h"
#include "si_protocol.h"

static StationPort port;
static SemaphoreHandle_t mtx;
static volatile StationOut g_out = StationOut::Off;
static volatile uint16_t g_units = 10;
static volatile bool g_full = false;  // full readout in announce / off too
static std::function<void(const si::Card&)> card_cb;
static si::FrameParser parser;
static std::vector<si::Frame> backlog;
static uint32_t rx_bytes = 0;  // everything received, also noise that is no valid frame

static struct {
  char state[12] = "starting";   // starting | connecting | ready | listening | loopback | error | off
  String error;
  String warning;
  uint32_t baud = 0;
  String link;                   // last connect: what happened at each baud rate
  bool have_info = false;
  si::StationInfo info;
  uint32_t cards = 0;
  uint32_t punches = 0;          // autosend punches received (SRR dongle / control station)
  uint32_t duplicates = 0;       // the same punch again (radio repeats) - dropped
  float clock_offset = NAN;      // station clock - device clock [s], NAN = not checked
  bool clock_invalid = false;    // station returned a nonsense date (lost power without battery)
  uint32_t clock_set_ms = 0;     // when we last set the station clock
} st;

// command queue: web handler -> station task
enum class Op : uint8_t { None, SyncTime, Program, Baud };
static struct {
  Op op = Op::None;
  bool running = false, done = false;
  uint8_t mode_id = 0;
  uint16_t code = 0;
  String err, info;
} op;

static void set_state(const char* state, const String& err = "") {
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (strcmp(st.state, state) || st.error != err)
    log_i("station: %s %s", state, err.c_str());
  strlcpy(st.state, state, sizeof st.state);
  st.error = err;
  if (strcmp(state, "ready")) st.have_info = false;
  xSemaphoreGive(mtx);
}

bool station_ready() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  bool r = !strcmp(st.state, "ready");
  xSemaphoreGive(mtx);
  return r;
}

uint16_t station_code() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  uint16_t c = st.have_info ? st.info.code : 0;
  xSemaphoreGive(mtx);
  return c;
}

void station_json(JsonObject o) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  o["state"] = st.state;
  o["error"] = st.error;
  if (st.baud) o["baud"] = st.baud;
  if (!st.link.isEmpty()) o["link"] = st.link;
  o["cards"] = st.cards;
  o["punches"] = st.punches;
  if (st.duplicates) o["duplicates"] = st.duplicates;
  if (!strcmp(st.state, "listening")) o["warning"] = st.warning;
  if (st.have_info) {
    o["code"] = st.info.code;
    o["serial"] = st.info.serial;
    o["firmware"] = st.info.firmware;
    o["mode"] = si::mode_name(st.info.mode_id);
    o["mode_id"] = st.info.mode_id;
    o["extended"] = st.info.extended;
    o["autosend"] = st.info.autosend;
    o["handshake"] = st.info.handshake;
    o["warning"] = st.warning;
    if (!isnan(st.clock_offset)) o["clock_offset_s"] = roundf(st.clock_offset * 100) / 100;
    if (st.clock_invalid) o["clock_invalid"] = true;
    if (st.clock_set_ms) o["clock_set_ago_s"] = (millis() - st.clock_set_ms) / 1000;
  }
  xSemaphoreGive(mtx);
}

// --- serial I/O --------------------------------------------------------------
static void read_frames(uint32_t timeout_ms, std::vector<si::Frame>& out) {
  out.clear();
  if (!backlog.empty()) {
    out.swap(backlog);
    return;
  }
  uint8_t buf[256];
  int n = port.read(buf, sizeof buf, timeout_ms);
  while (n > 0) {
    rx_bytes += n;
    parser.feed(buf, n, out);
    n = port.read(buf, sizeof buf, 0);
  }
}

enum class Req { Ok, Timeout, Removed };

// keep_others: frames other than the reply go to the backlog (idle ping);
// during a readout they are dropped like in si_bridge.py
static Req request(uint8_t cmd, const uint8_t* data, size_t n, std::vector<uint8_t>& reply,
                   uint32_t timeout = 1500, bool keep_others = false) {
  auto f = si::frame(cmd, data, n);
  port.write(f.data(), f.size());
  uint32_t start = millis();
  std::vector<si::Frame> frames, others;
  while (millis() - start < timeout) {
    read_frames(100, frames);
    for (size_t i = 0; i < frames.size(); i++) {
      if (frames[i].cmd == cmd) {
        reply = std::move(frames[i].data);
        if (keep_others) backlog.insert(backlog.end(), std::make_move_iterator(others.begin()),
                                        std::make_move_iterator(others.end()));
        backlog.insert(backlog.end(), std::make_move_iterator(frames.begin() + i + 1),
                       std::make_move_iterator(frames.end()));
        return Req::Ok;
      }
      if (frames[i].cmd == si::CMD_CARD_REMOVED && !keep_others) return Req::Removed;
      if (keep_others) others.push_back(std::move(frames[i]));
    }
  }
  if (keep_others) backlog.insert(backlog.end(), std::make_move_iterator(others.begin()),
                                  std::make_move_iterator(others.end()));
  return Req::Timeout;
}

static void send_ack() {
  uint8_t a = si::ACK;
  port.write(&a, 1);
}

static void send_wakeup_frame(const std::vector<uint8_t>& f) {
  uint8_t w = si::WAKEUP;
  port.write(&w, 1);
  port.write(f.data(), f.size());
}

// --- protocol ----------------------------------------------------------------
enum class Hs { Ok, NoAnswer, Loopback, Fail };

static Hs handshake(si::StationInfo& info, String& err) {
  uint8_t ms = 0x4D;
  send_wakeup_frame(si::frame(si::CMD_SET_MS, &ms, 1));
  uint32_t start = millis();
  std::vector<si::Frame> frames;
  while (millis() - start < 2000) {
    read_frames(200, frames);
    for (auto& fr : frames) {
      if (fr.cmd != si::CMD_SET_MS) continue;
      // a station answers CN1 CN0 4D; our own frame echoed back has just 4D
      if (fr.data.size() == 1) {
        err = "TX looped back to RX - converter wiring OK, no station";
        return Hs::Loopback;
      }
      std::vector<uint8_t> reply;
      uint8_t q[2] = {0x00, 0x80};
      if (request(si::CMD_GET_SYS, q, 2, reply) != Req::Ok) {
        err = "no reply to system data request";
        return Hs::Fail;
      }
      if (!si::parse_system_data(reply, info)) {
        err = "short system data";
        return Hs::Fail;
      }
      return Hs::Ok;
    }
  }
  err = "station does not answer (wiring, baud rate, extended protocol?)";
  return Hs::NoAnswer;
}

static bool read_blocks(uint8_t cmd, const std::vector<uint8_t>& blocks, std::vector<uint8_t>& out, Req& r) {
  for (uint8_t blk : blocks) {
    std::vector<uint8_t> reply;
    r = request(cmd, &blk, 1, reply);
    if (r != Req::Ok) return false;
    if (reply.size() < 3 + 128) {
      r = Req::Timeout;
      return false;
    }
    out.insert(out.end(), reply.begin() + 3, reply.begin() + 3 + 128);  // CN1 CN0 BN + 128 bytes
  }
  return true;
}

static bool read_card(uint8_t cmd, si::Card& card, String& err) {
  Req r = Req::Ok;
  std::vector<uint8_t> data;
  bool ok;
  if (cmd == si::CMD_SI5_DETECTED) {
    std::vector<uint8_t> reply;
    r = request(si::CMD_READ_SI5, nullptr, 0, reply);
    ok = r == Req::Ok && reply.size() >= 2 + 128 && si::parse_si5(reply.data() + 2, 128, card);
  } else if (cmd == si::CMD_SI6_DETECTED) {
    ok = true;
    for (uint8_t blk : si::SI6_BLOCKS) {
      size_t before = data.size();
      if (!read_blocks(si::CMD_READ_SI6, {blk}, data, r)) {
        ok = false;
        break;
      }
      const uint8_t* c = data.data() + before;
      if (c[124] == 0xEE && c[125] == 0xEE && c[126] == 0xEE && c[127] == 0xEE) break;
    }
    ok = ok && si::parse_si6(data.data(), data.size(), card);
  } else {
    std::vector<uint8_t> blocks;
    ok = read_blocks(si::CMD_READ_SI9, {0}, data, r);
    if (ok) {
      si::si9_blocks(data.data(), blocks);
      blocks.erase(blocks.begin());
      ok = read_blocks(si::CMD_READ_SI9, blocks, data, r) && si::parse_si9(data.data(), data.size(), card);
    }
  }
  if (!ok)
    err = r == Req::Removed ? "card removed too early - insert again"
                            : (r == Req::Timeout ? "readout timeout - insert again" : "unknown card data - insert again");
  return ok;
}

// --- clock / settings ---------------------------------------------------------
static bool local_now(timeval& tv, struct tm& tm) {
  gettimeofday(&tv, nullptr);
  if (tv.tv_sec < 1700000000) return false;  // no NTP yet
  localtime_r(&tv.tv_sec, &tm);
  return true;
}

static uint32_t serial_baud() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  uint32_t b = st.baud ? st.baud : 38400;
  xSemaphoreGive(mtx);
  return b;
}

// reads the station clock; false if it did not answer
static bool check_clock() {
  std::vector<uint8_t> reply;
  if (request(si::CMD_GET_TIME, nullptr, 0, reply, 1500, true) != Req::Ok) return false;
  timeval tv;
  struct tm now_tm, stm;
  uint8_t tss;
  bool sys = local_now(tv, now_tm);
  bool valid = si::parse_time(reply, stm, tss);
  float off = NAN;
  if (sys && valid) {
    // the reply (9 data + 6 framing bytes) took a while on the wire
    double now = tv.tv_sec + tv.tv_usec / 1e6 - 15 * 10.0 / serial_baud();
    off = (double)mktime(&stm) + tss / 256.0 - now;
    if (fabsf(off) > 400 * 86400.0f) valid = false;  // a "valid" date from another year = garbage
  }
  xSemaphoreTake(mtx, portMAX_DELAY);
  st.clock_invalid = !valid;
  st.clock_offset = valid ? off : NAN;
  xSemaphoreGive(mtx);
  return true;
}

static String sync_time(String& info) {
  timeval tv;
  struct tm tm;
  if (!local_now(tv, tm)) return "device time not synced yet (no NTP)";
  // aim at the moment the frame (7 data + 6 framing bytes) has arrived
  int64_t us = (int64_t)tv.tv_sec * 1000000 + tv.tv_usec + 13 * 10 * 1000000LL / serial_baud();
  time_t t = us / 1000000;
  localtime_r(&t, &tm);
  uint8_t d[7];
  si::time_payload(tm, us % 1000000, d);
  std::vector<uint8_t> reply;
  if (request(si::CMD_SET_TIME, d, sizeof d, reply, 1500, true) != Req::Ok) return "station did not confirm the time";
  xSemaphoreTake(mtx, portMAX_DELAY);
  st.clock_set_ms = millis();
  xSemaphoreGive(mtx);
  char buf[32];
  strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tm);
  info = String("station clock set to ") + buf;
  if (check_clock()) {
    xSemaphoreTake(mtx, portMAX_DELAY);
    float off = st.clock_offset;
    xSemaphoreGive(mtx);
    if (!isnan(off)) info += ", offset " + String(off, 2) + " s";
  }
  log_i("%s", info.c_str());
  return "";
}

static String program(uint8_t mode_id, uint16_t code, String& info) {
  std::vector<uint8_t> reply;
  uint8_t q[2] = {0x00, 0x80};
  if (request(si::CMD_GET_SYS, q, 2, reply, 1500, true) != Req::Ok || reply.size() < 3 + 0x75)
    return "cannot read the station settings";
  const uint8_t* mem = reply.data() + 3;
  uint8_t proto = mem[si::SYS_PROTO] | 0x01;           // extended protocol
  if ((mode_id & 0x0F) == si::MODE_READOUT)
    proto = (proto & ~0x02) | 0x04;                    // autosend off, handshake on
  else
    proto |= 0x02;                                     // autosend: punches are forwarded here
  uint8_t d[5] = {si::SYS_MODE, mode_id, (uint8_t)(code & 0xFF),
                  (uint8_t)((mem[si::SYS_FEEDBACK] & 0x3F) | ((code >> 8) & 0x03) << 6), proto};
  if (request(si::CMD_SET_SYS, d, sizeof d, reply, 1500, true) != Req::Ok)
    return "station did not confirm the new settings";
  info = String("station set to ") + si::mode_name(mode_id) + " " + code;
  log_i("%s", info.c_str());
  return "";
}

static String run_op(Op o, uint8_t mode_id, uint16_t code, String& info) {
  xSemaphoreTake(mtx, portMAX_DELAY);
  if (strcmp(st.state, "ready")) {
    String e = String("station not ready (") + st.state + ")";
    xSemaphoreGive(mtx);
    return e;
  }
  if (op.op != Op::None) {
    xSemaphoreGive(mtx);
    return "another station command is running";
  }
  op.op = o;
  op.running = op.done = false;
  op.mode_id = mode_id;
  op.code = code;
  xSemaphoreGive(mtx);
  uint32_t start = millis();
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(50));
    xSemaphoreTake(mtx, portMAX_DELAY);
    if (op.done) {
      String e = op.err;
      info = op.info;
      op.op = Op::None;
      op.done = false;
      xSemaphoreGive(mtx);
      return e;
    }
    if (!op.running && millis() - start > 5000) {  // the task did not pick it up (reconnecting)
      op.op = Op::None;
      xSemaphoreGive(mtx);
      return "station busy - try again";
    }
    xSemaphoreGive(mtx);
  }
}

String station_mode_id(const char* name, bool beacon, uint8_t& id) {
  static const struct {
    const char* name;
    uint8_t id;
    bool beacon;
  } modes[] = {{"readout", si::MODE_READOUT, true}, {"control", si::MODE_CONTROL, true},
               {"start", si::MODE_START, true},     {"finish", si::MODE_FINISH, true},
               {"clear", si::MODE_CLEAR, false},    {"check", si::MODE_CHECK, false}};
  for (auto& m : modes) {
    if (strcmp(name, m.name)) continue;
    if (beacon && !m.beacon) return "beacon is only available for readout, control, start and finish";
    id = m.id + (beacon ? si::MODE_BEACON_OFFSET : 0);
    return "";
  }
  return "mode: readout | control | start | finish | clear | check";
}

String station_sync_time(String& info) { return run_op(Op::SyncTime, 0, 0, info); }
String station_program(uint8_t mode_id, uint16_t code, String& info) { return run_op(Op::Program, mode_id, code, info); }
String station_set_baud(uint32_t baud, String& info) {
  if (baud != 38400 && baud != 4800) return "baud: 38400 or 4800";
  return run_op(Op::Baud, 0, baud == 38400 ? 1 : 0, info);
}

static int32_t now_units(bool& synced) {
  time_t now = time(nullptr);
  synced = now > 1700000000;
  struct tm tm;
  localtime_r(&now, &tm);
  return (tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec) * si::UNITS;
}

static uint8_t station_mode_now() {
  xSemaphoreTake(mtx, portMAX_DELAY);
  uint8_t m = st.have_info ? st.info.mode_id : 0;
  xSemaphoreGive(mtx);
  return m;
}

// SRR radio punches can arrive more than once; the same card + code + time within 10 min is a repeat
static bool duplicate_punch(const si::PunchRecord& p) {
  static struct {
    uint32_t card;
    int32_t time;
    uint16_t code;
    uint32_t ms;
  } seen[64];
  static size_t next = 0;
  uint32_t now = millis();
  for (auto& s : seen)
    if (s.ms && s.card == p.card && s.code == p.code && s.time == p.time && now - s.ms < 600000) return true;
  seen[next] = {p.card, p.time, p.code, now ? now : 1};
  next = (next + 1) % 64;
  return false;
}

static void handle(uint8_t cmd, const std::vector<uint8_t>& payload) {
  StationOut mode = g_out;
  uint16_t station = station_code();
  if (cmd == si::CMD_PUNCH) {
    si::PunchRecord p;
    if (!si::parse_punch(payload.data(), payload.size(), p)) return;
    bool dup = duplicate_punch(p);
    xSemaphoreTake(mtx, portMAX_DELAY);
    st.punches++;
    if (dup) st.duplicates++;
    xSemaphoreGive(mtx);
    if (dup) {
      log_i("punch: card %u at %u repeated - dropped", p.card, p.code);
      return;
    }
    Event e;
    e.type = EvType::Punch;
    e.card = p.card;
    e.code = p.code;
    e.station = station;
    e.punch_time = si::fmt_time(p.time);
    if (mode == StationOut::Meos) e.record = si::meos_punch(p.code, p.card, p.time, g_units);
    log_i("punch: card %u at %u, %s", p.card, p.code, e.punch_time.c_str());
    punchlog_add(p.code, p.card, p.time, station_mode_now());  // for MeOS remote input (ROC / MIP)
    events_push(std::move(e), mode != StationOut::Off);
    return;
  }
  if (cmd != si::CMD_SI5_DETECTED && cmd != si::CMD_SI6_DETECTED && cmd != si::CMD_SI9_DETECTED) return;
  xSemaphoreTake(mtx, portMAX_DELAY);
  st.cards++;
  xSemaphoreGive(mtx);

  if (mode != StationOut::Meos && !g_full) {  // announce / off: the number is enough, no readout
    Event e;
    e.type = EvType::Card;
    e.card = si::detected_card_number(cmd, payload.data(), payload.size());
    e.kind = si::detected_kind(cmd);
    e.station = station;
    send_ack();  // station beeps
    log_i("card %u (%s) detected", (unsigned)e.card, e.kind.c_str());
    bool deliver = mode == StationOut::Announce && e.card;
    events_push(std::move(e), deliver);
    return;
  }

  si::Card card;
  String err;
  if (!read_card(cmd, card, err)) {
    log_w("readout failed: %s", err.c_str());
    Event e;
    e.type = EvType::Fail;
    e.card = si::detected_card_number(cmd, payload.data(), payload.size());
    e.station = station;
    e.error = err;
    events_push(std::move(e), false);
    return;
  }
  send_ack();  // station beeps: read OK
  bool synced;
  int32_t now = now_units(synced);
  if (synced) card.resolve_half_day(now);
  Event e;
  e.type = EvType::Card;
  e.card = card.number;
  e.kind = card.kind;
  e.station = station;
  e.punches = card.punches.size();
  e.start = si::fmt_time(card.start);
  e.finish = si::fmt_time(card.finish);
  bool deliver = mode == StationOut::Announce && card.number;
  if (mode == StationOut::Meos) {
    deliver = si::meos_card(card, g_units, e.record);
    if (!deliver) e.error = "fewer than 2 punches - MeOS TCP input cannot take it";
  }
  log_i("card %u (%s): %u punches, start %s, finish %s", card.number, card.kind, e.punches, e.start.c_str(),
        e.finish.c_str());
  events_push(std::move(e), deliver);
  if (card_cb) card_cb(card);
}

void station_simulate(uint32_t card_no, uint16_t punch_code) {
  StationOut mode = g_out;
  Event e;
  e.sim = true;
  e.card = card_no;
  e.station = station_code();
  bool synced;
  int32_t now = now_units(synced);
  if (punch_code) {
    e.type = EvType::Punch;
    e.code = punch_code;
    e.punch_time = si::fmt_time(now);
    if (mode == StationOut::Meos) e.record = si::meos_punch(punch_code, card_no, now, g_units);
    if (synced) punchlog_add(punch_code, card_no, now, station_mode_now());
    events_push(std::move(e), mode != StationOut::Off);
    return;
  }
  e.type = EvType::Card;
  e.kind = "SI10/11/SIAC";
  si::Card c;
  if (mode == StationOut::Meos || g_full) {  // a short course: start 30 min ago, three controls, finish now
    c.number = card_no;
    c.kind = "SI10/11/SIAC";
    c.start = std::max<int32_t>(0, now - 30 * 60 * si::UNITS);
    c.finish = now;
    for (int i = 0; i < 3; i++) c.punches.push_back({(uint16_t)(31 + i), c.start + (i + 1) * 7 * 60 * si::UNITS + i * 437});
    e.punches = c.punches.size();
    e.start = si::fmt_time(c.start);
    e.finish = si::fmt_time(c.finish);
    if (mode == StationOut::Meos) si::meos_card(c, g_units, e.record);
  }
  events_push(std::move(e), mode != StationOut::Off);
  if (c.number && card_cb) card_cb(c);
}

void station_on_card(std::function<void(const si::Card&)> cb) { card_cb = cb; }

// --- task --------------------------------------------------------------------
static void station_task(void*) {
  uint32_t baud_cfg = 0, seen_gen = 0, port_key = 0;
  bool first = true, enabled = false, no_battery = false;
  String disabled_reason;
  int tries38 = 3;
  std::vector<si::Frame> frames;

  auto config_changed = [&]() -> bool {  // true if the port / serial settings changed -> reconnect
    uint32_t g = port.gen();
    if (!first && g == seen_gen) return false;
    seen_gen = g;
    StationSettings s = port.settings();
    no_battery = s.no_battery;
    tries38 = s.baud_tries;
    g_out = s.out;
    g_units = s.units;
    g_full = s.full_readout;
    uint32_t key = port.key();
    bool ch = first || key != port_key || s.baud != baud_cfg || s.enabled != enabled;
    first = false;
    port_key = key;
    baud_cfg = s.baud;
    enabled = s.enabled;
    disabled_reason = s.disabled_reason;
    return ch;
  };
  auto open_at = [&](uint32_t b) {
    port.open(b);
    parser.reset();
    backlog.clear();
  };
  auto wait = [&](uint32_t ms) {  // sleep, but wake up early on a change
    for (uint32_t t = 0; t < ms; t += 100) {
      if (seen_gen != port.gen()) return;
      vTaskDelay(pdMS_TO_TICKS(100));
    }
  };

  for (;;) {
    config_changed();
    String why;
    if (!enabled) {
      if (port.close) port.close();
      set_state("off", disabled_reason);
      wait(1000);
      continue;
    }
    if (!port.ready(why)) {
      set_state("off", why);
      wait(1000);
      continue;
    }
    uint32_t bauds[2] = {baud_cfg ? baud_cfg : 38400, 4800};
    int nb = baud_cfg ? 1 : 2;
    si::StationInfo info;
    String err;
    Hs hs = Hs::NoAnswer;
    uint32_t baud = 0;
    String link;
    for (int i = 0; i < nb; i++) {
      open_at(bauds[i]);
      set_state("connecting");
      int tries = bauds[i] == 38400 ? tries38 : 2;
      uint32_t rx0 = rx_bytes;
      int t = 0;
      for (; t < tries; t++) {
        hs = handshake(info, err);
        if (hs == Hs::Ok || hs == Hs::Loopback) break;
        vTaskDelay(pdMS_TO_TICKS(200));
      }
      uint32_t noise = rx_bytes - rx0;
      if (hs == Hs::Ok || hs == Hs::Loopback) {
        baud = bauds[i];
        link += String(baud) + ": OK" + (t ? " on try " + String(t + 1) : "");
        break;
      }
      link += String(bauds[i]) + ": no answer x" + tries + (noise ? " (" + String(noise) + " B noise)" : "") + "; ";
    }
    if (link.endsWith("; ")) link.remove(link.length() - 2);
    log_i("station link: %s", link.c_str());
    xSemaphoreTake(mtx, portMAX_DELAY);
    st.link = link;
    xSemaphoreGive(mtx);
    if (hs == Hs::Loopback) {
      xSemaphoreTake(mtx, portMAX_DELAY);
      st.baud = baud;
      xSemaphoreGive(mtx);
      set_state("loopback", err);
      wait(3000);
      continue;
    }
    if (hs != Hs::Ok) {
      // No handshake (SRR dongle that does not answer, station in a mode without replies): keep the
      // port open and take any autosend punch that arrives. The handshake is retried while it is quiet.
      uint32_t lbaud = baud_cfg ? baud_cfg : 38400;
      open_at(lbaud);
      xSemaphoreTake(mtx, portMAX_DELAY);
      st.baud = lbaud;
      st.warning = err + " - listening for autosend / SRR punches only";
      xSemaphoreGive(mtx);
      set_state("listening", err);
      uint32_t last_rx = millis(), since = millis();
      bool retry = false;
      for (;;) {
        if (config_changed()) break;
        read_frames(500, frames);
        if (!frames.empty()) last_rx = millis();
        for (auto& fr : frames) handle(fr.cmd, fr.data);
        if (millis() - since > 30000 && millis() - last_rx > 5000) {  // quiet: try a real handshake again
          si::StationInfo i2;
          String e2;
          if (handshake(i2, e2) == Hs::Ok) {
            retry = true;
            break;
          }
          since = millis();
        }
      }
      if (retry) log_i("station answers now - reconnecting");
      continue;
    }

    String warn;
    if (!info.extended) warn += "extended protocol is off; ";
    bool readout = (info.mode_id & 0x0F) == si::MODE_READOUT;
    if (readout && info.autosend) warn += "readout station with AUTOSEND - switch autosend off; ";
    if (readout && !info.handshake) warn += "handshake is off; ";
    if (!readout && !info.autosend) warn += "autosend is off - punches are not forwarded; ";
    if (warn.endsWith("; ")) warn.remove(warn.length() - 2);
    xSemaphoreTake(mtx, portMAX_DELAY);
    st.info = info;
    st.baud = baud;
    st.warning = warn;
    st.clock_offset = NAN;
    st.clock_invalid = false;
    st.clock_set_ms = 0;
    xSemaphoreGive(mtx);
    set_state("ready");
    xSemaphoreTake(mtx, portMAX_DELAY);
    st.have_info = true;
    xSemaphoreGive(mtx);
    log_i("station %u ready: %s, %u baud, extended=%d handshake=%d autosend=%d", info.code,
          si::mode_name(info.mode_id), baud, info.extended, info.handshake, info.autosend);

    uint32_t last_rx = millis();
    bool clock_done = false;      // set after this (re)connect - a station without battery lost it
    uint32_t clock_check_at = 0;  // next station clock check, 0 = as soon as NTP is there
    uint32_t clock_retry_at = 0;
    for (;;) {
      if (config_changed()) break;
      read_frames(500, frames);
      if (!frames.empty()) last_rx = millis();
      for (auto& fr : frames) handle(fr.cmd, fr.data);

      // clock: set it when the station has no battery, otherwise just watch the offset
      if (time(nullptr) > 1700000000) {
        if (no_battery && !clock_done && (int32_t)(millis() - clock_retry_at) >= 0) {
          String info, err = sync_time(info);
          if (err.isEmpty()) {
            clock_done = true;
            clock_check_at = millis() + 600000;
          } else {
            log_w("station clock: %s", err.c_str());
            clock_retry_at = millis() + 10000;
          }
        } else if (!clock_check_at || (int32_t)(millis() - clock_check_at) >= 0) {
          check_clock();
          clock_check_at = millis() + 600000;
        }
      }

      // commands from the web UI
      Op o = Op::None;
      uint8_t mode_id = 0;
      uint16_t code = 0;
      xSemaphoreTake(mtx, portMAX_DELAY);
      if (op.op != Op::None && !op.running && !op.done) {
        o = op.op;
        mode_id = op.mode_id;
        code = op.code;
        op.running = true;
      }
      xSemaphoreGive(mtx);
      // switch the station's own serial speed; if the line cannot carry the new rate, ask it to go back
      auto change_baud = [&](uint32_t target, String& info) -> String {
        if (target == baud) {
          info = "station already runs at " + String(baud) + " baud";
          return "";
        }
        uint8_t v = target == 38400 ? 1 : 0, back = baud == 38400 ? 1 : 0;
        std::vector<uint8_t> reply;
        request(si::CMD_SET_BAUD, &v, 1, reply, 1500, true);  // the reply may already come at the new rate
        vTaskDelay(pdMS_TO_TICKS(100));
        open_at(target);
        si::StationInfo i2;
        String e;
        for (int t = 0; t < 3; t++)
          if (handshake(i2, e) == Hs::Ok) {
            info = "station switched to " + String(target) + " baud";
            if (baud_cfg && baud_cfg != target && port.save_baud) port.save_baud(target);
            return "";
          }
        for (int t = 0; t < 3; t++) {  // TX may work even when the reply does not get through
          send_wakeup_frame(si::frame(si::CMD_SET_BAUD, &back, 1));
          vTaskDelay(pdMS_TO_TICKS(300));
        }
        open_at(baud);
        for (int t = 0; t < 3; t++)
          if (handshake(i2, e) == Hs::Ok)
            return "no answer at " + String(target) + " baud (line too weak?) - station switched back to " +
                   String(baud);
        return "no answer at " + String(target) + " nor " + String(baud) + " baud - set baud to auto and check wiring";
      };
      if (o != Op::None) {
        String info, err = o == Op::SyncTime ? sync_time(info)
                           : o == Op::Baud   ? change_baud(code ? 38400 : 4800, info)
                                             : program(mode_id, code, info);
        if (o == Op::SyncTime && err.isEmpty()) clock_done = true;
        xSemaphoreTake(mtx, portMAX_DELAY);
        op.err = err;
        op.info = info;
        op.running = false;
        op.done = true;
        xSemaphoreGive(mtx);
        last_rx = millis();
        if ((o == Op::Program && err.isEmpty()) || o == Op::Baud) break;  // reconnect: new mode / code / speed
      }
      if (millis() - last_rx > 30000) {  // idle: make sure the station is still there
        std::vector<uint8_t> reply;
        uint8_t q[2] = {0x00, 0x80};
        if (request(si::CMD_GET_SYS, q, 2, reply, 1500, true) != Req::Ok) {
          set_state("error", "station stopped answering");
          break;
        }
        last_rx = millis();
      }
    }
  }
}

void station_begin(const StationPort& p) {
  punchlog_begin();
  port = p;
  mtx = xSemaphoreCreateMutex();
  xTaskCreate(station_task, "station", 8192, nullptr, 5, nullptr);
}
