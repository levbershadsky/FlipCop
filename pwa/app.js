// FlipCop dashboard: Flipper link (Bluetooth, phone_link.js) or a Marauder board
// driven directly over Web Serial; HUD radar, device list, timeline, alerts.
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
  safe: false,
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
  setMode("usb");
  addTimeline("link", "USB board connected");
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
  addTimeline("link", "USB board disconnected");
  renderLink();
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
  onHit(rec, `${rec.ruleLabel}: ${rec.ssid || rec.mac}`);
}

let audioCtx = null;
// Browsers only start audio from a user gesture: call from a tap so later
// alert beeps (which arrive from Bluetooth/serial, not taps) can play.
function unlockAudio() {
  try {
    audioCtx = audioCtx || new (window.AudioContext || window.webkitAudioContext)();
    if (audioCtx.state === "suspended") audioCtx.resume();
  } catch (e) {}
}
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

/* ============================== Mode: Flipper link / USB ============================== */

// "flipper": devices come from FlipCop on the Flipper over Bluetooth (phone_link.js).
// "usb": this page drives a Marauder board itself over Web Serial (code above).
let mode = null;
const F = { model: new PhoneLink.FlipperModel(), transport: null, state: "offline" };
const TL = []; // timeline, newest first
const TL_MAX = 200;

function setMode(m) {
  mode = m;
  $("rulesFlipperNote").hidden = m !== "flipper";
  $("rulesUsb").hidden = m === "flipper";
  queueRender();
}

function currentDevices() {
  return mode === "flipper" ? [...F.model.devices.values()] : [...S.devices.values()];
}

function recKey(rec) { return mode === "flipper" ? "f" + rec.slot : devKey(rec); }

function findRec(key) {
  if (!key) return null;
  if (key[0] === "f") return mode === "flipper" ? F.model.devices.get(+key.slice(1)) || null : null;
  return S.devices.get(key) || null;
}

async function connectFlipper() {
  if (F.transport && F.state !== "offline" && F.state !== "error") {
    F.transport.disconnect();
    return;
  }
  if (S.connected) await disconnect();
  if (!F.transport) {
    F.transport = new PhoneLink.FlipperTransport({ onMessage: onFlipperMessage, onState: onFlipperState });
  }
  if (!F.transport.available) {
    alert("This browser has no Web Bluetooth. On iPhone, open this page in the Bluefy browser; on Android or desktop use Chrome.");
    return;
  }
  try {
    await F.transport.connect();
  } catch (e) {
    if (!e || e.name !== "NotFoundError") alert("Could not connect to the Flipper: " + ((e && e.message) || e));
  }
}

function onFlipperState(st) {
  const prev = F.state;
  F.state = st;
  if (st === "linked") {
    // The Flipper answers SYNC with a full snapshot: start from a clean slate
    F.model.devices.clear();
    setMode("flipper");
    addTimeline("link", "Flipper linked" + (F.transport && F.transport.name ? " · " + F.transport.name : ""));
    requestWakeLock();
  } else if (st === "reconnecting" && prev === "linked") {
    addTimeline("link", "Link lost · reconnecting");
  } else if (st === "offline" && prev !== "offline") {
    addTimeline("link", "Flipper disconnected");
  }
  renderLink();
  queueRender();
}

function onFlipperMessage(msg) {
  for (const e of F.model.apply(msg)) {
    if (e.kind === "new") csvRow(e.rec);
    else if (e.kind === "alert") onHit(e.rec, e.text);
    else if (e.kind === "watched") addTimeline("watch", `WATCH ${e.rec.ssid || e.rec.mac} seen`, "WATCH device seen");
    else if (e.kind === "scan") addTimeline("scan", e.on ? "Scan running" : "Scan paused");
  }
  queueRender();
}

function sendFlipper(kind, arg) {
  if (!F.transport || F.state !== "linked") return;
  F.transport.send(PhoneLink.encodeCommand(kind, arg)).catch(err => console.warn("send failed", err));
}

/* ---------------------------- actions (both modes) ---------------------------- */

function actToggle(rec, watch) {
  if (!rec) return;
  if (mode === "flipper") {
    sendFlipper(watch ? "watch" : "mute", rec.slot);
  } else {
    const key = rec.macKnown ? rec.mac : rec.ssid;
    if (watch) toggleWatch(key); else toggleMute(key);
  }
}

function scanRunning() {
  if (mode === "flipper") {
    const st = F.model.status && F.model.status.state;
    return st === "scanning" || st === "starting";
  }
  return S.scanWanted;
}

function actScan() {
  if (mode === "flipper" && F.state === "linked") {
    sendFlipper("scan", !scanRunning());
  } else if (mode === "usb" && S.connected) {
    if (S.scanWanted) { stopScan(); sendCmd("stopscan\n"); addTimeline("scan", "Scan stopped"); }
    else { startScan(); addTimeline("scan", "Scan started"); }
  } else {
    switchTab("setup");
  }
}

/* ---------------------------- alerts / timeline ---------------------------- */

let alertRecKey = null;

function onHit(rec, text) {
  S.alerts.unshift({ t: new Date(), text, rssi: rec ? rec.rssi : -128, mac: rec ? rec.mac : null });
  if (S.alerts.length > 200) S.alerts.pop();
  const rssi = rec && rec.rssi > -128 ? ` · ${rec.rssi} dBm` : "";
  const label = rec && rec.ruleLabel ? rec.ruleLabel : text.replace(/: .*$/, "");
  addTimeline("hit", `HIT ${text}${rssi}`, `HIT ${label}${rssi}`);
  showAlertCard(rec, text);
  notifyUser(text);
}

function notifyUser(text) {
  if (settings.notif && typeof Notification !== "undefined" && Notification.permission === "granted") {
    try { new Notification("FlipCop", { body: text, tag: "flipcop", renotify: true }); } catch (e) {}
  }
  if (settings.vibro && navigator.vibrate) navigator.vibrate([120, 80, 120, 80, 240]);
  if (settings.sound) beep();
}

// safeText: what to show instead while Safe mode is on (identifying entries)
function addTimeline(kind, text, safeText) {
  TL.unshift({ t: Date.now(), kind, text, safeText: safeText || text });
  if (TL.length > TL_MAX) TL.pop();
  queueRender();
}

function showAlertCard(rec, text) {
  alertRecKey = rec ? recKey(rec) : null;
  const watched = rec && rec.watched && !isRuleHit(rec);
  $("alertKicker").textContent = watched ? "⚠ WATCHED DEVICE" : "⚠ WATCH RULE MATCH";
  $("alertTitle").textContent = rec ? (rec.ruleLabel && !watched ? rec.ruleLabel : displayName(rec)) : maskText(text);
  $("alertMeta").textContent = rec ? metaLine(rec) : "";
  $("alertDetails").disabled = !rec;
  $("alertMute").disabled = !rec;
  $("alertCard").hidden = false;
  clearTimeout(showAlertCard._t);
  showAlertCard._t = setTimeout(hideAlertCard, 15000);
}

function hideAlertCard() { $("alertCard").hidden = true; }

/* ---------------------------- presentation helpers ---------------------------- */

// Safe mode hides identifying text on screen (for screenshots); CSV keeps it.
function maskSsid(s) {
  if (!settings.safe || !s) return s;
  return s.slice(0, 2) + "•".repeat(Math.min(6, Math.max(3, s.length - 2)));
}
function maskMac(m) {
  if (!m) return m;
  return settings.safe ? m.slice(0, 8) + ":••:••:••" : m;
}
function maskText(t) { return settings.safe ? (t || "").replace(/: .*$/, ": ••••") : t; }

function displayName(rec) {
  if (rec.type === "STA") return maskMac(rec.mac) || "(station)";
  if (rec.type === "AP" && (!rec.ssid || rec.ssid === "(hidden)")) return "(hidden SSID)";
  return maskSsid(rec.ssid) || maskMac(rec.mac) || "(unknown)";
}

const isRuleHit = rec => !!rec.ruleId && rec.ruleId !== "watch" && rec.ruleId !== 255;

// Log-distance path loss, d = 10^((P1m - rssi) / (10 n)). Wi-Fi radios transmit
// far hotter than BLE beacons, so each gets its own 1 m reference. Rough by nature:
// walls, bodies and antennas easily move this by 2x either way.
const PATH = { wifi: { p1m: -40, n: 3.0 }, ble: { p1m: -59, n: 2.5 } };
function distM(rssi, type) {
  if (rssi == null || rssi <= -128) return null;
  const m = type === "BLE" ? PATH.ble : PATH.wifi;
  return Math.pow(10, (m.p1m - rssi) / (10 * m.n));
}
function distLabel(rssi, type) {
  const d = distM(rssi, type);
  if (d == null) return "";
  if (d >= 100) return "100 m+";
  if (d < 5) return "<5 m";
  return "~" + Math.round(d / 5) * 5 + " m";
}

function badgeOf(rec) {
  if (isRuleHit(rec)) return { cls: "b-high", text: "HIGH · " + (rec.ruleLabel || "RULE").toUpperCase() };
  if (rec.watched) return { cls: "b-watch", text: "WATCHED" };
  if (rec.muted) return { cls: "b-none", text: "MUTED" };
  return { cls: "b-none", text: [rec.type, rec.brand].filter(Boolean).join(" · ").toUpperCase() };
}

function barsOf(rssi) {
  const n = rssi <= -128 ? 0 : rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : rssi >= -85 ? 1 : 0;
  return '<span class="bars">' + [4, 7, 10, 13].map((h, i) =>
    `<i class="${i < n ? "f" : ""}" style="height:${h}px"></i>`).join("") + "</span>";
}

const dbm = rssi => (rssi > -128 ? `${rssi} dBm`.replace("-", "−") : "— dBm");

function metaLine(rec) {
  return [maskMac(rec.mac), rec.rssi > -128 ? dbm(rec.rssi) : null, distLabel(rec.rssi, rec.type) || null, rec.ch ? "ch " + rec.ch : null]
    .filter(Boolean).join(" · ");
}

function ago(ms) {
  const s = Math.max(0, Math.round((Date.now() - ms) / 1000));
  if (s < 90) return s + "s ago";
  if (s < 5400) return Math.round(s / 60) + "m ago";
  return Math.round(s / 3600) + "h ago";
}

function esc(s) { const d = document.createElement("div"); d.textContent = s ?? ""; return d.innerHTML; }

/* ---------------------------- rendering ---------------------------- */

const $ = id => document.getElementById(id);
let renderPending = false;
let activeTab = "radar";
let filter = "all";
let sheetKey = null;

function queueRender() {
  if (renderPending) return;
  renderPending = true;
  requestAnimationFrame(() => {
    renderPending = false;
    renderStats();
    renderLink();
    if (activeTab === "devices") renderList();
    if (activeTab === "timeline") renderTimeline();
    if (sheetKey) renderSheet();
  });
}

function updateScanUI() { queueRender(); }

function renderLink() {
  const chip = $("linkChip");
  let text = "OFFLINE", cls = "chip off";
  if (mode === "flipper" || (F.state !== "offline" && F.state !== "error")) {
    if (F.state === "linked") { text = "FLIPPER LINKED"; cls = "chip ok"; }
    else if (F.state === "connecting") { text = "CONNECTING"; cls = "chip warn"; }
    else if (F.state === "reconnecting") { text = "RECONNECTING"; cls = "chip warn"; }
    else if (F.state === "error") { text = "LINK ERROR"; cls = "chip warn"; }
  } else if (S.connected) {
    text = "USB · MARAUDER"; cls = "chip ok";
  }
  chip.textContent = text;
  chip.className = cls;
  const linked = F.state === "linked" || F.state === "reconnecting" || F.state === "connecting";
  $("flipperState").textContent = F.state.toUpperCase();
  $("flipperBtn").textContent = linked ? "DISCONNECT" : "CONNECT FLIPPER";
  $("usbState").textContent = S.connected ? "CONNECTED" : "OFF";
  $("usbBtn").textContent = S.connected ? "DISCONNECT" : "CONNECT USB";
  $("clearBtn").textContent = mode === "flipper" ? "RESYNC" : "CLEAR";
}

function scanInfo() {
  if (mode === "flipper") {
    if (F.state !== "linked" || !F.model.status) return { value: "—", label: "SCAN", live: false };
    const st = F.model.status.state;
    if (st === "scanning") return { value: "LIVE", label: "SCANNING", live: true };
    if (st === "starting") return { value: "START", label: "STARTING", live: false };
    if (st === "nouart") return { value: "NO BOARD", label: "CHECK WIFI BOARD", live: false };
    return { value: "PAUSED", label: "TAP TO SCAN", live: false };
  }
  if (mode === "usb" && S.connected) {
    if (!S.scanWanted) return { value: "PAUSED", label: "TAP TO SCAN", live: false };
    return S.scanActive ? { value: "LIVE", label: "SCANNING", live: true } : { value: "START", label: "STARTING", live: false };
  }
  return { value: "—", label: "CONNECT", live: false };
}

function renderStats() {
  const recs = currentDevices();
  let hits = 0;
  for (const r of recs) if (isRuleHit(r)) hits++;
  $("statSeen").textContent = recs.length;
  $("statHits").textContent = hits;
  $("hitTile").className = "stat" + (hits ? " hit" : "");
  const si = scanInfo();
  $("statScan").textContent = si.value;
  $("statScanLbl").textContent = si.label;
  $("scanTile").className = "stat scan-tile" + (si.live ? " live" : "");
  const hint = $("radarHint");
  if (!mode || (mode === "flipper" && F.state === "offline")) {
    hint.textContent = "Connect your Flipper in SETUP."; hint.hidden = false;
  } else if (!recs.length) {
    hint.textContent = si.live ? "Listening…" : "No devices yet. Tap SCAN to start."; hint.hidden = false;
  } else {
    hint.hidden = true;
  }
}

function sortRecs(recs) {
  return recs.sort((a, b) => {
    const ha = isRuleHit(a) ? 1 : 0, hb = isRuleHit(b) ? 1 : 0;
    if (ha !== hb) return hb - ha;
    if (a.watched !== b.watched) return b.watched - a.watched;
    if (a.muted !== b.muted) return a.muted - b.muted;
    return (b.rssi > -128 ? b.rssi : -999) - (a.rssi > -128 ? a.rssi : -999);
  });
}

function renderList() {
  const all = currentDevices();
  const counts = { hits: 0, watch: 0, muted: 0 };
  for (const r of all) {
    if (isRuleHit(r)) counts.hits++;
    if (r.watched) counts.watch++;
    if (r.muted) counts.muted++;
  }
  $("cntAll").textContent = all.length || "";
  $("cntHits").textContent = counts.hits || "";
  $("cntWatch").textContent = counts.watch || "";
  $("cntMuted").textContent = counts.muted || "";
  const pick = { all: () => true, hits: isRuleHit, watch: r => r.watched, muted: r => r.muted }[filter];
  const recs = sortRecs(all.filter(pick)).slice(0, 300);
  $("devEmpty").hidden = recs.length > 0;
  $("devList").innerHTML = recs.map(rec => {
    const b = badgeOf(rec);
    const cls = isRuleHit(rec) ? "hit" : rec.watched ? "watch" : rec.muted ? "mute" : "";
    const right = [rec.security || rec.type, rec.ch ? "ch " + rec.ch : ""].filter(Boolean).join(" · ");
    const left = rec.rssi > -128 ? `${barsOf(rec.rssi)}${dbm(rec.rssi)} · ${distLabel(rec.rssi, rec.type)}` : "signal n/a";
    return `<div class="card dev ${cls}" data-k="${esc(recKey(rec))}">
      <div class="l1"><span class="name">${esc(displayName(rec))}</span><span class="badge ${b.cls}">${esc(b.text)}</span></div>
      <div class="l2"><span>${left}</span><span>${esc(right)}</span></div></div>`;
  }).join("");
}

function renderTimeline() {
  $("tlEmpty").hidden = TL.length > 0;
  const cls = { hit: "h", watch: "w", scan: "s", link: "l" };
  $("timeline").innerHTML = TL.map(e =>
    `<div class="ev"><span>${new Date(e.t).toLocaleTimeString([], { hour12: false })}</span>` +
    `<span class="${cls[e.kind] || ""}">${esc(settings.safe ? e.safeText : e.text)}</span></div>`).join("");
}

function openSheet(key) {
  sheetKey = key;
  renderSheet();
  $("sheet").hidden = false;
}

function closeSheet() {
  sheetKey = null;
  $("sheet").hidden = true;
}

function renderSheet() {
  const rec = findRec(sheetKey);
  if (!rec) { closeSheet(); return; }
  const b = badgeOf(rec);
  $("shName").textContent = displayName(rec);
  $("shBadge").textContent = b.text;
  $("shBadge").className = "badge " + b.cls;
  const rows = [
    ["Type", { AP: "Access point", STA: "Client device", BLE: "Bluetooth LE" }[rec.type] || rec.type],
    rec.type === "STA" ? ["Network", maskSsid(rec.ssid) || "—"] : null,
    ["MAC", maskMac(rec.mac) || "unknown"],
    ["Vendor", rec.brand || "—"],
    ["Signal", rec.rssi > -128 ? `${dbm(rec.rssi)}  ${distLabel(rec.rssi, rec.type)} (estimate)` : "n/a"],
    ["Channel", rec.ch || "—"],
    rec.type === "AP" ? ["Security", rec.security || "—"] : null,
    ["Rule", isRuleHit(rec) ? rec.ruleLabel : rec.watched ? "Watched" : "—"],
    ["First seen", ago(rec.firstSeen)],
    ["Last seen", ago(rec.lastSeen)],
  ].filter(Boolean);
  $("shRows").innerHTML = rows.map(([k, v]) => `<dt>${esc(k)}</dt><dd>${esc(String(v))}</dd>`).join("");
  $("shWatch").textContent = rec.watched ? "UNWATCH" : "WATCH";
  $("shWatch").className = "btn" + (rec.watched ? " on" : "");
  $("shMute").textContent = rec.muted ? "UNMUTE" : "MUTE";
  $("shMute").className = "btn" + (rec.muted ? " on" : "");
}

function switchTab(name) {
  activeTab = name;
  document.querySelectorAll(".tab").forEach(t => t.classList.toggle("on", t.dataset.tab === name));
  document.querySelectorAll(".page").forEach(p => p.classList.toggle("active", p.id === "tab-" + name));
  $("brandTitle").textContent = name === "radar" ? "FLIPCOP" : name.toUpperCase();
  queueRender();
}

/* ---------------------------- radar ---------------------------- */

const radar = $("radar");
const rctx = radar.getContext("2d");
let sweep = 0;
const LOG101 = Math.log10(101);
const RING_10 = Math.log10(11) / LOG101;
const RING_30 = Math.log10(31) / LOG101;

const blipAngle = rec => {
  let h = 2166136261;
  const s = rec.macKnown ? rec.mac : rec.ssid || "";
  for (let i = 0; i < s.length; i++) { h ^= s.charCodeAt(i); h = Math.imul(h, 16777619); }
  return ((h >>> 8) & 0xff) / 255 * Math.PI * 2;
};

// Radius on a log-distance scale: rings at ~10 m, ~30 m and 100 m+.
const blipRadius = rec => {
  const d = distM(rec.rssi, rec.type);
  if (d == null) return 0.95;
  return Math.max(0.06, Math.min(1, Math.log10(1 + d) / LOG101));
};

function sizeRadar() {
  const dpr = window.devicePixelRatio || 1;
  const w = Math.round((radar.clientWidth || 340) * dpr);
  if (radar.width !== w) { radar.width = w; radar.height = w; }
}

function drawRadar() {
  sizeRadar();
  const ctx = rctx, w = radar.width, dpr = window.devicePixelRatio || 1;
  const cx = w / 2, cy = w / 2, R = w / 2 - 6 * dpr;
  ctx.clearRect(0, 0, w, w);

  const bg = ctx.createRadialGradient(cx, cy, 0, cx, cy, R);
  bg.addColorStop(0, "rgba(28,111,163,.25)");
  bg.addColorStop(1, "rgba(10,42,68,0)");
  ctx.fillStyle = bg;
  ctx.beginPath(); ctx.arc(cx, cy, R, 0, 7); ctx.fill();

  ctx.strokeStyle = "rgba(63,184,232,.35)";
  ctx.lineWidth = dpr;
  ctx.beginPath(); ctx.arc(cx, cy, R, 0, 7); ctx.stroke();
  ctx.setLineDash([2 * dpr, 4 * dpr]);
  for (const f of [RING_10, RING_30]) { ctx.beginPath(); ctx.arc(cx, cy, R * f, 0, 7); ctx.stroke(); }
  ctx.setLineDash([]);
  ctx.strokeStyle = "rgba(63,184,232,.16)";
  ctx.beginPath(); ctx.moveTo(cx - R, cy); ctx.lineTo(cx + R, cy); ctx.moveTo(cx, cy - R); ctx.lineTo(cx, cy + R); ctx.stroke();

  ctx.font = `${8 * dpr}px ui-monospace, Menlo, monospace`;
  ctx.fillStyle = "#5f8fb2";
  ctx.fillText("~10 m", cx + 4 * dpr, cy - R * RING_10 - 3 * dpr);
  ctx.fillText("~30 m", cx + 4 * dpr, cy - R * RING_30 - 3 * dpr);
  ctx.fillText("100 m+", cx + 4 * dpr, cy - R + 10 * dpr);

  // Sweep wedge (fading trail) + leading edge
  sweep = (sweep + 0.03) % (Math.PI * 2);
  for (let i = 0; i < 18; i++) {
    const a0 = sweep - (i + 1) * 0.035, a1 = sweep - i * 0.035;
    ctx.fillStyle = `rgba(83,214,255,${0.2 * (1 - i / 18)})`;
    ctx.beginPath(); ctx.moveTo(cx, cy);
    ctx.arc(cx, cy, R, a0 - Math.PI / 2, a1 - Math.PI / 2);
    ctx.closePath(); ctx.fill();
  }
  ctx.save();
  ctx.shadowColor = "rgba(142,234,255,.9)"; ctx.shadowBlur = 6 * dpr;
  ctx.strokeStyle = "#8eeaff"; ctx.lineWidth = 1.5 * dpr;
  ctx.beginPath(); ctx.moveTo(cx, cy);
  ctx.lineTo(cx + Math.sin(sweep) * R, cy - Math.cos(sweep) * R); ctx.stroke();
  ctx.restore();

  // Blips
  const now = Date.now();
  const recs = currentDevices();
  const labels = [];
  ctx.save();
  for (const rec of recs) {
    if (rec.muted) continue;
    const a = blipAngle(rec), r = blipRadius(rec) * R;
    const x = cx + Math.sin(a) * r, y = cy - Math.cos(a) * r;
    if (isRuleHit(rec)) {
      ctx.shadowColor = "#ff4d5e"; ctx.shadowBlur = 8 * dpr;
      ctx.fillStyle = "#ff4d5e";
      ctx.beginPath(); ctx.arc(x, y, 4 * dpr, 0, 7); ctx.fill();
      ctx.strokeStyle = "rgba(255,77,94,.5)"; ctx.lineWidth = dpr;
      ctx.beginPath(); ctx.arc(x, y, 10 * dpr, 0, 7); ctx.stroke();
      labels.push({ x, y, text: (rec.ruleLabel || "HIT").toUpperCase() });
    } else if (rec.watched) {
      ctx.shadowColor = "#ffbe46"; ctx.shadowBlur = 6 * dpr;
      ctx.fillStyle = "#ffbe46";
      const s = 4.5 * dpr;
      ctx.beginPath(); ctx.moveTo(x, y - s); ctx.lineTo(x + s, y); ctx.lineTo(x, y + s); ctx.lineTo(x - s, y); ctx.closePath(); ctx.fill();
    } else {
      const age = (now - rec.lastSeen) / 1000;
      ctx.shadowColor = "#7fe3ff"; ctx.shadowBlur = 5 * dpr;
      ctx.fillStyle = "#7fe3ff";
      ctx.globalAlpha = Math.max(0.35, 1 - age / 120);
      ctx.beginPath(); ctx.arc(x, y, (rec.type === "AP" ? 2.5 : 2) * dpr, 0, 7); ctx.fill();
      ctx.globalAlpha = 1;
    }
  }
  ctx.restore();
  ctx.font = `700 ${9 * dpr}px ui-monospace, Menlo, monospace`;
  ctx.fillStyle = "#ff8a96";
  for (const l of labels.slice(0, 5)) {
    const tw = ctx.measureText(l.text).width;
    const lx = l.x + 12 * dpr + tw > w ? l.x - 12 * dpr - tw : l.x + 12 * dpr;
    ctx.fillText(l.text, lx, l.y - 3 * dpr);
  }
  ctx.fillStyle = "#bff3ff";
  ctx.beginPath(); ctx.arc(cx, cy, 3 * dpr, 0, 7); ctx.fill();
  requestAnimationFrame(drawRadar);
}
requestAnimationFrame(drawRadar);

/* ---------------------------- wake lock ---------------------------- */

async function requestWakeLock() {
  try { S.wakeLock = await navigator.wakeLock.request("screen"); } catch (e) {}
}
function releaseWakeLock() { try { S.wakeLock?.release(); } catch (e) {} S.wakeLock = null; }
document.addEventListener("visibilitychange", () => {
  if (document.visibilityState === "visible" && (S.connected || F.state === "linked")) requestWakeLock();
});

/* ---------------------------- wiring ---------------------------- */

$("flipperBtn").onclick = () => { unlockAudio(); connectFlipper(); };
$("usbBtn").onclick = () => {
  unlockAudio();
  if (S.connected) disconnect();
  else {
    if (F.transport && F.state !== "offline") F.transport.disconnect();
    connect();
  }
};
$("linkChip").onclick = () => switchTab("setup");
$("scanTile").onclick = () => actScan();
$("safeBtn").setAttribute("aria-pressed", settings.safe ? "true" : "false");
$("safeBtn").onclick = () => {
  settings.safe = !settings.safe;
  saveSettings();
  $("safeBtn").setAttribute("aria-pressed", settings.safe ? "true" : "false");
  queueRender();
};

document.querySelectorAll(".tab").forEach(t => { t.onclick = () => switchTab(t.dataset.tab); });
document.querySelectorAll("#filterSeg button").forEach(b => {
  b.onclick = () => {
    filter = b.dataset.f;
    document.querySelectorAll("#filterSeg button").forEach(x => x.classList.toggle("on", x === b));
    renderList();
  };
});

$("devList").onclick = e => {
  const card = e.target.closest(".card");
  if (card) openSheet(card.dataset.k);
};
$("shWatch").onclick = () => actToggle(findRec(sheetKey), true);
$("shMute").onclick = () => actToggle(findRec(sheetKey), false);
$("shClose").onclick = closeSheet;
$("sheet").onclick = e => { if (e.target === $("sheet")) closeSheet(); };

$("alertClose").onclick = hideAlertCard;
$("alertDetails").onclick = () => { if (findRec(alertRecKey)) openSheet(alertRecKey); hideAlertCard(); };
$("alertMute").onclick = () => { actToggle(findRec(alertRecKey), false); hideAlertCard(); };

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
  `<li><code>${o ? "OUI " + o : "SSID ~" + s}</code> ${esc(l)}</li>`).join("");

$("exportBtn").onclick = () => {
  const blob = new Blob([S.csvHeader + S.csvRows.join("\n") + "\n"], { type: "text/csv" });
  const a = document.createElement("a");
  a.href = URL.createObjectURL(blob);
  a.download = `flipcop_${new Date().toISOString().replace(/[:T]/g, "-").slice(0, 19)}.csv`;
  a.click();
};

$("clearBtn").onclick = () => {
  if (mode === "flipper") {
    // The Flipper owns the device list: refetch it instead
    F.model.devices.clear();
    sendFlipper("sync");
  } else {
    S.devices.clear(); S.enrichQueue = []; S.seenTotal = 0;
    sendCmd("clearlist -a\n");
  }
  queueRender();
};

setMode(null);
renderLink();

// index.html?replay drives the UI with a synthetic session (dev/replay.js)
if (typeof location !== "undefined" && /[?&]replay\b/.test(location.search)) {
  const s = document.createElement("script");
  s.src = "dev/replay.js";
  document.body.appendChild(s);
}

/* ---------------------------- service worker ---------------------------- */

if ("serviceWorker" in navigator) {
  navigator.serviceWorker.register("sw.js").catch(() => {});
}
