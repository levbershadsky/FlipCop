// FlipCop Marauder UART client.
// Speaks the ESP32 Marauder serial CLI over the Flipper's GPIO USART (pins 13/14)
// at 115200 baud. Supports firmware v1.2 .. v1.21+:
//   scan start:   "scanall" (v1.20+, AP+stations) with fallback to "sniffbeacon"
//   poll:         "list -a" (APs) and "list -c" (stations per AP)
//   enrich:       "info -a <i>" -> BSSID / Brand / Security (recent firmware)
//   stop:         "stopscan"
#pragma once

#include <furi.h>
#include <furi_hal_serial.h>
#include <stdbool.h>
#include <stdint.h>

#include "devices.h"

typedef enum {
    ScanModeAP = 0, // sniffbeacon: APs only (works on all Marauder versions)
    ScanModeAPSta,  // scanall: APs + stations (v1.20+), falls back if unsupported
} ScanMode;

// Called by the worker when a device record changed in a way the app should react to.
typedef void (*MarauderDeviceCb)(void* ctx, DeviceRec* rec, DevEvent evt);

typedef struct Marauder {
    FuriThread* thread;
    FuriStreamBuffer* rx_stream;
    volatile uint16_t rx_pending; // bytes received since the worker was last woken
    FuriHalSerialHandle* serial;
    struct Expansion* expansion; // disabled while we own the USART
    FuriMutex* db_mutex;
    FuriMutex* tx_mutex;
    volatile bool running;
    volatile bool scan_requested;
    volatile bool scan_active;
    ScanMode scan_mode;
    bool scanall_fallback_done;
    bool scanall_ok; // scanall has been confirmed once: never fall back
    uint8_t scan_attempts; // unconfirmed start commands in the current sequence
    uint32_t scan_cmd_tick; // when we last sent a start command
    uint32_t next_poll_tick;
    bool poll_toggle;

    // Watchdog: reboot Marauder when a confirmed scan stops producing devices
    uint32_t last_data_tick; // last parsed AP/station/BLE line (or scan start)
    uint32_t wd_interval; // current no-data limit, doubles per reboot
    bool booting; // waiting for Marauder to come back after "reboot"
    uint32_t boot_until;

    // Enrichment queue (firmware list indices of APs lacking a MAC)
    uint8_t enrich_queue[8];
    uint8_t enrich_head, enrich_tail;
    int16_t enrich_pending; // -1 none
    uint32_t enrich_deadline;
    DeviceRec* enrich_rec;
    uint8_t info_mac[6];
    bool info_has_mac;
    char info_brand[DEV_BRAND_MAX];
    char info_security[DEV_SEC_MAX];

    // RX line assembly
    char line[256];
    size_t line_len;

    // Parser context
    int parser_state;
    bool in_station_section;
    char sta_parent[64];

    // Injected dependencies
    DevDB* db;
    const struct Rules* rules;
    MarauderDeviceCb device_cb;
    void* cb_ctx;
} Marauder;

void marauder_init(Marauder* m);
void marauder_free(Marauder* m);

// Start/stop the UART worker. db/rules/db_mutex must outlive the worker.
bool marauder_start(
    Marauder* m,
    DevDB* db,
    const struct Rules* rules,
    FuriMutex* db_mutex,
    MarauderDeviceCb cb,
    void* cb_ctx);
void marauder_stop(Marauder* m);

// Scan control (safe from any thread; all TX happens on the worker)
void marauder_set_scan(Marauder* m, bool on);
void marauder_clear_devices(Marauder* m);
