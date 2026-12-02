// Single-page web UI (served at /). Talks to the JSON API in web.cpp.
#pragma once
#include <pgmspace.h>

static const char INDEX_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>pibridge S3</title>
<style>
  :root { color-scheme: light dark; font-family: system-ui, sans-serif; }
  body { max-width: 760px; margin: 1.5rem auto; padding: 0 1rem; }
  h1 { font-size: 1.35rem; margin-bottom: .2rem; }
  h2 { font-size: 1.05rem; margin: 1.6rem 0 .5rem; border-top: 1px solid #8884; padding-top: .9rem; }
  .meta { font-size: .88rem; opacity: .75; }
  .grid { display: grid; grid-template-columns: auto 1fr; gap: .35rem .8rem; align-items: center; font-size: .95rem; }
  .dot { display: inline-block; width: .75rem; height: .75rem; border-radius: 50%; background: gray; margin-right: .4rem; vertical-align: -1px; }
  .ok { background: #2a2; } .warn { background: #e90; } .err { background: #d22; }
  .row { display: flex; gap: .6rem; align-items: center; flex-wrap: wrap; margin: .5rem 0; }
  label { display: flex; gap: .4rem; align-items: center; }
  input[type=text], input[type=password], input[type=number], select { padding: .4rem; font-size: 1rem; min-width: 0; }
  input.wide { flex: 1 1 14rem; }
  input.num { width: 6rem; }
  button { padding: .5rem 1rem; font-size: 1rem; cursor: pointer; }
  .small { font-size: .85rem; }
  .msg { font-size: .9rem; min-height: 1.2em; }
  .msg.bad, .bad { color: #d22; }
  .nets input { flex: 1 1 10rem; }
  #scan li { cursor: pointer; } #scan li:hover { text-decoration: underline; }
  textarea { width: 100%; box-sizing: border-box; font: .88rem ui-monospace, monospace; }
  code { font: .88em ui-monospace, monospace; word-break: break-all; }
  table { width: 100%; border-collapse: collapse; font-size: .88rem; }
  td, th { text-align: left; padding: .25rem .4rem; border-bottom: 1px solid #8884; }
  .annb button { border: 0; border-radius: 6px; color: #fff; font-weight: 600; }
  .b-ok { background: #1a7f1a; } .b-place { background: #d9a400; color: #000 !important; } .b-disq { background: #aa1111; }
  .b-rental { background: #e02020; } .b-unknown { background: #6e28a0; } .b-text { background: #2a3550; }
  #anncur { padding: .5rem .8rem; border-radius: 6px; font-weight: 600; }
  pre.api { font: .8rem ui-monospace, monospace; background: #8882; padding: .5rem; border-radius: 4px; overflow-x: auto; }
</style>
</head>
<body>
<h1 id="title">pibridge S3</h1>
<div class="meta" id="sub"></div>

<h2>Status</h2>
<div class="grid">
  <span><span class="dot" id="d-wifi"></span>Wi-Fi</span><span id="s-wifi">-</span>
  <span><span class="dot" id="d-printer"></span>Printer</span><span id="s-printer">-</span>
  <span><span class="dot" id="d-print"></span>Print server</span><span id="s-print">-</span>
  <span><span class="dot" id="d-serial"></span>SI adapter</span><span id="s-serial">-</span>
  <span><span class="dot" id="d-station"></span>SI station</span><span id="s-station">-</span>
  <span><span class="dot" id="d-uplink"></span>SI uplink</span><span id="s-uplink">-</span>
  <span><span class="dot" id="d-pull"></span>Pull server</span><span id="s-pull">-</span>
  <span><span class="dot" id="d-wg"></span>WireGuard</span><span id="s-wg">-</span>
  <span><span class="dot" id="d-bat"></span>Battery</span><span id="s-bat">-</span>
</div>
<div class="small bad" id="s-warn"></div>
<h3 class="small">USB devices</h3>
<table><thead><tr><th>ID</th><th>Product</th><th>Driver</th><th>Interfaces</th></tr></thead><tbody id="usb"></tbody></table>

<h2>Announcement</h2>
<div class="meta">Shown on the LCD and on the <a href="/display" target="_blank">display page</a> (monitor / tablet;
  click once there to enable its sound), sound on the I2S speaker (Display → Sound). BOOT or Clear dismisses it.</div>
<div class="row"><label>Card <input type="number" id="a_card" style="width:8rem"></label>
  <label>Name <input type="text" id="a_name" size="16"></label>
  <label>Place <input type="number" id="a_place" min="1" value="1" class="num"></label>
  <label>Text <input type="text" id="a_text" size="14" placeholder="optional"></label>
  <label><input type="checkbox" id="a_sound" checked> sound</label></div>
<div class="row annb" id="annbtns">
  <button class="b-ok" data-type="ok">Punching OK</button>
  <button class="b-place" data-type="place">n. place</button>
  <button class="b-disq" data-type="disq">DISQ :(</button>
  <button class="b-rental" data-type="rental">Rental card</button>
  <button class="b-unknown" data-type="unknown">Unknown card → IT</button>
  <button class="b-text" data-type="text">Text</button>
  <button id="aclear">Clear</button></div>
<div id="anncur" class="meta">no announcement</div>
<details class="small"><summary>API for the results system</summary>
<pre class="api">POST http://&lt;device&gt;/api/announce   (JSON, form fields or query string; CORS open;
                                      Basic auth admin:&lt;password&gt; if an admin password is set)
  type    ok | place | disq | rental | unknown | text   (Czech aliases: misto, disk, pujceny, neznamy ...)
  place   number (type place)      card  SI card number      name, club, time  optional
  text    extra line (type text: the message)   title  overrides the big text
  seconds on screen (default ok 8, place 12, disq 15, rental/unknown 20)    sound  true/false

curl -d type=place -d place=7 -d card=8123456 -d name='Jan Novák' http://&lt;device&gt;/api/announce
curl -H 'Content-Type: application/json' -d '{"type":"unknown","card":2001234}' http://&lt;device&gt;/api/announce
GET /api/announce (current + last 20)   POST /api/announce/clear   POST /api/announce/sound type=disq</pre></details>
<h3>Pull server (passive mode)</h3>
<div class="meta">When the results system cannot reach this unit (NAT, phone hotspot), the unit long-polls the server
  for announcements and print jobs itself (ObTisk pull protocol, docs/pull-protocol.md). Empty URL = off.</div>
<div class="row"><label><input type="checkbox" id="pull_enabled"> enabled</label>
  <input type="text" id="pull_url" class="wide" placeholder="https://server/api/obtisk/v1"></div>
<div class="row"><input type="password" id="pull_token" class="wide" placeholder="Bearer token">
  <label class="small"><input type="checkbox" id="pull_token_clear"> clear</label></div>
<div class="row"><label>long poll <input type="number" id="pull_wait" class="num" min="0" max="50"> s</label>
  <label><input type="checkbox" id="pull_print"> print jobs</label>
  <label class="small" title="only for self-signed test servers"><input type="checkbox" id="pull_insecure"> skip TLS check</label>
  <button onclick="savePull()">Save</button><span class="msg" id="m-pull"></span></div>

<h2>Printer</h2>
<div class="meta">Raw TCP (socket:// / JetDirect) on the port below. Plain UTF-8 text is printed in PC852 with feed + cut,
  ESC/POS passes through - same as the Pi bridge.</div>
<div class="row"><label>TCP port <input type="number" id="printer_port" class="num"></label>
  <button onclick="save({printer_port: +$('printer_port').value}, 'm-pr')">Save</button>
  <button onclick="post('/api/print/test',{}).then(()=>msg('m-pr','test page sent')).catch(e=>msg('m-pr',e.message,true))">Test page</button>
  <span class="msg" id="m-pr"></span></div>
<textarea id="ptext" rows="3" placeholder="Text to print"></textarea>
<div class="row"><label><input type="checkbox" id="pbig"> double size</label>
  <button onclick="printText()">Print text</button><span class="msg" id="m-pt"></span></div>

<h2>SportIdent</h2>
<div class="row"><label><input type="radio" name="mode" value="raw"> Raw TCP (like ser2net) - MeOS reads the station itself</label></div>
<div class="row" style="margin-left:1.6rem"><label>TCP port <input type="number" id="raw_port" class="num"></label>
  <span class="meta">Mac: mac/si_connect.sh &lt;ip&gt;</span></div>
<div class="row"><label><input type="radio" name="mode" value="meos"> Readout to MeOS (TCP input)</label></div>
<div class="row" style="margin-left:1.6rem"><input type="text" id="meos_host" class="wide" placeholder="MeOS computer IP">
  <label>port <input type="number" id="meos_port" class="num"></label>
  <label>units/s <input type="number" id="units" class="num"></label></div>
<div class="row"><label><input type="radio" name="mode" value="announce"> Announce card (POST JSON to URL)</label></div>
<div class="row" style="margin-left:1.6rem"><input type="text" id="url" class="wide" placeholder="https://server/api/si/announce"></div>
<div class="row" style="margin-left:1.6rem"><input type="password" id="token" class="wide" placeholder="Bearer token (optional)">
  <label class="small"><input type="checkbox" id="token_clear"> clear</label>
  <label>heartbeat <input type="number" id="heartbeat_s" class="num"> s</label></div>
<div class="row"><label><input type="radio" name="mode" value="off"> Off (cards only shown here)</label></div>
<div class="row"><label>Baud <select id="baud"><option value="38400">38400</option><option value="4800">4800</option>
  <option value="0">auto (not in raw)</option></select></label>
  <button onclick="saveSi()">Save SportIdent</button><span class="msg" id="m-si"></span></div>
<div class="row"><label>Simulate card <input type="number" id="sim_card" value="8123456" style="width:8rem"></label>
  <button onclick="post('/api/simulate',{card:+$('sim_card').value}).then(()=>msg('m-sim','queued')).catch(e=>msg('m-sim',e.message,true))">Simulate</button>
  <span class="msg" id="m-sim"></span></div>
<div class="row"><label>Simulate punch: card <input type="number" id="simp_card" value="8123456" style="width:8rem"></label>
  <label>code <input type="number" id="simp_code" value="31" class="num"></label>
  <button onclick="post('/api/simulate',{card:+$('simp_card').value,code:+$('simp_code').value}).then(()=>msg('m-simp','queued')).catch(e=>msg('m-simp',e.message,true))">Simulate punch</button>
  <span class="msg" id="m-simp"></span></div>
<h3 class="small">Last events</h3>
<table><thead><tr><th>Time</th><th>Type</th><th>Card</th><th>Detail</th><th>State</th></tr></thead><tbody id="hist"></tbody></table>

<div id="station-ui"></div>

<h2>Wi-Fi networks</h2>
<div class="meta">The strongest visible network from the list is used. With none reachable for 30 s the device
  opens its own access point <b id="apname">pb-xxxx</b> (web UI at 192.168.4.1).</div>
<div id="nets"></div>
<div class="row"><button onclick="scan()">Scan</button><span class="msg" id="m-scan"></span></div>
<ul id="scan" class="small"></ul>
<div class="row"><label>AP password <input type="password" id="ap_pass" placeholder="unchanged"></label>
  <label class="small"><input type="checkbox" id="ap_pass_clear"> open AP</label></div>
<div class="row"><label><input type="checkbox" id="power_save"> Wi-Fi power save</label></div>
<div class="row"><button onclick="saveWifi()">Save Wi-Fi</button><span class="msg" id="m-wifi"></span></div>

<h2>WireGuard</h2>
<div class="meta">Paste a wg-quick config ([Interface] + one [Peer]). Only AllowedIPs go through the tunnel
  (0.0.0.0/0 = everything). Keys are shown as (hidden) - leave them like that to keep them.</div>
<textarea id="wg_conf" rows="10" spellcheck="false" placeholder="[Interface]
PrivateKey = ...
Address = 10.10.10.6/24

[Peer]
PublicKey = ...
Endpoint = vpn.example.org:51820
AllowedIPs = 10.10.10.0/24
PersistentKeepalive = 25"></textarea>
<div class="row"><label><input type="checkbox" id="wg_enabled"> tunnel enabled</label>
  <button onclick="wgKeygen()">New key pair</button></div>
<div class="small" id="wg_pub"></div>
<div class="row"><button onclick="save({wg_conf: $('wg_conf').value, wg_enabled: $('wg_enabled').checked}, 'm-wg')">Save WireGuard</button>
  <span class="msg" id="m-wg"></span></div>

<h2>Display</h2>
<div class="meta">SPI LCD, e.g. GMT020-02 (ST7789V): VCC 3V3, GND, SCL→SCK, SDA→MOSI, CS, DC, RES→RST. BOOT button:
  next screen, hold 3 s = access point.</div>
<div class="row"><label>Type <select id="lcd"><option value="none">none</option><option value="st7789v">ST7789V</option>
  <option value="ili9341">ILI9341</option></select></label>
  <label>Rotation <select id="lcd_rotation"><option value="1">landscape</option><option value="3">landscape 180°</option>
  <option value="0">portrait</option><option value="2">portrait 180°</option></select></label></div>
<div class="row small"><label>SCK <input type="number" id="lcd_sck" class="num"></label>
  <label>MOSI <input type="number" id="lcd_mosi" class="num"></label><label>CS <input type="number" id="lcd_cs" class="num"></label>
  <label>DC <input type="number" id="lcd_dc" class="num"></label><label>RST <input type="number" id="lcd_rst" class="num"></label>
  <label>BL <input type="number" id="lcd_bl" class="num"></label><label>Button <input type="number" id="button_pin" class="num"></label></div>
<div class="row"><button onclick="saveLcd()">Save display</button><span class="msg" id="m-lcd"></span></div>
<h3 class="small">Sound (announcements)</h3>
<div class="meta">I2S amplifier MAX98357A (or DAC PCM5102A): VIN 5V, GND, BCLK, LRC→WS, DIN; SD/GAIN unconnected.
  Free pins: e.g. 4 / 5 / 6 (not 19/20 USB, 35-37 PSRAM, 43/44 console, LCD pins).</div>
<div class="row"><label>Output <select id="sound"><option value="none">none</option><option value="i2s">I2S</option></select></label>
  <label>BCLK <input type="number" id="snd_bclk" class="num"></label><label>WS <input type="number" id="snd_ws" class="num"></label>
  <label>DIN <input type="number" id="snd_dout" class="num"></label>
  <label>Volume <input type="range" id="snd_volume" min="0" max="100"></label></div>
<div class="row"><button onclick="saveSound()">Save sound</button>
  <select id="snd_test"><option>ok</option><option>place</option><option>disq</option><option>rental</option><option>unknown</option><option>text</option></select>
  <button onclick="post('/api/announce/sound',{type:$('snd_test').value}).then(()=>msg('m-snd','playing')).catch(e=>msg('m-snd',e.message,true))">Test</button>
  <span class="msg" id="m-snd"></span></div>
<h3 class="small">RGB LED</h3>
<div class="meta">On-board WS2812 (DevKitC GPIO48, v1.1 boards GPIO38; -1 = off). Copies the display colour
  (announcements, card readouts); at start-up white → orange (no Wi-Fi) → yellow (no WireGuard) → green → off.
  Keep the brightness low - at 100 % the LED draws ~50 mA and gets warm.</div>
<div class="row"><label>Pin <input type="number" id="led_pin" class="num"></label>
  <label>Brightness <input type="range" id="led_brightness" min="0" max="100"></label>
  <label><input type="checkbox" id="led_beep"> beep at start-up</label>
  <button onclick="saveLed()">Save</button><span class="msg" id="m-led"></span></div>
<h3 class="small">Battery</h3>
<div class="meta">Main battery through a resistor divider to an ADC1 pin (GPIO1-10, max ~3.1 V on the pin).
  Calibrate: measure the battery with a multimeter, enter the volts, press Calibrate (sets the ratio).</div>
<div class="row"><label>Pin <input type="number" id="bat_pin" class="num"></label>
  <label>Ratio <input type="number" id="bat_ratio" class="num" step="0.001"></label>
  <label>0 % at <input type="number" id="bat_empty" class="num" step="0.1"> V</label>
  <label>100 % at <input type="number" id="bat_full" class="num" step="0.1"> V</label>
  <button onclick="saveBat()">Save</button></div>
<div class="row"><label>Battery now <input type="number" id="bat_now" class="num" step="0.01"> V</label>
  <button onclick="calBat()">Calibrate</button><span class="msg" id="m-bat"></span></div>

<h2>Device</h2>
<div class="row"><label>Device ID <input type="text" id="device_id"></label></div>
<div class="row"><label>Admin password <input type="password" id="admin_pass" placeholder="unchanged"></label>
  <label class="small"><input type="checkbox" id="admin_pass_clear"> no password</label></div>
<div class="row"><label>Time zone <input type="text" id="tz" class="wide"></label></div>
<div class="row"><label>NTP server <input type="text" id="ntp"></label></div>
<div class="row"><button onclick="saveDev()">Save device</button><span class="msg" id="m-dev"></span></div>

<h2>Tools</h2>
<div class="row"><button onclick="post('/api/ap',{}).then(()=>msg('m-tools','AP on for 15 min'))">Start AP (15 min)</button>
  <button onclick="if(confirm('Reboot?'))post('/api/reboot',{}).then(()=>msg('m-tools','rebooting...'))">Reboot</button>
  <span class="msg" id="m-tools"></span></div>
<div class="row"><input type="file" id="fw" accept=".bin"><button onclick="ota()">Update firmware</button>
  <span class="msg" id="m-ota"></span></div>

<script src="/station.js"></script>
<script>
const $ = id => document.getElementById(id);
let cfg = null;

function msg(id, text, bad) { const e = $(id); e.textContent = text; e.className = 'msg' + (bad ? ' bad' : ''); }
async function api(path, opts) {
  const r = await fetch(path, opts);
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(j.error || r.statusText);
  return j;
}
const post = (path, body) => api(path, {method: 'POST', headers: {'Content-Type': 'application/json'}, body: JSON.stringify(body)});
async function save(body, m) {
  try { cfg = await post('/api/config', body); fill(); msg(m, 'saved'); }
  catch (e) { msg(m, e.message, true); }
}

function fill() {
  for (const k of ['printer_port','device_id','tz','ntp','raw_port','meos_host','meos_port','units','url','heartbeat_s','pull_url','pull_wait']) $(k).value = cfg[k];
  $('pull_print').checked = cfg.pull_print; $('pull_enabled').checked = cfg.pull_enabled;
  $('pull_insecure').checked = cfg.pull_insecure;
  $('pull_token').value = ''; $('pull_token').placeholder = cfg.pull_token_set ? 'token set (unchanged)' : 'Bearer token';
  $('pull_token_clear').checked = false;
  document.querySelectorAll('input[name=mode]').forEach(r => r.checked = r.value === cfg.mode);
  $('baud').value = String(cfg.baud);
  if (window.stationFill) window.stationFill(cfg);
  $('lcd').value = cfg.lcd; $('lcd_rotation').value = String(cfg.lcd_rotation);
  for (const k of ['lcd_sck','lcd_mosi','lcd_cs','lcd_dc','lcd_rst','lcd_bl','button_pin']) $(k).value = cfg[k];
  for (const k of ['bat_pin','bat_ratio','bat_empty','bat_full','led_pin','led_brightness']) $(k).value = cfg[k];
  $('led_beep').checked = cfg.led_beep;
  $('sound').value = cfg.sound; for (const k of ['snd_bclk','snd_ws','snd_dout','snd_volume']) $(k).value = cfg[k];
  $('token').value = ''; $('token').placeholder = cfg.token_set ? 'token set (unchanged)' : 'Bearer token (optional)';
  $('token_clear').checked = false;
  $('power_save').checked = cfg.power_save;
  $('ap_pass').value = ''; $('ap_pass').placeholder = cfg.ap_pass_set ? 'unchanged' : 'open AP';
  $('admin_pass').value = ''; $('admin_pass').placeholder = cfg.admin_pass_set ? 'unchanged' : 'none';
  for (const k of ['ap_pass_clear','admin_pass_clear']) $(k).checked = false;
  $('apname').textContent = cfg.device_id;
  $('wg_conf').value = cfg.wg_conf || ''; $('wg_enabled').checked = cfg.wg_enabled;
  const box = $('nets'); box.innerHTML = '';
  for (let i = 0; i < 5; i++) {
    const n = cfg.nets[i] || {};
    const row = document.createElement('div'); row.className = 'row nets';
    row.innerHTML = `<input type="text" placeholder="SSID ${i + 1}"><input type="password" placeholder="${n.pass_set ? 'unchanged' : 'password'}">`;
    row.children[0].value = n.ssid || '';
    box.appendChild(row);
  }
}

function saveSi() {
  const checked = document.querySelector('input[name=mode]:checked'), mode = checked ? checked.value : 'off';
  const b = {mode, raw_port: +$('raw_port').value, baud: +$('baud').value, meos_host: $('meos_host').value,
             meos_port: +$('meos_port').value, units: +$('units').value, url: $('url').value, heartbeat_s: +$('heartbeat_s').value};
  if ($('token_clear').checked) b.token = ''; else if ($('token').value) b.token = $('token').value;
  save(b, 'm-si');
}
function savePull() {
  const b = {pull_enabled: $('pull_enabled').checked, pull_url: $('pull_url').value, pull_wait: +$('pull_wait').value,
             pull_print: $('pull_print').checked, pull_insecure: $('pull_insecure').checked};
  if ($('pull_token_clear').checked) b.pull_token = ''; else if ($('pull_token').value) b.pull_token = $('pull_token').value;
  save(b, 'm-pull');
}
function saveLcd() {
  const b = {lcd: $('lcd').value, lcd_rotation: +$('lcd_rotation').value};
  for (const k of ['lcd_sck','lcd_mosi','lcd_cs','lcd_dc','lcd_rst','lcd_bl','button_pin']) b[k] = +$(k).value;
  save(b, 'm-lcd');
}
function saveLed() { save({led_pin: +$('led_pin').value, led_brightness: +$('led_brightness').value,
                           led_beep: $('led_beep').checked}, 'm-led'); }
function saveBat() {
  const b = {};
  for (const k of ['bat_pin','bat_ratio','bat_empty','bat_full']) b[k] = +$(k).value;
  save(b, 'm-bat');
}
function calBat() { save({bat_pin: +$('bat_pin').value, bat_calibrate: +$('bat_now').value}, 'm-bat'); }
function saveSound() {
  const b = {sound: $('sound').value};
  for (const k of ['snd_bclk','snd_ws','snd_dout','snd_volume']) b[k] = +$(k).value;
  save(b, 'm-snd');
}
$('annbtns').onclick = async ev => {
  const type = ev.target.dataset.type;
  if (!type) return;
  const b = {type, sound: $('a_sound').checked};
  if ($('a_card').value) b.card = +$('a_card').value;
  if ($('a_name').value) b.name = $('a_name').value;
  if ($('a_text').value) b.text = $('a_text').value;
  if (type === 'place') b.place = +$('a_place').value;
  try { await post('/api/announce', b); refresh(); } catch (e) { $('anncur').textContent = 'error: ' + e.message; }
};
$('aclear').onclick = () => post('/api/announce/clear', {}).then(refresh);
function saveWifi() {
  const nets = [];
  document.querySelectorAll('#nets .row').forEach(r => {
    const ssid = r.children[0].value.trim(), pass = r.children[1].value;
    if (!ssid) return;
    const n = {ssid};
    const old = (cfg.nets || []).find(o => o.ssid === ssid);
    if (pass || !old) n.pass = pass;
    nets.push(n);
  });
  const b = {nets, power_save: $('power_save').checked};
  if ($('ap_pass_clear').checked) b.ap_pass = ''; else if ($('ap_pass').value) b.ap_pass = $('ap_pass').value;
  save(b, 'm-wifi');
}
function saveDev() {
  const b = {device_id: $('device_id').value, tz: $('tz').value, ntp: $('ntp').value};
  if ($('admin_pass_clear').checked) b.admin_pass = ''; else if ($('admin_pass').value) b.admin_pass = $('admin_pass').value;
  save(b, 'm-dev');
}
async function printText() {
  try { await post('/api/print/text', {text: $('ptext').value, big: $('pbig').checked}); msg('m-pt', 'printed'); }
  catch (e) { msg('m-pt', e.message, true); }
}
async function wgKeygen() {
  try {
    const k = await post('/api/wg/keygen', {});
    let t = $('wg_conf').value;
    if (/^\s*PrivateKey\s*=.*$/mi.test(t)) t = t.replace(/^\s*PrivateKey\s*=.*$/mi, 'PrivateKey = ' + k.private_key);
    else if (/^\s*\[Interface\]/mi.test(t)) t = t.replace(/^\s*\[Interface\].*$/mi, m => m + '\nPrivateKey = ' + k.private_key);
    else t = '[Interface]\nPrivateKey = ' + k.private_key + '\nAddress = \n\n[Peer]\nPublicKey = \nEndpoint = \nAllowedIPs = \nPersistentKeepalive = 25\n' + t;
    $('wg_conf').value = t;
    $('wg_pub').innerHTML = 'New public key (add it as a peer on the server, then save): <code></code>';
    $('wg_pub').querySelector('code').textContent = k.public_key;
  } catch (e) { msg('m-wg', e.message, true); }
}
async function scan() {
  msg('m-scan', 'scanning...');
  try {
    await post('/api/scan', {});
    let s;
    for (let i = 0; i < 20; i++) {
      await new Promise(r => setTimeout(r, 700));
      s = await api('/api/scan');
      if (!s.running) break;
    }
    $('scan').innerHTML = '';
    for (const n of s.networks) {
      const li = document.createElement('li');
      li.textContent = `${n.ssid}  (${n.rssi} dBm, ch ${n.channel}${n.secure ? '' : ', open'})`;
      li.onclick = () => {
        const rows = [...document.querySelectorAll('#nets .row')];
        const r = rows.find(r => r.children[0].value === n.ssid) || rows.find(r => !r.children[0].value);
        if (r) { r.children[0].value = n.ssid; r.children[1].focus(); }
      };
      $('scan').appendChild(li);
    }
    msg('m-scan', s.networks.length + ' networks - click one to add it');
  } catch (e) { msg('m-scan', e.message, true); }
}
function ota() {
  const f = $('fw').files[0];
  if (!f) return msg('m-ota', 'choose a .bin file', true);
  const fd = new FormData(); fd.append('firmware', f, f.name);
  const x = new XMLHttpRequest();
  x.upload.onprogress = e => msg('m-ota', Math.round(100 * e.loaded / e.total) + ' %');
  x.onload = () => msg('m-ota', x.responseText, x.status !== 200);
  x.onerror = () => msg('m-ota', 'upload failed', true);
  x.open('POST', '/update'); x.send(fd);
}

const dot = (id, cls) => $(id).className = 'dot ' + cls;
function fmtAge(s) { return s < 60 ? s + ' s' : s < 3600 ? Math.round(s / 60) + ' min' : Math.round(s / 3600) + ' h'; }
async function refresh() {
  let s;
  try { s = await api('/api/status'); } catch (e) { $('sub').textContent = 'offline: ' + e.message; return; }
  $('title').textContent = 'pibridge ' + s.device;
  $('sub').textContent = `fw ${s.fw} · up ${fmtAge(s.uptime_s)} · ${s.time || 'time not synced'} · ${s.wifi.hostname}`;
  const w = s.wifi;
  dot('d-wifi', w.connected ? (w.rssi > -75 ? 'ok' : 'warn') : (w.ap.on ? 'warn' : 'err'));
  $('s-wifi').textContent = (w.connected ? `${w.ssid} · ${w.ip} · ${w.rssi} dBm` : 'not connected') +
    (w.ap.on ? ` · AP ${w.ap.ssid} (${w.ap.clients} clients)` : '');
  const p = s.printer;
  dot('d-printer', !p.present ? 'err' : p.error ? 'err' : p.paper_low ? 'warn' : 'ok');
  $('s-printer').textContent = !p.present ? 'not connected' :
    `${p.product} (${p.id})` + (p.online === false ? ' · offline' : '') + (p.error ? ' · ERROR' : '') +
    (p.paper_low ? ' · paper low' : '') + ` · ${p.bytes} bytes printed` + (p.errors ? ` · ${p.errors} errors` : '');
  const ps = s.print_server;
  dot('d-print', ps.busy ? 'warn' : ps.failed ? 'warn' : 'ok');
  $('s-print').textContent = `TCP ${ps.port} · ${ps.busy ? 'receiving from ' + ps.client + ' (' + ps.job_bytes + ' B)' : 'idle'}` +
    ` · ${ps.jobs} jobs` + (ps.failed ? ` · ${ps.failed} failed (${ps.last_error})` : '') +
    (ps.last_job_s !== undefined ? ` · last ${fmtAge(ps.last_job_s)} ago, ${ps.last_job_bytes} B` : '');
  const se = s.serial;
  dot('d-serial', se.ready ? 'ok' : se.present ? 'warn' : 'err');
  $('s-serial').textContent = !se.present ? 'not connected' :
    `${se.chip} ${se.id} · ${se.baud} Bd · rx ${se.rx} B · tx ${se.tx} B` + (se.error ? ' - ' + se.error : '');
  const st = s.station;
  if (s.mode === 'raw') {
    const r = s.raw;
    dot('d-station', r.client ? 'ok' : 'warn');
    $('s-station').textContent = `raw TCP ${r.port}: ` + (r.client ? `${r.client} connected ${fmtAge(r.connected_s)}` : 'no client') +
      ` · to station ${r.to_station} B · from station ${r.from_station} B`;
  } else {
    dot('d-station', st.state === 'ready' ? (st.warning ? 'warn' : 'ok') : st.state === 'loopback' ? 'warn' :
        st.state === 'listening' ? (st.punches ? 'ok' : 'warn') : 'err');
    const pd = (st.punches ? ` · ${st.punches} punches` : '') + (st.duplicates ? ` (${st.duplicates} repeats dropped)` : '');
    $('s-station').textContent = st.state === 'ready'
      ? `station ${st.code} · ${st.mode} · ${st.baud} Bd · SN ${st.serial} · fw ${st.firmware} · ${st.cards} cards` + pd
      : st.state === 'listening' ? `listening (SRR / autosend, no handshake) · ${st.baud} Bd` + pd
      : st.state + (st.error ? ' - ' + st.error : '');
  }
  const extra = window.stationUpdate ? window.stationUpdate(s) : '';
  $('s-warn').textContent = s.mode !== 'raw' ? [st.warning, extra].filter(Boolean).join('; ') : '';
  const a = s.announce, colors = {ok:'#1a7f1a', place:'#d9a400', disq:'#aa1111', rental:'#e02020', unknown:'#6e28a0', text:'#2a3550'};
  $('anncur').style.background = a ? colors[a.type] : ''; $('anncur').style.color = a ? (a.type === 'place' ? '#000' : '#fff') : '';
  $('anncur').textContent = a ? [a.headline, a.card, a.name, a.text || a.subline, Math.ceil(a.remaining) + ' s'].filter(x => x !== undefined && x !== '').join(' · ')
    : 'no announcement' + (s.sound ? ` · sound: ${s.sound.device}${s.sound.error ? ' - ' + s.sound.error : ''}` : '');
  const u = s.uplink;
  dot('d-uplink', ['off','raw'].includes(s.mode) ? '' : ['idle','connected'].includes(u.state) ? 'ok' : u.state === 'error' ? 'err' : 'warn');
  $('s-uplink').textContent = `${s.mode}` + (['off','raw'].includes(s.mode) ? '' : `: ${u.state}` + (u.error ? ' - ' + u.error : '') +
    ` · sent ${u.sent} · queued ${u.pending}`);
  // pull client state (pull.cpp); "pl" - "p" is already the printer status in this function
  const pl = s.pull || {state: 'off'};
  dot('d-pull', pl.state === 'off' ? '' : pl.state === 'online' ? 'ok' : pl.state === 'no wifi' ? 'warn' : 'err');
  $('s-pull').textContent = pl.state === 'off' ? 'off' : pl.state + (pl.error ? ' - ' + pl.error : '') +
    ` · ${pl.events} events · printed ${pl.printed}` + (pl.failed ? ` · failed ${pl.failed}` : '') + (pl.queue ? ` · queue ${pl.queue}` : '') +
    (pl.ack_failed ? ` · ACK FAILED ${pl.ack_failed}: ${pl.last_ack}` : '');
  $('hist').innerHTML = '';
  for (const e of s.history) {
    const tr = document.createElement('tr');
    let detail = e.kind || '';
    if (e.type === 'punch') detail = `control ${e.code} at ${e.punch_time}`;
    if (e.punches !== undefined) detail += ` · ${e.punches} punches · ${e.start} - ${e.finish}`;
    if (e.error) detail += ' · ' + e.error;
    if (e.simulated) detail += ' (simulated)';
    tr.innerHTML = `<td>${e.time || fmtAge(e.age_s) + ' ago'}</td><td>${e.type}</td><td>${e.card}</td><td></td><td>${e.state}</td>`;
    tr.children[3].textContent = detail;
    if (e.type === 'fail' || e.state === 'rejected' || e.state === 'dropped') tr.className = 'bad';
    $('hist').appendChild(tr);
  }
  const g = s.wireguard;
  const bt = s.battery || {pin: -1};
  dot('d-bat', bt.pin < 0 ? '' : bt.error ? 'err' : bt.warning || (bt.percent != null && bt.percent <= 10) ? 'warn' : 'ok');
  $('s-bat').textContent = bt.pin < 0 ? 'off' : bt.error ? `GPIO${bt.pin}: ${bt.error} (${bt.adc_mv} mV)` :
    `${bt.voltage.toFixed(2)} V` + (bt.percent != null ? ` · ${bt.percent} %` : '') + ` · GPIO${bt.pin} ${bt.adc_mv} mV` +
    (bt.warning ? ' · ' + bt.warning : '');
  dot('d-wg', g.state === 'off' ? '' : g.state === 'up' ? 'ok' : ['invalid','error'].includes(g.state) ? 'err' : 'warn');
  $('s-wg').textContent = g.state === 'off' ? 'off' : `${g.state}` + (g.address ? ` · ${g.address}` : '') +
    (g.endpoint ? ` · ${g.endpoint}` : '') + (g.handshake_age_s !== undefined ? ` · handshake ${fmtAge(g.handshake_age_s)} ago` : '') +
    (g.error ? ' - ' + g.error : '');
  if (g.public_key && !$('wg_pub').querySelector('code')) $('wg_pub').textContent = 'Public key: ' + g.public_key;
  $('usb').innerHTML = '';
  for (const d of s.usb) {
    const tr = document.createElement('tr');
    tr.innerHTML = '<td></td><td></td><td></td><td></td>';
    tr.children[0].textContent = d.id;
    tr.children[1].textContent = [d.manufacturer, d.product].filter(Boolean).join(' ');
    tr.children[2].textContent = d.driver;
    tr.children[3].textContent = d.interfaces.join(', ');
    $('usb').appendChild(tr);
  }
}
api('/api/config').then(c => { cfg = c; fill(); }).catch(e => msg('m-wifi', e.message, true));
refresh(); setInterval(refresh, 2000);
</script>
</body>
</html>
)HTML";
