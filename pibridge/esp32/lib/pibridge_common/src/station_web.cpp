#include "station_web.h"

#include <ArduinoJson.h>

#include "punchlog.h"
#include "si_station.h"

static WebServer* srv;
static std::function<bool()> auth_fn;
static std::function<String()> admin_pass_fn;

static void send_json(JsonDocument& d, int code = 200) {
  String s;
  serializeJson(d, s);
  srv->sendHeader("Cache-Control", "no-store");
  srv->send(code, "application/json", s);
}

static void send_result(const String& err, const String& info, int err_code = 409) {
  JsonDocument d;
  if (!err.isEmpty()) {
    d["error"] = err;
    return send_json(d, err_code);
  }
  d["ok"] = true;
  d["info"] = info;
  send_json(d);
}

static bool body(JsonDocument& in) {
  if (!deserializeJson(in, srv->arg("plain"))) return true;
  send_result("invalid JSON", "", 400);
  return false;
}

static void api_time() {
  if (!auth_fn()) return;
  String info, err = station_sync_time(info);
  send_result(err, info);
}

static void api_program() {
  if (!auth_fn()) return;
  JsonDocument in;
  if (!body(in)) return;
  int code = in["code"] | 0;
  if (code < 1 || code > 511) return send_result("code: 1-511", "", 400);
  uint8_t mode_id;
  String err = station_mode_id(in["mode"] | "", in["beacon"] | false, mode_id);
  if (!err.isEmpty()) return send_result(err, "", 400);
  String info;
  err = station_program(mode_id, code, info);
  send_result(err, info);
}

static void api_baud() {
  if (!auth_fn()) return;
  JsonDocument in;
  if (!body(in)) return;
  String info, err = station_set_baud(in["baud"] | 0, info);
  send_result(err, info);
}

// MeOS polls these; no basic auth (MeOS cannot send it)
static void roc() {
  String b = punchlog_roc(strtoul(srv->arg("lastId").c_str(), nullptr, 10), srv->arg("date"), srv->arg("time"),
                          srv->client().remoteIP().toString());
  srv->sendHeader("Cache-Control", "no-store");
  srv->send(200, "text/plain; charset=utf-8", b);
}

static void mip() {
  // MeOS sends competition / lastid / pwd as HTTP headers (query args accepted too for testing)
  auto get = [](const char* k) { return srv->hasHeader(k) ? srv->header(k) : srv->arg(k); };
  String pw = admin_pass_fn();
  if (!pw.isEmpty() && get("pwd") != pw) {
    srv->send(403, "text/plain", "wrong password\n");
    return;
  }
  String b = punchlog_mip(strtoul(get("lastid").c_str(), nullptr, 10), srv->client().remoteIP().toString());
  srv->sendHeader("Cache-Control", "no-store");
  srv->send(200, "text/xml; charset=utf-8", b);
}

static const char STATION_JS[] PROGMEM = R"JS((() => {
const box = document.getElementById('station-ui');
if (!box) return;
box.innerHTML = `
<h2>SI station</h2>
<div class="meta">Writes the operating mode and code into the connected station. Readout = autosend off +
  handshake on; all other modes = autosend on, so punches are forwarded by this bridge.</div>
<div class="row"><label>Mode <select id="st_mode">
    <option value="readout">readout</option><option value="control">control</option>
    <option value="start">start</option><option value="finish">finish</option>
    <option value="clear">clear</option><option value="check">check</option></select></label>
  <label>code <input type="number" id="st_code" class="num" min="1" max="511"></label>
  <label><input type="checkbox" id="st_beacon"> beacon (SIAC Air+)</label></div>
<div class="row"><button onclick="stProgram()">Program station</button><span class="msg" id="m-stp"></span></div>
<div class="row"><span>Serial link: <b id="st_link">-</b></span></div>
<div class="row"><span>Station speed:</span><button onclick="stBaud(38400)">Switch station to 38400</button>
  <button onclick="stBaud(4800)">Switch station to 4800</button><span class="msg" id="m-stb"></span></div>
<div class="row"><label>auto baud: tries at 38400 before 4800
  <input type="number" id="baud_tries" class="num" min="1" max="10" onchange="save({baud_tries: +this.value}, 'm-stb')"></label></div>
<div class="row"><span>Station clock: <b id="st_clock">-</b></span></div>
<div class="row"><button onclick="stTime()">Set station clock now</button><span class="msg" id="m-stt"></span></div>
<div class="row"><label><input type="checkbox" id="st_no_battery" onchange="save({st_no_battery: this.checked}, 'm-stt')">
  station has no backup battery - set its clock automatically after every power-up (once NTP time is known)</label></div>

<h2>MeOS remote input (ROC / MIP)</h2>
<div class="meta">Punches from control / start / finish / clear / check stations and SRR dongles (autosend) are
  kept here and MeOS fetches them itself: Services &rarr; Remote input, URL below. MIP marks start / finish /
  check punches; ROC sends only the code (MeOS maps it). Works over WireGuard too. The last 3000 punches are
  kept in RAM; after a reboot unfetched punches are gone (the station still has them in its backup memory).</div>
<div class="grid small" id="ri_urls"></div>
<div class="row small" id="ri_state">-</div>`;

let filled = false;
const beaconCheck = () => {
  const ok = !['clear', 'check'].includes($('st_mode').value);
  $('st_beacon').disabled = !ok; if (!ok) $('st_beacon').checked = false;
};
document.getElementById('st_mode').onchange = beaconCheck;
window.stProgram = async () => {
  const b = {mode: $('st_mode').value, code: +$('st_code').value, beacon: $('st_beacon').checked};
  if (!confirm(`Program the station as ${b.beacon ? 'beacon ' : ''}${b.mode} ${b.code}?`)) return;
  msg('m-stp', 'writing...');
  try { const r = await post('/api/station/program', b); msg('m-stp', r.info); filled = false; }
  catch (e) { msg('m-stp', e.message, true); }
};
window.stBaud = async b => {
  if (!confirm(`Switch the station's serial speed to ${b} baud? If the line cannot carry it, the bridge switches it back.`)) return;
  msg('m-stb', 'switching...');
  try { const r = await post('/api/station/baud', {baud: b}); msg('m-stb', r.info); }
  catch (e) { msg('m-stb', e.message, true); }
};
window.stTime = async () => {
  msg('m-stt', 'setting...');
  try { const r = await post('/api/station/time', {}); msg('m-stt', r.info); }
  catch (e) { msg('m-stt', e.message, true); }
};
window.stationFill = cfg => {
  $('st_no_battery').checked = !!cfg.st_no_battery;
  $('baud_tries').value = cfg.baud_tries || 3;
};
window.stationUpdate = s => {
  const st = s.station || {}, w = s.wifi || {}, g = s.wireguard || {};
  let warn = '';
  $('st_link').textContent = (st.baud ? st.baud + ' baud' : '-') + (st.link ? ' · ' + st.link : '');
  if (st.state === 'ready') {
    let ck = st.clock_invalid ? 'invalid (lost power?)' : st.clock_offset_s === undefined
      ? (s.time ? 'not checked yet' : 'unknown - device time not synced')
      : (Math.abs(st.clock_offset_s) < 0.5 ? 'OK ' : '') + `(${st.clock_offset_s > 0 ? '+' : ''}${st.clock_offset_s} s)`;
    if (st.clock_set_ago_s !== undefined) ck += ` · set ${fmtAge(st.clock_set_ago_s)} ago`;
    $('st_clock').textContent = ck;
    if (st.clock_invalid || Math.abs(st.clock_offset_s || 0) >= 2) warn = 'station clock is wrong - set it';
    if (!filled && st.mode_id !== undefined) {   // preset the form from the station once
      filled = true;
      const base = {2: 'control', 3: 'start', 4: 'finish', 5: 'readout', 7: 'clear', 10: 'check'}[st.mode_id & 15];
      if (base) $('st_mode').value = base;
      $('st_beacon').checked = (st.mode_id & 16) !== 0;
      $('st_code').value = st.code; beaconCheck();
    }
  } else $('st_clock').textContent = '-';

  const ri = s.remote_input || {}, hosts = [];
  if (w.connected) hosts.push(w.ip);
  if (g.state === 'up' && g.address) hosts.push(g.address.split('/')[0]);
  if (w.ap && w.ap.on) hosts.push(w.ap.ip);
  $('ri_urls').innerHTML = '';
  for (const h of hosts) for (const [t, p] of [['MIP', '/mip'], ['ROC', '/roc']]) {
    const a = document.createElement('span'), b = document.createElement('code');
    a.textContent = t; b.textContent = `http://${h}${p}`; $('ri_urls').append(a, b);
  }
  $('ri_state').textContent = `${ri.stored || 0} punches stored` + (ri.last_id ? ` · last id ${ri.last_id}` : '') +
    (ri.poll_ago_s !== undefined ? ` · MeOS (${ri.poll_proto}, ${ri.poll_from}) polled ${fmtAge(ri.poll_ago_s)} ago, got ${ri.poll_returned}`
                                 : ' · not polled by MeOS yet');
  return warn;
};
})();
)JS";

static void station_js() {
  if (!auth_fn()) return;
  srv->sendHeader("Cache-Control", "no-store");
  srv->send_P(200, "text/javascript; charset=utf-8", STATION_JS);
}

void station_web_begin(WebServer& server, std::function<bool()> auth, std::function<String()> admin_pass) {
  srv = &server;
  auth_fn = auth;
  admin_pass_fn = admin_pass;
  server.on("/api/station/time", HTTP_POST, api_time);
  server.on("/api/station/program", HTTP_POST, api_program);
  server.on("/api/station/baud", HTTP_POST, api_baud);
  server.on("/roc", HTTP_GET, roc);
  server.on("/getpunches.asp", HTTP_GET, roc);  // same path as roc.olresultat.se
  server.on("/mip", mip);
  server.on("/station.js", HTTP_GET, station_js);
  const char* hdrs[] = {"competition", "lastid", "pwd"};
  server.collectHeaders(hdrs, 3);
}
