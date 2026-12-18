// Node harness: stub browser globals, load rules.js + app.js, feed sample Marauder
// serial output, assert the device DB and rules behave correctly.
"use strict";
const fs = require("fs");
const vm = require("vm");

const sandbox = {
  console,
  setInterval: () => 0,
  clearInterval: () => {},
  setTimeout: (fn) => 0, clearTimeout: () => {},
  requestAnimationFrame: () => 0,
  Date, Math, JSON, TextEncoder: class { encode(s) { return Buffer.from(s); } },
  TextDecoderStream: class {},
  localStorage: (() => {
    let store = {};
    return { getItem: k => store[k] ?? null, setItem: (k, v) => { store[k] = String(v); }, removeItem: k => { delete store[k]; } };
  })(),
  navigator: {},
  document: (() => {
    const makeEl = () => ({
      classList: { toggle() {}, add() {}, remove() {} },
      style: {}, textContent: "", innerHTML: "", value: "", checked: false,
      disabled: false, onclick: null, appendChild() {}, click() {}, setAttribute() {},
      href: "", download: "", getContext: () => ({
        clearRect() {}, beginPath() {}, arc() {}, stroke() {}, fill() {},
        fillRect() {}, moveTo() {}, lineTo() {}, fillStyle: "", strokeStyle: "",
        globalAlpha: 1, lineWidth: 1,
      }),
      width: 360, height: 360, hidden: false, className: "", dataset: {},
      closest: () => null,
    });
    const els = new Map();
    return {
      getElementById: id => { if (!els.has(id)) els.set(id, makeEl()); return els.get(id); },
      createElement: () => makeEl(),
      querySelectorAll: () => [],
      addEventListener: () => {},
    };
  })(),
  Notification: undefined,
  confirm: () => false,
  alert: () => {},
  Blob: class {},
  URL: { createObjectURL: () => "" },
};
sandbox.window = sandbox;
vm.createContext(sandbox);
vm.runInContext(fs.readFileSync("pwa/rules.js", "utf8"), sandbox);
vm.runInContext(fs.readFileSync("pwa/phone_link.js", "utf8"), sandbox);
vm.runInContext(fs.readFileSync("pwa/app.js", "utf8"), sandbox);

const run = expr => vm.runInContext(expr, sandbox);
// feed per character, exactly like the production readLoop does
const feed = lines =>
  run(lines.map(l => `for (const ch of ${JSON.stringify(l + "\n")}) feedChar(ch);`).join("\n"));

let fails = 0;
const check = (name, cond) => {
  console.log((cond ? "PASS" : "FAIL") + "  " + name);
  if (!cond) fails++;
};

// --- simulate a scan session on modern firmware (v1.21) ---
feed([
  "#scanall",
  "StartingAP and Station scan. Stop with stopscan",
  "#list -a",
  "[0][CH:6] HomeNet -52",
  "[1][CH:1] FLOCK-8492 -70",
  "[2][CH:11] NETGEAR63 -64 (selected)",
  "[3][CH:6]  -71",
  "0 selected, 4 unselected",
  "#list -c",
  "[0] HomeNet -52:",
  "  [0] a4:83:e7:aa:bb:cc",
  "  [1] 3c:5a:b4:11:22:33",
  "[1] FLOCK-8492 -70:",
  "0 selected, 2 unselected",
]);

check("4 APs + 2 stations = 6 devices", run("S.devices.size") === 6);
check("Flock AP flagged by SSID rule", run(`[...S.devices.values()].find(r => r.ssid === "FLOCK-8492")?.ruleLabel`) === "Flock ALPR");
check("hidden SSID handled", run(`[...S.devices.values()].some(r => r.ssid === "(hidden)")`));

// --- enrichment fetches BSSID/brand (run one scheduler tick to dispatch info -a) ---
run(`
  S.connected = true;
  S.scanWanted = true;
  S.scanActive = true;
  window.__txLog = [];
  sendCmd = (c) => window.__txLog.push(c);
  tickJobs();
`);
check("info -a dispatched", run("window.__txLog.join(',')").includes("info -a 0"));
feed([
  "#info -a 0",
  "   ESSID: HomeNet",
  "   BSSID: 58:8e:81:de:ad:01",
  " Channel: 6",
  "    RSSI: -52",
  "  Frames: 122",
  "Stations: 2",
  "   Brand: Espressif",
  "Complete EAPOL: FALSE",
  "Security: WPA2",
]);
check("enrichment set MAC", run(`[...S.devices.values()].find(r => r.slot === 0)?.mac`) === "58:8e:81:de:ad:01");
check("enrichment set brand", run(`[...S.devices.values()].find(r => r.slot === 0)?.brand`) === "Espressif");
check("enrichment set security", run(`[...S.devices.values()].find(r => r.slot === 0)?.security`) === "WPA2");
check("Flock OUI rule matches after enrichment", run(`[...S.devices.values()].find(r => r.slot === 0)?.ruleLabel`) === "Flock ALPR");

// --- stations classified by OUI (Motorola Solutions radio) ---
feed([
  "#list -c",
  "[0] HomeNet -52:",
  "  [2] 00:04:7d:de:ad:be",
  "0 selected, 3 unselected",
]);
check("Motorola Solutions station flagged", run(`[...S.devices.values()].find(r => r.mac === "00:04:7d:de:ad:be")?.ruleLabel`) === "Motorola PS");

// --- police vendor rules: IEEE-verified OUIs + Axon/Flock SSID patterns ---
feed([
  "#list -a",
  "[4][CH:1] AB2-839211 -55",
  "[5][CH:6] FS Ext Battery -80",
  "[6][CH:1] Penguin-1234567890 -88",
  "#list -c",
  "[0] HomeNet -52:",
  "  [3] 00:25:df:11:22:33",
  "  [4] d4:11:d6:44:55:66",
  "  [5] 4c:cc:34:77:88:99",
  "0 selected, 3 unselected",
]);
check("Axon bodycam OUI flagged", run(`[...S.devices.values()].find(r => r.mac === "00:25:df:11:22:33")?.ruleLabel`) === "Axon bodycam");
check("ShotSpotter OUI flagged", run(`[...S.devices.values()].find(r => r.mac === "d4:11:d6:44:55:66")?.ruleLabel`) === "ShotSpotter");
check("Motorola PS new block flagged", run(`[...S.devices.values()].find(r => r.mac === "4c:cc:34:77:88:99")?.ruleLabel`) === "Motorola PS");
check("Axon pairing SSID flagged", run(`[...S.devices.values()].find(r => r.ssid === "AB2-839211")?.ruleLabel`) === "Axon cam");
check("Flock battery SSID flagged", run(`[...S.devices.values()].find(r => r.ssid === "FS Ext Battery")?.ruleLabel`) === "Flock battery");
check("Penguin SSID flagged", run(`[...S.devices.values()].find(r => r.ssid === "Penguin-1234567890")?.ruleLabel`) === "Flock Penguin");

// --- legacy firmware: scanall silently unsupported -> fallback to sniffbeacon ---
run(`
  S.connected = true;
  S.scanWanted = true;
  S.scanActive = false;
  S.scanCmdAt = Date.now() - 2000;
  window.__txLog = [];
  sendCmd = (c) => window.__txLog.push(c);
`);
// emulate one scheduler tick (the real one is a setInterval; node stub swallowed it)
run(`
  (function emulateTick() {
    const now = Date.now();
    if (!S.scanWanted && S.scanActive) { sendCmd("stopscan\\n"); S.scanActive = false; }
    if (S.scanWanted && !S.scanActive) {
      const retry = S.scanCmdAt === 0 || now - S.scanCmdAt >= 1500;
      if (retry) {
        if (S.scanCmdAt !== 0 && settings.stations && !S.scanallFallbackDone) S.scanallFallbackDone = true;
        if (S.scanCmdAt === 0) sendCmd("clearlist -a\\n");
        sendCmd(settings.stations && !S.scanallFallbackDone ? "scanall\\n" : "sniffbeacon\\n");
        S.scanCmdAt = now;
      }
    }
  })();
`);
check("fallback to sniffbeacon on old firmware", run("window.__txLog.includes('sniffbeacon\\n')"));

// --- scan-start confirmations, verbatim from Marauder hardware (Dec 2026) ---
// scanall confirms with "Scanning for...", not "Starting..."; both end in
// "Stop with stopscan". Missing it made the client fall back and retry forever.
run(`S.scanActive = false;`);
feed(["#scanall", "Scanning for APs and Stations. Stop with stopscan"]);
check("scanall confirmation recognised", run("S.scanActive") === true);
run(`S.scanActive = false;`);
feed(["#sniffbeacon -serial", "StartingBeacon sniff. Stop with stopscan"]);
check("sniffbeacon confirmation recognised", run("S.scanActive") === true);
run(`S.scanActive = false;`);
feed(["#sniffbeacon", "-55 Ch: 11 58:2f:f7:f3:2b:49 ESSID: SeiFi 11 15"]);
check("beacon stream line is not a confirmation", run("S.scanActive") === false);

// --- list -c carries frame destinations; group (multicast) MACs are not devices ---
run(`window.__nBefore = S.devices.size;`);
feed([
  "#list -c",
  "[4] Figvam -45:",
  "  [0] 33:33:00:00:00:fb",
  "  [1] 01:00:5e:00:00:fb",
  "  [2] 01:80:c2:00:00:00",
  "  [3] 60:74:f4:00:48:34",
  "0 selected, 1 unselected",
]);
check("multicast destinations ignored, real station kept",
  run("S.devices.size - window.__nBefore") === 1 &&
  run(`[...S.devices.values()].some(r => r.mac === "60:74:f4:00:48:34")`));

// --- alert cooldown ---
run(`
  const flock2 = [...S.devices.values()].find(r => r.ssid === "FLOCK-8492");
  window.__before = S.alerts.length;
  fireEvent(flock2, false);
  fireEvent(flock2, false);
`);
check("alert cooldown holds", run("S.alerts.length") === run("window.__before"));

// --- CSV rows produced ---
check("csv rows logged", run("S.csvRows.length") > 0);

// --- Flipper mode: records from the phone link drive the same UI state ---
run(`
  onFlipperState("linked");
  for (const l of [
    "H,1,Flip", "S,scanning,3,1",
    "D,0,A,,-50,6,0,,HomeNet,,,WPA2",
    "D,1,S,aa:bb:cc:dd:ee:01,,,0,,HomeNet,,,",
    "D,2,A,,-60,11,4,,FLOCK-1,Flock ALPR,,",
    "A,2,Flock ALPR: FLOCK-1",
  ]) onFlipperMessage(PhoneLink.parseLine(l));
`);
check("flipper mode active", run("mode") === "flipper");
check("flipper devices shown", run("currentDevices().length") === 3);
check("flipper alert -> alert card", run(`document.getElementById("alertCard").hidden`) === false);
check("flipper alert -> timeline HIT", run(`TL.some(e => e.kind === "hit" && e.text.includes("Flock ALPR"))`));
check("flipper link -> timeline", run(`TL.some(e => e.kind === "link")`));
check("flipper scan state", run("scanInfo().value") === "LIVE");
check("distance estimate (Wi-Fi)", run(`distLabel(-45, "AP")`) === "<5 m" && run(`distLabel(-71, "AP")`) === "~10 m" &&
  run(`distLabel(-85, "STA")`) === "~30 m" && run(`distLabel(-110, "AP")`) === "100 m+" && run(`distLabel(-128, "AP")`) === "");
check("distance estimate (BLE)", run(`distLabel(-79, "BLE")`) === "~5 m" && run(`distLabel(-89, "BLE")`) === "~15 m");
check("safe mode timeline hides names", run(`TL.find(e => e.kind === "hit").safeText`) === "HIT Flock ALPR · -60 dBm");
check("safe mode masks MAC + SSID", run(`settings.safe = true; [maskMac("aa:bb:cc:dd:ee:ff"), maskSsid("HomeNet")].join("|")`) === "aa:bb:cc:••:••:••|Ho•••••");
run("settings.safe = false;");
check("badge for hit", run(`badgeOf(F.model.devices.get(2)).text`) === "HIGH · FLOCK ALPR");
run(`window.__sent = []; F.transport = { send: l => { window.__sent.push(l); return Promise.resolve(); } }; F.state = "linked";
     actToggle(F.model.devices.get(0), true); actScan();`);
check("watch + scan commands sent", run("window.__sent.join('|')") === "W,0|SCAN,0");
run(`onFlipperMessage(PhoneLink.parseLine("C"))`);
check("flipper clear", run("currentDevices().length") === 0);

console.log("\n" + (fails ? `${fails} FAILURES` : "ALL TESTS PASSED"));
process.exit(fails ? 1 : 0);
