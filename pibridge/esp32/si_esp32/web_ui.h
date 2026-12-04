// Single-page web UI (served at /). Talks to the JSON API in web.cpp.
#pragma once
#include <pgmspace.h>

static const char INDEX_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>SI bridge</title>
<style>
  :root { color-scheme: light dark; font-family: system-ui, sans-serif; }
  body { max-width: 720px; margin: 1.5rem auto; padding: 0 1rem; }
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
  .warn-text { color: #c70; font-size: .9rem; }
  .table-wrap { overflow-x: auto; }
  table { width: 100%; border-collapse: collapse; font-size: .88rem; }
  td, th { text-align: left; padding: .25rem .4rem; border-bottom: 1px solid #8884; white-space: nowrap; }
  .nets input { flex: 1 1 10rem; }
  #scan li { cursor: pointer; } #scan li:hover { text-decoration: underline; }
  details summary { cursor: pointer; font-weight: 600; }
  pre { font: .82rem ui-monospace, monospace; background: #8882; padding: .6rem; overflow-x: auto; border-radius: 4px; }
  .modefields { margin-left: 1.6rem; }
  textarea { width: 100%; box-sizing: border-box; font: .88rem ui-monospace, monospace; }
  code { font: .88em ui-monospace, monospace; word-break: break-all; }
</style>
</head>
<body>
<h1 id="title">SI bridge</h1>
<div class="meta" id="sub"></div>

<h2>Status</h2>
<div class="grid">
  <span><span class="dot" id="d-wifi"></span>Wi-Fi</span><span id="s-wifi">-</span>
  <span><span class="dot" id="d-station"></span>Station</span><span id="s-station">-</span>
  <span><span class="dot" id="d-uplink"></span>Uplink</span><span id="s-uplink">-</span>
  <span><span class="dot" id="d-bat"></span>Battery</span><span id="s-bat">-</span>
  <span><span class="dot" id="d-wg"></span>WireGuard</span><span id="s-wg">-</span>
  <span><span class="dot" id="d-prn"></span>Printer</span><span id="s-prn">-</span>
</div>
<div class="warn-text" id="s-warn"></div>

<h2>Mode</h2>
<div class="row"><label><input type="radio" name="mode" value="announce"> Announce card</label></div>
<div class="modefields">
  <div class="meta">Every card inserted / punch received is POSTed as JSON to this URL.</div>
  <div class="row"><input type="text" id="url" class="wide" placeholder="https://server/api/si/announce"></div>
  <div class="row"><input type="password" id="token" class="wide" placeholder="Bearer token (optional)">
    <label class="small"><input type="checkbox" id="token_clear"> clear</label></div>
  <div class="row"><label>Status heartbeat every <input type="number" id="heartbeat_s" class="num" min="0"> s (0 = off)</label></div>
</div>
<div class="row"><label><input type="radio" name="mode" value="meos"> Readout to MeOS (TCP input)</label></div>
<div class="modefields">
  <div class="row"><input type="text" id="meos_host" class="wide" placeholder="MeOS computer IP">
    <label>port <input type="number" id="meos_port" class="num"></label>
    <label>units/s <input type="number" id="units" class="num"></label></div>
</div>
<div class="row"><label><input type="radio" name="mode" value="off"> Off (cards only shown here)</label></div>
<div class="row"><button onclick="saveMode()">Save mode</button><span class="msg" id="m-mode"></span></div>

<div id="station-ui"></div>

<h2>Wi-Fi networks</h2>
<div class="meta">The strongest visible network from the list is used. With none reachable for 30 s the
  device opens its own access point <b id="apname">si-xxxx</b> (web UI at 192.168.4.1).</div>
<div id="nets"></div>
<div class="row"><button onclick="scan()">Scan</button><span class="msg" id="m-scan"></span></div>
<ul id="scan" class="small"></ul>
<div class="row"><label>AP password <input type="password" id="ap_pass" placeholder="unchanged"></label>
  <label class="small"><input type="checkbox" id="ap_pass_clear"> open AP</label></div>
<div class="row"><label><input type="checkbox" id="power_save"> Wi-Fi power save</label>
  <label><input type="checkbox" id="ext_antenna"> external antenna</label></div>
<div class="row"><button onclick="saveWifi()">Save Wi-Fi</button><span class="msg" id="m-wifi"></span></div>

<h2>WireGuard</h2>
<div class="meta">Paste a wg-quick config ([Interface] + one [Peer]). Only AllowedIPs go through the tunnel
  (0.0.0.0/0 = everything). Keys are shown as (hidden) - leave them like that to keep them.</div>
<textarea id="wg_conf" rows="10" spellcheck="false" placeholder="[Interface]
PrivateKey = ...
Address = 10.10.10.5/24

[Peer]
PublicKey = ...
Endpoint = vpn.example.org:51820
AllowedIPs = 10.10.10.0/24
PersistentKeepalive = 25"></textarea>
<div class="row"><label><input type="checkbox" id="wg_enabled"> tunnel enabled</label>
  <button onclick="wgKeygen()">New key pair</button></div>
<div class="small" id="wg_pub"></div>
<div class="row"><button onclick="saveWg()">Save WireGuard</button><span class="msg" id="m-wg"></span></div>

<h2>Hardware</h2>
<div class="row"><label>SI RX GPIO <input type="number" id="rx_pin" class="num"></label>
  <label>TX GPIO <input type="number" id="tx_pin" class="num"></label>
  <label>baud <select id="baud"><option value="0">auto</option><option>38400</option><option>4800</option></select></label></div>
<div class="row"><label>Battery ADC GPIO <input type="number" id="bat_pin" class="num"></label>
  <label>divider ratio <input type="number" id="bat_ratio" class="num" step="0.01"></label></div>
<div class="row"><button onclick="saveHw()">Save hardware</button><span class="msg" id="m-hw"></span></div>

<h2>Receipt printer</h2>
<div class="meta">Bluetooth LE mini thermal printer (58 mm, "YHK-xxxx", app QuickPrint). When on, every card is
  read out completely (station in readout mode with handshake) and a receipt with punches and splits is printed.
  The printer is free for the phone again 60 s after the last receipt.</div>
<div class="row"><label><input type="checkbox" id="prn_enabled"> print every readout</label>
  <label><input type="checkbox" id="prn_flip"> upside down</label></div>
<div class="row"><label>Printer <input type="text" id="prn_name" placeholder="first YHK-xxxx"></label>
  <span class="small">name prefix or MAC</span></div>
<div class="row"><button onclick="savePrn()">Save printer</button>
  <button onclick="post('/api/printer/test',{}).then(()=>msg('m-prn','test receipt queued')).catch(e=>msg('m-prn',e.message,true))">Test print</button>
  <span class="msg" id="m-prn"></span></div>

<h2>Stored readouts</h2>
<div class="meta">The last ~124 complete readouts are kept in flash (also over a reboot); the oldest are
  overwritten. Stored whenever a card is read out completely (printer on, or MeOS mode).</div>
<div class="row"><span id="rl-count">-</span>
  <a href="/api/readouts?format=csv">download CSV</a> <a href="/api/readouts">download JSON</a></div>
<div class="row"><label>Card <input type="number" id="rl_card" placeholder="last" style="width:8rem"></label>
  <button onclick="reprint()">Print again</button>
  <button onclick="if(confirm('Delete all stored readouts?'))post('/api/readouts/clear',{}).then(()=>msg('m-rl','cleared'))">Clear</button>
  <span class="msg" id="m-rl"></span></div>

<h2>Device</h2>
<div class="row"><label>Device ID <input type="text" id="device_id"></label></div>
<div class="row"><label>Admin password <input type="password" id="admin_pass" placeholder="unchanged"></label>
  <label class="small"><input type="checkbox" id="admin_pass_clear"> no password</label></div>
<div class="row"><label>Time zone <input type="text" id="tz" class="wide"></label></div>
<div class="row"><label>NTP server <input type="text" id="ntp"></label></div>
<div class="row"><button onclick="saveDev()">Save device</button><span class="msg" id="m-dev"></span></div>

<h2>Last events</h2>
<div class="table-wrap"><table>
  <thead><tr><th>Time</th><th>Type</th><th>Card</th><th>Detail</th><th>State</th></tr></thead>
  <tbody id="hist"></tbody>
</table></div>

<h2>Tools</h2>
<div class="row"><label>Card <input type="number" id="sim_card" value="8123456" style="width:8rem"></label>
  <label>punch code <input type="number" id="sim_code" class="num" placeholder="(card)"></label>
  <button onclick="simulate()">Simulate</button><span class="msg" id="m-sim"></span></div>
<div class="row"><button onclick="post('/api/ap',{}).then(()=>msg('m-tools','AP on for 15 min'))">Start AP (15 min)</button>
  <button onclick="if(confirm('Reboot?'))post('/api/reboot',{}).then(()=>msg('m-tools','rebooting...'))">Reboot</button>
  <span class="msg" id="m-tools"></span></div>
<div class="row"><input type="file" id="fw" accept=".bin"><button onclick="ota()">Update firmware</button>
  <span class="msg" id="m-ota"></span></div>

<details><summary>Announce JSON format</summary>
<p class="small">POST to the URL, <code>Content-Type: application/json</code>, optional
<code>Authorization: Bearer &lt;token&gt;</code>. Any 2xx = delivered. Other answers / no network: retried
(queue of 500), except 4xx (not 408/429) which drops that event. <code>(device, boot, seq)</code> is unique -
use it to ignore duplicates. <code>time</code> is null until NTP is synced; <code>age_s</code> = seconds
between the event and sending it.</p>
<pre>{"type":"card", "seq":12, "card":8123456, "kind":"SI8+", "station":1,
 "time":"2026-11-22T14:05:31+01:00", "age_s":0,
 "device":"si-11cbb0", "boot":7, "battery":{"mv":3980,"pct":75}, "rssi":-58, "queued":0}

{"type":"punch", "seq":13, "card":8123456, "station":31, "code":31, "punch_time":"14:05:40", ...}

{"type":"status", "fw":"0.1.0", "uptime_s":3600, "time":"...",
 "sistation":{"state":"ready","code":1,"mode":"readout",...}, "device":..., "battery":..., ...}</pre>
</details>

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
  document.querySelectorAll('input[name=mode]').forEach(r => r.checked = r.value === cfg.mode);
  for (const k of ['url','heartbeat_s','meos_host','meos_port','units','rx_pin','tx_pin','bat_pin','bat_ratio','prn_name','device_id','tz','ntp'])
    $(k).value = cfg[k];
  $('baud').value = String(cfg.baud);
  window.stationFill?.(cfg);
  $('prn_enabled').checked = cfg.prn_enabled; $('prn_flip').checked = cfg.prn_flip;
  $('power_save').checked = cfg.power_save; $('ext_antenna').checked = cfg.ext_antenna;
  $('token').value = ''; $('token').placeholder = cfg.token_set ? 'token set (unchanged)' : 'Bearer token (optional)';
  $('ap_pass').value = ''; $('ap_pass').placeholder = cfg.ap_pass_set ? 'unchanged' : 'open AP';
  $('admin_pass').value = ''; $('admin_pass').placeholder = cfg.admin_pass_set ? 'unchanged' : 'none';
  for (const k of ['token_clear','ap_pass_clear','admin_pass_clear']) $(k).checked = false;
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

function saveMode() {
  const mode = document.querySelector('input[name=mode]:checked')?.value || 'off';
  const b = {mode, url: $('url').value, heartbeat_s: +$('heartbeat_s').value,
             meos_host: $('meos_host').value, meos_port: +$('meos_port').value, units: +$('units').value};
  if ($('token_clear').checked) b.token = ''; else if ($('token').value) b.token = $('token').value;
  save(b, 'm-mode');
}
function saveWifi() {
  const nets = [];
  document.querySelectorAll('#nets .row').forEach(r => {
    const ssid = r.children[0].value.trim(), pass = r.children[1].value;
    if (!ssid) return;
    const n = {ssid};
    const old = (cfg.nets || []).find(o => o.ssid === ssid);
    if (pass || !old) n.pass = pass;   // empty password on a new network = open network
    nets.push(n);
  });
  const b = {nets, power_save: $('power_save').checked, ext_antenna: $('ext_antenna').checked};
  if ($('ap_pass_clear').checked) b.ap_pass = ''; else if ($('ap_pass').value) b.ap_pass = $('ap_pass').value;
  save(b, 'm-wifi');
}
function saveHw() {
  save({rx_pin: +$('rx_pin').value, tx_pin: +$('tx_pin').value, baud: +$('baud').value,
        bat_pin: +$('bat_pin').value, bat_ratio: +$('bat_ratio').value}, 'm-hw');
}
function savePrn() {
  save({prn_enabled: $('prn_enabled').checked, prn_flip: $('prn_flip').checked, prn_name: $('prn_name').value}, 'm-prn');
}
async function reprint() {
  try { const r = await post('/api/readouts/print', {card: +$('rl_card').value || 0}); msg('m-rl', `card ${r.card} queued`); }
  catch (e) { msg('m-rl', e.message, true); }
}
function saveDev() {
  const b = {device_id: $('device_id').value, tz: $('tz').value, ntp: $('ntp').value};
  if ($('admin_pass_clear').checked) b.admin_pass = ''; else if ($('admin_pass').value) b.admin_pass = $('admin_pass').value;
  save(b, 'm-dev');
}
function saveWg() { save({wg_conf: $('wg_conf').value, wg_enabled: $('wg_enabled').checked}, 'm-wg'); }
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
async function simulate() {
  const b = {card: +$('sim_card').value};
  if ($('sim_code').value) b.code = +$('sim_code').value;
  try { await post('/api/simulate', b); msg('m-sim', 'queued'); refresh(); } catch (e) { msg('m-sim', e.message, true); }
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
  $('title').textContent = 'SI bridge ' + s.device;
  $('sub').textContent = `fw ${s.fw} · up ${fmtAge(s.uptime_s)} · ${s.time || 'time not synced'} · ${s.wifi.hostname}`;
  const w = s.wifi;
  dot('d-wifi', w.connected ? (w.rssi > -75 ? 'ok' : 'warn') : (w.ap.on ? 'warn' : 'err'));
  $('s-wifi').textContent = (w.connected ? `${w.ssid} · ${w.ip} · ${w.rssi} dBm` : 'not connected') +
    (w.ap.on ? ` · AP ${w.ap.ssid} (${w.ap.clients} clients)` : '');
  const st = s.station;
  dot('d-station', st.state === 'ready' ? (st.warning ? 'warn' : 'ok') : st.state === 'loopback' ? 'warn' : 'err');
  $('s-station').textContent = st.state === 'ready'
    ? `station ${st.code} · ${st.mode} · ${st.baud} Bd · SN ${st.serial} · fw ${st.firmware}`
    : st.state + (st.error ? ' - ' + st.error : '');
  const warn = [st.warning, window.stationUpdate?.(s)].filter(Boolean).join('; ');
  $('s-warn').textContent = warn;
  const u = s.uplink;
  dot('d-uplink', s.mode === 'off' ? '' : ['idle','connected'].includes(u.state) ? 'ok' : u.state === 'error' ? 'err' : 'warn');
  $('s-uplink').textContent = `${s.mode}: ${u.state}` + (u.error ? ' - ' + u.error : '') +
    ` · sent ${u.sent} · queued ${u.pending}` + (u.last_ok_s !== undefined ? ` · last OK ${fmtAge(u.last_ok_s)} ago` : '');
  const b = s.battery;
  dot('d-bat', !b.present ? '' : b.pct > 30 ? 'ok' : b.pct > 10 ? 'warn' : 'err');
  $('s-bat').textContent = b.present ? `${b.pct} % · ${(b.mv / 1000).toFixed(2)} V` : `not measured (${b.mv} mV)`;
  const g = s.wireguard;
  dot('d-wg', g.state === 'off' ? '' : g.state === 'up' ? 'ok' : ['invalid','error'].includes(g.state) ? 'err' : 'warn');
  $('s-wg').textContent = g.state === 'off' ? 'off' : `${g.state}` + (g.address ? ` · ${g.address}` : '') +
    (g.endpoint ? ` · ${g.endpoint}` : '') + (g.handshake_age_s !== undefined ? ` · handshake ${fmtAge(g.handshake_age_s)} ago` : '') +
    (g.error ? ' - ' + g.error : '');
  const p = s.printer;
  dot('d-prn', p.state === 'off' ? '' : ['connected','idle','printing'].includes(p.state) && !p.error ? 'ok' : p.state === 'error' || p.state === 'not found' ? 'err' : 'warn');
  $('s-prn').textContent = p.state === 'off' ? 'off' : p.state + (p.name ? ` · ${p.name}` : '') +
    (p.volt_mv ? ` · ${(p.volt_mv / 1000).toFixed(1)} V` : '') + ` · printed ${p.printed}` +
    (p.failed ? ` · failed ${p.failed}` : '') + (p.error ? ' - ' + p.error : '');
  const rl = s.readouts;
  $('rl-count').textContent = rl.capacity ? `${rl.count} stored (max ${rl.capacity})` : 'no storage partition';
  if (g.public_key && !$('wg_pub').querySelector('code')) $('wg_pub').textContent = 'Public key: ' + g.public_key;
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
}
api('/api/config').then(c => { cfg = c; fill(); }).catch(e => msg('m-mode', e.message, true));
refresh(); setInterval(refresh, 2000);
</script>
</body>
</html>
)HTML";
