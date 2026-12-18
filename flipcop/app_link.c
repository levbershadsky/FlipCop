// FlipCop <-> phone link glue (see app_link.h).
#include "app_link.h"
#include "flipcop_app_i.h"
#include "fcproto.h"

#include <furi_hal_version.h>
#include <stdlib.h>

#define TAG "FlipCopLink"

#define LINK_UPDATE_MIN_MS 5000 // routine refresh of one device at most every 5 s
#define LINK_RSSI_STEP     3    // ... and only when RSSI moved this much

// What, besides RSSI, makes a record worth resending immediately
static uint8_t link_sig(const DeviceRec* rec) {
    return (rec->rule_id != 0 ? 1 : 0) | (rec->watched ? 2 : 0) | (rec->muted ? 4 : 0) |
           (rec->mac_known ? 8 : 0) | (rec->brand[0] ? 16 : 0) | (rec->security[0] ? 32 : 0) |
           (rec->channel ? 64 : 0);
}

static inline void dirty_set(AppLinkState* ls, uint8_t slot) {
    ls->dirty[slot >> 3] |= (uint8_t)(1u << (slot & 7));
}

static inline bool dirty_take(AppLinkState* ls, uint8_t slot) {
    uint8_t bit = (uint8_t)(1u << (slot & 7));
    bool was = ls->dirty[slot >> 3] & bit;
    ls->dirty[slot >> 3] &= (uint8_t)~bit;
    return was;
}

void app_link_mark_dirty_locked(FlipCopApp* app, uint8_t slot) {
    if(slot < DEV_MAX) dirty_set(&app->link, slot);
}

void app_link_device_event_locked(FlipCopApp* app, const DeviceRec* rec, DevEvent evt) {
    if(!app->phonelink) return;
    uint8_t slot = (uint8_t)(rec - app->db.items);
    if(slot >= DEV_MAX) return;
    AppLinkState* ls = &app->link;
    if(evt != DevEventUpdate || ls->sent_tick[slot] == 0 || ls->sent_sig[slot] != link_sig(rec)) {
        dirty_set(ls, slot);
        return;
    }
    if(rec->rssi == -128 || ls->sent_rssi[slot] == -128) return;
    if(furi_get_tick() - ls->sent_tick[slot] < LINK_UPDATE_MIN_MS) return;
    if(abs(rec->rssi - ls->sent_rssi[slot]) >= LINK_RSSI_STEP) dirty_set(ls, slot);
}

void app_link_alert_locked(FlipCopApp* app, const DeviceRec* rec, const char* text) {
    if(!app->phonelink) return;
    AppLinkState* ls = &app->link;
    uint8_t idx;
    if(ls->alert_count < APP_LINK_ALERTS) {
        idx = (ls->alert_head + ls->alert_count) % APP_LINK_ALERTS;
        ls->alert_count++;
    } else { // full: overwrite the oldest
        idx = ls->alert_head;
        ls->alert_head = (ls->alert_head + 1) % APP_LINK_ALERTS;
    }
    ls->alerts[idx].slot = (uint8_t)(rec - app->db.items);
    strlcpy(ls->alerts[idx].text, text, sizeof(ls->alerts[idx].text));
}

void app_link_cleared_locked(FlipCopApp* app) {
    AppLinkState* ls = &app->link;
    memset(ls->dirty, 0, sizeof(ls->dirty));
    memset(ls->sent_tick, 0, sizeof(ls->sent_tick));
    ls->alert_count = 0;
    ls->need_clear = true;
    ls->need_status = true;
}

void app_link_status_changed(FlipCopApp* app) {
    if(!app->phonelink) return;
    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    app->link.need_status = true;
    furi_mutex_release(app->db_mutex);
}

// ---------------------------------------------------------------------------
// Pump (phonelink thread): turn pending state into lines while there is room

static const char* link_scan_state(FlipCopApp* app) {
    return !app->serial_ok              ? "nouart" :
           app->marauder.scan_active    ? "scanning" :
           app->scan_running            ? "starting" :
                                          "paused";
}

static bool send_device_locked(FlipCopApp* app, uint8_t slot) {
    const DeviceRec* rec = &app->db.items[slot];
    FcpDevice d = {
        .slot = slot,
        .type = rec->type == DevTypeAP ? 'A' : rec->type == DevTypeStation ? 'S' : 'B',
        .mac = rec->mac_known ? rec->mac : NULL,
        .rssi = rec->rssi,
        .channel = rec->channel,
        .rule_id = rec->rule_id,
        .watched = rec->watched,
        .muted = rec->muted,
        .ssid = rec->ssid,
        .label = rec->rule_id ? rec->rule_label : "",
        .brand = rec->brand,
        .sec = rec->security,
    };
    char line[FCP_LINE_MAX + 1];
    if(fcp_line_device(line, sizeof(line), &d) < 0) return true; // unencodable: skip
    if(!phonelink_send(app->phonelink, line)) return false;
    AppLinkState* ls = &app->link;
    ls->sent_rssi[slot] = rec->rssi;
    ls->sent_tick[slot] = furi_get_tick() | 1; // never 0 once sent
    ls->sent_sig[slot] = link_sig(rec);
    return true;
}

static void link_pump(void* ctx) {
    FlipCopApp* app = ctx;
    PhoneLink* pl = app->phonelink;
    AppLinkState* ls = &app->link;
    char line[FCP_LINE_MAX + 1];
    if(!pl) return; // still starting up

    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    if(ls->need_clear && phonelink_send(pl, "C")) ls->need_clear = false;
    if(ls->need_hello) {
        const char* name = furi_hal_version_get_name_ptr();
        fcp_line_hello(line, sizeof(line), name ? name : "");
        if(phonelink_send(pl, line)) ls->need_hello = false;
    }

    uint32_t hits = 0;
    for(size_t i = 0; i < app->db.count; i++)
        if(app->db.items[i].rule_id) hits++;
    fcp_line_status(line, sizeof(line), link_scan_state(app), app->db.count, hits);
    if((ls->need_status || strcmp(line, ls->last_status) != 0) && phonelink_send(pl, line)) {
        strlcpy(ls->last_status, line, sizeof(ls->last_status));
        ls->need_status = false;
    }

    // Alerts, each preceded by its device record so the phone can show it
    while(ls->alert_count && phonelink_queue_free(pl) >= 2) {
        uint8_t slot = ls->alerts[ls->alert_head].slot;
        if(slot < app->db.count && dirty_take(ls, slot) && !send_device_locked(app, slot)) {
            dirty_set(ls, slot);
            break;
        }
        fcp_line_alert(line, sizeof(line), slot, ls->alerts[ls->alert_head].text);
        if(!phonelink_send(pl, line)) break;
        ls->alert_head = (ls->alert_head + 1) % APP_LINK_ALERTS;
        ls->alert_count--;
    }

    for(size_t slot = 0; slot < app->db.count && phonelink_queue_free(pl) > 0; slot++) {
        if(!dirty_take(ls, (uint8_t)slot)) continue;
        if(!send_device_locked(app, (uint8_t)slot)) {
            dirty_set(ls, (uint8_t)slot);
            break;
        }
    }
    furi_mutex_release(app->db_mutex);
}

// ---------------------------------------------------------------------------
// Commands (phonelink thread)

static void link_on_line(void* ctx, const char* line) {
    FlipCopApp* app = ctx;
    FcpCmd cmd = fcp_parse_command(line);
    switch(cmd.kind) {
    case FcpCmdWatch:
    case FcpCmdMute:
        if(!flipcop_toggle_slot(app, (uint8_t)cmd.arg, cmd.kind == FcpCmdWatch)) {
            app_link_status_changed(app); // unknown slot: nudge the phone to resync
        }
        break;
    case FcpCmdScan:
        flipcop_set_scan(app, cmd.arg != 0);
        break;
    case FcpCmdSync:
        furi_mutex_acquire(app->db_mutex, FuriWaitForever);
        app->link.need_hello = true;
        app->link.need_status = true;
        for(size_t slot = 0; slot < app->db.count; slot++) dirty_set(&app->link, (uint8_t)slot);
        furi_mutex_release(app->db_mutex);
        break;
    case FcpCmdNone:
    default:
        FURI_LOG_D(TAG, "Ignored line: %.20s", line);
        break;
    }
}

static void link_on_state(void* ctx, PhoneLinkState state) {
    FlipCopApp* app = ctx;
    app->link_state = state;
}

void app_link_start(FlipCopApp* app) {
    if(app->phonelink) return;
    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    memset(&app->link, 0, sizeof(app->link));
    furi_mutex_release(app->db_mutex);
    PhoneLinkCallbacks cb = {
        .on_line = link_on_line,
        .on_pump = link_pump,
        .on_state = link_on_state,
        .ctx = app,
    };
    app->link_state = PhoneLinkStateOff;
    PhoneLink* pl = phonelink_start(&cb);
    app->link_state = phonelink_state(pl);
    app->phonelink = pl;
}

void app_link_stop(FlipCopApp* app) {
    if(!app->phonelink) return;
    PhoneLink* pl = app->phonelink;
    phonelink_stop(pl); // joins the link thread: no pump/commands after this
    app->phonelink = NULL;
    app->link_state = PhoneLinkStateOff;
}
