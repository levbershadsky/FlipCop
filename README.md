# FlipCop

**Passive Wi-Fi awareness radar for the Flipper Zero** — original, open-source software in the
same capability class as commercial "signal awareness" apps (SØPHIA, etc.): it observes public
Wi-Fi broadcasts around you, highlights police / fleet / surveillance-equipment signatures, and
alerts you when they appear. Built for the **official Flipper Zero Wi-Fi Dev Board running
Marauder firmware**.

```
  ┌──────────────────┐   UART 115200   ┌───────────────┐   Bluetooth LE   ┌──────────────────┐
  │  Wi-Fi Dev Board  │◄───────────────►│  Flipper Zero │◄────────────────►│ iPhone / Android │
  │  ESP32-S2 +       │   GPIO 13/14    │  FlipCop .fap │   (optional)     │ live dashboard   │
  │  Marauder firmware│                 │  radar + alert│                  │ watch/mute/scan  │
  └──────────────────┘                 └───────────────┘                  └──────────────────┘
```

No root. No cloud. No SIM. Passive listening only — it never transmits, deauths, or reads
traffic. It sees the same public beacons any Wi-Fi scanner sees.

---

## What it does

| Capability | Flipper app (.fap) | Phone PWA |
|---|---|---|
| Live Wi-Fi observation (SSIDs, MACs, RSSI, channel) | ✅ radar + list | ✅ radar + list |
| Police / fleet / ALPR equipment signatures | ✅ built-in rules | ✅ same rules |
| Watchlist with vibro + sound + visual alerts | ✅ | ✅ notifications + sound + vibration |
| Mute list (filter known noise) | ✅ | ✅ |
| Manufacturer (OUI) classification | ✅ (recent Marauder) | ✅ (recent Marauder) |
| CSV session export | ✅ to SD card | ✅ download |
| Runs while driving, phone-free | ✅ vibro/beep on the Flipper | — |
| Stations (client devices) | ✅ Marauder v1.20+ | ✅ v1.20+ |

### Built-in watch signatures

**Flock ALPR / plate readers**
- The 27 community-verified Flock radio-module OUIs (same list ESP32 Marauder uses)
- Flock Safety's own IEEE block (`B4:1E:52`)
- SSID/name patterns: `flock` (covers `Flock-XXXXXX` hotspots, `Flock Camera`,
  `flocksafety`, `flockos`), `fs ext battery`, `penguin` (Penguin battery packs),
  `alpr`/`lpr-`, Vigilant and Genetec (AutoVu) LPR vendors incl. their OUIs,
  Ubicquia streetlight hubs that feed police plate readers

**Police body & in-car cameras** (IEEE-verified vendor blocks)
- Axon Enterprise (`00:25:DF`, plus field-attributed `D8:1F:65`), Vievu, Zepcam,
  WatchGuard Video (Motorola), Digital Ally, ICOP Digital, International Police
  Technologies (VisionHawk), PRO-VISION, i-PRO, Safety Vision
- Axon pairing network SSIDs: `AB2-` / `AB3-` / `AB4-` (Body 2/3/4) and `axon`
  hotspots — a body cam broadcasting next to you is about as strong a clue as
  Wi-Fi gets

**Speed / traffic enforcement**
- Gatsometer, Redflex, Sensys Traffic, Idemia Public Security, Decatur Electronics
  (police radar), plus `police`, `patrol`, `cruiser`, `squad` soft clues

**Gunshot detection & forensics**
- ShotSpotter / SoundThinking acoustic sensors (police-exclusive vendor)
- Cellebrite phone-forensic extraction gear, Patrol Products Consortium police
  vehicle upfits (tablets/control systems)

**Public-safety radio & fleet comms**
- Motorola Solutions OUIs (7 blocks — police/fire radios, vehicle routers,
  Vigilant LPR), Sierra Wireless AirLink, CalAmp, Cradlepoint (3 blocks), Digi
- `firstnet` / `band14` public-safety broadband SSIDs, lightbar vendors
  (`whelen`, `fedsig`)

**Your own rules** — `rules.txt` (see below)

Every police-vendor OUI above is a 24-bit IEEE registration with a single
registrant, checked against an IEEE registry snapshot; larger vendor blocks
(MA-M/MA-S — e.g. Kustom Signals radar `58:E8:76:C`, Stalker radar
`1C:82:59:D`, Fusus crime-center hubs) are deliberately **excluded** because
their /24 prefix is shared with unrelated companies and would false-alert.
Add them yourself via `rules.txt` if you accept that trade-off.

Honest limitations, from the same field research:
- Flock turned its camera hotspot **off around December 2025**; current cameras
  sit in station mode and send probe requests instead of beacons, so the SSID
  rules mostly find older cameras. The OUIs still catch hardware that does
  beacon.
- Several Flock "module" OUIs belong to radio-module makers (Liteon, Silicon
  Labs, USI) whose chips are in laptops and smart plugs too — occasional false
  "Flock" hits are possible; mute a device from the list view if it annoys you.
- Body cams and radars often stay silent until they sync; a match proves the
  gear is there, not that it is aimed at you.

A match is a **clue, not proof**. Consumer gear shares some OUIs, SSIDs lie, and absence of a
match proves nothing. The app tells you what is broadcasting; you decide what it means.

---

## Hardware & firmware requirements

- Flipper Zero
- Official **Wi-Fi Dev Board** (ESP32-S2) attached to the GPIO header
- **Marauder firmware** on the dev board (any version v1.2 through current v1.21+):
  - v1.2–1.19: AP scanning only (`sniffbeacon`)
  - v1.20+: APs + stations (`scanall`, auto-fallback if unsupported)
  - recent versions: MAC/brand lookup via `info -a` (auto-detected)
  - if a scan stays silent for 30 s, FlipCop sends Marauder `reboot` and restarts the scan
    (backs off up to 10 min when there really is nothing around)
- For the PWA: an Android phone or desktop with Chrome/Edge (Web Serial), plus a USB-C data cable

> The official dev board (ESP32-S2) has **no Bluetooth**. BLE observation is not part of v1.

---

## Install

### 1. Flipper app

Copy `flipcop/dist/flipcop.fap` to your Flipper:

- **qFlipper**: drag the file onto the SD card into `apps/GPIO/`, or
- **USB/FTP**: same path, or
- Build it yourself (below) and `ufbt --install`? → `ufbt` then copy from `dist/`.

The app appears under **Apps → GPIO → FlipCop Radar**. It starts scanning automatically when
launched. Requires firmware with **API 88.2** (official firmware 1.5.1 or newer; current
Momentum/Unleashed releases work).

Controls:

| Key | Radar screen | List screen | Detail screen |
|---|---|---|---|
| OK | Menu | Device details | Toggle watch |
| Up | Start/stop scan | Move up | Move up |
| Down | Device list | Move down | Move down |
| Left | — | — | Toggle mute |
| Back | Exit | Radar | Back |

### 2. Phone dashboard

The dashboard in [`pwa/`](pwa/) is a web app with two modes.

#### Phone link (recommended): the Flipper does the work, the phone is its screen

FlipCop keeps running on the Flipper (scanning, rules, vibration, CSV log) and streams live
devices to your phone over Bluetooth LE. From the phone you can watch / mute devices and
start / stop scanning; the Flipper stays the source of truth (`watch.txt`, `mute.txt`).

1. On the Flipper: **FlipCop › Settings › Phone link: On** (the setting is remembered). The
   radar shows `Phone wait` while it advertises as `FlipCop <your Flipper's name>`.
2. **iPhone:** install **Bluefy** from the App Store (Safari has no Web Bluetooth) and open
   **https://levbershadsky.github.io/FlipCop/** in it. **Android / desktop:** use Chrome.
3. **SETUP › CONNECT FLIPPER**, pick `FlipCop …`. The first time, the Flipper shows a 6-digit
   pairing code; type it on the phone. The Flipper's radar row turns to `Phone live`.
4. Keep the page open (it holds a screen wake lock). If you walk out of range it reconnects by
   itself and resyncs.

Notes:
- While Phone link is on, FlipCop uses its own Bluetooth profile and bond (stored in
  `/ext/apps_data/flipcop/.phonelink.keys`); the official Flipper mobile app can't connect until
  you exit FlipCop. Exiting restores the normal Bluetooth profile; your existing bond with the
  official app is untouched.
- Phone link and the BLE-scan build share the radio, so they never run together (the setting
  shows `N/A`).
- Alerts on the phone need the page in the foreground. The Flipper still vibrates on its own.
- Rules are edited on the Flipper (`rules.txt`); the phone shows them read-only.
- **Safe mode** (◐) hides network names and half of each MAC on screen for screenshots.
  Distances are rough estimates from signal strength.

#### USB mode: drive a Marauder board directly (no Flipper)

1. Connect the dev board to an Android phone or computer with a **USB-C data cable**.
2. Open the dashboard in Chrome (Web Serial needs Chrome/Edge and HTTPS or localhost).
3. **SETUP › CONNECT USB** → pick the board's serial port → tap the **SCAN** tile.

The USB mode shares the Flipper app's rule set and Marauder protocol (`sniffbeacon`/`scanall`,
`list -a`/`list -c` polling, `info -a` enrichment).

To run the dashboard locally: `cd pwa && python3 -m http.server 8080` and open
`http://localhost:8080` (add `?replay` for a synthetic demo session without hardware).

### 3. About BLE (read this before expecting Bluetooth features)

The Flipper Zero's radio **hardware** supports BLE, but every shipping firmware — stock OFW,
Momentum, Unleashed, RogueMaster — loads ST's **"BLE Light" radio stack, which is
peripheral-only and cannot observe**. There is no scan API in any of their SDKs, so no app
(including FlipCop) can scan BLE on them. This is a radio-stack limitation, not a missing
header.

FlipCop therefore ships BLE observation as a **separate build target**:

- `flipcop.fap` — stock build. Wi-Fi via the dev board only. BLE row in settings shows `N/A`.
- `flipcop_ble.fap` (source target `flipcop_ble`) — compiled with `FCP_BLE_SCAN=1` against a
  firmware SDK that exports the scanning HAL (`furi_hal_bt_start_scanning`). That exists today
  only in specialized builds: **Flipper Blue++**, elhenro's patched Momentum, and
  eternal-flame-AD's Unleashed fork. You must flash such a firmware first; it replaces your
  current one. On it, FlipCop scans BLE advertisements with real MACs and adds AirTag/FindMy
  and Flock-battery detections to the same radar and rules.

Practical alternatives without swapping firmware:

- A Bluetooth-capable ESP32 board (C3/S3, ~$10) running Marauder — FlipCop already parses its
  `list -b` BLE output (name + RSSI, no MACs).
- Your phone: its BLE radio is the best tracker/phone detector you own; a future companion app
  could scan BLE natively with background notifications.

---

## Watch rules & data files

All files live in `/ext/apps_data/flipcop/` on the SD card and are created on first save:

| File | Purpose |
|---|---|
| `settings.conf` | scan mode, alert mode, CSV logging, MAC enrichment, cooldown |
| `watch.txt` | one entry per line: exact MAC (`aa:bb:cc:dd:ee:ff`) or SSID to alert on |
| `mute.txt` | entries to never alert on |
| `rules.txt` | custom signature rules |
| `log_YYYYMMDD_HHMMSS.csv` | session CSV log (first-seen + every alert), appended every ~3 s and never held open, so you can copy it with qFlipper while FlipCop runs |

`rules.txt` format:

```
# OUI rules match the first 3 bytes of a MAC
OUI:12:34:56=My fleet
# SSID rules are case-insensitive substrings
SSID:mykeyword=My network
```

You can also manage watch/mute entries on the device itself (device detail screen → OK =
watch, Left = mute) or in the PWA (tap a device).

---

## Building from source

### Flipper app

```
pip install ufbt
cd flipcop
ufbt fap_flipcop        # stock build (official SDK): Wi-Fi radar -> dist/flipcop.fap
```

BLE-enabled build (only useful on firmware that exports the BLE scanning API — see "About
BLE"):

```
ufbt update --index-url=<SDK index of a scanning-capable firmware> --channel=<its channel>
ufbt fap_flipcop_ble    # -> dist/flipcop_ble.fap
```

### PWA

No build step. Tests:

```
node pwa/test_parser.js        # Marauder parser, rules, Flipper mode UI state
node pwa/test_phone_link.js    # phone link codec, line assembly, BLE transport (faked)
make -C tests/fcproto          # Flipper-side protocol module (host C)
uv run --with bleak python tests/phonelink_e2e.py   # real Flipper over BlueZ (Linux)
```

The dashboard is deployed to GitHub Pages by `.github/workflows/pages.yml` on every push to
`main` that touches `pwa/`.

---

## Project layout

```
flipcop/            Flipper Zero app (C, ufbt)
  application.fam   app manifest (two targets: flipcop, flipcop_ble)
  application.c     lifecycle + scenes
  marauder.c/.h     Marauder serial client (worker thread, parser, poller)
  blescanner.c/.h   BLE observation via the Flipper's own radio (full-stack firmware only)
  devices.c/.h      deduplicated device database
  rules.c/.h        built-in + user watch rules
  csvlog.c/.h       CSV session logger
  phonelink.c/.h    BLE phone link: custom GATT profile, line I/O thread
  fcproto.c/.h      phone link wire protocol v1 (pure C, host-tested)
  app_link.c/.h     what to send the phone (dirty-slot snapshot/updates) + phone commands
  view_radar/…      radar, list, detail views
  dist/flipcop.fap  prebuilt app, official SDK 1.5.1 (API 88.2; runs on stock/Unleashed/Momentum)
pwa/                phone dashboard (vanilla JS PWA)
  index.html        UI
  app.js            Flipper mode + Web Serial Marauder client, HUD, alerts, timeline
  phone_link.js     phone link protocol + Web Bluetooth transport + Flipper-mode model
  rules.js          shared built-in rule table
  test_*.js         node test suites
  dev/replay.js     synthetic session for index.html?replay
tests/
  fcproto/          host tests for flipcop/fcproto.c
  phonelink_e2e.py  end-to-end phone link test against a real Flipper
```

## Roadmap

- Wardrive-style GPS tagging with a GPS module
- Phone-side native app for BLE scanning with background notifications

## Legal & safety

This software passively observes public wireless metadata in your vicinity, like any Wi-Fi
scanner (WiGLE, Kismet, Marauder). It does not intercept communications, decrypt anything, jam
anything, or identify people. Laws on scanner use vary by jurisdiction — know yours, and use
judgment. The authors accept no liability for misuse.

FlipCop is an original, independent project — not affiliated with or endorsed by DetecX/S0PHIA,
Flipper Devices, or the ESP32 Marauder project. The Flock OUI list is reproduced from the
publicly documented list in ESP32 Marauder. Police-vendor OUIs are public IEEE registrations;
their vendor identities and field relevance were cross-checked against community signature
research (all-cameras-are-beacons, flock-you, RFSentinel, OVERWATCH) — identifiers only, no
code taken from those projects.
