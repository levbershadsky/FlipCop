// FlipCop device detail view implementation.
#include "view_detail.h"
#include "flipcop_app_i.h"

#include <gui/elements.h>
#include <stdio.h>

typedef struct {
    FlipCopApp* app;
    uint8_t order[256];
    size_t order_count;
    size_t selected;
    uint8_t sel_slot; // db slot of the shown device (identity, survives re-sorts)
} DetailModel;

struct DetailView {
    View* view;
};

static void format_age(char* out, size_t len, uint32_t ms) {
    uint32_t s = ms / 1000;
    if(s < 90) {
        snprintf(out, len, "%lus", (unsigned long)s);
    } else if(s < 5400) {
        snprintf(out, len, "%lum", (unsigned long)(s / 60));
    } else {
        snprintf(out, len, "%luh", (unsigned long)(s / 3600));
    }
}

// Draw str at (x, y) clipped with an ellipsis to width px.
static void draw_fit(Canvas* canvas, uint8_t x, uint8_t y, const char* str, uint8_t width) {
    FuriString* fs = furi_string_alloc_set(str);
    elements_string_fit_width(canvas, fs, width);
    canvas_draw_str(canvas, x, y, furi_string_get_cstr(fs));
    furi_string_free(fs);
}

static void detail_draw_cb(Canvas* canvas, void* _model) {
    DetailModel* model = _model;
    FlipCopApp* app = model->app;
    canvas_clear(canvas);

    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    devdb_build_display_order(&app->db, model->order, &model->order_count);
    if(model->order_count == 0) {
        furi_mutex_release(app->db_mutex);
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(canvas, 64, 30, AlignCenter, AlignCenter, "No devices yet");
        canvas_draw_str_aligned(canvas, 64, 44, AlignCenter, AlignCenter, "Start a scan first");
        return;
    }
    model->selected = devdb_sync_selection(
        model->order, model->order_count, &model->sel_slot, model->selected);
    DeviceRec* rec = &app->db.items[model->sel_slot];

    char mac[18] = "";
    if(rec->mac_known) {
        snprintf(
            mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x",
            rec->mac[0], rec->mac[1], rec->mac[2], rec->mac[3], rec->mac[4], rec->mac[5]);
    }
    char line[48];

    // ---- Title row: name + position ----
    canvas_set_font(canvas, FontSecondary);
    snprintf(line, sizeof(line), "%u/%u", (unsigned)(model->selected + 1), (unsigned)model->order_count);
    uint8_t pos_w = canvas_string_width(canvas, line);
    canvas_draw_str_aligned(canvas, 127, 8, AlignRight, AlignBottom, line);
    const char* title = rec->type == DevTypeStation ? mac :
                        rec->ssid[0]                 ? rec->ssid :
                        rec->type == DevTypeAP       ? "(hidden SSID)" :
                                                       mac;
    canvas_set_font(canvas, FontPrimary);
    draw_fit(canvas, 0, 9, title, 128 - pos_w - 4);
    canvas_set_font(canvas, FontSecondary);

    // ---- Role / rule match (inverted when it matched a watch rule) ----
    if(rec->rule_id != 0) {
        canvas_draw_box(canvas, 0, 12, 128, 10);
        canvas_set_color(canvas, ColorWhite);
        snprintf(line, sizeof(line), "! %s", rec->rule_label);
    } else if(rec->type == DevTypeStation) {
        if(rec->ssid[0]) snprintf(line, sizeof(line), "Client of %s", rec->ssid);
        else snprintf(line, sizeof(line), "Client device");
    } else {
        const char* role = rec->type == DevTypeAP ? "Access point" : "BLE device";
        if(rec->brand[0]) snprintf(line, sizeof(line), "%s - %s", role, rec->brand);
        else snprintf(line, sizeof(line), "%s", role);
    }
    draw_fit(canvas, 1, 20, line, 126);
    canvas_set_color(canvas, ColorBlack);

    // Info lines stack from here, skipping any that are empty (no blank gaps)
    uint8_t y = 30;

    // ---- MAC (stations already show it as the title) ----
    if(rec->type == DevTypeStation) {
        if(rec->brand[0]) snprintf(line, sizeof(line), "Vendor %s", rec->brand);
        else line[0] = '\0';
    } else {
        snprintf(line, sizeof(line), "MAC %s", rec->mac_known ? mac : "pending lookup");
    }
    if(line[0]) {
        draw_fit(canvas, 0, y, line, 128);
        y += 9;
    }

    // ---- Signal / channel / security ----
    int n = rec->rssi <= -128 ? snprintf(line, sizeof(line), "Signal n/a") :
                                snprintf(line, sizeof(line), "%d dBm", (int)rec->rssi);
    if(rec->channel > 0 && n > 0 && (size_t)n < sizeof(line))
        n += snprintf(line + n, sizeof(line) - n, "  ch %u", rec->channel);
    if(rec->security[0] && n > 0 && (size_t)n < sizeof(line))
        snprintf(line + n, sizeof(line) - n, "  %s", rec->security);
    draw_fit(canvas, 0, y, line, 128);
    y += 9;

    // ---- Timing ----
    uint32_t now = furi_get_tick();
    char last_buf[8], first_buf[8];
    format_age(last_buf, sizeof(last_buf), now - rec->last_seen);
    format_age(first_buf, sizeof(first_buf), now - rec->first_seen);
    snprintf(line, sizeof(line), "Seen %s ago, first %s ago", last_buf, first_buf);
    draw_fit(canvas, 0, y, line, 128);

    bool muted = rec->muted, watched = rec->watched;
    furi_mutex_release(app->db_mutex);

    // Button labels show the action, i.e. the opposite of the current state
    elements_button_left(canvas, muted ? "Unmute" : "Mute");
    elements_button_center(canvas, watched ? "Unwatch" : "Watch");
}

static bool detail_input_cb(InputEvent* event, void* ctx) {
    FlipCopApp* app = ctx;
    if(event->type != InputTypeShort && event->type != InputTypeRepeat) return false;
    switch(event->key) {
    case InputKeyUp:
        with_view_model(
            app->detail_view->view,
            DetailModel * model,
            {
                if(model->selected > 0) {
                    model->selected--;
                    model->sel_slot = model->order[model->selected];
                }
            },
            true);
        return true;
    case InputKeyDown:
        with_view_model(
            app->detail_view->view,
            DetailModel * model,
            {
                if(model->selected + 1 < model->order_count) {
                    model->selected++;
                    model->sel_slot = model->order[model->selected];
                }
            },
            true);
        return true;
    case InputKeyOk:
        view_dispatcher_send_custom_event(app->view_dispatcher, 120); // toggle watch
        return true;
    case InputKeyLeft:
        view_dispatcher_send_custom_event(app->view_dispatcher, 121); // toggle mute
        return true;
    default:
        return false;
    }
}

DetailView* detail_view_alloc(FlipCopApp* app) {
    DetailView* detail = malloc(sizeof(DetailView));
    detail->view = view_alloc();
    view_allocate_model(detail->view, ViewModelTypeLocking, sizeof(DetailModel));
    with_view_model(
        detail->view,
        DetailModel * model,
        {
            model->app = app;
            model->order_count = 0;
            model->selected = 0;
            model->sel_slot = DEVDB_NO_SLOT;
        },
        false);
    view_set_draw_callback(detail->view, detail_draw_cb);
    view_set_input_callback(detail->view, detail_input_cb);
    view_set_context(detail->view, app);
    return detail;
}

void detail_view_free(DetailView* detail) {
    view_free(detail->view);
    free(detail);
}

View* detail_view_get_view(DetailView* detail) {
    return detail->view;
}

void detail_view_set_selection(DetailView* detail, size_t slot) {
    with_view_model(
        detail->view,
        DetailModel * model,
        {
            model->sel_slot = (uint8_t)slot;
            model->selected = 0;
        },
        true);
}

static void detail_apply_toggle(DetailView* detail, bool watch) {
    // Act on the device shown (its slot), never on a list position: the order
    // re-sorts underneath, e.g. watching a device moves it to the top.
    FlipCopApp* app;
    uint8_t slot;
    with_view_model(
        detail->view,
        DetailModel * model,
        {
            app = model->app;
            slot = model->sel_slot;
        },
        false);

    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    if(slot == DEVDB_NO_SLOT || slot >= app->db.count) {
        furi_mutex_release(app->db_mutex);
        return;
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
        strncpy(key, rec->ssid, sizeof(key) - 1);
        key[sizeof(key) - 1] = '\0';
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
    furi_mutex_release(app->db_mutex);

    with_view_model(
        detail->view, DetailModel * model, { UNUSED(model); }, true);
}

void detail_view_toggle_watch(DetailView* detail) {
    detail_apply_toggle(detail, true);
}

void detail_view_toggle_mute(DetailView* detail) {
    detail_apply_toggle(detail, false);
}
