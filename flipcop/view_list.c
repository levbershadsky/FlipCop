// FlipCop device list view implementation.
#include "view_list.h"
#include "flipcop_app_i.h"

#include <gui/elements.h>
#include <stdio.h>

#define LIST_VISIBLE 4
#define LIST_REFRESH_MS 500

typedef struct {
    FlipCopApp* app;
    uint8_t order[256];
    size_t order_count;
    size_t selected;
    size_t top; // first visible row
    uint8_t sel_slot; // db slot of the selected device (identity, survives re-sorts)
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
    canvas_set_font(canvas, FontSecondary);

    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    devdb_build_display_order(&app->db, model->order, &model->order_count);
    // follow the selected device through re-sorts, keep it inside the scrolling window
    model->selected = devdb_sync_selection(
        model->order, model->order_count, &model->sel_slot, model->selected);
    if(model->selected < model->top) model->top = model->selected;
    if(model->selected >= model->top + LIST_VISIBLE) model->top = model->selected - LIST_VISIBLE + 1;

    uint32_t hits = 0;
    for(size_t i = 0; i < app->db.count; i++) {
        if(app->db.items[i].rule_id != 0) hits++;
    }

    // ---- Header ----
    char header[32];
    snprintf(header, sizeof(header), "Devices: %lu", (unsigned long)model->order_count);
    canvas_draw_str(canvas, 0, 8, header);
    if(hits > 0) {
        snprintf(header, sizeof(header), "%lu hit%s", (unsigned long)hits, hits == 1 ? "" : "s");
        canvas_draw_str_aligned(canvas, 127, 8, AlignRight, AlignBottom, header);
    }
    canvas_draw_line(canvas, 0, 10, 127, 10);

    if(model->order_count == 0) {
        furi_mutex_release(app->db_mutex);
        canvas_draw_str_aligned(canvas, 64, 30, AlignCenter, AlignCenter, "Nothing seen yet");
        return;
    }

    // ---- Rows ----
    const uint8_t right = model->order_count > LIST_VISIBLE ? 122 : 126;
    for(size_t r = 0; r < LIST_VISIBLE; r++) {
        size_t idx = model->top + r;
        if(idx >= model->order_count) break;
        const DeviceRec* rec = &app->db.items[model->order[idx]];
        uint8_t y = 20 + r * 10; // baseline; row box spans y-8..y+1

        char name[DEV_SSID_MAX + 1];
        if(rec->type == DevTypeStation && rec->mac_known) {
            snprintf(
                name, sizeof(name), "%02x:%02x:%02x:%02x:%02x:%02x",
                rec->mac[0], rec->mac[1], rec->mac[2], rec->mac[3], rec->mac[4], rec->mac[5]);
        } else {
            strncpy(name, rec->ssid[0] ? rec->ssid : "(hidden)", sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
        }
        char rssi[8];
        if(rec->rssi <= -128) {
            strcpy(rssi, "--");
        } else {
            snprintf(rssi, sizeof(rssi), "%d", rec->rssi);
        }

        bool sel = idx == model->selected;
        if(sel) {
            canvas_draw_box(canvas, 0, y - 8, right + 1, 10);
            canvas_set_color(canvas, ColorWhite);
        }
        canvas_draw_str(canvas, 1, y, type_char(rec));
        // name gets whatever width the rssi column leaves
        uint8_t name_w = right - 8 - canvas_string_width(canvas, rssi) - 3;
        FuriString* fs = furi_string_alloc_set(name);
        elements_string_fit_width(canvas, fs, name_w);
        canvas_draw_str(canvas, 8, y, furi_string_get_cstr(fs));
        furi_string_free(fs);
        canvas_draw_str_aligned(canvas, right - 1, y, AlignRight, AlignBottom, rssi);
        canvas_set_color(canvas, ColorBlack);
    }
    furi_mutex_release(app->db_mutex);

    if(model->order_count > LIST_VISIBLE) {
        elements_scrollbar_pos(canvas, 126, 12, 40, model->selected, model->order_count);
    }
    elements_button_center(canvas, "Details");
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
            app->list_view->view,
            ListModel * model,
            {
                if(model->selected + 1 < model->order_count) {
                    model->selected++;
                    model->sel_slot = model->order[model->selected];
                }
            },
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
            model->top = 0;
            model->sel_slot = DEVDB_NO_SLOT;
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
        list->view, ListModel * model, { sel = model->sel_slot; }, false);
    return sel;
}
