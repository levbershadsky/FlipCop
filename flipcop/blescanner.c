// FlipCop BLE scanner implementation.
//
// Compiled WITH FCP_BLE_SCAN=1: drives the Flipper's own radio (STM32WB55) using
// the scanning HAL that ships in firmware forks with the BLE "full" radio stack
// (e.g. Flipper Blue++, eternal-flame-AD's Unleashed fork). Those firmwares
// export furi_hal_bt_start_scanning() and deliver raw advertisement reports.
//
// Compiled WITHOUT it (stock OFW / Momentum / Unleashed releases): the radio
// stack is "light" (peripheral-only) and cannot observe; everything is a stub.
#include "blescanner.h"
#include "flipcop_app_i.h"

#include <stdio.h>
#include <string.h>
#define BLE_QUEUE_SIZE   16
#define BLE_ADV_MAX_LEN  31
#define BLE_LRU_SIZE     8
#define BLE_LRU_HOLD_MS  1500

typedef struct {
    uint8_t mac[6]; // normal order: mac[0] is the first octet
    int8_t rssi;
    uint8_t len;
    uint8_t data[BLE_ADV_MAX_LEN];
} BleEventMsg;

struct BleScanner {
    FuriMessageQueue* queue;
    FuriThread* thread;
    volatile bool running;
    // callback-side LRU to keep the queue from flooding
    uint8_t lru_mac[BLE_LRU_SIZE][6];
    uint32_t lru_tick[BLE_LRU_SIZE];
    uint8_t lru_next;
    uint32_t dropped;
    // deps
    DevDB* db;
    const struct Rules* rules;
    FuriMutex* db_mutex;
    MarauderDeviceCb device_cb;
    void* cb_ctx;
};

#ifdef FCP_BLE_SCAN

#include <furi_hal_bt.h>

// BLE SIG company IDs we can name
typedef struct {
    uint16_t id;
    const char* name;
} CompanyId;

static const CompanyId company_ids[] = {
    {0x004C, "Apple"},
    {0x0006, "Microsoft"},
    {0x0075, "Samsung"},
    {0x00E0, "Google"},
    {0x0087, "Garmin"},
    {0x0157, "Anker"},
    {0x09C8, "XUNTONG"}, // Flock camera battery beacon
};

static const char* company_name(uint16_t id) {
    for(size_t i = 0; i < sizeof(company_ids) / sizeof(company_ids[0]); i++) {
        if(company_ids[i].id == id) return company_ids[i].name;
    }
    return NULL;
}

// Called from the radio stack's event thread. Must not block or allocate.
static void ble_scan_cb(
    uint8_t event_type,
    uint8_t address_type,
    uint8_t mac_address[6],
    int8_t rssi,
    uint8_t size,
    const uint8_t* data,
    void* context) {
    UNUSED(event_type);
    UNUSED(address_type);
    BleScanner* bs = context;
    if(!bs || !bs->running) return;

    // LRU dedup: skip if we queued this MAC within the hold window
    uint32_t now = furi_get_tick();
    for(size_t i = 0; i < BLE_LRU_SIZE; i++) {
        if(bs->lru_tick[i] != 0 && (now - bs->lru_tick[i]) < BLE_LRU_HOLD_MS &&
           memcmp(bs->lru_mac[i], mac_address, 6) == 0) {
            return;
        }
    }
    memcpy(bs->lru_mac[bs->lru_next], mac_address, 6);
    bs->lru_tick[bs->lru_next] = now;
    bs->lru_next = (uint8_t)((bs->lru_next + 1) % BLE_LRU_SIZE);

    BleEventMsg msg;
    // HCI reports deliver the address LSB-first; normalize to msb-first
    for(int i = 0; i < 6; i++) msg.mac[i] = mac_address[5 - i];
    msg.rssi = rssi;
    msg.len = size > BLE_ADV_MAX_LEN ? BLE_ADV_MAX_LEN : size;
    memcpy(msg.data, data, msg.len);

    if(furi_message_queue_put(bs->queue, &msg, 0) != FuriStatusOk) {
        bs->dropped++;
    }
}

// Parse one advertisement: extract name, company id, Apple continuity type
static void parse_adv(
    const uint8_t* data,
    uint8_t len,
    char* name,
    size_t name_len,
    uint16_t* company_id,
    uint8_t* apple_type) {
    name[0] = '\0';
    *company_id = 0;
    *apple_type = 0;
    uint8_t cursor = 0;
    while(cursor + 1 < len) {
        uint8_t l = data[cursor];
        if(l == 0) break;
        uint8_t type = data[cursor + 1];
        const uint8_t* payload = data + cursor + 2;
        uint8_t plen = l - 1;
        if(cursor + 2 + plen > len) break;
        if((type == 0x08 || type == 0x09) && name_len > 0) {
            uint8_t n = plen < name_len - 1 ? plen : (uint8_t)(name_len - 1);
            memcpy(name, payload, n);
            name[n] = '\0';
        } else if(type == 0xFF && plen >= 3) {
            *company_id = (uint16_t)(payload[0] | (payload[1] << 8));
            if(*company_id == 0x004C) *apple_type = payload[2];
        }
        cursor = (uint8_t)(cursor + l + 1);
    }
}

static int32_t ble_worker(void* ctx) {
    BleScanner* bs = ctx;
    BleEventMsg msg;
    while(bs->running) {
        if(furi_message_queue_get(bs->queue, &msg, 250) != FuriStatusOk) continue;

        char name[32];
        uint16_t cid;
        uint8_t apple_type;
        parse_adv(msg.data, msg.len, name, sizeof(name), &cid, &apple_type);
        const char* brand = company_name(cid);

        DevEvent evt = DevEventUpdate;
        furi_mutex_acquire(bs->db_mutex, FuriWaitForever);
        DeviceRec* rec = devdb_upsert_ble(bs->db, bs->rules, msg.mac, name, brand, msg.rssi, &evt);
        if(rec) {
            // Special detections layered on top of OUI/SSID rules
            bool special = false;
            char label[RULE_LABEL_MAX];
            if(cid == 0x004C && apple_type == 0x12) {
                strncpy(label, "FindMy tag?", sizeof(label) - 1);
                special = true;
            } else if(cid == 0x09C8 || strncmp(name, "Penguin-", 8) == 0) {
                strncpy(label, "Flock battery", sizeof(label) - 1);
                special = true;
            }
            if(special && rec->rule_id == 0 && !rec->muted) {
                label[sizeof(label) - 1] = '\0';
                rec->rule_id = 0xFE;
                strncpy(rec->rule_label, label, RULE_LABEL_MAX - 1);
                rec->rule_label[RULE_LABEL_MAX - 1] = '\0';
            }
            if(rec->rule_id != 0 && evt == DevEventUpdate && rec->last_alert == 0) {
                evt = DevEventHit; // first sighting of a special/BLE match
            }
        }
        furi_mutex_release(bs->db_mutex);

        if(rec && bs->device_cb) bs->device_cb(bs->cb_ctx, rec, evt);
    }
    return 0;
}

bool blescanner_supported(void) {
    return furi_hal_bt_get_radio_stack() == FuriHalBtStackFull;
}

BleScanner* blescanner_start(
    DevDB* db,
    const struct Rules* rules,
    FuriMutex* db_mutex,
    MarauderDeviceCb device_cb,
    void* cb_ctx) {
    if(!blescanner_supported()) return NULL;
    BleScanner* bs = malloc(sizeof(BleScanner));
    memset(bs, 0, sizeof(BleScanner));
    bs->db = db;
    bs->rules = rules;
    bs->db_mutex = db_mutex;
    bs->device_cb = device_cb;
    bs->cb_ctx = cb_ctx;
    bs->queue = furi_message_queue_alloc(BLE_QUEUE_SIZE, sizeof(BleEventMsg));
    bs->running = true;
    bs->thread = furi_thread_alloc_ex("FlipCopBle", 2048, ble_worker, bs);
    furi_thread_start(bs->thread);
    furi_hal_bt_start_scanning(ble_scan_cb, bs, false); // passive: no scan requests
    return bs;
}

void blescanner_stop(BleScanner* bs) {
    if(!bs) return;
    bs->running = false;
    furi_hal_bt_stop_scanning();
    furi_thread_join(bs->thread);
    furi_thread_free(bs->thread);
    furi_message_queue_free(bs->queue);
    free(bs);
}

#else // !FCP_BLE_SCAN - stubs for firmware without the scanning API

bool blescanner_supported(void) {
    return false;
}

BleScanner* blescanner_start(
    DevDB* db,
    const struct Rules* rules,
    FuriMutex* db_mutex,
    MarauderDeviceCb device_cb,
    void* cb_ctx) {
    UNUSED(db);
    UNUSED(rules);
    UNUSED(db_mutex);
    UNUSED(device_cb);
    UNUSED(cb_ctx);
    return NULL;
}

void blescanner_stop(BleScanner* bs) {
    UNUSED(bs);
}

#endif
