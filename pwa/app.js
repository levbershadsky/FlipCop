// FlipCop PWA - Web Serial Marauder client, radar UI, alert engine.
"use strict";

/* ============================== State ============================== */

const S = {
  port: null,
  reader: null,
  connected: false,
  scanWanted: false,
  scanActive: false,
  scanallFallbackDone: false,
  scanCmdAt: 0,
  nextPollAt: 0,
  pollToggle: false,
  enrichQueue: [],
  enrichBusy: false,
  lineBuf: "",
  parserState: "idle",
  inStationSection: false,
  staParent: "",
  enrich: null, // {slot, rec}
  devices: new Map(), // key -> rec
  seenTotal: 0,
  alerts: [],
  alertSeq: 0,
  lastAlertByKey: new Map(),
  csvRows: [],
  csvHeader: "utc,type,mac,ssid,channel,rssi,brand,security,rule,watched\n",
  wakeLock: null,
};

const settings = {
  stations: true,
  enrich: true,
  builtin: true,
  notif: true,
  sound: true,
  vibro: true,
  cooldownS: 60,
};
try { Object.assign(settings, JSON.parse(localStorage.getItem("flipcop_settings") || "{}")); } catch (e) {}
function saveSettings() { localStorage.setItem("flipcop_settings", JSON.stringify(settings)); }

let userRules = loadUserRules();

/* ============================== Marauder client ============================== */

const BAUD = 115200;

async function connect() {
  if (!("serial" in navigator)) {
    alert("Web Serial is not available. Use Chrome/Edge on Android or desktop (HTTPS or localhost).");
    return;
  }
  try {
    S.port = await navigator.serial.requestPort();
    await S.port.open({ baudRate: BAUD });
  } catch (e) {
    console.warn("connect failed", e);
    return;
  }
  S.connected = true;
  setStatus("CONNECTED", true);
  scanBtn.disabled = false;
  requestWakeLock();
  readLoop();
  sendCmd("stopscan\n"); // ensure idle
}

async function disconnect() {
  S.scanWanted = false;
  S.connected = false;
  try { if (S.reader) await S.reader.cancel(); } catch (e) {}
  try { await S.port.close(); } catch (e) {}
  S.port = null;
  setStatus("DISCONNECTED", false);
  scanBtn.disabled = true;
  releaseWakeLock();
}

async function readLoop() {
  const decoder = new TextDecoderStream();
  S.port.readable.pipeTo(decoder.writable).catch(() => {});
  S.reader = decoder.readable.getReader();
  try {
    while (S.connected) {
      const { value, done } = await S.reader.read();
      if (done) break;
      if (value) for (const ch of value) feedChar(ch);
    }
  } catch (e) { /* port closed */ }
  if (S.connected) disconnect();
}

function sendCmd(cmd) {
  if (!S.port || !S.port.writable) return;
  const writer = S.port.writable.getWriter();
  writer.write(new TextEncoder().encode(cmd)).finally(() => writer.releaseLock());
}

function feedChar(c) {
  if (c === "\n" || c === "\r") {
    if (S.lineBuf) { handleLine(S.lineBuf); S.lineBuf = ""; }
  } else if (S.lineBuf.length < 256) {
    S.lineBuf += c;
  } else {
    S.lineBuf = "";
  }
}

/* ---------------------------- protocol scheduler ---------------------------- */

function tickJobs() {
  if (!S.connected) return;
  const now = Date.now();

  if (!S.scanWanted && S.scanActive) {
    sendCmd("stopscan\n");
    S.scanActive = false;
    S.scanCmdAt = 0;
    updateScanUI();
  }

  if (S.scanWanted && !S.scanActive) {
    const retry = S.scanCmdAt === 0 || now - S.scanCmdAt >= 1500;
    if (retry) {
      if (S.scanCmdAt !== 0 && settings.stations && !S.scanallFallbackDone) {
        S.scanallFallbackDone = true; // scanall unsupported -> fall back
      }
      if (S.scanCmdAt === 0) sendCmd("clearlist -a\n");
      sendCmd(settings.stations && !S.scanallFallbackDone ? "scanall\n" : "sniffbeacon\n");
      S.scanCmdAt = now;
    }
  }

  if (S.scanWanted && S.scanActive && now >= S.nextPollAt) {
    S.nextPollAt = now + 2000;
    sendCmd(S.pollToggle && settings.stations && !S.scanallFallbackDone ? "list -c\n" : "list -a\n");
    S.pollToggle = !S.pollToggle;
  }

  if (!S.enrichBusy && S.enrichQueue.length && S.scanActive && settings.enrich) {
    const slot = S.enrichQueue.shift();
    const rec = findApBySlot(slot);
    if (rec && !rec.macKnown && !rec.enriched) {
      S.enrich = { slot, rec };
      sendCmd(`info -a ${slot}\n`);
      S.enrichBusy = true;
      S.enrichDeadline = now + 2500;
      S.parserState = "info";
    }
  }

  if (S.enrichBusy && now > S.enrichDeadline) finishEnrich();
}

setInterval(tickJobs, 200);

function startScan() {
  S.scanWanted = true;
  S.scanActive = false;
  S.scanCmdAt = 0;
  S.nextPollAt = Date.now() + 2000;
  updateScanUI();
}

function stopScan() {
  S.scanWanted = false;
  updateScanUI();
}

/* ---------------------------- line parsing ---------------------------- */

function handleLine(raw) {
  let s = raw.trim();
  if (!s) return;

  if (s.startsWith("#")) {
    const cmd = s.slice(1);
    if (cmd.startsWith("list -a")) { S.parserState = "listA"; S.inStationSection = false; }
    else if (cmd.startsWith("list -c")) { S.parserState = "listC"; S.inStationSection = false; }
    else if (cmd.startsWith("info -a")) { S.parserState = "info"; }
    else S.parserState = "idle";
    return;
  }

  // "StartingBeacon sniff. Stop with stopscan" / "Scanning for APs and Stations. Stop with stopscan"
  if (s.startsWith("Starting") || s.includes("Stop with stopscan")) {
    S.scanActive = true;
    updateScanUI();
    return;
  }

  if (!s.startsWith("[") && s.includes("selected") && S.parserState !== "idle") {
    if (S.parserState === "info") finishEnrich();
    else S.parserState = "idle";
    return;
  }

  switch (S.parserState) {
    case "listA": {
      const ap = parseApLine(s);
      if (ap) { handleApLine(ap); return; }
      break;
    }
    case "listC": {
      const hdr = parseStationHeader(s);
      if (hdr) { S.staParent = hdr; S.inStationSection = true; return; }
      if (S.inStationSection) {
        const sta = parseStationEntry(s);
        if (sta) { handleStationLine(sta); return; }
        const ap = parseApLine(s);
        if (ap) { S.parserState = "listA"; handleApLine(ap); return; }
      }
      break;
    }
    case "info":
      handleInfoLine(s);
      return;
  }

  // fallbacks
  if (s.startsWith("[") && s.includes("[CH:")) { const ap = parseApLine(s); if (ap) handleApLine(ap); return; }
  if (s.startsWith("[") && s.includes("[RSSI:")) { const ble = parseBleLine(s); if (ble) handleBleLine(ble); return; }
  if (s.startsWith("[") && S.inStationSection) { const sta = parseStationEntry(s); if (sta) handleStationLine(sta); }
}

// "[12][CH:6] My AP -50" / "... -50 (selected)" / "[3][CH:6]  -71" (hidden)
function parseApLine(s) {
  const m = s.match(/^\[(\d+)\]\[CH:(\d+)\]\s(.*?)(?:\s\(selected\))?$/);
  if (!m) return null;
  const rest = m[3];
  const sp = rest.lastIndexOf(" ");
  if (sp < 0) return null;
  const rssi = parseInt(rest.slice(sp + 1), 10);
  if (isNaN(rssi)) return null;
  return { idx: +m[1], ch: +m[2], ssid: rest.slice(0, sp).trim(), rssi };
}

// "[4] MyAP -52:"
function parseStationHeader(s) {
  const m = s.match(/^\[(\d+)\]\s(.*):$/);
  if (!m) return null;
  let name = m[2].trim();
  const sp = name.lastIndexOf(" ");
  if (sp >= 0 && !isNaN(parseInt(name.slice(sp + 1), 10))) name = name.slice(0, sp).trim();
  return name;
}

// "  [3] aa:bb:cc:dd:ee:ff"
function parseStationEntry(s) {
  const m = s.trim().match(/^\[(\d+)\]\s([0-9a-fA-F:]{17})/);
  if (!m) return null;
  // Marauder lists frame destinations too; group (multicast/broadcast) MACs are not devices
  if (parseInt(m[2].slice(0, 2), 16) & 1) return null;
  return { idx: +m[1], mac: m[2].toLowerCase() };
}

// "[0][RSSI:-70] Device Name"
function parseBleLine(s) {
  const m = s.match(/^\[(\d+)\]\[RSSI:(-?\d+)\]\s(.*)$/);
  if (!m) return null;
  return { idx: +m[1], rssi: +m[2], name: m[3].trim() };
}

/* ---------------------------- device db ---------------------------- */

function devKey(rec) { return rec.type + "|" + (rec.mac || rec.ssid); }

function upsert(recIn) {
  const key = devKey(recIn);
  let rec = S.devices.get(key);
  const isNew = !rec;
  if (isNew) {
    rec = { ...recIn, firstSeen: Date.now(), ruleId: null, ruleLabel: null, watched: false, muted: false, enriched: false };
    S.devices.set(key, rec);
    S.seenTotal++;
  } else {
    rec.rssi = recIn.rssi;
    rec.ch = recIn.ch ?? rec.ch;
    if (recIn.slot !== undefined) rec.slot = recIn.slot;
  }
  rec.lastSeen = Date.now();
  classify(rec);
  if (isNew && rec.type === "AP" && !rec.macKnown && rec.slot !== undefined) {
    S.enrichQueue.push(rec.slot);
  }
  return { rec, isNew };
}

function classify(rec) {
  const key = rec.mac || rec.ssid;
  rec.watched = isWatched(key) || isWatched(rec.ssid);
  rec.muted = isMuted(key) || isMuted(rec.ssid);
  rec.ruleId = null; rec.ruleLabel = null;
  if (rec.muted) return;
  const m = matchRules(rec.mac, rec.macKnown, rec.ssid, settings.builtin, userRules);
  if (m) { rec.ruleId = m.id; rec.ruleLabel = m.label; }
  else if (rec.watched) { rec.ruleId = "watch"; rec.ruleLabel = "Watched"; }
}

function reclassifyAll() {
  for (const rec of S.devices.values()) classify(rec);
}

function findApBySlot(slot) {
  for (const rec of S.devices.values())
    if (rec.type === "AP" && rec.slot === slot && !rec.macKnown && !rec.enriched) return rec;
  return null;
}

function handleApLine(ap) {
  const { rec, isNew } = upsert({
    type: "AP", ssid: ap.ssid || "(hidden)", rssi: ap.rssi, ch: ap.ch, slot: ap.idx,
    mac: null, macKnown: false, brand: "", security: "",
  });
  queueRender();
  fireEvent(rec, isNew);
}

function handleStationLine(sta) {
  const { rec, isNew } = upsert({
    type: "STA", ssid: S.staParent || "", mac: sta.mac, macKnown: true,
    rssi: -128, ch: 0, brand: "", security: "",
  });
  queueRender();
  fireEvent(rec, isNew);
}

function handleBleLine(ble) {
  const { rec, isNew } = upsert({
    type: "BLE", ssid: ble.name || "(unknown)", mac: null, macKnown: false,
    rssi: ble.rssi, ch: 0, brand: "", security: "",
  });
  queueRender();
  fireEvent(rec, isNew);
}

function handleInfoLine(s) {
  if (!S.enrich) { S.parserState = "idle"; return; }
  const rec = S.enrich.rec;
  let m;
  if ((m = s.match(/^BSSID:\s*([0-9a-fA-F:]{17})/))) {
    rec.mac = m[1].toLowerCase(); rec.macKnown = true;
  } else if ((m = s.match(/^Brand:\s*(.+)$/))) {
    rec.brand = m[1].trim().slice(0, 24);
  } else if ((m = s.match(/^Security:\s*(.+)$/))) {
    rec.security = m[1].trim().slice(0, 16);
    finishEnrich();
  } else if ((m = s.match(/^RSSI:\s*(-?\d+)/))) {
    rec.rssi = +m[1];
  }
}

function finishEnrich() {
  if (S.enrich) {
    const rec = S.enrich.rec;
    rec.enriched = true;
    classify(rec);
    fireEvent(rec, false);
  }
  S.enrich = null;
  S.enrichBusy = false;
  S.parserState = "idle";
  queueRender();
}

/* ---------------------------- watch / mute ---------------------------- */

function isWatched(v) { return watchSet.has(normEntry(v)); }
function isMuted(v) { return muteSet.has(normEntry(v)); }
function normEntry(v) { return (v || "").toLowerCase(); }

let watchSet = new Set(JSON.parse(localStorage.getItem("flipcop_watch") || "[]"));
let muteSet = new Set(JSON.parse(localStorage.getItem("flipcop_mute") || "[]"));

function toggleWatch(key) {
  const k = normEntry(key);
  if (watchSet.has(k)) watchSet.delete(k); else watchSet.add(k);
  localStorage.setItem("flipcop_watch", JSON.stringify([...watchSet]));
  reclassifyAll(); queueRender();
}
function toggleMute(key) {
  const k = normEntry(key);
  if (muteSet.has(k)) muteSet.delete(k); else muteSet.add(k);
  localStorage.setItem("flipcop_mute", JSON.stringify([...muteSet]));
  reclassifyAll(); queueRender();
}

/* ---------------------------- events / alerts ---------------------------- */

function fireEvent(rec, isNew) {
  if (isNew) csvRow(rec);
  if (rec.ruleId) {
    const now = Date.now();
    const last = S.lastAlertByKey.get(devKey(rec)) || 0;
    if (now - last > settings.cooldownS * 1000) {
      S.lastAlertByKey.set(devKey(rec), now);
      csvRow(rec);
      raiseAlert(rec);
    }
  }
}

function raiseAlert(rec) {
  S.alertSeq++;
  const text = `${rec.ruleLabel}: ${rec.ssid || rec.mac}`;
  S.alerts.unshift({ t: new Date(), text, rssi: rec.rssi, mac: rec.mac });
  if (S.alerts.length > 200) S.alerts.pop();
  showAlertBanner(text);
  renderAlerts();
  if (settings.notif && typeof Notification !== "undefined" && Notification.permission === "granted") {
    try { new Notification("FlipCop: " + rec.ruleLabel, { body: text, tag: "flipcop", renotify: true }); } catch (e) {}
  }
  if (settings.vibro && navigator.vibrate) navigator.vibrate([120, 80, 120, 80, 240]);
  if (settings.sound) beep();
}

let audioCtx = null;
function beep() {
  try {
    audioCtx = audioCtx || new (window.AudioContext || window.webkitAudioContext)();
    const t = audioCtx.currentTime;
    [[880, 0], [1245, 0.12], [880, 0.24]].forEach(([f, dt]) => {
      const o = audioCtx.createOscillator(), g = audioCtx.createGain();
      o.frequency.value = f; o.type = "square";
      g.gain.setValueAtTime(0.08, t + dt);
      g.gain.exponentialRampToValueAtTime(0.001, t + dt + 0.1);
      o.connect(g).connect(audioCtx.destination);
      o.start(t + dt); o.stop(t + dt + 0.11);
    });
  } catch (e) {}
}

function csvRow(rec) {
  const mac = rec.macKnown ? rec.mac : "-";
  const ts = new Date().toISOString();
  const line = [ts, rec.type, mac, rec.ssid, rec.ch ?? "", rec.rssi > -128 ? rec.rssi : "", rec.brand || "-", rec.security || "-", rec.ruleLabel || "-", rec.watched ? 1 : 0]
    .map(v => String(v).replace(/,/g, ";")).join(",");
  S.csvRows.push(line);
  if (S.csvRows.length > 20000) S.csvRows.shift();
}

/* ---------------------------- UI ----------------============ */

const $ = id => document.getElementById(id);
const scanBtn = $("scanBtn");
let renderPending = false;

function queueRender() {
  if (renderPending) return;
  renderPending = true;
  requestAnimationFrame(() => { renderPending = false; renderList(); renderStats(); });
}

function setStatus(text, ok) {
  const el = $("status");
  el.textContent = text;
  el.className = "status " + (ok ? "connected" : "disconnected");
}

function updateScanUI() {
  scanBtn.textContent = S.scanWanted ? "STOP SCAN" : "START SCAN";
  scanBtn.classList.toggle("danger", S.scanWanted);
}

function renderStats() {
  let ap = 0, sta = 0, hits = 0;
  for (const rec of S.devices.values()) {
    if (rec.type === "AP") ap++;
    else if (rec.type === "STA") sta++;
    if (rec.ruleId) hits++;
  }
  $("statAP").textContent = ap;
  $("statSTA").textContent = sta;
  $("statHits").textContent = hits;
  $("statSeen").textContent = S.seenTotal;
  $("devCount").textContent = S.devices.size ? `(${S.devices.size})` : "";
  $("alertCount").textContent = S.alerts.length ? `(${S.alerts.length})` : "";
}

function renderList() {
  const ul = $("devList");
  const recs = [...S.devices.values()].sort((a, b) => {
    const ha = a.ruleId ? 1 : 0, hb = b.ruleId ? 1 : 0;
    if (ha !== hb) return hb - ha;
    if (a.watched !== b.watched) return b.watched - a.watched;
    return (b.rssi > -128 ? b.rssi : -128) - (a.rssi > -128 ? a.rssi : -128);
  });
  ul.innerHTML = "";
  for (const rec of recs.slice(0, 300)) {
    const li = document.createElement("li");
    li.className = rec.ruleId ? "hit" : rec.muted ? "muted" : "";
    const flag = rec.ruleId ? "!" : rec.watched ? "W" : rec.muted ? "M" : rec.type === "STA" ? "s" : rec.type === "BLE" ? "b" : "·";
    const name = rec.type === "STA" ? rec.mac : rec.ssid;
    const rssi = rec.rssi > -128 ? rec.rssi : "";
    const sub = [rec.brand, rec.security, rec.ruleLabel].filter(Boolean).join(" · ");
    li.innerHTML = `<span class="flag">${flag}</span>
      <span class="name">${esc(name)}</span>
      <span class="rssi">${rssi}</span>
      ${sub ? `<span class="sub">${esc(sub)}</span>` : ""}`;
    li.onclick = () => {
      const key = rec.macKnown ? rec.mac : rec.ssid;
      if (confirm(`Watch or mute?\nOK = watch, Cancel = mute\n\n${key}`)) toggleWatch(key);
      else toggleMute(key);
    };
    ul.appendChild(li);
  }
}

function renderAlerts() {
  const ul = $("alertLog");
  ul.innerHTML = S.alerts.map(a =>
    `<li><span class="t">${a.t.toLocaleTimeString()}</span> <b>${esc(a.text)}</b> <span class="rssi">${a.rssi > -128 ? a.rssi + "dBm" : ""}</span></li>`).join("");
}

function showAlertBanner(text) {
  $("alertText").textContent = text;
  const b = $("alertBanner");
  b.classList.remove("hidden");
  clearTimeout(showAlertBanner._t);
  showAlertBanner._t = setTimeout(() => b.classList.add("hidden"), 4000);
}

function esc(s) { const d = document.createElement("div"); d.textContent = s ?? ""; return d.innerHTML; }

/* ---------------------------- radar ---------------------------- */

const radar = $("radar");
const rctx = radar.getContext("2d");
let sweep = 0;
const blipAngle = rec => {
  let h = 2166136261;
  const s = rec.macKnown ? rec.mac : rec.ssid || "";
  for (let i = 0; i < s.length; i++) { h ^= s.charCodeAt(i); h = Math.imul(h, 16777619); }
  return ((h >>> 8) & 0xff) / 255 * Math.PI * 2;
};
const blipRadius = rec => {
  let r = rec.rssi;
  if (r <= -128) return 0.92;
  r = Math.max(-90, Math.min(-30, r));
  return 0.15 + (1 - (r + 90) / 60) * 0.85;
};

function drawRadar() {
  const w = radar.width, h = radar.height;
  const cx = w / 2, cy = h / 2, R = Math.min(w, h) / 2 - 24;
  rctx.clearRect(0, 0, w, h);
  // rings
  rctx.strokeStyle = "#1c4"; rctx.globalAlpha = 0.25;
  [0.33, 0.66, 1].forEach(f => { rctx.beginPath(); rctx.arc(cx, cy, R * f, 0, 7); rctx.stroke(); });
  rctx.globalAlpha = 1;
  // blips
  for (const rec of S.devices.values()) {
    const a = blipAngle(rec), r = blipRadius(rec) * R;
    const x = cx + Math.sin(a) * r, y = cy - Math.cos(a) * r;
    if (rec.muted) continue;
    if (rec.ruleId) {
      rctx.fillStyle = "#f36"; rctx.beginPath(); rctx.arc(x, y, 5, 0, 7); rctx.fill();
      rctx.strokeStyle = "#f36"; rctx.beginPath(); rctx.arc(x, y, 9, 0, 7); rctx.stroke();
    } else if (rec.watched) {
      rctx.fillStyle = "#fd0"; rctx.fillRect(x - 2, y - 2, 5, 5);
    } else {
      const age = (Date.now() - rec.lastSeen) / 1000;
      rctx.fillStyle = rec.type === "STA" ? "#0cf" : "#4f6";
      rctx.globalAlpha = Math.max(0.25, 1 - age / 20);
      rctx.beginPath(); rctx.arc(x, y, 3, 0, 7); rctx.fill();
      rctx.globalAlpha = 1;
    }
  }
  // sweep
  sweep = (sweep + 0.05) % (Math.PI * 2);
  rctx.strokeStyle = "#1f5"; rctx.lineWidth = 2;
  rctx.beginPath(); rctx.moveTo(cx, cy);
  rctx.lineTo(cx + Math.sin(sweep) * R, cy - Math.cos(sweep) * R); rctx.stroke();
  rctx.lineWidth = 1;
  for (let t = 1; t <= 5; t++) {
    const a = sweep - t * 0.12;
    rctx.globalAlpha = 0.4 - t * 0.07;
    rctx.beginPath(); rctx.moveTo(cx, cy);
    rctx.lineTo(cx + Math.sin(a) * R, cy - Math.cos(a) * R); rctx.stroke();
  }
  rctx.globalAlpha = 1;
  // center
  rctx.fillStyle = "#1f5"; rctx.beginPath(); rctx.arc(cx, cy, 3, 0, 7); rctx.fill();
  requestAnimationFrame(drawRadar);
}
requestAnimationFrame(drawRadar);

/* ---------------------------- wake lock ---------------------------- */

async function requestWakeLock() {
  try { S.wakeLock = await navigator.wakeLock.request("screen"); } catch (e) {}
}
function releaseWakeLock() { try { S.wakeLock?.release(); } catch (e) {} S.wakeLock = null; }
document.addEventListener("visibilitychange", () => {
  if (document.visibilityState === "visible" && S.connected) requestWakeLock();
});

/* ---------------------------- wiring ---------------------------- */

$("connectBtn").onclick = () => S.connected ? disconnect() : connect();
scanBtn.onclick = () => { if (S.scanWanted) { stopScan(); sendCmd("stopscan\n"); } else startScan(); };

document.querySelectorAll(".tab").forEach(t => t.onclick = () => {
  document.querySelectorAll(".tab").forEach(x => x.classList.remove("active"));
  document.querySelectorAll(".tab-page").forEach(x => x.classList.remove("active"));
  t.classList.add("active");
  $("tab-" + t.dataset.tab).classList.add("active");
});

$("stationsChk").checked = settings.stations;
$("stationsChk").onchange = e => { settings.stations = e.target.checked; saveSettings(); };
$("enrichChk").checked = settings.enrich;
$("enrichChk").onchange = e => { settings.enrich = e.target.checked; saveSettings(); };
$("notifChk").checked = settings.notif;
$("notifChk").onchange = e => {
  settings.notif = e.target.checked; saveSettings();
  if (settings.notif && typeof Notification !== "undefined" && Notification.permission === "default")
    Notification.requestPermission();
};
$("soundChk").checked = settings.sound;
$("soundChk").onchange = e => { settings.sound = e.target.checked; saveSettings(); };
$("vibroChk").checked = settings.vibro;
$("vibroChk").onchange = e => { settings.vibro = e.target.checked; saveSettings(); };
$("builtinChk").checked = settings.builtin;
$("builtinChk").onchange = e => { settings.builtin = e.target.checked; saveSettings(); reclassifyAll(); queueRender(); };

$("rulesBox").value = userRulesToText(userRules);
$("saveRulesBtn").onclick = () => {
  userRules = parseUserRulesText($("rulesBox").value);
  saveUserRules(userRules);
  reclassifyAll(); queueRender();
  alert(`Saved ${userRules.length} rules.`);
};

$("builtinList").innerHTML = BUILTIN_RULES.map(([l, o, s]) =>
  `<li><code>${o ? "OUI " + o : "SSID ~" + s}</code> ${l}</li>`).join("");

$("exportBtn").onclick = () => {
  const blob = new Blob([S.csvHeader + S.csvRows.join("\n") + "\n"], { type: "text/csv" });
  const a = document.createElement("a");
  a.href = URL.createObjectURL(blob);
  a.download = `flipcop_${new Date().toISOString().replace(/[:T]/g, "-").slice(0, 19)}.csv`;
  a.click();
};

$("clearBtn").onclick = () => {
  S.devices.clear(); S.enrichQueue = []; S.seenTotal = 0;
  sendCmd("clearlist -a\n");
  queueRender();
};

/* ---------------------------- service worker ---------------------------- */

if ("serviceWorker" in navigator) {
  navigator.serviceWorker.register("sw.js").catch(() => {});
}
