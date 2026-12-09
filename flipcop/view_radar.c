// FlipCop radar view implementation.
#include "view_radar.h"
#include "flipcop_app_i.h"

#include <gui/elements.h>
#include <gui/canvas.h>
#include <stdio.h>

#define RADAR_PERIOD_MS 66
#define RADAR_STEP      6 // degrees per tick, ~1.1s per revolution

// Q12 sine table: sin(i * 2*pi/256) * 4096, angle 0 = north (+Y up)
static const int16_t sin_table[256] = {
        0,   101,   201,   301,   401,   501,   601,   700,
      799,   897,   995,  1092,  1189,  1285,  1380,  1474,
     1567,  1660,  1751,  1842,  1931,  2019,  2106,  2191,
     2276,  2359,  2440,  2520,  2598,  2675,  2751,  2824,
     2896,  2967,  3035,  3102,  3166,  3229,  3290,  3349,
     3406,  3461,  3513,  3564,  3612,  3659,  3703,  3745,
     3784,  3822,  3857,  3889,  3920,  3948,  3973,  3996,
     4017,  4036,  4052,  4065,  4076,  4085,  4091,  4095,
     4096,  4095,  4091,  4085,  4076,  4065,  4052,  4036,
     4017,  3996,  3973,  3948,  3920,  3889,  3857,  3822,
     3784,  3745,  3703,  3659,  3612,  3564,  3513,  3461,
     3406,  3349,  3290,  3229,  3166,  3102,  3035,  2967,
     2896,  2824,  2751,  2675,  2598,  2520,  2440,  2359,
     2276,  2191,  2106,  2019,  1931,  1842,  1751,  1660,
     1567,  1474,  1380,  1285,  1189,  1092,   995,   897,
      799,   700,   601,   501,   401,   301,   201,   101,
        0,  -101,  -201,  -301,  -401,  -501,  -601,  -700,
     -799,  -897,  -995, -1092, -1189, -1285, -1380, -1474,
    -1567, -1660, -1751, -1842, -1931, -2019, -2106, -2191,
    -2276, -2359, -2440, -2520, -2598, -2675, -2751, -2824,
    -2896, -2967, -3035, -3102, -3166, -3229, -3290, -3349,
    -3406, -3461, -3513, -3564, -3612, -3659, -3703, -3745,
    -3784, -3822, -3857, -3889, -3920, -3948, -3973, -3996,
    -4017, -4036, -4052, -4065, -4076, -4085, -4091, -4095,
    -4096, -4095, -4091, -4085, -4076, -4065, -4052, -4036,
    -4017, -3996, -3973, -3948, -3920, -3889, -3857, -3822,
    -3784, -3745, -3703, -3659, -3612, -3564, -3513, -3461,
    -3406, -3349, -3290, -3229, -3166, -3102, -3035, -2967,
    -2896, -2824, -2751, -2675, -2598, -2520, -2440, -2359,
    -2276, -2191, -2106, -2019, -1931, -1842, -1751, -1660,
    -1567, -1474, -1380, -1285, -1189, -1092,  -995,  -897,
     -799,  -700,  -601,  -501,  -401,  -301,  -201,  -101,
};

typedef struct {
    FlipCopApp* app;
    uint8_t sweep_deg;
    bool scan_active;
    char alert[64];
    uint32_t alert_until;
    uint32_t alert_seq_seen;
} RadarModel;

struct RadarView {
    View* view;
    FuriTimer* timer;
};

// Stable pseudo-angle for a device so blips don't jump around
static uint8_t blip_angle(const DeviceRec* rec) {
    uint32_t h = 2166136261u;
    if(rec->mac_known) {
        for(int i = 0; i < 6; i++) {
            h ^= rec->mac[i];
            h *= 16777619u;
        }
    } else {
        const char* s = rec->ssid;
        for(; *s; s++) {
            h ^= (uint8_t)*s;
            h *= 16777619u;
        }
    }
    return (uint8_t)((h >> 8) & 0xFF);
}

// RSSI (-30 close .. -90 far) -> radius fraction 0.15..1.0
static uint8_t blip_radius_frac(const DeviceRec* rec) {
    int rssi = rec->rssi;
    if(rssi <= -128) return 230; // unknown: near the edge
    if(rssi > -30) rssi = -30;
    if(rssi < -90) rssi = -90;
    // map [-90..-30] -> [230..38]
    return (uint8_t)(38 + ((-90 - rssi) * 192) / 60);
}

static void radar_draw_cb(Canvas* canvas, void* _model) {
    RadarModel* model = _model;
    FlipCopApp* app = model->app;
    canvas_clear(canvas);

    // ---- Header ----
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 0, 8, "FLIPCOP");
    canvas_set_font(canvas, FontSecondary);

    // ---- Radar scope ----
    const uint8_t cx = 46, cy = 38, R = 26;
    canvas_draw_circle(canvas, cx, cy, R);
    canvas_draw_circle(canvas, cx, cy, R / 2);
    canvas_draw_line(canvas, cx - R, cy, cx + R, cy);
    canvas_draw_line(canvas, cx, cy - R, cx, cy + R);

    uint32_t now = furi_get_tick();

    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    // Blips
    for(size_t i = 0; i < app->db.count; i++) {
        const DeviceRec* rec = &app->db.items[i];
        uint8_t ang = blip_angle(rec);            // 0..255
        uint8_t frac = blip_radius_frac(rec);     // 0..255 of R
        int16_t r = (int16_t)((frac * R) / 255);
        if(r < 2) r = 2;
        // angle 0 = north, clockwise
        int16_t x = cx + (int16_t)(((int32_t)r * sin_table[((ang + 64) & 0xFF)]) >> 12);
        int16_t y = cy - (int16_t)(((int32_t)r * sin_table[ang]) >> 12);
        if(rec->rule_id != 0) {
            canvas_draw_box(canvas, x - 1, y - 1, 3, 3);
            canvas_draw_circle(canvas, x, y, 3);
        } else if(rec->watched) {
            canvas_draw_box(canvas, x - 1, y - 1, 3, 3);
        } else if(rec->muted) {
            canvas_draw_dot(canvas, x, y);
        } else {
            canvas_draw_disc(canvas, x, y, 1);
        }
    }
    // Sweep line (drawn after blips so it passes over them)
    uint8_t sa = model->sweep_deg;
    int16_t sx = cx + (int16_t)(((int32_t)R * sin_table[((sa + 64) & 0xFF)]) >> 12);
    int16_t sy = cy - (int16_t)(((int32_t)R * sin_table[sa]) >> 12);
    canvas_draw_line(canvas, cx, cy, sx, sy);
    // trail
    for(int t = 1; t <= 3; t++) {
        uint8_t ta = (uint8_t)(sa - t * 10);
        int16_t tx = cx + (int16_t)(((int32_t)(R - t * 3) * sin_table[((ta + 64) & 0xFF)]) >> 12);
        int16_t ty = cy - (int16_t)(((int32_t)(R - t * 3) * sin_table[ta]) >> 12);
        canvas_draw_dot(canvas, tx, ty);
    }
    uint32_t seen = app->db.count;
    uint32_t hits = 0;
    uint32_t ble = 0;
    for(size_t i = 0; i < app->db.count; i++) {
        if(app->db.items[i].rule_id != 0) hits++;
        if(app->db.items[i].type == DevTypeBLE) ble++;
    }
    furi_mutex_release(app->db_mutex);

    // Center dot
    canvas_draw_dot(canvas, cx, cy);

    // ---- Right panel: alert / status ----
    canvas_set_font(canvas, FontSecondary);
    if(now < model->alert_until && model->alert[0]) {
        // Alert banner area
        canvas_draw_rbox(canvas, 76, 12, 51, 40, 2);
        canvas_set_color(canvas, ColorWhite);
        canvas_set_font(canvas, FontPrimary);
        canvas_draw_str_aligned(canvas, 101, 15, AlignCenter, AlignTop, "ALERT");
        canvas_set_font(canvas, FontSecondary);
        // wrap alert text into 3 lines of 8 chars
        char line[9];
        const char* p = model->alert;
        for(int li = 0; li < 3; li++) {
            size_t len = strlen(p);
            size_t take = len > 8 ? 8 : len;
            if(take == 0) break;
            strncpy(line, p, take);
            line[take] = '\0';
            canvas_draw_str(canvas, 78, 30 + li * 8, line);
            p += take;
        }
        canvas_set_color(canvas, ColorBlack);
        canvas_set_font(canvas, FontSecondary);
    } else {
        canvas_draw_str(canvas, 76, 18, !app->serial_ok ? "NO UART" :
                                       model->scan_active ? "SCANNING" : "PAUSED");
        char buf[20];
        snprintf(buf, sizeof(buf), "Seen:%lu", (unsigned long)seen);
        canvas_draw_str(canvas, 76, 28, buf);
        snprintf(buf, sizeof(buf), "Hits:%lu", (unsigned long)hits);
        canvas_draw_str(canvas, 76, 38, buf);
        if(ble > 0) {
            snprintf(buf, sizeof(buf), "BT:%lu", (unsigned long)ble);
            canvas_draw_str(canvas, 76, 48, buf);
        }
    }

    // ---- Bottom hint ----
    canvas_draw_str(canvas, 0, 63, "OK:menu Up:scan Dn:list");
}

static void radar_timer_cb(void* ctx) {
    RadarView* radar = ctx;
    RadarModel* model = view_get_model(radar->view);
    FlipCopApp* app = model->app;

    model->sweep_deg = (uint8_t)(model->sweep_deg + RADAR_STEP);

    // Pick up new alerts via the alert sequence number (race-free)
    furi_mutex_acquire(app->db_mutex, FuriWaitForever);
    if(app->alert_seq != model->alert_seq_seen) {
        model->alert_seq_seen = app->alert_seq;
        strncpy(model->alert, app->alert_text, sizeof(model->alert) - 1);
        model->alert[sizeof(model->alert) - 1] = '\0';
        model->alert_until = furi_get_tick() + 2500;
    }
    furi_mutex_release(app->db_mutex);

    if(app->flags & AppFlagScanState) {
        model->scan_active = app->marauder.scan_active;
        app->flags &= ~AppFlagScanState;
    }

    view_commit_model(radar->view, true);
}

static bool radar_input_cb(InputEvent* event, void* ctx) {
    FlipCopApp* app = ctx;
    if(event->type != InputTypeShort && event->type != InputTypeRepeat) return false;
    if(event->key == InputKeyUp) {
        view_dispatcher_send_custom_event(app->view_dispatcher, 100); // toggle scan
        return true;
    }
    if(event->key == InputKeyOk) {
        view_dispatcher_send_custom_event(app->view_dispatcher, 101); // menu
        return true;
    }
    if(event->key == InputKeyDown) {
        view_dispatcher_send_custom_event(app->view_dispatcher, 102); // list
        return true;
    }
    return false; // Back falls through to scene manager
}

RadarView* radar_view_alloc(FlipCopApp* app) {
    RadarView* radar = malloc(sizeof(RadarView));
    radar->view = view_alloc();
    view_allocate_model(radar->view, ViewModelTypeLocking, sizeof(RadarModel));
    with_view_model(
        radar->view,
        RadarModel * model,
        {
            model->app = app;
            model->sweep_deg = 0;
            model->scan_active = false;
            model->alert[0] = '\0';
            model->alert_until = 0;
            model->alert_seq_seen = 0;
        },
        false);
    view_set_draw_callback(radar->view, radar_draw_cb);
    view_set_input_callback(radar->view, radar_input_cb);
    view_set_context(radar->view, app);
    radar->timer = furi_timer_alloc(radar_timer_cb, FuriTimerTypePeriodic, radar);
    return radar;
}

void radar_view_free(RadarView* radar) {
    furi_timer_stop(radar->timer);
    furi_timer_free(radar->timer);
    view_free(radar->view);
    free(radar);
}

View* radar_view_get_view(RadarView* radar) {
    return radar->view;
}

void radar_view_timer_start(RadarView* radar) {
    furi_timer_start(radar->timer, furi_ms_to_ticks(RADAR_PERIOD_MS));
}

void radar_view_timer_stop(RadarView* radar) {
    furi_timer_stop(radar->timer);
}
