// Node tests for pwa/phone_link.js: protocol codec, line assembly, transport
// (with a fake navigator.bluetooth and fake timers) and the Flipper-mode model.
// Run: node pwa/test_phone_link.js
"use strict";
const PL = require("./phone_link.js");

let fails = 0;
const check = (name, cond) => {
  console.log((cond ? "PASS" : "FAIL") + "  " + name);
  if (!cond) fails++;
};
const eq = (a, b) => JSON.stringify(a) === JSON.stringify(b);

/* ---------------- percent codec ---------------- */
check("encode commas/percent/newline", PL.pctEncode("a,b%c\nd") === "a%2Cb%25c%0Ad");
check("decode round trip", PL.pctDecode(PL.pctEncode("x,y%z\r\t")) === "x,y%z\r\t");
check("unicode untouched", PL.pctEncode("Café 5G ☕") === "Café 5G ☕");
check("decode lowercase hex", PL.pctDecode("%2c") === ",");
check("malformed escape literal", PL.pctDecode("50%ZZ%2") === "50%ZZ%2");

/* ---------------- parseLine ---------------- */
check("hello", eq(PL.parseLine("H,1,E4tane4s"), { t: "hello", ver: 1, name: "E4tane4s" }));
check("status", eq(PL.parseLine("S,scanning,42,3"), { t: "status", state: "scanning", seen: 42, hits: 3 }));
check("clear", eq(PL.parseLine("C"), { t: "clear" }));
check("alert", eq(PL.parseLine("A,5,Flock: lot%2C B"), { t: "alert", slot: 5, text: "Flock: lot, B" }));

const ap = PL.parseLine("D,7,A,,,,0,,Home%2C Sweet,,,");
check("AP unknown mac/rssi/ch", ap && ap.t === "device" && ap.slot === 7 && ap.type === "AP" &&
  ap.mac === null && ap.rssi === null && ap.ch === null && ap.ruleId === 0 &&
  !ap.watched && !ap.muted && ap.ssid === "Home, Sweet" && ap.label === "" && ap.sec === "");
const sta = PL.parseLine("D,12,S,00:25:df:01:ab:ff,-61,6,3,WM,CityNet,Axon body cam,Axon,WPA2");
check("station full record", sta && sta.type === "STA" && sta.mac === "00:25:df:01:ab:ff" &&
  sta.rssi === -61 && sta.ch === 6 && sta.ruleId === 3 && sta.watched && sta.muted &&
  sta.ssid === "CityNet" && sta.label === "Axon body cam" && sta.brand === "Axon" && sta.sec === "WPA2");
check("BLE type", PL.parseLine("D,1,B,,-70,,0,,Tile,,,").type === "BLE");
check("extra fields tolerated", PL.parseLine("D,1,A,,-70,1,0,,x,,,,future").slot === 1);
check("short D rejected", PL.parseLine("D,1,A,,") === null);
check("bad slot rejected", PL.parseLine("D,x,A,,,,0,,a,,,") === null);
check("unknown type ignored", PL.parseLine("Z,1,2") === null);
check("empty ignored", PL.parseLine("") === null);

/* ---------------- commands ---------------- */
check("watch cmd", PL.encodeCommand("watch", 12) === "W,12");
check("mute cmd", PL.encodeCommand("mute", 0) === "M,0");
check("scan on", PL.encodeCommand("scan", true) === "SCAN,1");
check("scan off", PL.encodeCommand("scan", false) === "SCAN,0");
check("sync", PL.encodeCommand("sync") === "SYNC");

/* ---------------- LineAssembler ---------------- */
{
  const a = new PL.LineAssembler();
  const enc = s => new TextEncoder().encode(s);
  check("partial: no line yet", a.push(enc("S,scan")).length === 0);
  check("completes split line", eq(a.push(enc("ning,1,0\n")), ["S,scanning,1,0"]));
  check("two lines one chunk + CRLF", eq(a.push(enc("C\r\nH,1,x\n")), ["C", "H,1,x"]));
  const bytes = enc("D,1,A,,,,0,,Café,,,\n");
  const cut = bytes.indexOf(0xc3) + 1; // split inside the UTF-8 sequence of é
  check("utf-8 split: first half", a.push(bytes.slice(0, cut)).length === 0);
  check("utf-8 split: decoded", eq(a.push(bytes.slice(cut)), ["D,1,A,,,,0,,Café,,,"]));
  check("string chunks", eq(a.push("A,1,x\nC"), ["A,1,x"]) && eq(a.push("\n"), ["C"]));
}

/* ---------------- backoff ---------------- */
check("backoff schedule", eq([0, 1, 2, 3, 9].map(PL.backoffDelay), [1000, 2000, 5000, 10000, 10000]));

/* ---------------- FlipperModel ---------------- */
{
  const m = new PL.FlipperModel();
  let ev = m.apply(PL.parseLine("S,scanning,2,0"), 1000);
  check("status stored", m.status.state === "scanning" && m.status.seen === 2);
  check("scan start event", ev.some(e => e.kind === "scan" && e.on));
  ev = m.apply(PL.parseLine("D,0,A,,-50,6,0,,HomeNet,,,WPA2"), 1000);
  check("device upserted", m.devices.size === 1 && m.devices.get(0).ssid === "HomeNet" &&
    m.devices.get(0).rssi === -50 && m.devices.get(0).security === "WPA2" && m.devices.get(0).type === "AP");
  check("unknown rssi maps to -128", (m.apply(PL.parseLine("D,1,S,aa:bb:cc:dd:ee:01,,,0,,HomeNet,,,"), 1100),
    m.devices.get(1).rssi === -128 && m.devices.get(1).macKnown));
  m.apply(PL.parseLine("D,0,A,,-44,6,0,,HomeNet,,,WPA2"), 2000);
  check("update keeps firstSeen", m.devices.get(0).firstSeen === 1000 && m.devices.get(0).lastSeen === 2000 &&
    m.devices.get(0).rssi === -44);
  m.apply(PL.parseLine("D,0,A,,-80,1,0,,OtherNet,,,"), 3000);
  check("slot reuse replaces record", m.devices.get(0).ssid === "OtherNet" && m.devices.get(0).firstSeen === 3000);
  ev = m.apply(PL.parseLine("D,2,A,,-60,11,4,,FLOCK-1,Flock ALPR,,"), 3000);
  check("hit record labelled", m.devices.get(2).ruleId === 4 && m.devices.get(2).ruleLabel === "Flock ALPR");
  ev = m.apply(PL.parseLine("A,2,Flock ALPR: FLOCK-1"), 3100);
  check("alert event carries record", ev.length === 1 && ev[0].kind === "alert" && ev[0].rec.slot === 2 &&
    ev[0].text === "Flock ALPR: FLOCK-1");
  ev = m.apply(PL.parseLine("D,3,A,,-60,1,255,W,Fleet-07,Watched,,"), 3200);
  check("watched seen event", ev.some(e => e.kind === "watched" && e.rec.slot === 3));
  ev = m.apply(PL.parseLine("D,3,A,,-58,1,255,W,Fleet-07,Watched,,"), 3300);
  check("watched event only once", !ev.some(e => e.kind === "watched"));
  ev = m.apply(PL.parseLine("S,paused,4,1"), 4000);
  check("scan stop event", ev.some(e => e.kind === "scan" && !e.on));
  m.apply(PL.parseLine("C"), 5000);
  check("clear empties", m.devices.size === 0);
  m.apply(PL.parseLine("H,1,Flip"), 5000);
  check("hello name", m.hello && m.hello.name === "Flip");
}

/* ---------------- FlipperTransport (fake Web Bluetooth + timers) ---------------- */
function fakeBluetooth() {
  const writes = [];
  const listeners = {};
  let notifyCb = null;
  let failConnects = 0;
  const tx = {
    addEventListener: (t, fn) => { if (t === "characteristicvaluechanged") notifyCb = fn; },
    startNotifications: async () => tx,
  };
  const rx = { writeValueWithResponse: async buf => { writes.push(new TextDecoder().decode(buf)); } };
  const service = { getCharacteristic: async uuid => (uuid === PL.TX ? tx : rx) };
  const device = {
    name: "FlipCop Test",
    gatt: {
      connected: false,
      connect: async () => {
        if (failConnects > 0) { failConnects--; throw new Error("out of range"); }
        device.gatt.connected = true;
        return { getPrimaryService: async () => service };
      },
      disconnect: () => { device.gatt.connected = false; (listeners.gattserverdisconnected || []).forEach(f => f()); },
    },
    addEventListener: (t, fn) => { (listeners[t] = listeners[t] || []).push(fn); },
  };
  return {
    writes, device,
    api: { requestDevice: async opts => { device.opts = opts; return device; } },
    notify: str => notifyCb({ target: { value: new DataView(new TextEncoder().encode(str).buffer) } }),
    drop: () => { device.gatt.connected = false; (listeners.gattserverdisconnected || []).forEach(f => f()); },
    failNext: n => { failConnects = n; },
  };
}

function fakeTimers() {
  const q = [];
  return {
    setTimeout: (fn, ms) => { q.push({ fn, ms }); return q.length; },
    clearTimeout: () => {},
    q,
    async fire() { const t = q.shift(); if (t) { t.fn(); await flush(); } return t; },
  };
}

const flush = () => new Promise(r => setImmediate(r));

(async () => {
  const bt = fakeBluetooth();
  const timers = fakeTimers();
  const msgs = [], states = [];
  const tr = new PL.FlipperTransport({
    bluetooth: bt.api,
    setTimeout: timers.setTimeout,
    clearTimeout: timers.clearTimeout,
    onMessage: m => msgs.push(m),
    onState: s => states.push(s),
  });
  await tr.connect();
  await flush();
  check("requestDevice filters by name + optional service",
    bt.device.opts.filters[0].namePrefix === "FlipCop" && bt.device.opts.optionalServices.includes(PL.SERVICE));
  check("SYNC sent after connect", eq(bt.writes, ["SYNC\n"]));
  check("state linked", states[states.length - 1] === "linked");
  bt.notify("H,1,Test\nS,scanning,1,0\nD,0,A,,-50,1,0,,Net");
  bt.notify(",,,\nZ,junk\n");
  check("messages parsed across notifications", msgs.length === 3 && msgs[2].t === "device" && msgs[2].ssid === "Net");

  await tr.send(PL.encodeCommand("watch", 0));
  check("command written", bt.writes[1] === "W,0\n");
  const long = "A".repeat(400);
  bt.writes.length = 0;
  await tr.send(long);
  check("long write chunked <= 180 bytes", bt.writes.length === 3 && bt.writes.every(w => w.length <= 180) &&
    bt.writes.join("") === long + "\n");

  // Link drop -> reconnect with backoff, failing twice first
  bt.writes.length = 0;
  bt.failNext(2);
  bt.drop();
  await flush();
  check("reconnecting state", states[states.length - 1] === "reconnecting");
  check("first retry after 1 s", timers.q[0] && timers.q[0].ms === 1000);
  await timers.fire();
  check("second retry after 2 s", timers.q[0] && timers.q[0].ms === 2000);
  await timers.fire();
  check("third retry after 5 s", timers.q[0] && timers.q[0].ms === 5000);
  await timers.fire();
  check("relinked + SYNC resent", states[states.length - 1] === "linked" && eq(bt.writes, ["SYNC\n"]));

  // User disconnect: no reconnect
  timers.q.length = 0;
  tr.disconnect();
  await flush();
  check("user disconnect: offline, no retry", states[states.length - 1] === "offline" && timers.q.length === 0);

  console.log(fails ? `\n${fails} FAILURE(S)` : "\nALL PHONE LINK TESTS PASSED");
  process.exit(fails ? 1 : 0);
})();
