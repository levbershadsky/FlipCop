# FlipCop Phone Link — Design

Date: 2026-12-18
Status: approved in conversation, pending written-spec review

## Goal

Run FlipCop on the Flipper Zero (driving the Marauder Wi-Fi devboard, matching
rules, vibrating/beeping) and use an iPhone as a live, two-way dashboard over
Bluetooth LE. The phone shows the radar, device list and timeline; from the phone
the user can watch/mute devices and start/stop scanning. The Flipper remains the
single source of truth for devices, rules and watch/mute lists.

Non-goals: native iOS app; phone-side Marauder parsing in this mode; background
(screen-off) alerts on the phone; editing `rules.txt` from the phone.

## Constraints that shaped the design

- iPhone Safari has no Web Bluetooth. The dashboard runs in **Bluefy** (free App
  Store browser with Web Bluetooth). A native app would need a Mac + Apple
  developer setup.
- Web Bluetooth requires a secure context, so the dashboard is served over HTTPS
  from **GitHub Pages** (repo is private; user expects GitHub Pro via the Student
  plan. If Pages is refused on the private repo, stop and ask before falling back
  to Cloudflare Pages for `pwa/` only).
- The stock Flipper BLE serial profile is unusable for an app: on every connect
  the firmware's bt service opens an RPC session and installs its own data
  callback (`applications/services/bt/bt_service/bt.c`, `bt_open_rpc_connection`),
  and `bt_close_rpc_connection` is not exported.
- The SDK (Unleashed unlshd-095, API 88.26) **does** export what a custom profile
  needs: `bt_profile_start`, `bt_profile_restore_default`,
  `bt_keys_storage_set_storage_path`, `bt_set_status_changed_callback`,
  `ble_gatt_service_add`, `ble_gatt_characteristic_init/update/delete`,
  `ble_event_dispatcher_register_svc_handler/unregister_svc_handler`.

## Chosen approach

FlipCop registers its **own BLE profile with one custom GATT service** (the same
mechanism Flipper's BLE HID apps use), and restores the default profile on exit.

Rejected: re-hijacking the stock serial profile after RPC grabs it (racy,
fragile); Flipper RPC app-data exchange (`rpc_system_app_exchange_data_send` not
exported).

## Architecture

```
Wi-Fi devboard ─UART─▶ Flipper: FlipCop ─BLE GATT─▶ iPhone: Bluefy → FlipCop dashboard (GitHub Pages)
 (Marauder)            marauder.c, rules,            phone_link.js (transport + protocol)
                       devices DB, alerts            app.js state/UI (HUD redesign)
                       phonelink.c ◀── commands ───
```

### Flipper units

**`phonelink.c/.h` (new)** — owns everything BLE.
- `PhoneLink* phonelink_start(PhoneLinkCmdCb cb, void* ctx)`: sets FlipCop's
  key storage path, starts the custom profile, registers the GATT service.
  Returns NULL if BT is unavailable.
- `bool phonelink_send_line(PhoneLink*, const char* line, PhoneLinkPrio prio)`:
  enqueue one protocol line (without `\n`; the module appends it). Returns false
  if dropped.
- `PhoneLinkState phonelink_state(PhoneLink*)`: `Advertising` / `Connected`.
- `void phonelink_stop(PhoneLink*)`: unregister service, restore default profile
  and default key storage path.
- Inbound bytes on the RX characteristic are reassembled into lines and delivered
  to `cb` on FlipCop's worker context (not the BLE event thread).
- Depends on: furi, bt service, ble_glue GATT API. Knows nothing about devices.

**Profile / GATT details**
- Custom `FuriHalBleProfileTemplate` (`start`, `stop`, `get_gap_config`).
- GAP: advertised name `FlipCop <flipper name>` (truncated to the adv-name limit),
  `bonding_mode = true`, `pairing_method = GapPairingPinCodeShow` (PIN shown on
  the Flipper; iOS prompts for it on first connect).
- Key storage: `/ext/apps_data/flipcop/.phonelink.keys` via
  `bt_keys_storage_set_storage_path`, restored with
  `bt_keys_storage_set_default_path` on stop, so the user's existing Flipper app
  bond is untouched.
- Service UUID `ef4dba2a-1115-4b38-8707-9457c3f85aa2`
  - TX characteristic (Flipper → phone, notify) `6765971e-ad2f-43b0-93a1-3aa4dcda0ed3`
  - RX characteristic (phone → Flipper, write / write-without-response)
    `a2bfe26b-343f-40e8-b5c4-d63f26a5bbf2`
  - Both require an encrypted (paired) link.
- Payload chunking: lines are sent in chunks of `min(negotiated ATT MTU − 3, 240)`
  bytes (iOS typically 185 → 182). Fallback 20 bytes if no MTU exchange is seen.
  The receiver reassembles on `\n`.
- Outgoing queue: 32 lines. When full, drop the oldest `Low` priority line (RSSI
  refresh); `High` (alerts, hello, status, clear) is never dropped — if the queue
  is all `High`, the new line waits (bounded, 100 ms) then is dropped with a
  counter.

**`application.c` (changed)**
- New setting **Phone link: Off/On**, default **Off**, persisted in
  `settings.conf`. Shown as `N/A` and forced off while BLE scan (FCP_BLE_SCAN
  build with ble_scan on) is active, because both need the radio.
- When on: start phone link at app start, stop at exit.
- Forwards events to the link:
  - on connect: `H`, `S`, then every device as `D` (snapshot, `Low`), then `S`.
  - `DevEventNew` / `DevEventHit` → `D` (`High` for hits), alert → `A` (`High`).
  - routine updates → `D` (`Low`) at most once per device per 5 s and only when
    RSSI moved ≥ 3 dB or flags/rule changed.
  - scan state change → `S`; "Clear devices" → `C`.
- Executes phone commands through the same code paths the on-device UI uses
  (`detail_apply_toggle` logic for watch/mute by slot, `marauder_set_scan`, etc.)
  so behaviour is identical; watch/mute persist to `watch.txt` / `mute.txt`.
- Radar panel shows a compact link marker: `PH` (advertising, outline) /
  `PH` (connected, inverted).

### Wire protocol v1 (UTF-8 text, one message per line)

Fields are comma-separated. In string fields, `%`, `,`, `\r`, `\n` and bytes
< 0x20 are percent-encoded (`%25`, `%2C`, …). Numbers are decimal. Empty field =
unknown.

Flipper → phone

| Line | Meaning |
|---|---|
| `H,1,<flipper_name>` | hello, protocol version 1 |
| `S,<state>,<seen>,<hits>` | state: `scanning` / `starting` / `paused` / `nouart` |
| `D,<slot>,<type>,<mac>,<rssi>,<ch>,<rule_id>,<flags>,<ssid>,<label>,<brand>,<sec>` | full device record. type `A`/`S`/`B`; mac `aa:bb:cc:dd:ee:ff` or empty; rssi empty if unknown; flags subset of `WM` (watched, muted); label = rule label or empty; for stations `ssid` is the parent AP's SSID |
| `A,<slot>,<text>` | alert raised for device `slot` |
| `C` | device DB cleared |

Phone → Flipper

| Line | Effect |
|---|---|
| `W,<slot>` | toggle watch on the device in `slot` |
| `M,<slot>` | toggle mute on the device in `slot` |
| `SCAN,1` / `SCAN,0` | start / stop scanning |
| `SYNC` | resend `H`, `S` and the full snapshot |

Unknown lines are ignored on both sides (forward compatibility). Slot = the
device's db slot, which is stable (slots are reused, never moved — see
`devdb_sync_selection`). If a slot was reused by a different device the phone
just receives the new `D` for that slot and replaces its record.

### Phone (PWA) units

**`pwa/phone_link.js` (new)** — no DOM access; testable in node.
- `encodeCommand(kind, arg)` / `parseLine(line)` → typed message objects;
  `LineAssembler` (bytes/strings in, complete lines out); percent codec.
- `FlipperTransport`: Web Bluetooth connect
  (`requestDevice({filters:[{namePrefix:"FlipCop"}], optionalServices:[SERVICE]})`),
  notifications → `LineAssembler` → `onMessage`, `send(line)` chunked to ≤ 180 B,
  auto-reconnect on `gattserverdisconnected` with backoff 1 s, 2 s, 5 s, then every
  10 s; sends `SYNC` after every (re)connect.

**`pwa/app.js` (changed)**
- Two sources feed the same state: existing USB/Marauder client (unchanged
  logic) and Flipper mode, where `D`/`A`/`S`/`C` messages upsert/remove records
  in `S.devices` keyed by slot and drive alerts/timeline. Watch/Mute/Scan buttons
  call `FlipperTransport.send` in Flipper mode and the existing local logic in USB
  mode.
- In Flipper mode the Rules tab is read-only text: "Rules live on the Flipper
  (`rules.txt`)".
- New: timeline (event log: hits, watched seen, scan start/stop, link up/down;
  last 200 kept), Safe mode (masks SSIDs and the last 3 MAC octets in the UI and
  in screenshots; CSV export is unaffected), distance estimate.

**Distance estimate**: log-distance path loss, `d = 10^((−59 − rssi)/(10·2.7))`
metres, shown as `~N m` rounded to 5 m (≥ 100 → `100 m+`), hidden when RSSI is
unknown. Always labelled approximate.

**Risk badge** (no invented score): rule hit → `HIGH · <rule label>`; watched →
`WATCHED`; muted → `MUTED`; otherwise `<type> · <brand>` neutral chip.

**UI — HUD redesign** (applies to both USB and Flipper modes), per the approved
mockup: dark navy background with cyan accents, monospace "instrument"
typography, red for hits, amber for watched, dimmed muted rows.
- Tab bar: RADAR · DEVICES · TIMELINE · SETUP.
- Radar (home): link chip (`FLIPPER LINKED` / `USB` / `OFFLINE`), Safe-mode
  toggle, stat tiles (SEEN, HITS — red when > 0, scan state/channel), canvas HUD
  radar with range rings (~10 m / ~30 m / 100 m+), sweep, glowing blips, labelled
  hit blips, amber diamond for watched; latest alert as a card above the tab bar
  with DETAILS / MUTE.
- Devices: filter segments ALL / HITS / WATCH / MUTED; cards with name, badge,
  signal bars, dBm, ~distance, type/channel/security; tap → detail sheet with
  WATCH / MUTE.
- Timeline: reverse-chronological event list.
- Setup: connect (Flipper / USB), alert options (sound, notifications where
  supported), CSV export, clear, rules.
- FlipCop's own branding only; no SØPHIA/DetecX names, logos or artwork.

### Hosting

`.github/workflows/pages.yml`: on push to `main` (paths `pwa/**`), upload `pwa/`
as the Pages artifact and deploy. Service worker cache version bumped per deploy.

## Error handling

- BT unavailable / profile start fails → setting stays on but radar shows `PH !`
  and FlipCop continues standalone.
- Link drop → Flipper resumes advertising automatically (bt service); phone
  auto-reconnects and resyncs. No state is lost on either side.
- Malformed/unknown lines → ignored (counted in a debug counter).
- Command for a slot that is empty → ignored; the Flipper replies with a fresh
  `S` so the phone can resync if confused.
- Pairing rejected / wrong PIN → Web Bluetooth error shown in the link chip;
  user can retry.

## Testing

- **Node (`pwa/test_parser.js` + new `pwa/test_phone_link.js`)**: percent codec
  round-trip (commas, `%`, newline, unicode SSIDs); `parseLine` for every message
  type incl. empty/unknown fields and unknown types; `LineAssembler` with lines
  split across chunks and multiple lines per chunk; command encoding;
  reconnect backoff schedule with a fake clock; Flipper-mode state updates
  (D upsert, slot reuse, C clear, A → alert + timeline).
- **Visual**: a test page loads the real dashboard with a replay transport
  feeding a recorded session; render Radar / Devices / Timeline at iPhone width
  and compare against the approved mockup.
- **Flipper build**: ufbt against the unlshd-095 SDK, APPCHK clean.
- **On-device end-to-end** (laptop BlueZ + `bleak` as the phone): discover
  `FlipCop …`, pair with the PIN, receive `H`/`S`/snapshot, send `W`/`M`/
  `SCAN,0/1`/`SYNC`, and verify the effect on the Flipper screen (screenshots via
  RPC) and in `watch.txt` / `mute.txt`; verify default BT profile restored on exit
  (official-app bond untouched); verify Phone link Off never touches BT.
- **User acceptance on iPhone** (checklist): open the Pages URL in Bluefy,
  connect + PIN, see live devices, watch/mute a device and see it on the Flipper,
  stop/start scan, walk out of range and back (auto-reconnect).

## Open risks

- Exact custom-profile wiring (GAP config fields, MTU event access) is learned
  from the Unleashed source at implementation time; if the MTU isn't observable,
  chunks fall back to 20 B (slower snapshot, still correct).
- Bluefy's Web Bluetooth notification throughput and pairing UX are verified only
  in the user's acceptance test.
- GitHub Pages on a private repo depends on the account plan (see Constraints).

## As built (2026-12-18): deviations from the design above

- **Snapshot on `SYNC`, not on connect.** The Flipper sends nothing until the phone
  has enabled TX notifications *and* written its first line (an authenticated write,
  so the phone is paired). The phone sends `SYNC` right after subscribing.
- **Dirty bitmap instead of a 32-line priority queue.** `phonelink.c` has a 16-line
  queue; `app_link.c` marks db slots dirty and a pump fills the queue with `D` lines
  whenever there is room. Re-marking coalesces, so nothing is ever dropped and a full
  snapshot needs no buffer. Alerts are preceded by their device's `D` line.
- **Advertising:** 16-bit service UUID `0x3F0C` (the 128-bit UUID plus the name would
  overflow the 31-byte advertisement); the phone filters by name prefix `FlipCop`.
  Identity MAC = Flipper BLE MAC with byte 2 + 2.
- **Radar marker:** a `Phone` row replaces the BLE row: `wait` (advertising), `conn`
  (connected, not yet synced), `live` (inverted), `err`.
- **Distance model:** per radio type. Wi-Fi: −40 dBm at 1 m, exponent 3.0; BLE:
  −59 dBm at 1 m, exponent 2.5. Shown as `<5 m`, `~N m` (5 m steps) or `100 m+`. The
  original −59/2.7 put every Wi-Fi device within 5 m.
- **Clear devices** in Flipper mode is **RESYNC** (the Flipper owns the list).
- **Service worker** is network-first so Pages deploys reach the phone.
- The scan state tile on the radar doubles as the start/stop button.
