// FlipCop - passive Wi-Fi awareness radar for Flipper Zero + Marauder devboard.
// Central app types shared between modules.
#pragma once

#include <furi.h>
#include <furi_hal_serial.h>
#include <gui/gui.h>
#include <gui/view_dispatcher.h>
#include <gui/scene_manager.h>
#include <gui/modules/submenu.h>
#include <gui/modules/variable_item_list.h>
#include <gui/modules/widget.h>
#include <gui/modules/text_input.h>
#include <notification/notification.h>

#include "rules.h"
#include "devices.h"
#include "marauder.h"
#include "blescanner.h"
#include "csvlog.h"
#include "settings.h"
#include "view_radar.h"
#include "view_list.h"
#include "view_detail.h"
#include "phonelink.h"
#include "app_link.h"

#define FLIPCOP_APP_NAME   "FlipCop"
#define FLIPCOP_VERSION    "1.0"

#define FLIPCOP_DIR        "/ext/apps_data/flipcop"
#define FLIPCOP_PATH(name) FLIPCOP_DIR "/" name

// View ids for the view dispatcher
typedef enum {
    FlipCopViewRadar,
    FlipCopViewList,
    FlipCopViewDetail,
    FlipCopViewMenu,
    FlipCopViewWatch,
    FlipCopViewTextInput,
    FlipCopViewSettings,
    FlipCopViewAbout,
    FlipCopViewCount,
} FlipCopView;

// Scene ids for the scene manager (order must match scene_handlers[])
typedef enum {
    FlipCopSceneRadar,
    FlipCopSceneMenu,
    FlipCopSceneList,
    FlipCopSceneDetail,
    FlipCopSceneWatch,
    FlipCopSceneTextInput,
    FlipCopSceneSettings,
    FlipCopSceneAbout,
    FlipCopSceneCount,
} FlipCopScene;

// Events raised by the marauder worker thread to the UI (set as bit flags)
typedef enum {
    AppFlagAlert     = (1 << 0), // a new rule hit happened, alert_text is fresh
    AppFlagDbChanged = (1 << 1), // device list changed (new/removed/updated)
    AppFlagScanState = (1 << 2), // scan active state changed
} AppFlags;

typedef struct FlipCopApp {
    // GUI
    ViewDispatcher* view_dispatcher;
    SceneManager* scene_manager;
    NotificationApp* notification;
    Gui* gui;

    // Modules
    Settings settings;
    Rules rules;
    DevDB db;
    Marauder marauder;
    BleScanner* ble_scanner;
    CsvLog csv;

    // Views / modules
    RadarView* radar_view;
    ListView* list_view;
    DetailView* detail_view;
    Submenu* submenu;
    Submenu* watch_submenu;
    VariableItemList* var_list;
    Widget* about_widget;
    TextInput* text_input;
    char text_input_buf[40];
    bool text_input_is_watch;

    // Shared state (protected by db_mutex where noted)
    FuriMutex* db_mutex;
    volatile uint32_t flags;            // AppFlags, worker -> UI
    char alert_text[64];                // db_mutex
    uint32_t alert_seq;                 // db_mutex, bumped per alert
    bool serial_ok;                     // UART acquired at start
    bool scan_running;                  // UI-visible scan state

    // Phone link (NULL when off)
    PhoneLink* phonelink;
    volatile PhoneLinkState link_state;
    AppLinkState link;                  // db_mutex
} FlipCopApp;

// Called from application.c: raise alert for a record (already under db lock not required)
void flipcop_on_device_event(void* ctx, DeviceRec* rec, DevEvent evt);

// Toggle watch (or mute) on the device in db slot `slot`, persist the list and
// re-evaluate its rules. Shared by the detail view and the phone link so both
// behave identically. Thread-safe. False if the slot holds no device.
bool flipcop_toggle_slot(FlipCopApp* app, uint8_t slot, bool watch);

// Start/stop scanning (radar key, menu, phone). Thread-safe.
void flipcop_set_scan(FlipCopApp* app, bool on);
