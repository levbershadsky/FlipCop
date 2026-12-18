// FlipCop device database: deduplicated observations of APs, stations and BLE devices.
#pragma once

#include <furi.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "rules.h"

#define DEV_MAX        220
#define DEV_SSID_MAX   33
#define DEV_BRAND_MAX  20
#define DEV_SEC_MAX    14

typedef enum {
    DevEventNew = 0,  // device seen for the first time this session
    DevEventHit,      // device newly matched a watch rule (or re-hit after absence)
    DevEventUpdate,   // routine rssi/refresh update
} DevEvent;

typedef enum {
    DevTypeAP = 0,
    DevTypeStation,
    DevTypeBLE,
} DevType;

typedef struct DeviceRec {
    uint8_t mac[6];
    bool mac_known;
    char ssid[DEV_SSID_MAX];     // AP: essid. Station/BLE: name or parent ssid
    uint8_t parent_idx;          // station: index of parent AP in db, 0xFF none
    int8_t rssi;                 // -128 = unknown
    uint8_t channel;
    char brand[DEV_BRAND_MAX];
    char security[DEV_SEC_MAX];  // AP: "WPA2" etc, "" unknown
    DevType type;
    uint32_t first_seen;         // furi_get_tick() ms
    uint32_t last_seen;
    uint32_t last_alert;         // last alert tick for cooldown
    uint8_t rule_id;             // 0 = no match
    char rule_label[RULE_LABEL_MAX];
    uint8_t list_slot;           // firmware list index (APs), for info -a enrichment
    bool enriched;               // enrichment attempted
    bool watched;
    bool muted;
} DeviceRec;

typedef struct {
    DeviceRec items[DEV_MAX];
    size_t count;
    uint32_t seen_total;         // total unique devices ever seen this session
} DevDB;

void devdb_init(DevDB* db);
void devdb_clear(DevDB* db);

// Upsert an access point by essid (mesh nodes with same essid merge; latest rssi kept).
// Sets *evt to the event the app should process (New/Hit/Update).
DeviceRec* devdb_upsert_ap(
    DevDB* db,
    const struct Rules* rules,
    const char* essid,
    int8_t rssi,
    uint8_t channel,
    uint8_t list_slot,
    DevEvent* evt);

// Upsert a station by MAC.
DeviceRec* devdb_upsert_station(
    DevDB* db,
    const struct Rules* rules,
    const uint8_t mac[6],
    const char* parent_ssid,
    int8_t rssi,
    DevEvent* evt);

// Upsert a BLE device by MAC (real MAC from raw advertisements when available)
// and/or name (Marauder's list -b has no MAC).
DeviceRec* devdb_upsert_ble(
    DevDB* db,
    const struct Rules* rules,
    const uint8_t mac[6],
    const char* name,
    const char* brand,
    int8_t rssi,
    DevEvent* evt);

// Fill in MAC / brand / security from an info -a response, re-evaluate rules.
void devdb_enrich_ap(
    DevDB* db,
    const struct Rules* rules,
    DeviceRec* rec,
    const uint8_t mac[6],
    const char* brand,
    const char* security,
    int8_t rssi);

// Re-evaluate rules for a record (after watch/mute changes). Returns new rule id.
uint8_t devdb_reevaluate(DeviceRec* rec, const struct Rules* rules);

// Sort helper: builds an index array ordered by (rule hit desc, watched desc, rssi desc)
#define DEVDB_NO_SLOT 0xFF

// The display order re-sorts constantly (RSSI, hits, watch state). Views track the
// selected *device* by its db slot (stable: slots are reused, never moved) and call
// this after each rebuild to get its current position. If the slot is gone, falls
// back to `fallback` (clamped) and adopts the device found there.
size_t devdb_sync_selection(const uint8_t* order, size_t n, uint8_t* slot, size_t fallback);

void devdb_build_display_order(DevDB* db, uint8_t* order, size_t* order_count);
