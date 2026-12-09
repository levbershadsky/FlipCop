// FlipCop device list view implementation.
#include "view_list.h"
#include "flipcop_app_i.h"

#include <gui/elements.h>
#include <stdio.h>

#define LIST_VISIBLE 5
#define LIST_REFRESH_MS 500

typedef struct {
    FlipCopApp* app;
    uint8_t order[256];
    size_t order_count;
    size_t selected;
} ListModel;

struct ListView {
    View* view;
    FuriTimer* timer;
};

static const char* type_char(const DeviceRec* rec) {
    if(rec->rule_id != 0) return "!";
    if(rec->watched) return "W";
    if(rec->muted) return "M";
    if(rec->type == DevTypeStation) return "s";
    if(rec->type == DevTypeBLE) return "b";
    return "-";
}

static void list_draw_cb(Canvas* canvas, void* _model) {
    ListModel* model = _model;
    FlipCopApp* app = model->app;
    canvas_clear(canvas);

    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    devdb_build_display_order(&app->db, model->order, &model->order_count);
    // clamp selection
    if(model->order_count == 0) {
        model->selected = 0;
    } else if(model->selected >= model->order_count) {
        model->selected = model->order_count - 1;
    }
    char rows[LIST_VISIBLE][64];
    for(size_t r = 0; r < LIST_VISIBLE; r++) {
        rows[r][0] = '\0';
        size_t idx = model->selected / LIST_VISIBLE * LIST_VISIBLE + r;
        if(idx >= model->order_count) continue;
        const DeviceRec* rec = &app->db.items[model->order[idx]];
        char name[24];
        if(rec->type == DevTypeStation && rec->mac_known) {
            snprintf(
                name,
                sizeof(name),
                "%02x:%02x:%02x:%02x:%02x:%02x",
                rec->mac[0],
                rec->mac[1],
                rec->mac[2],
                rec->mac[3],
                rec->mac[4],
                rec->mac[5]);
        } else {
            strncpy(name, rec->ssid, sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
        }
        // truncate to fit ~15 chars after flag and rssi
        if(strlen(name) > 15) {
            name[15] = '\0';
        }
        int rssi = rec->rssi <= -128 ? 0 : rec->rssi;
        snprintf(rows[r], sizeof(rows[r]), "%s %-15s%4d", type_char(rec), name, rssi);
    }
    furi_mutex_release(app->db_mutex);

    canvas_set_font(canvas, FontSecondary);
    // header
    char header[40];
    snprintf(header, sizeof(header), "Devices %lu", (unsigned long)model->order_count);
    canvas_draw_str(canvas, 0, 8, header);

    for(size_t r = 0; r < LIST_VISIBLE; r++) {
        uint8_t y = 12 + r * 10;
        size_t idx = model->selected / LIST_VISIBLE * LIST_VISIBLE + r;
        if(idx >= model->order_count) break;
        if(idx == model->selected) {
            canvas_draw_box(canvas, 0, y - 8, 128, 10);
            canvas_set_color(canvas, ColorWhite);
            canvas_draw_str(canvas, 1, y, rows[r]);
            canvas_set_color(canvas, ColorBlack);
        } else {
            canvas_draw_str(canvas, 1, y, rows[r]);
        }
    }
    if(model->order_count > LIST_VISIBLE) {
        elements_scrollbar_pos(
            canvas, 126, 12, 52, model->selected, model->order_count);
    }
    canvas_draw_str(canvas, 0, 63, "OK:details  Back:radar");
}

static void list_timer_cb(void* ctx) {
    ListView* list = ctx;
    with_view_model(
        list->view, ListModel * model, { UNUSED(model); }, true);
}

static bool list_input_cb(InputEvent* event, void* ctx) {
    FlipCopApp* app = ctx;
    if(event->type != InputTypeShort && event->type != InputTypeRepeat) return false;
    switch(event->key) {
    case InputKeyUp:
        with_view_model(
            app->list_view->view,
            ListModel * model,
            { if(model->selected > 0) model->selected--; },
            true);
        return true;
    case InputKeyDown:
        with_view_model(
            app->list_view->view,
            ListModel * model,
            { model->selected++; },
            true);
        return true;
    case InputKeyOk:
        view_dispatcher_send_custom_event(app->view_dispatcher, 110); // open detail
        return true;
    default:
        return false;
    }
}

ListView* list_view_alloc(FlipCopApp* app) {
    ListView* list = malloc(sizeof(ListView));
    list->view = view_alloc();
    view_allocate_model(list->view, ViewModelTypeLocking, sizeof(ListModel));
    with_view_model(
        list->view,
        ListModel * model,
        {
            model->app = app;
            model->order_count = 0;
            model->selected = 0;
        },
        false);
    view_set_draw_callback(list->view, list_draw_cb);
    view_set_input_callback(list->view, list_input_cb);
    view_set_context(list->view, app);
    list->timer = furi_timer_alloc(list_timer_cb, FuriTimerTypePeriodic, list);
    return list;
}

void list_view_free(ListView* list) {
    furi_timer_stop(list->timer);
    furi_timer_free(list->timer);
    view_free(list->view);
    free(list);
}

View* list_view_get_view(ListView* list) {
    return list->view;
}

void list_view_timer_start(ListView* list) {
    furi_timer_start(list->timer, furi_ms_to_ticks(LIST_REFRESH_MS));
}

void list_view_timer_stop(ListView* list) {
    furi_timer_stop(list->timer);
}

size_t list_view_get_selection(ListView* list) {
    size_t sel = 0;
    with_view_model(
        list->view, ListModel * model, { sel = model->selected; }, false);
    return sel;
}
