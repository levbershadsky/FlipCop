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
    if(model->selected >= model->order_count) model->selected = model->order_count - 1;
    DeviceRec* rec = &app->db.items[model->order[model->selected]];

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

    // ---- MAC (stations already show it as the title) ----
    if(rec->type == DevTypeStation) {
        if(rec->brand[0]) snprintf(line, sizeof(line), "Vendor %s", rec->brand);
        else line[0] = '\0';
    } else {
        snprintf(line, sizeof(line), "MAC %s", rec->mac_known ? mac : "pending lookup");
    }
    draw_fit(canvas, 0, 30, line, 128);

    // ---- Signal / channel / security ----
    int n = rec->rssi <= -128 ? snprintf(line, sizeof(line), "Signal n/a") :
                                snprintf(line, sizeof(line), "%d dBm", (int)rec->rssi);
    if(rec->channel > 0 && n > 0 && (size_t)n < sizeof(line))
        n += snprintf(line + n, sizeof(line) - n, "  ch %u", rec->channel);
    if(rec->security[0] && n > 0 && (size_t)n < sizeof(line))
        snprintf(line + n, sizeof(line) - n, "  %s", rec->security);
    draw_fit(canvas, 0, 39, line, 128);

    // ---- Timing ----
    uint32_t now = furi_get_tick();
    char last_buf[8], first_buf[8];
    format_age(last_buf, sizeof(last_buf), now - rec->last_seen);
    format_age(first_buf, sizeof(first_buf), now - rec->first_seen);
    snprintf(line, sizeof(line), "Seen %s ago, first %s ago", last_buf, first_buf);
    draw_fit(canvas, 0, 48, line, 128);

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
            { if(model->selected > 0) model->selected--; },
            true);
        return true;
    case InputKeyDown:
        with_view_model(
            app->detail_view->view,
            DetailModel * model,
            { model->selected++; },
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

void detail_view_set_selection(DetailView* detail, size_t selection) {
    with_view_model(
        detail->view,
        DetailModel * model,
        { model->selected = selection; },
        true);
}

static void detail_apply_toggle(DetailView* detail, bool watch) {
    FlipCopApp* app;
    size_t sel;
    size_t order_count;
    uint8_t order[256];
    with_view_model(
        detail->view,
        DetailModel * model,
        {
            app = model->app;
            sel = model->selected;
            order_count = model->order_count;
            memcpy(order, model->order, sizeof(order));
        },
        false);
    if(sel >= order_count) return;

    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    DeviceRec* rec = &app->db.items[order[sel]];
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
