// FlipCop phone link (protocol v1) for the dashboard: codec, line assembly,
// Web Bluetooth transport and the Flipper-mode device model. No DOM access, so
// it runs unchanged in node for tests (pwa/test_phone_link.js).
//
// Flipper -> phone: H,1,<name>  S,<state>,<seen>,<hits>  A,<slot>,<text>  C
//   D,<slot>,<A|S|B>,<mac>,<rssi>,<ch>,<rule_id>,<flags WM>,<ssid>,<label>,<brand>,<sec>
// Phone -> Flipper: W,<slot>  M,<slot>  SCAN,1|0  SYNC
"use strict";
(function (root) {
  const SERVICE = "ef4dba2a-1115-4b38-8707-9457c3f85aa2";
  const TX = "6765971e-ad2f-43b0-93a1-3aa4dcda0ed3"; // notify, Flipper -> phone
  const RX = "a2bfe26b-343f-40e8-b5c4-d63f26a5bbf2"; // write, phone -> Flipper
  const WRITE_CHUNK = 180; // fits iOS' usual 185-byte ATT MTU
  const MAX_LINE = 4096;

  /* ---------------- codec ---------------- */

  function pctEncode(s) {
    return String(s ?? "").replace(/[%,\x00-\x1f]/g, c =>
      "%" + c.charCodeAt(0).toString(16).toUpperCase().padStart(2, "0"));
  }

  // Escapes only ever encode single bytes < 0x80, so fromCharCode is exact.
  function pctDecode(s) {
    return String(s ?? "").replace(/%([0-9a-fA-F]{2})/g, (_, h) => String.fromCharCode(parseInt(h, 16)));
  }

  const TYPES = { A: "AP", S: "STA", B: "BLE" };
  const intOrNull = v => (v === "" || v === undefined ? null : Number.isFinite(+v) ? +v : null);
  const isSlot = v => /^\d+$/.test(v) && +v < 256;

  function parseLine(line) {
    if (!line) return null;
    const f = line.split(",");
    switch (f[0]) {
      case "H":
        return f.length >= 3 ? { t: "hello", ver: +f[1], name: pctDecode(f[2]) } : null;
      case "S":
        return f.length >= 4 ? { t: "status", state: f[1], seen: +f[2] || 0, hits: +f[3] || 0 } : null;
      case "C":
        return { t: "clear" };
      case "A":
        return f.length >= 3 && isSlot(f[1]) ? { t: "alert", slot: +f[1], text: pctDecode(f[2]) } : null;
      case "D": {
        if (f.length < 12 || !isSlot(f[1]) || !TYPES[f[2]]) return null;
        return {
          t: "device",
          slot: +f[1],
          type: TYPES[f[2]],
          mac: f[3] || null,
          rssi: intOrNull(f[4]),
          ch: intOrNull(f[5]),
          ruleId: +f[6] || 0,
          watched: f[7].includes("W"),
          muted: f[7].includes("M"),
          ssid: pctDecode(f[8]),
          label: pctDecode(f[9]),
          brand: pctDecode(f[10]),
          sec: pctDecode(f[11]),
        };
      }
      default:
        return null; // unknown line types are ignored (forward compatible)
    }
  }

  function encodeCommand(kind, arg) {
    switch (kind) {
      case "watch": return `W,${arg | 0}`;
      case "mute": return `M,${arg | 0}`;
      case "scan": return `SCAN,${arg ? 1 : 0}`;
      case "sync": return "SYNC";
      default: throw new Error("unknown command " + kind);
    }
  }

  /* ---------------- line assembly ---------------- */

  // Bytes (or strings) in, complete lines out. Lines are split on '\n' at the
  // byte level, so a UTF-8 sequence cut across notifications decodes intact.
  class LineAssembler {
    constructor() {
      this.buf = new Uint8Array(0);
      this.enc = new TextEncoder();
      this.dec = new TextDecoder();
    }
    push(chunk) {
      const bytes = typeof chunk === "string" ? this.enc.encode(chunk) : chunk;
      const joined = new Uint8Array(this.buf.length + bytes.length);
      joined.set(this.buf);
      joined.set(bytes, this.buf.length);
      const lines = [];
      let start = 0;
      for (let i = 0; i < joined.length; i++) {
        if (joined[i] !== 0x0a) continue;
        const line = this.dec.decode(joined.subarray(start, i)).replace(/\r$/, "");
        if (line) lines.push(line);
        start = i + 1;
      }
      this.buf = joined.slice(start);
      if (this.buf.length > MAX_LINE) this.buf = new Uint8Array(0); // runaway line: drop
      return lines;
    }
  }

  const BACKOFF = [1000, 2000, 5000];
  const backoffDelay = attempt => BACKOFF[attempt] ?? 10000;

  /* ---------------- transport ---------------- */

  // States: connecting -> linked -> reconnecting -> linked ... ; offline; error
  class FlipperTransport {
    constructor(opts) {
      this.bt = opts.bluetooth || (typeof navigator !== "undefined" ? navigator.bluetooth : null);
      this.onMessage = opts.onMessage || (() => {});
      this.onState = opts.onState || (() => {});
      this.onLine = opts.onLine || (() => {});
      this._setTimeout = opts.setTimeout || ((f, ms) => setTimeout(f, ms));
      this._clearTimeout = opts.clearTimeout || (t => clearTimeout(t));
      this.device = null;
      this.rx = null;
      this.state = "offline";
      this.attempt = 0;
      this.userClosed = false;
      this.timer = null;
      this.chain = Promise.resolve();
      this.asm = new LineAssembler();
      this.encoder = new TextEncoder();
    }

    get available() { return !!this.bt; }
    get name() { return this.device ? this.device.name : ""; }

    _state(s, detail) {
      this.state = s;
      this.onState(s, detail);
    }

    async connect() {
      if (!this.bt) throw new Error("Web Bluetooth is not available in this browser");
      this.userClosed = false;
      const device = await this.bt.requestDevice({
        filters: [{ namePrefix: "FlipCop" }],
        optionalServices: [SERVICE],
      });
      if (this.device !== device) {
        this.device = device;
        device.addEventListener("gattserverdisconnected", () => this._onDisconnected());
      }
      this._state("connecting");
      try {
        await this._open();
      } catch (e) {
        this._state("error", e);
        throw e;
      }
    }

    async _open() {
      const server = await this.device.gatt.connect();
      const service = await server.getPrimaryService(SERVICE);
      const tx = await service.getCharacteristic(TX);
      this.rx = await service.getCharacteristic(RX);
      this.asm = new LineAssembler();
      if (!this._txBound || this._txBound !== tx) {
        tx.addEventListener("characteristicvaluechanged", e => this._onNotify(e));
        this._txBound = tx;
      }
      await tx.startNotifications();
      this.attempt = 0;
      this._state("linked");
      await this.send(encodeCommand("sync")); // the Flipper answers with H, S and a snapshot
    }

    _onNotify(e) {
      const v = e.target.value;
      for (const line of this.asm.push(new Uint8Array(v.buffer, v.byteOffset, v.byteLength))) {
        this.onLine(line);
        const msg = parseLine(line);
        if (msg) this.onMessage(msg);
      }
    }

    _onDisconnected() {
      this.rx = null;
      if (this.userClosed) {
        this._state("offline");
        return;
      }
      this._state("reconnecting");
      this._schedule();
    }

    _schedule() {
      this._clearTimeout(this.timer);
      const delay = backoffDelay(this.attempt++);
      this.timer = this._setTimeout(async () => {
        if (this.userClosed) return;
        try {
          await this._open();
        } catch (e) {
          this._schedule();
        }
      }, delay);
    }

    // Writes are serialized: Web Bluetooth rejects overlapping GATT operations.
    send(line) {
      const bytes = this.encoder.encode(line + "\n");
      const run = async () => {
        if (!this.rx) throw new Error("not linked");
        for (let off = 0; off < bytes.length; off += WRITE_CHUNK) {
          const part = bytes.slice(off, off + WRITE_CHUNK);
          if (this.rx.writeValueWithResponse) await this.rx.writeValueWithResponse(part);
          else await this.rx.writeValue(part);
        }
      };
      const p = this.chain.then(run);
      this.chain = p.catch(() => {});
      return p;
    }

    disconnect() {
      this.userClosed = true;
      this._clearTimeout(this.timer);
      if (this.device && this.device.gatt.connected) this.device.gatt.disconnect();
      else this._state("offline");
    }
  }

  /* ---------------- Flipper-mode model ---------------- */

  // Device records keyed by the Flipper's db slot, in the same shape the
  // dashboard renders for USB mode. apply() returns UI events.
  class FlipperModel {
    constructor() {
      this.devices = new Map();
      this.status = null;
      this.hello = null;
      this.watchedSeen = new Set();
    }

    static sameDevice(a, m) {
      if (a.type !== m.type) return false;
      if (a.mac && m.mac && a.mac !== m.mac) return false;
      if (m.type === "STA") return a.mac === m.mac;
      return a.ssid === m.ssid;
    }

    apply(msg, now = Date.now()) {
      const events = [];
      switch (msg.t) {
        case "hello":
          this.hello = msg;
          break;
        case "status": {
          const prev = this.status ? this.status.state : null;
          this.status = msg;
          if (msg.state === "scanning" && prev !== "scanning") events.push({ kind: "scan", on: true });
          if (msg.state === "paused" && prev && prev !== "paused") events.push({ kind: "scan", on: false });
          break;
        }
        case "clear":
          this.devices.clear();
          events.push({ kind: "clear" });
          break;
        case "device": {
          const old = this.devices.get(msg.slot);
          const keep = old && FlipperModel.sameDevice(old, msg);
          const rec = {
            slot: msg.slot,
            type: msg.type,
            mac: msg.mac,
            macKnown: !!msg.mac,
            ssid: msg.ssid,
            rssi: msg.rssi ?? -128,
            ch: msg.ch ?? 0,
            brand: msg.brand,
            security: msg.sec,
            ruleId: msg.ruleId || null,
            ruleLabel: msg.label || null,
            watched: msg.watched,
            muted: msg.muted,
            firstSeen: keep ? old.firstSeen : now,
            lastSeen: now,
          };
          this.devices.set(msg.slot, rec);
          const key = rec.type + "|" + (rec.mac || rec.ssid);
          if (rec.watched && !this.watchedSeen.has(key)) {
            this.watchedSeen.add(key);
            events.push({ kind: "watched", rec });
          }
          events.push({ kind: keep ? "update" : "new", rec });
          break;
        }
        case "alert":
          events.push({ kind: "alert", rec: this.devices.get(msg.slot) || null, text: msg.text, slot: msg.slot });
          break;
      }
      return events;
    }
  }

  const api = {
    SERVICE, TX, RX, WRITE_CHUNK,
    pctEncode, pctDecode, parseLine, encodeCommand, backoffDelay,
    LineAssembler, FlipperTransport, FlipperModel,
  };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  else root.PhoneLink = api;
})(typeof globalThis !== "undefined" ? globalThis : this);
