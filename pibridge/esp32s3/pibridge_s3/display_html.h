// Full-screen announcement page served at /display. GENERATED from pi/web/display.html by
// esp32s3/tools/mkdisplay.sh - edit the Pi file and re-run, do not edit here.
#pragma once
#include <pgmspace.h>

static const char DISPLAY_HTML[] PROGMEM = R"HTML(<!doctype html>
<html lang="cs">
<head>
<meta charset="utf-8">
<!-- {{NAME}} = device name (S3 device_id / Pi hostname), filled in by the server -->
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1,user-scalable=no,viewport-fit=cover">
<title>{{NAME}}</title>
<!-- iOS "Add to Home Screen": own full-screen app without Safari bars, named after the reader -->
<meta name="apple-mobile-web-app-capable" content="yes">
<meta name="mobile-web-app-capable" content="yes">
<meta name="apple-mobile-web-app-status-bar-style" content="black-translucent">
<meta name="apple-mobile-web-app-title" content="{{NAME}}">
<meta name="application-name" content="{{NAME}}">
<meta name="theme-color" content="#11151f">
<link rel="apple-touch-icon" href="/apple-touch-icon.png">
<link rel="icon" type="image/png" href="/apple-touch-icon.png">
<link rel="manifest" href="/manifest.json">
<style>
  :root { --bg: #11151f; --fg: #fff; font-family: system-ui, sans-serif; }
  html, body { margin: 0; height: 100%; background: var(--bg); color: var(--fg); overflow: hidden; }
  /* no rubber-band scrolling, text selection or long-press menu on the iPad */
  body { position: fixed; top: 0; right: 0; bottom: 0; left: 0; transition: background .2s;
         -webkit-user-select: none; user-select: none; -webkit-touch-callout: none;
         -webkit-tap-highlight-color: transparent; -webkit-text-size-adjust: 100%; }
  #wrap { position: absolute; top: 0; right: 0; bottom: 0; left: 0; display: flex; flex-direction: column;
          align-items: center; justify-content: center; text-align: center; box-sizing: border-box;
          padding: env(safe-area-inset-top) calc(4vw + env(safe-area-inset-right))
                   env(safe-area-inset-bottom) calc(4vw + env(safe-area-inset-left)); }
  #big { font-size: min(22vw, 30vh); font-weight: 800; line-height: 1; letter-spacing: -.02em; }
  #card { font-size: min(8vw, 10vh); font-weight: 700; margin-top: 3vh; font-variant-numeric: tabular-nums; }
  #l1 { font-size: min(6vw, 8vh); margin-top: 2vh; }
  #l2 { font-size: min(4.5vw, 6vh); margin-top: 1vh; opacity: .9; }
  #idle { font-size: min(14vw, 20vh); font-weight: 700; opacity: .35; font-variant-numeric: tabular-nums; }
  #devname { font-size: min(5vw, 6vh); font-weight: 600; opacity: .3; margin-top: 2vh; }
  #hint { position: fixed; left: 0; right: 0; bottom: calc(2.5rem + env(safe-area-inset-bottom)); text-align: center;
          font-size: 1rem; opacity: .55; display: none; }
  #strip { position: fixed; left: 0; right: 0; bottom: 0; padding: 2vh; font-size: min(5vw, 6vh);
           font-weight: 800; background: #e02020; display: none; }
  #enable { position: fixed; top: calc(1rem + env(safe-area-inset-top)); right: calc(1rem + env(safe-area-inset-right)); padding: .6rem 1rem; font-size: 1rem; border-radius: 6px;
            border: 0; background: #ffffff22; color: #fff; cursor: pointer; }
  #err { position: fixed; top: calc(.5rem + env(safe-area-inset-top)); left: calc(.5rem + env(safe-area-inset-left)); font-size: .9rem; opacity: .6; }
  /* last 6 announcements under the current one */
  :root { --rh: 33vh; }
  body.hasrecent #wrap { bottom: var(--rh); }
  body.hasrecent #big { font-size: min(18vw, 21vh); }
  body.hasrecent #card { font-size: min(7vw, 8vh); margin-top: 2vh; }
  body.hasrecent #l1 { font-size: min(5vw, 6vh); margin-top: 1.2vh; }
  body.hasrecent #l2 { font-size: min(4vw, 4.6vh); }
  body.hasrecent #strip { bottom: var(--rh); }
  body.hasrecent #hint { bottom: calc(var(--rh) + 1rem); }
  #recent { position: fixed; left: 0; right: 0; bottom: 0; height: var(--rh); box-sizing: border-box;
            padding: .8vh calc(2vw + env(safe-area-inset-right)) calc(.8vh + env(safe-area-inset-bottom)) calc(2vw + env(safe-area-inset-left));
            background: #0b0e16; color: #fff; display: none; flex-direction: column; justify-content: flex-start; }
  body.hasrecent #recent { display: flex; }
  .row { display: flex; align-items: center; height: calc((var(--rh) - 2vh) / 6); font-size: min(3.6vw, 3.4vh);
         white-space: nowrap; overflow: hidden; border-top: 1px solid #ffffff14; }
  .row:first-child { border-top: 0; }
  .row .t { width: 4.2em; opacity: .55; font-variant-numeric: tabular-nums; flex: none; }
  .row .h { width: 7.5em; padding: .1em .4em; margin-right: .6em; border-radius: .25em; font-weight: 800;
            text-align: center; flex: none; overflow: hidden; text-overflow: ellipsis; }
  .row .c { width: 5.5em; font-weight: 700; font-variant-numeric: tabular-nums; flex: none; }
  .row .n { flex: 1; overflow: hidden; text-overflow: ellipsis; }
  .row .n small { opacity: .55; font-size: .85em; margin-left: .5em; }
  .blink { animation: blink .5s steps(1) infinite; }
  @keyframes blink { 50% { background: #fff; color: #e02020; } }
</style>
</head>
<body>
<div id="wrap"><div id="idle"></div></div>
<div id="strip" class="blink">+ VRAŤ PŮJČENÝ ČIP</div>
<button id="enable">🔇 zapnout zvuk</button>
<div id="hint">Celá obrazovka: Sdílet → Přidat na plochu</div>
<div id="recent"></div>
<div id="err"></div>
<script>
// plain ES2017 only: old iPads (iOS 12 / Safari 12) have no ?. ?? and no AudioNode.connect() chaining
const token = new URLSearchParams(location.search).get("token") || "";
const $ = id => document.getElementById(id);
const esc = s => String(s == null ? "" : s).replace(/[&<>"]/g, c => ({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;"}[c]));
const STYLE = { ok: ["#1a7f1a", "#fff"], place: ["#f0be14", "#000"], disq: ["#aa1111", "#fff"],
                rental: ["#e02020", "#fff"], unknown: ["#6e28a0", "#fff"], text: ["#2a3550", "#fff"] };
let sounds = {}, audio = null, lastId = null, recentKey = "";
const devName = document.title.indexOf("{{") === 0 ? "" : document.title;   // raw file opened without a server
// in Safari (not started from the home screen) show how to get the full-screen app
if (navigator.standalone === false) {
  $("hint").style.display = "block";
  setTimeout(() => { $("hint").style.display = "none"; }, 20000);
}

$("enable").onclick = () => {
  audio = audio || new (window.AudioContext || window.webkitAudioContext)();
  audio.resume();
  $("enable").style.display = "none";
  play("ok");
};

function play(type) {
  const notes = sounds[type];
  if (!audio || !notes) return;
  let t = audio.currentTime + 0.02;
  for (const [f0, f1, dur] of notes) {
    if (f0 > 0) {
      const osc = audio.createOscillator(), gain = audio.createGain();
      osc.type = "triangle";
      osc.frequency.setValueAtTime(f0, t);
      osc.frequency.linearRampToValueAtTime(f1, t + dur);
      gain.gain.setValueAtTime(0, t);
      gain.gain.linearRampToValueAtTime(0.5, t + 0.01);
      gain.gain.setValueAtTime(0.5, Math.max(t + 0.01, t + dur - 0.03));
      gain.gain.linearRampToValueAtTime(0, t + dur);
      osc.connect(gain);
      gain.connect(audio.destination);
      osc.start(t); osc.stop(t + dur + 0.01);
    }
    t += dur;
  }
}

function render(a) {
  const body = document.body;
  if (!a) {
    body.style.background = ""; body.style.color = ""; body.classList.remove("blink");
    $("strip").style.display = "none";
    $("wrap").innerHTML = `<div id="idle">${new Date().toLocaleTimeString("cs-CZ", {hour: "2-digit", minute: "2-digit"})}</div>` +
      (devName ? `<div id="devname">${esc(devName)}</div>` : "");
    return;
  }
  const [bg, fg] = STYLE[a.type] || STYLE.text;
  body.style.background = bg; body.style.color = fg;
  body.classList.toggle("blink", a.type === "rental");
  const who = [a.name, a.time].filter(Boolean).join(" · ");
  let l1 = who || a.subline, l2 = a.text || (who ? a.subline : a.club);
  if (a.type === "unknown") { l1 = "neznámý čip"; l2 = who || a.text; }
  $("wrap").innerHTML = `<div id="big">${esc(a.headline)}</div>` +
    (a.card != null ? `<div id="card">${esc(a.card)}</div>` : "") +
    (l1 ? `<div id="l1">${esc(l1)}</div>` : "") + (l2 ? `<div id="l2">${esc(l2)}</div>` : "");
  $("strip").style.display = a.rental && a.type !== "rental" ? "block" : "none";
}

// rows = display_recent from GET /api/announce: the device (or the pull server) already picked the 6
function renderRecent(rows) {
  rows = (rows || []).slice(0, 6);
  const key = JSON.stringify(rows);
  if (key === recentKey) return;                   // no DOM churn every 700 ms
  recentKey = key;
  document.body.classList.toggle("hasrecent", rows.length > 0);
  $("recent").innerHTML = rows.map(r => {
    const st = STYLE[r.type] || STYLE.text;
    const who = [r.name, r.time].filter(Boolean).join(" · ") || r.text || r.subline || "";
    return `<div class="row"><span class="t">${esc(r.at)}</span>` +
      `<span class="h" style="background:${st[0]};color:${st[1]}">${esc(r.headline)}</span>` +
      `<span class="c">${r.card != null ? esc(r.card) : ""}</span>` +
      `<span class="n">${esc(who)}${r.club ? `<small>${esc(r.club)}</small>` : ""}</span></div>`;
  }).join("");
}

async function poll() {
  try {
    const r = await fetch("/api/announce?t=" + Date.now(), { cache: "no-store", credentials: "same-origin",
                                                              headers: token ? { Authorization: "Bearer " + token } : {} });
    if (!r.ok) throw new Error(r.status);
    const j = await r.json();
    sounds = j.sounds || sounds;
    const a = j.current;
    if (a && a.id !== lastId && lastId !== null && a.sound) play(a.type);
    if (lastId === null || a) lastId = a ? a.id : 0;
    render(a);
    renderRecent(j.display_recent);
    $("err").textContent = "";
  } catch (e) { $("err").textContent = "no connection to the unit (" + e.message + ")"; }
}
poll(); setInterval(poll, 700);
</script>
</body>
</html>
)HTML";
