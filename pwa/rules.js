// FlipCop PWA - built-in watch rules (mirrors the Flipper FAP table).
// Flock OUI list mirrors the community-maintained list used by ESP32 Marauder.
"use strict";

const FLOCK_OUIS = [
  "58:8e:81","cc:cc:cc","ec:1b:bd","90:35:ea","04:0d:84","f0:82:c0","1c:34:f1",
  "38:5b:44","94:34:69","b4:e3:f9","70:c9:4e","3c:91:80","d8:f3:bc","80:30:49",
  "14:5a:fc","74:4c:a1","08:3a:88","9c:2f:9d","94:08:53","e4:aa:ea","f4:6a:dd",
  "f8:a2:d6","e0:0a:f6","00:f4:8d","d0:39:57","e8:d0:fc","b4:1e:52",
];

// Police / surveillance vendor OUIs. 24-bit MA-L blocks with a single
// registrant, verified against an IEEE registry snapshot (Wireshark manuf).
// MA-M/MA-S vendor blocks (Kustom, Stalker, Fusus, ...) are excluded on
// purpose: their /24 prefix is shared with unrelated companies. Vendor
// identities cross-checked against community signature research
// (all-cameras-are-beacons, flock-you, RFSentinel/OVERWATCH docs).
const POLICE_OUIS = [
  ["Axon bodycam", "00:25:df"],   // Axon Enterprise (body cams, TASER)
  ["Axon (field)", "d8:1f:65"],   // field-attributed to Axon; IEEE: Private
  ["Zepcam bodycam", "48:46:8d"], // dedicated body-worn cameras
  ["Vievu bodycam", "fc:01:9e"],  // body cams, now Axon
  ["IPT police video", "00:1c:3f"], // International Police Technologies
  ["WatchGuard cam", "00:1d:96"], // in-car/body cams (Motorola)
  ["Digital Ally", "00:23:bd"],   // in-car/body cams
  ["ICOP video", "00:1b:be"],     // in-car video
  ["Pro-Vision cam", "9c:83:bf"], // fleet/body cams
  ["i-PRO cam", "d4:2d:c5"],      // body/surveillance cams
  ["Safety Vision", "00:22:af"],  // police/transit mobile video
  ["ShotSpotter", "d4:11:d6"],    // gunshot detection sensors
  ["Gatsometer", "00:18:29"],     // speed/traffic enforcement
  ["Redflex", "00:30:7e"],         // red-light/speed cameras
  ["Sensys traffic", "00:22:9f"], // traffic enforcement
  ["Adaptive LPR", "00:1d:4d"],   // ANPR/ALPR
  ["Idemia PS", "00:24:ae"],      // speed cameras
  ["Ubicquia ALPR", "94:7b:be"], // streetlight hubs feeding police ALPR
  ["Genetec", "00:0a:b1"],        // AutoVu ALPR
  ["Genetec", "00:bf:15"],
  ["Genetec", "0c:bf:15"],
  ["Decatur radar", "6c:18:11"],  // police speed radar
  ["Patrol Products", "38:43:69"], // police vehicle upfits
  ["Cellebrite", "00:16:00"],     // phone forensics
  ["Motorola PS", "4c:cc:34"],
  ["Motorola PS", "10:74:6f"],    // Motorola Solutions Malaysia
  ["Motorola PS", "9c:86:2b"],
  ["Motorola PS", "b8:e2:8c"],
  ["Fleet router", "00:e0:1c"],  // Cradlepoint vehicle routers
];

const BUILTIN_RULES = [
  // [label, oui or null, ssid substring or null]
  ...FLOCK_OUIS.map(o => ["Flock ALPR", o, null]),
  ["Motorola PS", "00:04:7d", null],  // Motorola Solutions (radios, vehicle routers)
  ["Motorola PS", "00:18:85", null],
  ["Motorola PS", "00:1f:92", null],
  ["CalAmp fleet", "00:0a:99", null],
  ["Fleet LTE", "00:a0:d5", null],    // Sierra Wireless AirLink
  ["Fleet LTE", "28:a3:31", null],
  ["Fleet LTE", "50:13:9d", null],
  ["Fleet LTE", "64:ce:6e", null],
  ["Fleet LTE", "84:db:2f", null],
  ["Fleet LTE", "cc:93:4a", null],
  ["Fleet router", "00:30:44", null], // Cradlepoint
  ["Fleet router", "00:40:9d", null], // Digi International
  ...POLICE_OUIS.map(([label, oui]) => [label, oui, null]),
  ["Flock ALPR", null, "flock"],
  ["Axon cam", null, "axon"],
  ["Axon cam", null, "ab2-"], // Axon Body 2/3/4 pairing networks
  ["Axon cam", null, "ab3-"],
  ["Axon cam", null, "ab4-"],
  ["Flock battery", null, "fs ext battery"],
  ["Flock Penguin", null, "penguin"],
  ["Vigilant LPR", null, "vigilant"],
  ["Genetec LPR", null, "genetec"],
  ["FirstNet PS", null, "firstnet"],
  ["FirstNet PS", null, "band14"],
  ["Police?", null, "police"],
  ["Police?", null, "pd-"],
  ["Patrol?", null, "patrol"],
  ["Cruiser?", null, "cruiser"],
  ["Squad car", null, "squad"],
  ["ALPR?", null, "alpr"],
  ["LPR?", null, "lpr-"],
  ["Lightbar", null, "whelen"],
  ["Lightbar", null, "fedsig"],
];

// userRules: [{type:'oui'|'ssid', value, label}]
function loadUserRules() {
  try { return JSON.parse(localStorage.getItem("flipcop_rules") || "[]"); }
  catch (e) { return []; }
}

function saveUserRules(rules) {
  localStorage.setItem("flipcop_rules", JSON.stringify(rules));
}

function parseUserRulesText(text) {
  const out = [];
  for (let line of text.split(/\r?\n/)) {
    line = line.trim();
    if (!line || line.startsWith("#")) continue;
    const eq = line.indexOf("=");
    if (eq < 0) continue;
    const label = line.slice(eq + 1).trim() || "Custom";
    const head = line.slice(0, eq).trim();
    if (head.toLowerCase().startsWith("oui:")) {
      const m = head.slice(4).trim().toLowerCase().match(/^([0-9a-f]{2})[:-]?([0-9a-f]{2})[:-]?([0-9a-f]{2})$/);
      if (m) out.push({ type: "oui", value: `${m[1]}:${m[2]}:${m[3]}`, label });
    } else if (head.toLowerCase().startsWith("ssid:")) {
      const v = head.slice(5).trim().toLowerCase();
      if (v) out.push({ type: "ssid", value: v, label });
    }
  }
  return out;
}

function userRulesToText(rules) {
  return rules.map(r => r.type === "oui" ? `OUI:${r.value}=${r.label}` : `SSID:${r.value}=${r.label}`).join("\n");
}

// Match a device against builtin + user rules. Returns {id, label} or null.
function matchRules(mac, macKnown, ssid, useBuiltin, userRules) {
  const oui = macKnown ? mac.slice(0, 8).toLowerCase() : null;
  const ssidLower = ssid ? ssid.toLowerCase() : "";
  for (const r of userRules) {
    if (r.type === "oui" && oui === r.value) return { id: "u" + r.value, label: r.label };
    if (r.type === "ssid" && ssidLower.includes(r.value)) return { id: "u" + r.value, label: r.label };
  }
  if (useBuiltin) {
    for (const [label, roui, rssid] of BUILTIN_RULES) {
      if (roui && oui === roui) return { id: "b" + roui + label, label };
      if (rssid && ssidLower.includes(rssid)) return { id: "b" + rssid + label, label };
    }
  }
  return null;
}
