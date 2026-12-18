# Phone Link Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** FlipCop on the Flipper streams its live device picture to an iPhone dashboard (Bluefy, GitHub Pages) over a custom BLE GATT service, and accepts watch/mute/scan commands back.

**Architecture:** A self-contained `phonelink.c` registers a custom BLE profile (one GATT service, TX notify + RX write) and moves text lines in/out on its own thread. A pure-C `fcproto.c` (host-tested) builds/parses protocol v1 lines. `application.c` glues the two: a per-slot dirty bitmap decides which `D` records to (re)send, so snapshots and updates never overflow a queue. The PWA gains `phone_link.js` (pure protocol + Web Bluetooth transport, node-tested) and a HUD redesign.

**Tech Stack:** C (Flipper SDK, Unleashed unlshd-095 / API 88.26, ufbt), host `cc` for protocol tests; vanilla JS PWA, node for tests; GitHub Actions Pages.

Spec: `docs/superpowers/specs/2026-12-18-phone-link-design.md`

## Global Constraints

- SDK pinned to unlshd-095 (API 88.26); build with `cd flipcop && ufbt fap_flipcop`, deploy with `ufbt launch APPID=flipcop`.
- Service `ef4dba2a-1115-4b38-8707-9457c3f85aa2`, TX notify `6765971e-ad2f-43b0-93a1-3aa4dcda0ed3`, RX write `a2bfe26b-343f-40e8-b5c4-d63f26a5bbf2`; both need an encrypted (paired) link.
- Pairing: `GapPairingPinCodeShow`, bonding on, keys at `/ext/apps_data/flipcop/.phonelink.keys`; default key path + default profile restored on stop.
- Never advertise 16-bit UUIDs 0x3080–0x3083 (official Flipper app claims them). Advertise name `FlipCop <flipper name>`; phone filters by `namePrefix: "FlipCop"`.
- Separate BLE identity: `mac_address[2] += 2` relative to the Flipper's own BLE MAC.
- Protocol v1 exactly as in the spec table; percent-encode `%` `,` CR LF and bytes < 0x20 in string fields; unknown lines ignored both ways.
- Phone link setting default **Off**; `N/A` while BLE scan is running. Off ⇒ the BT service is never touched.
- FlipCop branding only. No SØPHIA/DetecX names, logos or artwork in the UI.
- Commits end with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.

## Deviations from the spec (decided while planning)

1. **Snapshot is sent on `SYNC`, not on connect.** The phone sends `SYNC` right after it subscribes to TX notifications; anything sent before the CCCD is enabled would be lost. The Flipper tracks the CCCD write (TX handle + 2) and sends nothing while unsubscribed.
2. **Device records use a dirty bitmap instead of a 32-line queue.** `phonelink` keeps a small line queue for `H`/`S`/`A`/`C` (High); `D` records are pulled from `application.c` through a pump callback whenever the queue has room. Marking a slot dirty twice coalesces, so nothing is ever dropped and a 220-device snapshot needs no buffer. Low-priority rate limiting (≤ 1 per device per 5 s, RSSI Δ ≥ 3 dB) decides when a slot is marked dirty.

## File map

| File | Responsibility |
|---|---|
| `flipcop/fcproto.c/.h` (new) | Pure C: percent encode/decode, `D`/`S`/`A`/`H` line builders, command parser, RX line assembler. No furi includes. |
| `tests/fcproto/test_fcproto.c` (new) | Host unit tests for fcproto (outside `flipcop/`, which ufbt globs). |
| `flipcop/phonelink.c/.h` (new) | BLE profile + GATT service + thread: RX → lines → callback; queue/pump → chunked notifications. |
| `flipcop/settings.c/.h` | `phone_link` setting persisted. |
| `flipcop/application.c`, `flipcop_app_i.h` | Phone link lifecycle, dirty bitmap, pump, command execution, settings row, Clear-devices fix. |
| `flipcop/view_detail.c` | Watch/mute toggle moved to a shared `flipcop_toggle_slot()`. |
| `flipcop/view_radar.c` | `Phone` row (adv / link / err). |
| `pwa/phone_link.js` (new) | Protocol + `LineAssembler` + `FlipperTransport` (Web Bluetooth, reconnect). |
| `pwa/test_phone_link.js` (new) | Node tests for phone_link.js and Flipper-mode state. |
| `pwa/app.js`, `index.html`, `style.css`, `sw.js` | Flipper mode, HUD redesign, timeline, safe mode, distance. |
| `.github/workflows/pages.yml` (new) | Deploy `pwa/` to GitHub Pages. |
| `README.md` | Phone link usage. |

---

### Task 1: Settings — `phone_link` field, Clear-devices fix

**Files:** Modify `flipcop/settings.h`, `flipcop/settings.c`, `flipcop/application.c` (settings scene)

**Interfaces:** Produces `Settings.phone_link` (bool, default false), key `phone_link=0|1` in `settings.conf`.

- [ ] Add `bool phone_link;` to `Settings`; default false; load/save key `phone_link`.
- [ ] Settings scene: the enter callback currently clears devices on OK from **any** row. Clear only when `index == SETTINGS_CLEAR_INDEX` (last row).
- [ ] Build `ufbt fap_flipcop` — expect success, no new warnings.
- [ ] Commit `Settings: phone_link option; Clear devices only from its own row`.

### Task 2: `fcproto` — protocol v1 in pure C, host-tested

**Files:** Create `flipcop/fcproto.h`, `flipcop/fcproto.c`, `tests/fcproto/test_fcproto.c`, `tests/fcproto/Makefile`

**Interfaces (produces):**
```c
size_t fcp_escape(char* out, size_t out_len, const char* in);          // returns chars written (excl NUL); truncates on whole escapes
size_t fcp_unescape(char* out, size_t out_len, const char* in);
typedef struct { uint8_t slot; char type; /* 'A','S','B' */ const uint8_t* mac; /* NULL = unknown */
                 int rssi; /* -128 unknown */ uint8_t channel; /* 0 unknown */ uint8_t rule_id;
                 bool watched, muted; const char *ssid, *label, *brand, *sec; } FcpDevice;
int fcp_line_device(char* out, size_t len, const FcpDevice* d);        // "D,..." ; returns length or -1
int fcp_line_status(char* out, size_t len, const char* state, uint32_t seen, uint32_t hits);
int fcp_line_alert(char* out, size_t len, uint8_t slot, const char* text);
int fcp_line_hello(char* out, size_t len, const char* name);
typedef enum { FcpCmdNone, FcpCmdWatch, FcpCmdMute, FcpCmdScan, FcpCmdSync } FcpCmdKind;
typedef struct { FcpCmdKind kind; int arg; } FcpCmd;
FcpCmd fcp_parse_command(const char* line);                            // unknown/malformed -> FcpCmdNone
typedef struct { char buf[128]; size_t len; bool overflow; } FcpAssembler;
void fcp_asm_init(FcpAssembler* a);
// Feeds bytes; calls on_line for each complete line (CR stripped). Overlong lines are discarded whole.
void fcp_asm_feed(FcpAssembler* a, const uint8_t* data, size_t n, void (*on_line)(void* ctx, const char* line), void* ctx);
```

- [ ] Write `tests/fcproto/test_fcproto.c` covering: escape/unescape round trip (`a,b%c\nd`, control bytes, UTF-8 SSID untouched), truncation never splits an escape, `D` line for AP with unknown MAC/RSSI (empty fields), station with flags `WM`, `S`/`A`/`H` lines, command parse (`W,12`, `M,0`, `SCAN,1`, `SCAN,0`, `SYNC`, `SYNC\r`, `W,`, `W,abc`, `W,300`, `X,1`, empty), assembler with a line split across 3 chunks, two lines in one chunk, CRLF, overlong line discarded then next line OK.
- [ ] Run `make -C tests/fcproto` — expect compile failure (no fcproto.c).
- [ ] Implement `fcproto.c`.
- [ ] Run `make -C tests/fcproto` — expect `ALL FCPROTO TESTS PASSED`.
- [ ] `ufbt fap_flipcop` builds (fcproto compiled into the FAP, unused yet).
- [ ] Commit `fcproto: phone link protocol v1 (host-tested)`.

### Task 3: `phonelink` — BLE profile, GATT service, line I/O thread

**Files:** Create `flipcop/phonelink.h`, `flipcop/phonelink.c`

**Interfaces (produces):**
```c
typedef enum { PhoneLinkStateOff, PhoneLinkStateAdvertising, PhoneLinkStateConnected, PhoneLinkStateError } PhoneLinkState;
typedef struct {
    void (*on_line)(void* ctx, const char* line);   // phonelink thread
    void (*on_pump)(void* ctx);                      // phonelink thread, whenever subscribed and queue has room
    void (*on_state)(void* ctx, PhoneLinkState st);  // any thread
    void* ctx;
} PhoneLinkCallbacks;
PhoneLink* phonelink_start(const PhoneLinkCallbacks* cb);   // NULL if BT unavailable
void phonelink_stop(PhoneLink* pl);
bool phonelink_send(PhoneLink* pl, const char* line);       // enqueue (copies, appends '\n'); false if full or not subscribed
size_t phonelink_queue_free(PhoneLink* pl);
bool phonelink_subscribed(PhoneLink* pl);
PhoneLinkState phonelink_state(PhoneLink* pl);
const char* phonelink_name(PhoneLink* pl);                  // advertised name
```

Key implementation facts (from Unleashed sources, verified against SDK headers):
- Profile template `{start, stop, get_gap_config}`; `start(params)` allocates `{FuriHalBleProfileBase base; ...}` with `base.config = &template`, registers the svc event handler, `ble_gatt_service_add(UUID_TYPE_128, &uuid, PRIMARY_SERVICE, 8, &handle)`, `ble_gatt_characteristic_init` ×2. `stop` deletes chars + service and unregisters the handler (the HAL frees the instance).
- TX: `FlipperGattCharacteristicDataCallback`, `max_length 244`, `CHAR_PROP_NOTIFY | CHAR_PROP_READ`, `ATTR_PERMISSION_ENCRY_READ`, variable length; the callback receives a `{ptr,len}` struct passed as `source` to `ble_gatt_characteristic_update` (which returns **true on failure**).
- RX: Fixed, length 244, `CHAR_PROP_WRITE | CHAR_PROP_WRITE_WITHOUT_RESP`, `ATTR_PERMISSION_ENCRY_WRITE`, `GATT_NOTIFY_ATTRIBUTE_WRITE`, variable.
- Event handler: `hci_uart_pckt`/`hci_event_pckt`/`evt_blecore_aci` declared locally (not in SDK). `0x0C01` attribute modified: RX value handle (`rx.handle + 1`) → copy into a stream buffer, set thread flag, return `BleEventAckFlowEnable`; TX CCCD (`tx.handle + 2`) → `subscribed = data[0] & 1`. `0x0C03` MTU → store, return `BleEventNotAck` so gap still sees it. `HCI_DISCONNECTION_COMPLETE_EVT_CODE` → unsubscribed, NotAck.
- Lifecycle like the HID app: `bt_disconnect` → 200 ms → `bt_keys_storage_set_storage_path` → `bt_profile_start(bt, &template, pl)` → `furi_hal_bt_start_advertising` → `bt_set_status_changed_callback`. Stop: callback NULL → `bt_disconnect` → 200 ms → `bt_keys_storage_set_default_path` → `furi_check(bt_profile_restore_default(bt))`.
- GAP: `adv_service` 16-bit `0xFC0C`? **No** — avoid registered-member UUIDs too: advertise no service UUID (`UUID_Type = 0`)… gap.c always writes the service field, so use 128-bit service UUID only if the name still fits; otherwise 16-bit `0x3F0C` (unassigned, not in 0x308x). Decided at implementation by checking gap.c adv packing; phone filters by name either way.
- Thread loop (stack 2 KiB): wait flags {RX, TX, STOP} with 50 ms timeout; drain RX through `fcp_asm_feed` → `on_line`; if subscribed: `on_pump`, then send queued lines in chunks of `clamp(mtu - 3, 20, 240)`.

- [ ] Implement; build clean.
- [ ] Commit `phonelink: custom BLE GATT profile with line I/O`.

### Task 4: App wiring — lifecycle, dirty bitmap, commands, radar row

**Files:** Modify `flipcop/flipcop_app_i.h`, `flipcop/application.c`, `flipcop/view_detail.c`, `flipcop/view_radar.c`

**Interfaces:**
- Produces `bool flipcop_toggle_slot(FlipCopApp* app, uint8_t slot, bool watch)` (in application.c, declared in flipcop_app_i.h). `detail_apply_toggle` calls it.
- App fields: `PhoneLink* phonelink; PhoneLinkState link_state; uint8_t link_dirty[(DEV_MAX+7)/8]; int8_t link_rssi[DEV_MAX]; uint32_t link_tick[DEV_MAX]; volatile bool link_need_hello, link_need_status, link_need_clear; char link_alert[64]; uint8_t link_alert_slot; volatile bool link_alert_pending; char link_last_status[48];`

Behaviour:
- `phone_link && !ble_scanner` at start → `phonelink_start`. Settings toggle starts/stops it live. Exit → stop before marauder_stop.
- Device events: New/Hit → mark dirty immediately (+ alert pending for hits that notified). Update → mark dirty only if `now - link_tick[slot] ≥ 5000 && |rssi - link_rssi[slot]| ≥ 3` or flags changed.
- `on_pump`: (1) pending clear → `C`; (2) hello → `H`; (3) status line changed or requested → `S`; (4) alert → `A`; (5) dirty slots → `D` while queue has room (lock db per record).
- Commands: `W/M` → `flipcop_toggle_slot` then mark dirty; empty slot → request `S`. `SCAN,x` → same as radar toggle (`scan_running`, `marauder_set_scan`, flags). `SYNC` → hello + status + mark all `count` slots dirty.
- Clear devices → clear dirty bitmap, request `C` + `S`.
- Radar: when link enabled, row y=43 shows `Phone` + `adv`/`link` (inverted)/`err`.
- Settings row `Phone link` Off/On, `N/A` (locked) while the BLE scanner runs.

- [ ] Implement; build; deploy (`ufbt launch APPID=flipcop`); screenshot radar with link Off (no row) and On (`adv`).
- [ ] Commit `Phone link: wire BLE link into FlipCop (snapshot, updates, commands)`.

### Task 5: Hardware E2E with bleak (laptop as the phone)

**Files:** Create `tests/phonelink_e2e.py`

- [ ] Script (run with `uv run --with bleak`): scan for name prefix `FlipCop`, connect, pair (PIN typed on stdin from the Flipper screen), start TX notify, send `SYNC`, assert `H,1,` then `S,` then ≥ 1 `D,` within 10 s; send `W,<slot>` of the first AP → expect a `D` for that slot with `W` flag and `watch.txt` containing it on the SD; `W` again removes; `SCAN,0` → `S,paused`; `SCAN,1` → `S,starting|scanning`.
- [ ] Exit FlipCop and verify the default profile is back (`bt` advertises as the Flipper name; official app bond untouched — `/int/.bt.keys` md5 unchanged).
- [ ] Commit `tests: phone link end-to-end script (bleak)`.

### Task 6: `pwa/phone_link.js` + tests

**Files:** Create `pwa/phone_link.js`, `pwa/test_phone_link.js`

**Interfaces (produces, global `PhoneLink` namespace for the browser, `module.exports` for node):**
```js
PhoneLink.SERVICE, PhoneLink.TX, PhoneLink.RX
PhoneLink.pctEncode(str) / pctDecode(str)
PhoneLink.encodeCommand("watch"|"mute"|"scan"|"sync", arg) -> "W,3" | "M,3" | "SCAN,1" | "SYNC"
PhoneLink.parseLine(line) -> {t:"hello",ver,name} | {t:"status",state,seen,hits} |
    {t:"device",slot,type,mac,rssi,ch,ruleId,watched,muted,ssid,label,brand,sec} |
    {t:"alert",slot,text} | {t:"clear"} | null
class LineAssembler { push(chunk: Uint8Array|string) -> string[] }
PhoneLink.backoffDelay(attempt) -> 1000, 2000, 5000, then 10000
class FlipperTransport { constructor({onMessage, onState, bluetooth, setTimeout}); connect(); disconnect(); send(line) }
```
- [ ] Write failing tests (codec round trip incl. unicode, every message type, empty fields → null/""; unknown type → null; assembler split/multi/CRLF/UTF-8 split across chunks; commands; backoff; transport with a fake `navigator.bluetooth`: connect → startNotifications → sends `SYNC`; disconnect event → reconnect after 1 s with fake timers; `send` chunks ≤ 180 B).
- [ ] `node pwa/test_phone_link.js` fails; implement; passes.
- [ ] Commit `PWA: phone_link.js protocol + Web Bluetooth transport`.

### Task 7: PWA Flipper mode + HUD redesign

**Files:** Modify `pwa/app.js`, `pwa/index.html`, `pwa/style.css`, `pwa/sw.js`, `pwa/test_parser.js`

- [ ] Flipper-mode reducer `applyFlipperMessage(msg)` (pure, exported for tests): device → upsert `S.devices["f"+slot]`; clear → empty; alert → alert banner + timeline; status → stats. Tests in `test_phone_link.js` (slot reuse replaces record, C clears, A pushes timeline).
- [ ] HUD per mockup: tabs RADAR · DEVICES · TIMELINE · SETUP; link chip; Safe mode; stat tiles; canvas radar with rings/sweep/blips; devices filter segments + cards + detail sheet with WATCH/MUTE; timeline list; setup page (connect Flipper / USB, sound, notifications, CSV, clear, rules read-only in Flipper mode).
- [ ] Distance `~N m` (log-distance, n = 2.7, P0 = −59, 5 m rounding, `100 m+`), risk badge.
- [ ] Replay page `pwa/dev/replay.html` feeds recorded lines through the real reducer; render at 390 px and compare against the mockup.
- [ ] `node pwa/test_parser.js && node pwa/test_phone_link.js` pass. Bump `sw.js` cache, add `phone_link.js` to ASSETS.
- [ ] Commit `PWA: Flipper mode and HUD redesign`.

### Task 8: Hosting, docs, PR

**Files:** Create `.github/workflows/pages.yml`; modify `README.md`

- [ ] Pages workflow (`actions/upload-pages-artifact` path `pwa`, `actions/deploy-pages`), on push to main touching `pwa/**` + manual dispatch.
- [ ] README: Phone link section (enable setting, open URL in Bluefy, PIN pairing, what works from the phone, limits).
- [ ] Push branch, open PR. After merge, enable Pages (Actions source). If GitHub refuses Pages for the private repo: stop and ask before any fallback.
