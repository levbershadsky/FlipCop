// FlipCop device database implementation.
#include "devices.h"
#include "rules.h"
#include "flipcop_app_i.h"

#include <stdio.h>
#include <string.h>

void devdb_init(DevDB* db) {
    memset(db, 0, sizeof(DevDB));
}

void devdb_clear(DevDB* db) {
    db->count = 0;
}

static DeviceRec* devdb_alloc(DevDB* db) {
    if(db->count < DEV_MAX) {
        DeviceRec* rec = &db->items[db->count++];
        memset(rec, 0, sizeof(DeviceRec));
        rec->parent_idx = 0xFF;
        rec->rssi = -128;
        return rec;
    }
    // Full: evict the oldest non-hit, non-watched record (slot reuse keeps indices stable)
    int oldest = -1;
    uint32_t oldest_tick = 0xFFFFFFFF;
    for(size_t i = 0; i < db->count; i++) {
        DeviceRec* r = &db->items[i];
        if(r->rule_id != 0 || r->watched) continue;
        if(r->last_seen < oldest_tick) {
            oldest_tick = r->last_seen;
            oldest = (int)i;
        }
    }
    if(oldest < 0) return NULL; // everything is a keep; drop new device
    DeviceRec* rec = &db->items[oldest];
    memset(rec, 0, sizeof(DeviceRec));
    rec->parent_idx = 0xFF;
    rec->rssi = -128;
    return rec;
}

static void devdb_touch(DeviceRec* rec, int8_t rssi, uint32_t now) {
    rec->last_seen = now;
    if(rssi > -128) {
        rec->rssi = rssi; // keep latest signal reading for proximity display
    }
}

// Reclassify against watch/mute/rules. Writes the previous rule id when non-NULL.
static void devdb_classify(DeviceRec* rec, const struct Rules* rules, uint8_t* prev_rule_id) {
    if(prev_rule_id) *prev_rule_id = rec->rule_id;
    char label[RULE_LABEL_MAX];
    char key[64];
    if(rec->mac_known) {
        snprintf(
            key,
            sizeof(key),
            "%02x:%02x:%02x:%02x:%02x:%02x",
            rec->mac[0],
            rec->mac[1],
            rec->mac[2],
            rec->mac[3],
            rec->mac[4],
            rec->mac[5]);
    } else {
        key[0] = '\0';
    }
    rec->watched = rules_is_watched(rules, key) || rules_is_watched(rules, rec->ssid);
    rec->muted = rules_is_muted(rules, key) || rules_is_muted(rules, rec->ssid);
    if(rec->muted) {
        rec->rule_id = 0;
        rec->rule_label[0] = '\0';
        return;
    }
    uint8_t id = rules_match(rules, rec->mac, rec->mac_known, rec->ssid, label, sizeof(label));
    if(id == 0 && rec->watched) {
        strncpy(label, "Watched", sizeof(label) - 1);
        label[sizeof(label) - 1] = '\0';
        id = 0xFF;
    }
    rec->rule_id = id;
    if(id != 0) {
        strncpy(rec->rule_label, label, RULE_LABEL_MAX - 1);
        rec->rule_label[RULE_LABEL_MAX - 1] = '\0';
    } else {
        rec->rule_label[0] = '\0';
    }
}

static DevEvent devdb_event_for(bool is_new, uint8_t prev_rule_id, const DeviceRec* rec) {
    if(is_new) return DevEventNew;
    if(rec->rule_id != 0 && prev_rule_id == 0) return DevEventHit;
    return DevEventUpdate;
}

DeviceRec* devdb_upsert_ap(
    DevDB* db,
    const struct Rules* rules,
    const char* essid,
    int8_t rssi,
    uint8_t channel,
    uint8_t list_slot,
    DevEvent* evt) {
    uint32_t now = furi_get_tick();
    bool is_new = false;
    const char* name = (essid && essid[0]) ? essid : "(hidden)";
    DeviceRec* rec = NULL;
    for(size_t i = 0; i < db->count; i++) {
        if(db->items[i].type == DevTypeAP && strcmp(db->items[i].ssid, name) == 0) {
            rec = &db->items[i];
            break;
        }
    }
    if(!rec) {
        rec = devdb_alloc(db);
        if(!rec) {
            *evt = DevEventUpdate;
            return NULL;
        }
        is_new = true;
        rec->type = DevTypeAP;
        rec->first_seen = now;
        strncpy(rec->ssid, name, DEV_SSID_MAX - 1);
        rec->ssid[DEV_SSID_MAX - 1] = '\0';
        db->seen_total++;
    }
    uint8_t prev_rule;
    rec->list_slot = list_slot;
    rec->channel = channel;
    devdb_touch(rec, rssi, now);
    devdb_classify(rec, rules, &prev_rule);
    *evt = devdb_event_for(is_new, prev_rule, rec);
    return rec;
}

DeviceRec* devdb_upsert_station(
    DevDB* db,
    const struct Rules* rules,
    const uint8_t mac[6],
    const char* parent_ssid,
    int8_t rssi,
    DevEvent* evt) {
    uint32_t now = furi_get_tick();
    bool is_new = false;
    DeviceRec* rec = NULL;
    for(size_t i = 0; i < db->count; i++) {
        if(db->items[i].type == DevTypeStation && db->items[i].mac_known &&
           memcmp(db->items[i].mac, mac, 6) == 0) {
            rec = &db->items[i];
            break;
        }
    }
    if(!rec) {
        rec = devdb_alloc(db);
        if(!rec) {
            *evt = DevEventUpdate;
            return NULL;
        }
        is_new = true;
        rec->type = DevTypeStation;
        rec->first_seen = now;
        memcpy(rec->mac, mac, 6);
        rec->mac_known = true;
        db->seen_total++;
    }
    if(parent_ssid && parent_ssid[0]) {
        strncpy(rec->ssid, parent_ssid, DEV_SSID_MAX - 1);
        rec->ssid[DEV_SSID_MAX - 1] = '\0';
    }
    // attach to parent AP record
    rec->parent_idx = 0xFF;
    if(parent_ssid && parent_ssid[0]) {
        for(size_t i = 0; i < db->count; i++) {
            if(db->items[i].type == DevTypeAP && strcmp(db->items[i].ssid, parent_ssid) == 0) {
                rec->parent_idx = (uint8_t)i;
                break;
            }
        }
    }
    uint8_t prev_rule;
    devdb_touch(rec, rssi, now);
    devdb_classify(rec, rules, &prev_rule);
    *evt = devdb_event_for(is_new, prev_rule, rec);
    return rec;
}

DeviceRec* devdb_upsert_ble(
    DevDB* db,
    const struct Rules* rules,
    const uint8_t mac[6],
    const char* name,
    const char* brand,
    int8_t rssi,
    DevEvent* evt) {
    uint32_t now = furi_get_tick();
    bool is_new = false;
    const char* nm = (name && name[0]) ? name : "(unknown)";
    DeviceRec* rec = NULL;
    for(size_t i = 0; i < db->count; i++) {
        DeviceRec* r = &db->items[i];
        if(r->type != DevTypeBLE) continue;
        if(mac && r->mac_known && memcmp(r->mac, mac, 6) == 0) {
            rec = r;
            break;
        }
        if(!mac && !r->mac_known && strcmp(r->ssid, nm) == 0) {
            rec = r;
            break;
        }
    }
    if(!rec) {
        rec = devdb_alloc(db);
        if(!rec) {
            *evt = DevEventUpdate;
            return NULL;
        }
        is_new = true;
        rec->type = DevTypeBLE;
        rec->first_seen = now;
        strncpy(rec->ssid, nm, DEV_SSID_MAX - 1);
        rec->ssid[DEV_SSID_MAX - 1] = '\0';
        if(mac) {
            memcpy(rec->mac, mac, 6);
            rec->mac_known = true;
        }
        db->seen_total++;
    }
    if(brand && brand[0]) {
        strncpy(rec->brand, brand, DEV_BRAND_MAX - 1);
        rec->brand[DEV_BRAND_MAX - 1] = '\0';
    }
    uint8_t prev_rule;
    devdb_touch(rec, rssi, now);
    devdb_classify(rec, rules, &prev_rule);
    *evt = devdb_event_for(is_new, prev_rule, rec);
    return rec;
}

void devdb_enrich_ap(
    DevDB* db,
    const struct Rules* rules,
    DeviceRec* rec,
    const uint8_t mac[6],
    const char* brand,
    const char* security,
    int8_t rssi) {
    UNUSED(db);
    uint8_t prev_rule;
    if(mac) {
        memcpy(rec->mac, mac, 6);
        rec->mac_known = true;
    }
    if(brand && brand[0]) {
        strncpy(rec->brand, brand, DEV_BRAND_MAX - 1);
        rec->brand[DEV_BRAND_MAX - 1] = '\0';
    }
    if(security && security[0]) {
        strncpy(rec->security, security, DEV_SEC_MAX - 1);
        rec->security[DEV_SEC_MAX - 1] = '\0';
    }
    devdb_touch(rec, rssi, furi_get_tick());
    devdb_classify(rec, rules, &prev_rule);
}

uint8_t devdb_reevaluate(DeviceRec* rec, const struct Rules* rules) {
    rec->rule_id = 0;
    rec->rule_label[0] = '\0';
    rec->muted = false;
    rec->watched = false;
    devdb_classify(rec, rules, NULL);
    return rec->rule_id;
}

static bool devdb_order_cmp(const DeviceRec* a, const DeviceRec* b) {
    // hits first, then watched, then strongest rssi, then newest
    uint8_t ha = (a->rule_id != 0) ? 1 : 0;
    uint8_t hb = (b->rule_id != 0) ? 1 : 0;
    if(ha != hb) return ha > hb;
    if(a->watched != b->watched) return a->watched;
    if(a->rssi != b->rssi) return a->rssi > b->rssi;
    return a->last_seen > b->last_seen;
}

void devdb_build_display_order(DevDB* db, uint8_t* order, size_t* order_count) {
    size_t n = 0;
    for(size_t i = 0; i < db->count && n < 255; i++) {
        order[n++] = (uint8_t)i;
    }
    // insertion sort (n <= DEV_MAX)
    for(size_t i = 1; i < n; i++) {
        uint8_t key = order[i];
        size_t j = i;
        // shift while key belongs before its predecessor (cmp(a,b): a sorts first)
        while(j > 0 && devdb_order_cmp(&db->items[key], &db->items[order[j - 1]])) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = key;
    }
    *order_count = n;
}

size_t devdb_sync_selection(const uint8_t* order, size_t n, uint8_t* slot, size_t fallback) {
    if(n == 0) {
        *slot = DEVDB_NO_SLOT;
        return 0;
    }
    if(*slot != DEVDB_NO_SLOT) {
        for(size_t i = 0; i < n; i++) {
            if(order[i] == *slot) return i;
        }
    }
    if(fallback >= n) fallback = n - 1;
    *slot = order[fallback];
    return fallback;
}
