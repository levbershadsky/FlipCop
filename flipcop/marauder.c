// FlipCop Marauder UART client implementation.
#include "marauder.h"
#include "flipcop_app_i.h"

#include <furi_hal_serial.h>
#include <furi_hal_serial_control.h>
#include <expansion/expansion.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MARAUDER_BAUD      115200
#define RX_STREAM_SIZE     4096
#define POLL_INTERVAL_MS   2000
#define SCAN_CMD_RETRY_MS  1500
#define ENRICH_TIMEOUT_MS  2500
// Marauder sometimes keeps "scanning" but stops reporting anything until it reboots.
#define WD_FIRST_MS        30000 // no parsed device for this long -> reboot the board
#define WD_MAX_MS          600000 // backoff cap when there really is nothing around
#define BOOT_WAIT_MS       7000 // Marauder boot time before scan commands are heard
#define SCANALL_ATTEMPTS   4 // unconfirmed scanall tries before falling back to sniffbeacon
#define TAG                "FlipCop"

#define WORKER_EVT_STOP (1 << 0)
#define WORKER_EVT_RX   (1 << 1)
#define WORKER_EVT_TICK (1 << 2)
#define WORKER_EVT_ALL  (WORKER_EVT_STOP | WORKER_EVT_RX | WORKER_EVT_TICK)

// Parser states driven by command echo lines ("#<cmd>")
typedef enum {
    PstateIdle = 0,
    PstateListA,
    PstateListC,
    PstateInfo,
} ParserState;

// ---------------------------------------------------------------------------
// TX helper (worker thread only)

static void marauder_tx_str(Marauder* m, const char* s) {
    if(!m->serial) return;
    furi_mutex_acquire(m->tx_mutex, FuriWaitForever);
    furi_hal_serial_tx(m->serial, (const uint8_t*)s, strlen(s));
    furi_hal_serial_tx_wait_complete(m->serial);
    furi_mutex_release(m->tx_mutex);
}

static void marauder_tx_from_app(Marauder* m, const char* s) {
    if(!m->serial) return;
    furi_mutex_acquire(m->tx_mutex, FuriWaitForever);
    furi_hal_serial_tx(m->serial, (const uint8_t*)s, strlen(s));
    furi_hal_serial_tx_wait_complete(m->serial);
    furi_mutex_release(m->tx_mutex);
}

// ---------------------------------------------------------------------------
// Parsing helpers

static char* trim_leading(char* s) {
    while(*s == ' ' || *s == '\t' || *s == '\r') s++;
    return s;
}

static void trim_trailing(char* s) {
    size_t l = strlen(s);
    while(l > 0 && (s[l - 1] == ' ' || s[l - 1] == '\r' || s[l - 1] == '\t')) s[--l] = '\0';
}

static bool parse_hex_mac(const char* s, uint8_t out[6]) {
    // accepts aa:bb:cc:dd:ee:ff or aa-bb-cc-dd-ee-ff
    unsigned int b[6];
    char sep0, sep1, sep2, sep3, sep4;
    if(sscanf(
           s,
           "%2x%c%2x%c%2x%c%2x%c%2x%c%2x",
           &b[0],
           &sep0,
           &b[1],
           &sep1,
           &b[2],
           &sep2,
           &b[3],
           &sep3,
           &b[4],
           &sep4,
           &b[5]) != 11)
        return false;
    if(sep0 != ':' && sep0 != '-') return false;
    if(sep1 != sep0 || sep2 != sep0 || sep3 != sep0 || sep4 != sep0) return false;
    if(out) {
        for(int i = 0; i < 6; i++) out[i] = (uint8_t)b[i];
    }
    return true;
}

// "[12][CH:6] My AP -50 [(selected)]"
static bool parse_ap_line(const char* l, int* idx, int* ch, char* ssid, size_t ssid_len, int* rssi) {
    if(*l != '[') return false;
    char* end;
    long i = strtol(l + 1, &end, 10);
    if(end == l + 1 || *end != ']') return false;
    if(strncmp(end + 1, "[CH:", 4) != 0) return false;
    const char* p = end + 5;
    long c = strtol(p, &end, 10);
    if(end == p || *end != ']') return false;
    p = end + 1;
    if(*p != ' ') return false;
    p++;
    static char rest[192];
    strncpy(rest, p, sizeof(rest) - 1);
    rest[sizeof(rest) - 1] = '\0';
    trim_trailing(rest);
    // strip " (selected)"
    size_t rl = strlen(rest);
    if(rl > 11 && strcmp(rest + rl - 11, " (selected)") == 0) rest[rl - 11] = '\0';
    // rssi = last token
    char* sp = strrchr(rest, ' ');
    if(!sp) return false;
    char* tok = sp + 1;
    char* num_end;
    long r = strtol(tok, &num_end, 10);
    if(num_end == tok || *num_end != '\0') return false;
    *sp = '\0';
    trim_trailing(rest);
    *idx = (int)i;
    *ch = (int)c;
    *rssi = (int)r;
    if(ssid && ssid_len > 0) {
        strncpy(ssid, rest, ssid_len - 1);
        ssid[ssid_len - 1] = '\0';
    }
    return true;
}

// Station entry: "  [3] aa:bb:cc:dd:ee:ff [(selected)]"
static bool parse_station_entry(const char* l, uint8_t mac_out[6]) {
    while(*l == ' ') l++;
    if(*l != '[') return false;
    char* end;
    strtol(l + 1, &end, 10);
    if(end == l + 1 || *end != ']') return false;
    const char* p = end + 1;
    if(*p != ' ') return false;
    p++;
    if(!parse_hex_mac(p, mac_out)) return false;
    return true;
}

// Station section header: "[4] MyAP -52:"
static bool parse_station_header(const char* l, char* ssid, size_t ssid_len) {
    if(*l != '[') return false;
    char* end;
    strtol(l + 1, &end, 10);
    if(end == l + 1 || *end != ']') return false;
    const char* p = end + 1;
    if(*p != ' ') return false;
    p++;
    static char rest[192];
    strncpy(rest, p, sizeof(rest) - 1);
    rest[sizeof(rest) - 1] = '\0';
    trim_trailing(rest);
    size_t rl = strlen(rest);
    if(rl == 0 || rest[rl - 1] != ':') return false;
    rest[rl - 1] = '\0';
    // rest = "MyAP -52" -> drop trailing rssi token if numeric
    char* sp = strrchr(rest, ' ');
    if(sp) {
        char* tok = sp + 1;
        char* num_end;
        strtol(tok, &num_end, 10);
        if(num_end != tok && *num_end == '\0') *sp = '\0';
    }
    trim_trailing(rest);
    if(ssid && ssid_len > 0) {
        strncpy(ssid, rest, ssid_len - 1);
        ssid[ssid_len - 1] = '\0';
    }
    return true;
}

// BLE list line: "[0][RSSI:-70] Device Name"
static bool parse_ble_line(const char* l, char* name, size_t name_len, int* rssi) {
    if(*l != '[') return false;
    char* end;
    strtol(l + 1, &end, 10);
    if(end == l + 1 || *end != ']' || strncmp(end + 1, "[RSSI:", 6) != 0) return false;
    const char* p = end + 7;
    long r = strtol(p, &end, 10);
    if(end == p || *end != ']') return false;
    p = end + 1;
    if(*p == ' ') p++;
    *rssi = (int)r;
    if(name && name_len > 0) {
        strncpy(name, p, name_len - 1);
        name[name_len - 1] = '\0';
        trim_trailing(name);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Watchdog bookkeeping (worker thread)

static void mark_data(Marauder* m) {
    m->last_data_tick = furi_get_tick();
    m->wd_interval = WD_FIRST_MS;
}

// ---------------------------------------------------------------------------
// Line handlers (worker thread). DB mutations happen under db_mutex.

static void handle_ap_line(Marauder* m, const char* l) {
    int idx, ch, rssi;
    char ssid[64];
    if(!parse_ap_line(l, &idx, &ch, ssid, sizeof(ssid), &rssi)) return;
    mark_data(m);
    DevEvent evt = DevEventUpdate;
    furi_mutex_acquire(m->db_mutex, FuriWaitForever);
    DeviceRec* rec =
        devdb_upsert_ap(m->db, m->rules, ssid, (int8_t)rssi, (uint8_t)ch, (uint8_t)idx, &evt);
    if(rec && !rec->mac_known && !rec->enriched && rec->list_slot < 250) {
        // queue enrichment for this firmware list slot
        uint8_t next = (uint8_t)((m->enrich_tail + 1) % (sizeof(m->enrich_queue)));
        if(next != m->enrich_head) {
            m->enrich_queue[m->enrich_tail] = rec->list_slot;
            m->enrich_tail = next;
        }
    }
    furi_mutex_release(m->db_mutex);
    if(rec && m->device_cb) m->device_cb(m->cb_ctx, rec, evt);
}

static void handle_station_entry(Marauder* m, const char* l) {
    uint8_t mac[6];
    if(!parse_station_entry(l, mac)) return;
    // Marauder lists frame destinations too; group (multicast/broadcast) MACs are not devices
    if(mac[0] & 0x01) return;
    mark_data(m);
    DevEvent evt = DevEventUpdate;
    furi_mutex_acquire(m->db_mutex, FuriWaitForever);
    DeviceRec* rec = devdb_upsert_station(m->db, m->rules, mac, m->sta_parent, -128, &evt);
    furi_mutex_release(m->db_mutex);
    if(rec && m->device_cb) m->device_cb(m->cb_ctx, rec, evt);
}

static void handle_ble_line(Marauder* m, const char* l) {
    char name[64];
    int rssi;
    if(!parse_ble_line(l, name, sizeof(name), &rssi)) return;
    mark_data(m);
    DevEvent evt = DevEventUpdate;
    furi_mutex_acquire(m->db_mutex, FuriWaitForever);
    DeviceRec* rec = devdb_upsert_ble(m->db, m->rules, NULL, name, NULL, (int8_t)rssi, &evt);
    furi_mutex_release(m->db_mutex);
    if(rec && m->device_cb) m->device_cb(m->cb_ctx, rec, evt);
}

// Apply collected info -a fields and finish enrichment.
static void finish_enrich(Marauder* m) {
    DeviceRec* rec = m->enrich_rec;
    if(rec) {
        furi_mutex_acquire(m->db_mutex, FuriWaitForever);
        devdb_enrich_ap(
            m->db,
            m->rules,
            rec,
            m->info_has_mac ? m->info_mac : NULL,
            m->info_brand,
            m->info_security,
            -128);
        rec->enriched = true;
        furi_mutex_release(m->db_mutex);
        DevEvent evt = (rec->rule_id != 0) ? DevEventHit : DevEventUpdate;
        if(m->device_cb) m->device_cb(m->cb_ctx, rec, evt);
    }
    m->enrich_rec = NULL;
    m->enrich_pending = -1;
    m->parser_state = PstateIdle;
}

static void handle_info_line(Marauder* m, char* l) {
    char* s = trim_leading(l);
    trim_trailing(s);
    if(!m->enrich_rec) {
        m->parser_state = PstateIdle;
        return;
    }
    if(strncmp(s, "BSSID:", 6) == 0) {
        uint8_t mac[6];
        if(parse_hex_mac(s + 6, mac)) {
            memcpy(m->info_mac, mac, 6);
            m->info_has_mac = true;
        }
    } else if(strncmp(s, "Brand:", 6) == 0) {
        strncpy(m->info_brand, s + 6, DEV_BRAND_MAX - 1);
        m->info_brand[DEV_BRAND_MAX - 1] = '\0';
    } else if(strncmp(s, "Security:", 9) == 0) {
        strncpy(m->info_security, s + 9, DEV_SEC_MAX - 1);
        m->info_security[DEV_SEC_MAX - 1] = '\0';
        finish_enrich(m); // Security is the last interesting line
    } else if(strncmp(s, "RSSI:", 5) == 0) {
        int r = atoi(s + 5);
        if(r > -128 && r < 0 && m->enrich_rec) m->enrich_rec->rssi = (int8_t)r;
    }
    // ESSID/Channel/Frames/Stations/Complete EAPOL ignored
}

// Process one complete line (no trailing newline). Returns true when consumed.
static bool handle_line(Marauder* m, char* l) {
    if(l[0] == '\0') return true;
    char* s = trim_leading(l);
    if(*s == '\0') return true;

    // Command echo from firmware: "#list -a"
    if(*s == '#') {
        const char* cmd = s + 1;
        if(strncmp(cmd, "list -a", 7) == 0) {
            m->parser_state = PstateListA;
            m->in_station_section = false;
        } else if(strncmp(cmd, "list -c", 7) == 0) {
            m->parser_state = PstateListC;
            m->in_station_section = false;
        } else if(strncmp(cmd, "info -a", 7) == 0) {
            m->parser_state = PstateInfo;
        } else {
            m->parser_state = PstateIdle;
        }
        return true;
    }

    // Scan start confirmations: "StartingBeacon sniff. Stop with stopscan",
    // "Scanning for APs and Stations. Stop with stopscan" (scanall) etc
    if(strncmp(s, "Starting", 8) == 0 || strstr(s, "Stop with stopscan") != NULL) {
        if(!m->scan_active) m->last_data_tick = furi_get_tick();
        if(strstr(s, "APs and Stations") != NULL) m->scanall_ok = true;
        m->scan_active = true;
        return true;
    }

    // Counts line ends a list response: "3 selected, 12 unselected" / "3 selected"
    if(*s != '[' && strstr(s, "selected") != NULL && m->parser_state != PstateIdle) {
        if(m->parser_state == PstateInfo) finish_enrich(m);
        else m->parser_state = PstateIdle;
        return true;
    }

    switch(m->parser_state) {
    case PstateListA: {
        int idx, ch, rssi;
        char ssid[64];
        if(parse_ap_line(s, &idx, &ch, ssid, sizeof(ssid), &rssi)) {
            handle_ap_line(m, s);
            return true;
        }
        break;
    }
    case PstateListC: {
        if(parse_station_header(s, m->sta_parent, sizeof(m->sta_parent))) {
            m->in_station_section = true;
            return true;
        }
        if(m->in_station_section) {
            uint8_t mac[6];
            if(parse_station_entry(s, mac)) {
                handle_station_entry(m, s);
                return true;
            }
            // drifted into AP list output (firmware merged responses)
            if(*s == '[' && strstr(s, "[CH:") != NULL) {
                m->parser_state = PstateListA;
                handle_ap_line(m, s);
                return true;
            }
        }
        break;
    }
    case PstateInfo:
        handle_info_line(m, s);
        return true;
    case PstateIdle:
    default:
        break;
    }

    // Best-effort fallbacks when the parser state got out of sync
    if(*s == '[' && strstr(s, "[CH:") != NULL) {
        handle_ap_line(m, s);
        return true;
    }
    if(*s == '[' && strstr(s, "[RSSI:") != NULL) {
        handle_ble_line(m, s);
        return true;
    }
    if(strncmp(s, "  [", 3) == 0 && m->in_station_section) {
        handle_station_entry(m, s);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Worker thread

static void tick_jobs(Marauder* m) {
    uint32_t now = furi_get_tick();

    // Enrichment timeout
    if(m->enrich_pending >= 0 && (int32_t)(now - m->enrich_deadline) >= 0) {
        finish_enrich(m);
    }

    // Stop scan when requested off
    if(!m->scan_requested && m->scan_active) {
        marauder_tx_str(m, "stopscan\n");
        m->scan_active = false;
        m->scan_cmd_tick = 0;
    }

    // Watchdog: scan confirmed but nothing parsed for a while -> reboot Marauder
    if(m->scan_requested && m->scan_active &&
       (int32_t)(now - m->last_data_tick) >= (int32_t)m->wd_interval) {
        FURI_LOG_W(TAG, "No scan data for %lus, rebooting Marauder", m->wd_interval / 1000);
        marauder_tx_str(m, "reboot\n");
        m->scan_active = false;
        m->scan_cmd_tick = 0; // full stopscan/clearlist/scan sequence once it is back
        m->booting = true;
        m->boot_until = now + BOOT_WAIT_MS;
        m->enrich_head = m->enrich_tail = 0; // list slots are gone after a reboot
        m->enrich_pending = -1;
        m->enrich_rec = NULL;
        m->parser_state = PstateIdle;
        m->scanall_fallback_done = false; // a slow confirm may have caused the fallback
        m->last_data_tick = now;
        if(m->wd_interval < WD_MAX_MS) m->wd_interval *= 2;
    }
    if(m->booting && (int32_t)(now - m->boot_until) >= 0) m->booting = false;

    // Scan start management with scanall -> sniffbeacon fallback
    if(m->scan_requested && !m->scan_active && !m->booting) {
        bool retry_now =
            (m->scan_cmd_tick == 0) || ((int32_t)(now - m->scan_cmd_tick) >= SCAN_CMD_RETRY_MS);
        if(retry_now) {
            if(m->scan_cmd_tick == 0) {
                m->scan_attempts = 0;
            } else if(++m->scan_attempts >= SCANALL_ATTEMPTS && m->scan_mode == ScanModeAPSta &&
                      !m->scanall_fallback_done && !m->scanall_ok) {
                // scanall never confirmed -> older firmware, fall back. Marauder can
                // take ~3 s to confirm its first scan after boot, so allow a few tries.
                m->scanall_fallback_done = true;
            }
            if(m->scan_cmd_tick == 0) {
                // A scan left running by another app makes Marauder echo the new
                // command without confirming it; force a known idle state first.
                marauder_tx_str(m, "stopscan\n");
                marauder_tx_str(m, "clearlist -a\n"); // fresh firmware-side list
            }
            if(m->scan_mode == ScanModeAPSta && !m->scanall_fallback_done) {
                marauder_tx_str(m, "scanall\n");
            } else {
                marauder_tx_str(m, "sniffbeacon\n");
            }
            m->scan_cmd_tick = now;
        }
    }

    // Periodic polling
    if(m->scan_requested && m->scan_active && (int32_t)(now - m->next_poll_tick) >= 0) {
        m->next_poll_tick = now + POLL_INTERVAL_MS;
        if(m->scan_mode == ScanModeAPSta && m->poll_toggle) {
            marauder_tx_str(m, "list -c\n");
        } else {
            marauder_tx_str(m, "list -a\n");
        }
        m->poll_toggle = !m->poll_toggle;
    }

    // Enrichment dispatch: one "info -a" at a time
    if(m->enrich_pending < 0 && m->enrich_head != m->enrich_tail && m->scan_active) {
        uint8_t slot = m->enrich_queue[m->enrich_head];
        m->enrich_head = (uint8_t)((m->enrich_head + 1) % (sizeof(m->enrich_queue)));
        DeviceRec* rec = NULL;
        furi_mutex_acquire(m->db_mutex, FuriWaitForever);
        for(size_t i = 0; i < m->db->count; i++) {
            DeviceRec* r = &m->db->items[i];
            if(r->type == DevTypeAP && r->list_slot == slot && !r->mac_known && !r->enriched) {
                rec = r;
                break;
            }
        }
        furi_mutex_release(m->db_mutex);
        if(rec) {
            char cmd[16];
            snprintf(cmd, sizeof(cmd), "info -a %u\n", (unsigned)slot);
            marauder_tx_str(m, cmd);
            m->info_has_mac = false;
            m->info_brand[0] = '\0';
            m->info_security[0] = '\0';
            m->enrich_pending = slot;
            m->enrich_rec = rec;
            m->enrich_deadline = now + ENRICH_TIMEOUT_MS;
            // The "#info -a" echo switches the parser once Marauder gets to this
            // command; switching now would swallow a list reply still streaming in.
        }
    }
}

static void drain_rx(Marauder* m) {
    uint8_t buf[256];
    size_t n;
    while((n = furi_stream_buffer_receive(m->rx_stream, buf, sizeof(buf), 0)) > 0) {
        for(size_t i = 0; i < n; i++) {
            char c = (char)buf[i];
            if(c == '\n' || c == '\r') {
                if(m->line_len > 0) {
                    m->line[m->line_len] = '\0';
                    handle_line(m, m->line);
                    m->line_len = 0;
                }
            } else if(m->line_len < sizeof(m->line) - 1) {
                m->line[m->line_len++] = c;
            } else {
                m->line_len = 0; // overlong line, drop
            }
        }
    }
}

static void marauder_rx_cb(FuriHalSerialHandle* handle, FuriHalSerialRxEvent event, void* ctx) {
    Marauder* m = ctx;
    if(event != FuriHalSerialRxEventData) return;
    uint8_t data;
    bool line_end = false;
    while(furi_hal_serial_async_rx_available(handle)) {
        data = furi_hal_serial_async_rx(handle);
        furi_stream_buffer_send(m->rx_stream, &data, 1, 0);
        if(data == '\n') line_end = true;
        m->rx_pending++;
    }
    // Wake the worker per line (or per 256 bytes), not per byte; the worker's
    // 200 ms timeout drains any partial line left over.
    if((line_end || m->rx_pending >= 256) && m->thread) {
        m->rx_pending = 0;
        furi_thread_flags_set(furi_thread_get_id(m->thread), WORKER_EVT_RX);
    }
}

static int32_t marauder_worker(void* ctx) {
    Marauder* m = ctx;
    while(m->running) {
        uint32_t events = furi_thread_flags_wait(WORKER_EVT_ALL, FuriFlagWaitAny, 200);
        if(events & FuriFlagError) events = 0; // timeout -> fall through to tick
        if(events & WORKER_EVT_STOP) break;
        drain_rx(m); // RX flag or timeout: pick up partial lines too
        tick_jobs(m);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Public API

void marauder_init(Marauder* m) {
    memset(m, 0, sizeof(Marauder));
    m->enrich_pending = -1;
    m->parser_state = PstateIdle;
    m->wd_interval = WD_FIRST_MS;
}

bool marauder_start(
    Marauder* m,
    DevDB* db,
    const struct Rules* rules,
    FuriMutex* db_mutex,
    MarauderDeviceCb cb,
    void* cb_ctx) {
    m->db = db;
    m->rules = rules;
    m->db_mutex = db_mutex;
    m->tx_mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    m->device_cb = cb;
    m->cb_ctx = cb_ctx;
    m->rx_stream = furi_stream_buffer_alloc(RX_STREAM_SIZE, 1);
    if(!m->rx_stream) return false;
    // The expansion-module service listens on this USART and furi_checks its own
    // acquire, so it must be off before we take the port (see expansion.h).
    m->expansion = furi_record_open(RECORD_EXPANSION);
    expansion_disable(m->expansion);
    m->serial = furi_hal_serial_control_acquire(FuriHalSerialIdUsart);
    if(!m->serial) {
        expansion_enable(m->expansion);
        furi_record_close(RECORD_EXPANSION);
        m->expansion = NULL;
        furi_stream_buffer_free(m->rx_stream);
        m->rx_stream = NULL;
        return false;
    }
    furi_hal_serial_init(m->serial, MARAUDER_BAUD);
    furi_hal_serial_async_rx_start(m->serial, marauder_rx_cb, m, false);
    m->running = true;
    m->thread = furi_thread_alloc_ex("FlipCopUart", 4096, marauder_worker, m);
    furi_thread_start(m->thread);
    return true;
}

void marauder_stop(Marauder* m) {
    if(!m->running) return;
    m->running = false;
    if(m->thread) {
        furi_thread_flags_set(furi_thread_get_id(m->thread), WORKER_EVT_STOP);
        furi_thread_join(m->thread);
        furi_thread_free(m->thread);
        m->thread = NULL;
    }
    if(m->serial) {
        furi_hal_serial_tx(m->serial, (const uint8_t*)"stopscan\n", 9);
        furi_hal_serial_tx_wait_complete(m->serial);
        furi_hal_serial_async_rx_stop(m->serial);
        furi_hal_serial_deinit(m->serial);
        furi_hal_serial_control_release(m->serial);
        m->serial = NULL;
    }
    if(m->expansion) {
        expansion_enable(m->expansion);
        furi_record_close(RECORD_EXPANSION);
        m->expansion = NULL;
    }
    if(m->tx_mutex) {
        furi_mutex_free(m->tx_mutex);
        m->tx_mutex = NULL;
    }
    if(m->rx_stream) {
        furi_stream_buffer_free(m->rx_stream);
        m->rx_stream = NULL;
    }
}

void marauder_set_scan(Marauder* m, bool on) {
    m->scan_requested = on;
    if(on) {
        // force a clean (re)start of the scan command on the worker
        m->scan_active = false;
        m->scan_cmd_tick = 0;
        m->next_poll_tick = furi_get_tick() + POLL_INTERVAL_MS;
        m->last_data_tick = furi_get_tick();
        m->wd_interval = WD_FIRST_MS;
    }
    if(m->thread) furi_thread_flags_set(furi_thread_get_id(m->thread), WORKER_EVT_TICK);
}

void marauder_clear_devices(Marauder* m) {
    m->enrich_head = m->enrich_tail = 0;
    m->enrich_pending = -1;
    m->enrich_rec = NULL;
    m->parser_state = PstateIdle;
    marauder_tx_from_app(m, "clearlist -a\n");
}
