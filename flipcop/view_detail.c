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

static void format_uptime(char* out, size_t len, uint32_t ms) {
    uint32_t s = ms / 1000;
    if(s < 90) {
        snprintf(out, len, "%lus ago", (unsigned long)s);
    } else if(s < 5400) {
        snprintf(out, len, "%lum ago", (unsigned long)(s / 60));
    } else {
        snprintf(out, len, "%luh ago", (unsigned long)(s / 3600));
    }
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

    char mac[18] = "-";
    if(rec->mac_known) {
        snprintf(
            mac,
            sizeof(mac),
            "%02x:%02x:%02x:%02x:%02x:%02x",
            rec->mac[0],
            rec->mac[1],
            rec->mac[2],
            rec->mac[3],
            rec->mac[4],
            rec->mac[5]);
    }
    uint32_t now = furi_get_tick();
    char seen_buf[12], last_buf[12];
    format_uptime(seen_buf, sizeof(seen_buf), now - rec->first_seen);
    format_uptime(last_buf, sizeof(last_buf), now - rec->last_seen);

    const char* type = rec->type == DevTypeAP ? "AP" :
                       rec->type == DevTypeStation ? "Station" :
                                                     "BLE";
    canvas_set_font(canvas, FontPrimary);
    // Title: ssid or mac, truncated
    char title[22];
    const char* name = rec->ssid[0] ? rec->ssid : mac;
    strncpy(title, name, sizeof(title) - 1);
    title[sizeof(title) - 1] = '\0';
    canvas_draw_str(canvas, 0, 9, title);
    canvas_set_font(canvas, FontSecondary);

    char line[40];
    if(rec->rule_id != 0) {
        snprintf(line, sizeof(line), "! %s", rec->rule_label);
        canvas_draw_str(canvas, 0, 19, line);
    } else if(rec->watched) {
        canvas_draw_str(canvas, 0, 19, "W watched");
    } else {
        canvas_draw_str(canvas, 0, 19, type);
    }

    snprintf(line, sizeof(line), "MAC %s", mac);
    canvas_draw_str(canvas, 0, 28, line);
    snprintf(line, sizeof(line), "RSSI %d  CH %u", (int)rec->rssi, rec->channel);
    canvas_draw_str(canvas, 0, 37, line);
    if(rec->brand[0]) {
        snprintf(line, sizeof(line), "Brand %s", rec->brand);
        canvas_draw_str(canvas, 0, 46, line);
    } else if(rec->security[0]) {
        snprintf(line, sizeof(line), "Sec %s", rec->security);
        canvas_draw_str(canvas, 0, 46, line);
    }
    snprintf(line, sizeof(line), "Seen %s / %s", seen_buf, last_buf);
    canvas_draw_str(canvas, 0, 55, line);
    furi_mutex_release(app->db_mutex);

    canvas_draw_str(canvas, 0, 63, "OK:watch Left:mute Up/Dn");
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
