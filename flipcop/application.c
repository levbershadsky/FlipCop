// FlipCop application: lifecycle, scenes, alerts.
#include "flipcop_app_i.h"

#include <gui/canvas.h>
#include <gui/elements.h>
#include <gui/modules/submenu.h>
#include <gui/modules/variable_item_list.h>
#include <gui/modules/widget.h>
#include <gui/modules/text_input.h>
#include <gui/scene_manager.h>
#include <gui/view_dispatcher.h>
#include <notification/notification_messages.h>
#include <stdio.h>

#define TAG "FlipCop"

// Custom events (radar/list/detail views)
enum {
    RadarEventToggleScan = 100,
    RadarEventMenu = 101,
    RadarEventList = 102,
    ListEventDetail = 110,
    DetailEventWatch = 120,
    DetailEventMute = 121,
};

// ---------------------------------------------------------------------------
// Alerts

static const NotificationSequence sequence_alert_vibro = {
    &message_vibro_on,
    &message_delay_100,
    &message_vibro_off,
    &message_delay_100,
    &message_vibro_on,
    &message_delay_100,
    &message_vibro_off,
    &message_delay_100,
    &message_vibro_on,
    &message_delay_250,
    &message_vibro_off,
};

static const NotificationSequence sequence_alert_sound = {
    &message_note_c6,
    &message_delay_100,
    &message_note_e7,
    &message_delay_100,
    &message_note_c7,
    &message_delay_250,
    &message_note_e7,
};

// Called from the Marauder worker thread when a device record changes.
void flipcop_on_device_event(void* ctx, DeviceRec* rec, DevEvent evt) {
    FlipCopApp* app = ctx;
    uint32_t now = furi_get_tick();

    bool hit = (evt == DevEventHit) || (evt == DevEventNew && rec->rule_id != 0);

    if(app->phonelink) {
        furi_mutex_acquire(app->db_mutex, FuriWaitForever);
        app_link_device_event_locked(app, rec, evt);
        furi_mutex_release(app->db_mutex);
    }

    if(evt == DevEventNew && app->settings.csv_log && app->csv.open) {
        csvlog_row(&app->csv, rec, rec->rule_id ? rec->rule_label : NULL);
    }

    if(hit) {
        bool notify = false;
        furi_mutex_acquire(app->db_mutex, FuriWaitForever);
        if(now - rec->last_alert > app->settings.cooldown_s * 1000u) {
            rec->last_alert = now;
            notify = true;
            // build alert text: "label: name"
            snprintf(
                app->alert_text, sizeof(app->alert_text), "%.18s: %.20s", rec->rule_label, rec->ssid);
            app->alert_seq++;
            app_link_alert_locked(app, rec, app->alert_text);
        }
        furi_mutex_release(app->db_mutex);

        if(notify && app->settings.csv_log && app->csv.open) {
            csvlog_row(&app->csv, rec, rec->rule_label);
        }
        if(notify) {
            switch(app->settings.alert_mode) {
            case AlertVibro:
                notification_message(app->notification, &sequence_alert_vibro);
                break;
            case AlertSound:
                notification_message(app->notification, &sequence_alert_sound);
                break;
            case AlertVibroSound:
                notification_message(app->notification, &sequence_alert_vibro);
                notification_message(app->notification, &sequence_alert_sound);
                break;
            case AlertOff:
            default:
                break;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Shared actions (UI thread and phone link thread)

void flipcop_set_scan(FlipCopApp* app, bool on) {
    if(!app->serial_ok) return;
    app->scan_running = on;
    marauder_set_scan(&app->marauder, on);
    app->flags |= AppFlagScanState;
    app_link_status_changed(app);
}

bool flipcop_toggle_slot(FlipCopApp* app, uint8_t slot, bool watch) {
    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    if(slot >= app->db.count) {
        furi_mutex_release(app->db_mutex);
        return false;
    }
    DeviceRec* rec = &app->db.items[slot];
    char key[40];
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
        strlcpy(key, rec->ssid, sizeof(key));
    }
    if(watch) {
        if(rules_is_watched(&app->rules, key)) {
            rules_watch_remove(&app->rules, key);
        } else {
            rules_watch_add(&app->rules, key);
        }
    } else {
        if(rules_is_muted(&app->rules, key)) {
            rules_mute_remove(&app->rules, key);
        } else {
            rules_mute_add(&app->rules, key);
        }
    }
    devdb_reevaluate(rec, &app->rules);
    app_link_mark_dirty_locked(app, slot);
    furi_mutex_release(app->db_mutex);
    app->flags |= AppFlagDbChanged;
    return true;
}

// ---------------------------------------------------------------------------
// Scene: Radar (root)

static void scene_radar_on_enter(void* ctx) {
    FlipCopApp* app = ctx;
    view_dispatcher_switch_to_view(app->view_dispatcher, FlipCopViewRadar);
    radar_view_timer_start(app->radar_view);
    app->flags |= AppFlagScanState;
}

static bool scene_radar_on_event(void* ctx, SceneManagerEvent event) {
    FlipCopApp* app = ctx;
    bool consumed = false;
    if(event.type == SceneManagerEventTypeCustom) {
        switch(event.event) {
        case RadarEventToggleScan:
            if(!app->serial_ok) break;
            flipcop_set_scan(app, !app->scan_running);
            consumed = true;
            break;
        case RadarEventMenu:
            scene_manager_next_scene(app->scene_manager, FlipCopSceneMenu);
            consumed = true;
            break;
        case RadarEventList:
            scene_manager_next_scene(app->scene_manager, FlipCopSceneList);
            consumed = true;
            break;
        default:
            break;
        }
    } else if(event.type == SceneManagerEventTypeBack) {
        if(!scene_manager_previous_scene(app->scene_manager)) {
            view_dispatcher_stop(app->view_dispatcher);
        }
        consumed = true;
    }
    return consumed;
}

static void scene_radar_on_exit(void* ctx) {
    FlipCopApp* app = ctx;
    radar_view_timer_stop(app->radar_view);
    UNUSED(app);
}

// ---------------------------------------------------------------------------
// Scene: Menu

static void menu_scan_cb(void* ctx, uint32_t index);
static void menu_list_cb(void* ctx, uint32_t index);
static void menu_radar_cb(void* ctx, uint32_t index);
static void menu_watch_cb(void* ctx, uint32_t index);
static void menu_settings_cb(void* ctx, uint32_t index);
static void menu_about_cb(void* ctx, uint32_t index);
static void menu_exit_cb(void* ctx, uint32_t index);

static void scene_menu_on_enter(void* ctx) {
    FlipCopApp* app = ctx;
    submenu_reset(app->submenu);
    submenu_add_item(
        app->submenu, app->scan_running ? "Pause scan" : "Start scan", 0, menu_scan_cb, app);
    submenu_add_item(app->submenu, "Radar view", 1, menu_radar_cb, app);
    submenu_add_item(app->submenu, "Device list", 2, menu_list_cb, app);
    submenu_add_item(app->submenu, "Watch & Mute", 3, menu_watch_cb, app);
    submenu_add_item(app->submenu, "Settings", 4, menu_settings_cb, app);
    submenu_add_item(app->submenu, "About", 5, menu_about_cb, app);
    submenu_add_item(app->submenu, "Exit", 6, menu_exit_cb, app);
    // Restore the last highlighted item; resetting to the top made Up wrap to Exit
    submenu_set_selected_item(
        app->submenu, scene_manager_get_scene_state(app->scene_manager, FlipCopSceneMenu));
    view_dispatcher_switch_to_view(app->view_dispatcher, FlipCopViewMenu);
}

static void menu_scan_cb(void* ctx, uint32_t index) {
    UNUSED(index);
    FlipCopApp* app = ctx;
    flipcop_set_scan(app, !app->scan_running);
    scene_manager_previous_scene(app->scene_manager);
}

static void menu_radar_cb(void* ctx, uint32_t index) {
    UNUSED(index);
    FlipCopApp* app = ctx;
    scene_manager_previous_scene(app->scene_manager);
}

static void menu_list_cb(void* ctx, uint32_t index) {
    UNUSED(index);
    FlipCopApp* app = ctx;
    scene_manager_next_scene(app->scene_manager, FlipCopSceneList);
}

static void menu_watch_cb(void* ctx, uint32_t index) {
    UNUSED(index);
    FlipCopApp* app = ctx;
    scene_manager_next_scene(app->scene_manager, FlipCopSceneWatch);
}

static void menu_settings_cb(void* ctx, uint32_t index) {
    UNUSED(index);
    FlipCopApp* app = ctx;
    scene_manager_next_scene(app->scene_manager, FlipCopSceneSettings);
}

static void menu_about_cb(void* ctx, uint32_t index) {
    UNUSED(index);
    FlipCopApp* app = ctx;
    scene_manager_next_scene(app->scene_manager, FlipCopSceneAbout);
}

static void menu_exit_cb(void* ctx, uint32_t index) {
    UNUSED(index);
    FlipCopApp* app = ctx;
    view_dispatcher_stop(app->view_dispatcher);
}

static bool scene_menu_on_event(void* ctx, SceneManagerEvent event) {
    FlipCopApp* app = ctx;
    bool consumed = false;
    if(event.type == SceneManagerEventTypeBack) {
        consumed = scene_manager_previous_scene(app->scene_manager);
    }
    return consumed;
}

static void scene_menu_on_exit(void* ctx) {
    FlipCopApp* app = ctx;
    scene_manager_set_scene_state(
        app->scene_manager, FlipCopSceneMenu, submenu_get_selected_item(app->submenu));
    submenu_reset(app->submenu);
    UNUSED(app);
}

// ---------------------------------------------------------------------------
// Scene: Device list

static void scene_list_on_enter(void* ctx) {
    FlipCopApp* app = ctx;
    view_dispatcher_switch_to_view(app->view_dispatcher, FlipCopViewList);
    list_view_timer_start(app->list_view);
}

static bool scene_list_on_event(void* ctx, SceneManagerEvent event) {
    FlipCopApp* app = ctx;
    bool consumed = false;
    if(event.type == SceneManagerEventTypeCustom) {
        if(event.event == ListEventDetail) {
            // carry selection from list to detail
            detail_view_set_selection(app->detail_view, list_view_get_selection(app->list_view));
            scene_manager_next_scene(app->scene_manager, FlipCopSceneDetail);
            consumed = true;
        }
    } else if(event.type == SceneManagerEventTypeBack) {
        consumed = scene_manager_previous_scene(app->scene_manager);
    }
    return consumed;
}

static void scene_list_on_exit(void* ctx) {
    FlipCopApp* app = ctx;
    list_view_timer_stop(app->list_view);
    UNUSED(app);
}

// ---------------------------------------------------------------------------
// Scene: Detail

static void scene_detail_on_enter(void* ctx) {
    FlipCopApp* app = ctx;
    view_dispatcher_switch_to_view(app->view_dispatcher, FlipCopViewDetail);
}

static bool scene_detail_on_event(void* ctx, SceneManagerEvent event) {
    FlipCopApp* app = ctx;
    bool consumed = false;
    if(event.type == SceneManagerEventTypeCustom) {
        if(event.event == DetailEventWatch) {
            detail_view_toggle_watch(app->detail_view);
            consumed = true;
        } else if(event.event == DetailEventMute) {
            detail_view_toggle_mute(app->detail_view);
            consumed = true;
        }
    } else if(event.type == SceneManagerEventTypeBack) {
        consumed = scene_manager_previous_scene(app->scene_manager);
    }
    return consumed;
}

static void scene_detail_on_exit(void* ctx) {
    UNUSED(ctx);
}

// ---------------------------------------------------------------------------
// Scene: Watch & Mute management

static void watch_rebuild(FlipCopApp* app);

static void watch_add_watch_cb(void* ctx, uint32_t index) {
    UNUSED(index);
    FlipCopApp* app = ctx;
    app->text_input_is_watch = true;
    scene_manager_next_scene(app->scene_manager, FlipCopSceneTextInput);
}

static void watch_add_mute_cb(void* ctx, uint32_t index) {
    UNUSED(index);
    FlipCopApp* app = ctx;
    app->text_input_is_watch = false;
    scene_manager_next_scene(app->scene_manager, FlipCopSceneTextInput);
}

static void watch_remove_cb(void* ctx, uint32_t index) {
    FlipCopApp* app = ctx;
    // watch entries occupy indexes 2..2+watch_count-1
    char entry[40] = "";
    if(index >= 2 && (index - 2) < app->rules.watch_count) {
        strncpy(entry, app->rules.watch[index - 2], sizeof(entry) - 1);
        entry[sizeof(entry) - 1] = '\0';
    }
    if(entry[0]) {
        rules_watch_remove(&app->rules, entry);
    }
    watch_rebuild(app);
}

static void watch_remove_mute_cb(void* ctx, uint32_t index) {
    FlipCopApp* app = ctx;
    size_t base = 2 + app->rules.watch_count;
    char entry[40] = "";
    if(index >= base && (index - base) < app->rules.mute_count) {
        strncpy(entry, app->rules.mute[index - base], sizeof(entry) - 1);
        entry[sizeof(entry) - 1] = '\0';
    }
    if(entry[0]) {
        rules_mute_remove(&app->rules, entry);
    }
    watch_rebuild(app);
}

static void watch_rebuild(FlipCopApp* app) {
    submenu_reset(app->watch_submenu);
    submenu_add_item(app->watch_submenu, "Add watch entry", 0, watch_add_watch_cb, app);
    submenu_add_item(app->watch_submenu, "Add mute entry", 1, watch_add_mute_cb, app);
    uint32_t idx = 2;
    static char labels[52][48];
    for(size_t i = 0; i < app->rules.watch_count; i++) {
        snprintf(labels[i], sizeof(labels[i]), "W: %s", app->rules.watch[i]);
        submenu_add_item(app->watch_submenu, labels[i], idx, watch_remove_cb, app);
        idx++;
    }
    for(size_t i = 0; i < app->rules.mute_count; i++) {
        snprintf(labels[26 + i], sizeof(labels[26 + i]), "M: %s", app->rules.mute[i]);
        submenu_add_item(app->watch_submenu, labels[26 + i], idx, watch_remove_mute_cb, app);
        idx++;
    }
    view_dispatcher_switch_to_view(app->view_dispatcher, FlipCopViewWatch);
}

static void scene_watch_on_enter(void* ctx) {
    FlipCopApp* app = ctx;
    watch_rebuild(app);
}

static bool scene_watch_on_event(void* ctx, SceneManagerEvent event) {
    FlipCopApp* app = ctx;
    bool consumed = false;
    if(event.type == SceneManagerEventTypeBack) {
        consumed = scene_manager_previous_scene(app->scene_manager);
    }
    return consumed;
}

static void scene_watch_on_exit(void* ctx) {
    FlipCopApp* app = ctx;
    submenu_reset(app->watch_submenu);
    UNUSED(app);
}

// ---------------------------------------------------------------------------
// Scene: Text input (add watch/mute entry)

static void text_input_result_cb(void* ctx) {
    FlipCopApp* app = ctx;
    const char* text = app->text_input_buf;
    if(text[0]) {
        if(app->text_input_is_watch) {
            rules_watch_add(&app->rules, text);
        } else {
            rules_mute_add(&app->rules, text);
        }
    }
    scene_manager_previous_scene(app->scene_manager);
}

static void scene_text_input_on_enter(void* ctx) {
    FlipCopApp* app = ctx;
    text_input_reset(app->text_input);
    text_input_set_header_text(
        app->text_input, app->text_input_is_watch ? "Watch SSID/MAC" : "Mute SSID/MAC");
    text_input_set_result_callback(app->text_input, text_input_result_cb, app, app->text_input_buf, sizeof(app->text_input_buf), false);
    view_dispatcher_switch_to_view(app->view_dispatcher, FlipCopViewTextInput);
}

static bool scene_text_input_on_event(void* ctx, SceneManagerEvent event) {
    FlipCopApp* app = ctx;
    bool consumed = false;
    if(event.type == SceneManagerEventTypeBack) {
        consumed = scene_manager_previous_scene(app->scene_manager);
    }
    return consumed;
}

static void scene_text_input_on_exit(void* ctx) {
    UNUSED(ctx);
}

// ---------------------------------------------------------------------------
// Scene: Settings

static void settings_apply_scan(FlipCopApp* app) {
    app->marauder.scan_mode = (ScanMode)app->settings.scan_mode;
    if(app->scan_running) {
        marauder_set_scan(&app->marauder, false);
        marauder_set_scan(&app->marauder, true);
    }
}

static void settings_scan_change(VariableItem* item) {
    FlipCopApp* app = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    app->settings.scan_mode = idx;
    variable_item_set_current_value_text(item, idx == 0 ? "AP only" : "AP+STA");
    settings_apply_scan(app);
}

static void settings_alert_change(VariableItem* item) {
    FlipCopApp* app = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    app->settings.alert_mode = idx;
    variable_item_set_current_value_text(
        item,
        idx == 0 ? "Off" :
        idx == 1 ? "Vibro" :
        idx == 2 ? "Sound" :
                   "Vib+Snd");
}

static void settings_csv_change(VariableItem* item) {
    FlipCopApp* app = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    app->settings.csv_log = idx != 0;
    variable_item_set_current_value_text(item, idx ? "On" : "Off");
    if(app->settings.csv_log) {
        if(!app->csv.open) csvlog_open(&app->csv);
    } else {
        csvlog_close(&app->csv);
    }
}

static void settings_enrich_change(VariableItem* item) {
    FlipCopApp* app = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    app->settings.enrich = idx != 0;
    variable_item_set_current_value_text(item, idx ? "On" : "Off");
}

static void settings_ble_change(VariableItem* item) {
    FlipCopApp* app = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    app->settings.ble_scan = idx != 0;
    variable_item_set_current_value_text(item, idx ? "On" : "Off");
    if(app->phonelink) {
        // The phone link owns the radio; BLE scan resumes once it is turned off
        variable_item_set_current_value_text(item, "N/A");
    } else if(app->settings.ble_scan && !app->ble_scanner && blescanner_supported()) {
        app->ble_scanner = blescanner_start(
            &app->db, &app->rules, app->db_mutex, flipcop_on_device_event, app);
    } else if(!app->settings.ble_scan && app->ble_scanner) {
        blescanner_stop(app->ble_scanner);
        app->ble_scanner = NULL;
    }
}

static const uint16_t cooldown_values[] = {30, 60, 120, 300};

static void settings_cooldown_change(VariableItem* item) {
    FlipCopApp* app = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    app->settings.cooldown_s = cooldown_values[idx];
    char buf[10];
    snprintf(buf, sizeof(buf), "%us", cooldown_values[idx]);
    variable_item_set_current_value_text(item, buf);
}

// Row order of the Settings list (variable_item_list indices)
enum {
    SettingsRowScan,
    SettingsRowAlerts,
    SettingsRowCsv,
    SettingsRowLookup,
    SettingsRowBle,
    SettingsRowCooldown,
    SettingsRowPhone,
    SettingsRowClear,
};

static void settings_phone_change(VariableItem* item) {
    FlipCopApp* app = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    if(app->ble_scanner) {
        // BLE scanning owns the radio
        variable_item_set_current_value_index(item, 0);
        variable_item_set_current_value_text(item, "N/A");
        return;
    }
    app->settings.phone_link = idx != 0;
    variable_item_set_current_value_text(item, idx ? "On" : "Off");
    if(app->settings.phone_link) {
        app_link_start(app);
    } else {
        app_link_stop(app);
    }
}

static void settings_clear_cb(void* context, uint32_t index) {
    // The enter callback fires for OK on any row; only the "Clear devices" row clears
    if(index != SettingsRowClear) return;
    FlipCopApp* app = context;
    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    devdb_clear(&app->db);
    app_link_cleared_locked(app);
    furi_mutex_release(app->db_mutex);
    marauder_clear_devices(&app->marauder);
}

static void scene_settings_on_enter(void* ctx) {
    FlipCopApp* app = ctx;
    variable_item_list_reset(app->var_list);

    VariableItem* item;
    item = variable_item_list_add(app->var_list, "Scan", 2, settings_scan_change, app);
    variable_item_set_current_value_index(item, app->settings.scan_mode);
    variable_item_set_current_value_text(
        item, app->settings.scan_mode == 0 ? "AP only" : "AP+STA");

    item = variable_item_list_add(app->var_list, "Alerts", 4, settings_alert_change, app);
    variable_item_set_current_value_index(item, app->settings.alert_mode);
    variable_item_set_current_value_text(
        item,
        app->settings.alert_mode == 0 ? "Off" :
        app->settings.alert_mode == 1 ? "Vibro" :
        app->settings.alert_mode == 2 ? "Sound" :
                                        "Vib+Snd");

    item = variable_item_list_add(app->var_list, "CSV log", 2, settings_csv_change, app);
    variable_item_set_current_value_index(item, app->settings.csv_log ? 1 : 0);
    variable_item_set_current_value_text(item, app->settings.csv_log ? "On" : "Off");

    item = variable_item_list_add(app->var_list, "MAC lookup", 2, settings_enrich_change, app);
    variable_item_set_current_value_index(item, app->settings.enrich ? 1 : 0);
    variable_item_set_current_value_text(item, app->settings.enrich ? "On" : "Off");

    item = variable_item_list_add(app->var_list, "BLE scan", 2, settings_ble_change, app);
    variable_item_set_current_value_index(item, app->settings.ble_scan ? 1 : 0);
    variable_item_set_current_value_text(
        item, app->ble_scanner ? "On" : (blescanner_supported() ? "Off" : "N/A"));

    item = variable_item_list_add(app->var_list, "Cooldown", 4, settings_cooldown_change, app);
    uint8_t ci = 1;
    for(uint8_t i = 0; i < 4; i++)
        if(cooldown_values[i] == app->settings.cooldown_s) ci = i;
    variable_item_set_current_value_index(item, ci);
    char buf[10];
    snprintf(buf, sizeof(buf), "%us", app->settings.cooldown_s);
    variable_item_set_current_value_text(item, buf);

    item = variable_item_list_add(app->var_list, "Phone link", 2, settings_phone_change, app);
    variable_item_set_current_value_index(item, app->phonelink ? 1 : 0);
    variable_item_set_current_value_text(
        item, app->ble_scanner ? "N/A" : (app->phonelink ? "On" : "Off"));

    variable_item_list_add(app->var_list, "Clear devices", 1, NULL, NULL);
    variable_item_list_set_enter_callback(app->var_list, settings_clear_cb, app);

    view_dispatcher_switch_to_view(app->view_dispatcher, FlipCopViewSettings);
}

static bool scene_settings_on_event(void* ctx, SceneManagerEvent event) {
    FlipCopApp* app = ctx;
    bool consumed = false;
    if(event.type == SceneManagerEventTypeBack) {
        settings_save(&app->settings);
        consumed = scene_manager_previous_scene(app->scene_manager);
    }
    return consumed;
}

static void scene_settings_on_exit(void* ctx) {
    FlipCopApp* app = ctx;
    settings_save(&app->settings);
    variable_item_list_reset(app->var_list);
    UNUSED(app);
}

// ---------------------------------------------------------------------------
// Scene: About

// Insert line breaks at spaces so no line exceeds `cols` characters: the text-scroll
// widget otherwise wraps mid-word. FontSecondary is ~5px/char, the widget ~124px wide.
static void wrap_words(FuriString* out, const char* text, size_t cols) {
    size_t col = 0;
    while(*text) {
        if(*text == '\n') {
            furi_string_push_back(out, *text++);
            col = 0;
            continue;
        }
        size_t wlen = strcspn(text, " \n");
        if(col > 0 && col + 1 + wlen > cols) {
            furi_string_push_back(out, '\n');
            col = 0;
        } else if(col > 0) {
            furi_string_push_back(out, ' ');
            col++;
        }
        for(size_t i = 0; i < wlen; i++) furi_string_push_back(out, text[i]);
        col += wlen;
        text += wlen;
        while(*text == ' ') text++;
    }
}

static void scene_about_on_enter(void* ctx) {
    FlipCopApp* app = ctx;
    widget_reset(app->about_widget);
    FuriString* text = furi_string_alloc_set("\e#FlipCop v1.1\n");
    wrap_words(
        text,
        "Passive Wi-Fi awareness radar for Flipper Zero + Marauder devboard.\n\n"
        "Observes public Wi-Fi broadcasts (SSIDs, MACs, signal). Matches police/fleet "
        "equipment signatures (Flock ALPR, Axon/body-cam and fleet-radio vendor OUIs, "
        "speed-enforcement and gunshot-detection gear) and your "
        "own watch rules. Alerts with vibro/sound.\n\n"
        "BLE observation (AirTags, phones) needs firmware with the BLE full stack "
        "(Blue++ or a scanning fork); this build shows BLE scan: N/A otherwise.\n\n"
        "Commands used: stopscan, clearlist -a, sniffbeacon, scanall, list -a, list -c, info -a\n\n"
        "A match is a clue, not proof. Observe responsibly and follow local law. "
        "Original app - not affiliated with S0PHIA/DetecX or Marauder.",
        23);
    widget_add_text_scroll_element(app->about_widget, 0, 0, 128, 64, furi_string_get_cstr(text));
    furi_string_free(text);
    view_dispatcher_switch_to_view(app->view_dispatcher, FlipCopViewAbout);
}

static bool scene_about_on_event(void* ctx, SceneManagerEvent event) {
    FlipCopApp* app = ctx;
    bool consumed = false;
    if(event.type == SceneManagerEventTypeBack) {
        consumed = scene_manager_previous_scene(app->scene_manager);
    }
    return consumed;
}

static void scene_about_on_exit(void* ctx) {
    FlipCopApp* app = ctx;
    widget_reset(app->about_widget);
    UNUSED(app);
}

// ---------------------------------------------------------------------------
// Scene handlers (SDK 1.x style: parallel arrays)

static const AppSceneOnEnterCallback flipcop_scene_on_enter_handlers[] = {
    [FlipCopSceneRadar] = scene_radar_on_enter,
    [FlipCopSceneMenu] = scene_menu_on_enter,
    [FlipCopSceneList] = scene_list_on_enter,
    [FlipCopSceneDetail] = scene_detail_on_enter,
    [FlipCopSceneWatch] = scene_watch_on_enter,
    [FlipCopSceneTextInput] = scene_text_input_on_enter,
    [FlipCopSceneSettings] = scene_settings_on_enter,
    [FlipCopSceneAbout] = scene_about_on_enter,
};

static const AppSceneOnEventCallback flipcop_scene_on_event_handlers[] = {
    [FlipCopSceneRadar] = scene_radar_on_event,
    [FlipCopSceneMenu] = scene_menu_on_event,
    [FlipCopSceneList] = scene_list_on_event,
    [FlipCopSceneDetail] = scene_detail_on_event,
    [FlipCopSceneWatch] = scene_watch_on_event,
    [FlipCopSceneTextInput] = scene_text_input_on_event,
    [FlipCopSceneSettings] = scene_settings_on_event,
    [FlipCopSceneAbout] = scene_about_on_event,
};

static const AppSceneOnExitCallback flipcop_scene_on_exit_handlers[] = {
    [FlipCopSceneRadar] = scene_radar_on_exit,
    [FlipCopSceneMenu] = scene_menu_on_exit,
    [FlipCopSceneList] = scene_list_on_exit,
    [FlipCopSceneDetail] = scene_detail_on_exit,
    [FlipCopSceneWatch] = scene_watch_on_exit,
    [FlipCopSceneTextInput] = scene_text_input_on_exit,
    [FlipCopSceneSettings] = scene_settings_on_exit,
    [FlipCopSceneAbout] = scene_about_on_exit,
};

static const SceneManagerHandlers flipcop_scene_handlers = {
    .on_enter_handlers = flipcop_scene_on_enter_handlers,
    .on_event_handlers = flipcop_scene_on_event_handlers,
    .on_exit_handlers = flipcop_scene_on_exit_handlers,
    .scene_num = FlipCopSceneCount,
};

// ---------------------------------------------------------------------------
// App lifecycle

// Main-thread tick: append buffered CSV rows every few seconds.
static void flipcop_tick_callback(void* ctx) {
    FlipCopApp* app = ctx;
    csvlog_tick(&app->csv);
}

static bool flipcop_custom_callback(void* ctx, uint32_t event) {
    FlipCopApp* app = ctx;
    return scene_manager_handle_custom_event(app->scene_manager, event);
}

static bool flipcop_back_callback(void* ctx) {
    FlipCopApp* app = ctx;
    return scene_manager_handle_back_event(app->scene_manager);
}

int32_t flipcop_app(void* p) {
    UNUSED(p);
    FlipCopApp* app = malloc(sizeof(FlipCopApp));
    memset(app, 0, sizeof(FlipCopApp));

    app->gui = furi_record_open(RECORD_GUI);
    app->notification = furi_record_open(RECORD_NOTIFICATION);
    app->db_mutex = furi_mutex_alloc(FuriMutexTypeNormal);

    settings_load(&app->settings);
    rules_load_files(&app->rules);
    devdb_init(&app->db);
    marauder_init(&app->marauder);
    csvlog_init(&app->csv);
    app->marauder.scan_mode = (ScanMode)app->settings.scan_mode;

    // Views
    app->radar_view = radar_view_alloc(app);
    app->list_view = list_view_alloc(app);
    app->detail_view = detail_view_alloc(app);
    app->submenu = submenu_alloc();
    app->watch_submenu = submenu_alloc();
    app->var_list = variable_item_list_alloc();
    app->about_widget = widget_alloc();
    app->text_input = text_input_alloc();
    app->text_input_buf[0] = '\0';

    app->view_dispatcher = view_dispatcher_alloc();
    view_dispatcher_set_event_callback_context(app->view_dispatcher, app);
    view_dispatcher_set_custom_event_callback(app->view_dispatcher, flipcop_custom_callback);
    view_dispatcher_set_tick_event_callback(app->view_dispatcher, flipcop_tick_callback, 1000);
    view_dispatcher_set_navigation_event_callback(app->view_dispatcher, flipcop_back_callback);
    view_dispatcher_attach_to_gui(app->view_dispatcher, app->gui, ViewDispatcherTypeFullscreen);

    view_dispatcher_add_view(app->view_dispatcher, FlipCopViewRadar, radar_view_get_view(app->radar_view));
    view_dispatcher_add_view(app->view_dispatcher, FlipCopViewList, list_view_get_view(app->list_view));
    view_dispatcher_add_view(app->view_dispatcher, FlipCopViewDetail, detail_view_get_view(app->detail_view));
    view_dispatcher_add_view(app->view_dispatcher, FlipCopViewMenu, submenu_get_view(app->submenu));
    view_dispatcher_add_view(app->view_dispatcher, FlipCopViewWatch, submenu_get_view(app->watch_submenu));
    view_dispatcher_add_view(app->view_dispatcher, FlipCopViewTextInput, text_input_get_view(app->text_input));
    view_dispatcher_add_view(app->view_dispatcher, FlipCopViewSettings, variable_item_list_get_view(app->var_list));
    view_dispatcher_add_view(app->view_dispatcher, FlipCopViewAbout, widget_get_view(app->about_widget));

    app->scene_manager = scene_manager_alloc(&flipcop_scene_handlers, app);

    // Start UART worker + scan
    app->serial_ok = marauder_start(
        &app->marauder, &app->db, &app->rules, app->db_mutex, flipcop_on_device_event, app);
    if(app->serial_ok) {
        app->scan_running = true;
        marauder_set_scan(&app->marauder, true);
    }
    // Start BLE observation when supported and enabled
    if(app->settings.ble_scan && blescanner_supported() && !app->settings.phone_link) {
        app->ble_scanner = blescanner_start(
            &app->db, &app->rules, app->db_mutex, flipcop_on_device_event, app);
    }
    // Phone link: after the BLE scanner decision (both need the radio)
    if(app->settings.phone_link && !app->ble_scanner) app_link_start(app);
    if(app->settings.csv_log) csvlog_open(&app->csv);

    scene_manager_next_scene(app->scene_manager, FlipCopSceneRadar);
    view_dispatcher_run(app->view_dispatcher);

    // Cleanup: phone link first (its thread reads the db and drives the scan)
    app_link_stop(app);
    csvlog_close(&app->csv);
    if(app->ble_scanner) {
        blescanner_stop(app->ble_scanner);
        app->ble_scanner = NULL;
    }
    marauder_stop(&app->marauder);
    csvlog_free(&app->csv); // after every row producer (Marauder, BLE) stopped
    scene_manager_free(app->scene_manager);
    view_dispatcher_remove_view(app->view_dispatcher, FlipCopViewRadar);
    view_dispatcher_remove_view(app->view_dispatcher, FlipCopViewList);
    view_dispatcher_remove_view(app->view_dispatcher, FlipCopViewDetail);
    view_dispatcher_remove_view(app->view_dispatcher, FlipCopViewMenu);
    view_dispatcher_remove_view(app->view_dispatcher, FlipCopViewWatch);
    view_dispatcher_remove_view(app->view_dispatcher, FlipCopViewTextInput);
    view_dispatcher_remove_view(app->view_dispatcher, FlipCopViewSettings);
    view_dispatcher_remove_view(app->view_dispatcher, FlipCopViewAbout);
    view_dispatcher_free(app->view_dispatcher);
    submenu_free(app->submenu);
    submenu_free(app->watch_submenu);
    variable_item_list_free(app->var_list);
    widget_free(app->about_widget);
    text_input_free(app->text_input);
    radar_view_free(app->radar_view);
    list_view_free(app->list_view);
    detail_view_free(app->detail_view);
    furi_mutex_free(app->db_mutex);
    furi_record_close(RECORD_NOTIFICATION);
    furi_record_close(RECORD_GUI);
    free(app);
    return 0;
}
