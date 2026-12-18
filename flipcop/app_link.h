// FlipCop <-> phone link glue: decides what to send (device records, status,
// alerts) and executes phone commands. Transport lives in phonelink.c, wire
// format in fcproto.c.
//
// Device records are not queued: each db slot has a dirty bit, and the pump
// sends dirty slots whenever the link has room. Re-marking coalesces, so a
// snapshot of every device needs no buffer and nothing is dropped.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "devices.h"
#include "phonelink.h"

#define APP_LINK_ALERTS 4

typedef struct {
    // All fields below are protected by app->db_mutex
    uint8_t dirty[(DEV_MAX + 7) / 8];
    int8_t sent_rssi[DEV_MAX];
    uint32_t sent_tick[DEV_MAX]; // 0 = never sent this connection
    uint8_t sent_sig[DEV_MAX];   // flags signature at last send (see link_sig)
    bool need_hello;
    bool need_status;
    bool need_clear;
    char last_status[40];
    struct {
        uint8_t slot;
        char text[64];
    } alerts[APP_LINK_ALERTS];
    uint8_t alert_head, alert_count;
} AppLinkState;

typedef struct FlipCopApp FlipCopApp;

// Start/stop the phone link (no-op if already in that state).
void app_link_start(FlipCopApp* app);
void app_link_stop(FlipCopApp* app);

// Hooks. *_locked variants require app->db_mutex held.
void app_link_device_event_locked(FlipCopApp* app, const DeviceRec* rec, DevEvent evt);
void app_link_alert_locked(FlipCopApp* app, const DeviceRec* rec, const char* text);
void app_link_mark_dirty_locked(FlipCopApp* app, uint8_t slot);
void app_link_cleared_locked(FlipCopApp* app);
// Ask for a fresh status line (scan state changed on the Flipper).
void app_link_status_changed(FlipCopApp* app);
