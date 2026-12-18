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

// 5x3 solid triangle glyph whose base sits on row y (hint arrows; SDK has no icons)
static void draw_arrow(Canvas* canvas, int x, int y, bool up) {
    for(int r = 0; r < 3; r++) {
        int row = up ? y - 2 + r : y - r;
        canvas_draw_line(canvas, x + 2 - r, row, x + 2 + r, row);
    }
}

// Copy the longest prefix of src that fits width px, breaking at a space when possible.
static size_t fit_prefix(Canvas* canvas, const char* src, char* out, size_t out_len, uint8_t width) {
    size_t n = 0, last_space = 0;
    while(src[n] && n < out_len - 1) {
        out[n] = src[n];
        out[n + 1] = '\0';
        if(canvas_string_width(canvas, out) > width) break;
        if(src[n] == ' ') last_space = n;
        n++;
    }
    if(src[n] && last_space > 0) n = last_space + 1; // wrap at word boundary
    out[n] = '\0';
    return n;
}

static void radar_draw_cb(Canvas* canvas, void* _model) {
    RadarModel* model = _model;
    FlipCopApp* app = model->app;
    canvas_clear(canvas);

    // ---- Radar scope: full height on the left ----
    const uint8_t cx = 31, cy = 32, R = 30;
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

    // ---- Right panel (x 66..127) ----
    const uint8_t px = 66;
    char buf[24];
    if(now < model->alert_until && model->alert[0]) {
        // Alert takes over the panel above the hints
        canvas_draw_rbox(canvas, px - 1, 0, 128 - px + 1, 47, 2);
        canvas_set_color(canvas, ColorWhite);
        canvas_set_font(canvas, FontPrimary);
        canvas_draw_str_aligned(canvas, 96, 2, AlignCenter, AlignTop, "ALERT");
        canvas_set_font(canvas, FontSecondary);
        const char* p = model->alert;
        char line[24];
        for(int li = 0; li < 3 && *p; li++) {
            size_t used = fit_prefix(canvas, p, line, sizeof(line), 128 - px - 3);
            if(used == 0) break;
            canvas_draw_str(canvas, px + 1, 22 + li * 9, line);
            p += used;
        }
        canvas_set_color(canvas, ColorBlack);
    } else {
        const char* status = !app->serial_ok    ? "NO UART" :
                             model->scan_active ? "SCANNING" :
                             app->scan_running  ? "STARTING" :
                                                  "PAUSED";
        canvas_set_font(canvas, FontPrimary);
        canvas_draw_str(canvas, px, 9, status);
        canvas_draw_line(canvas, px, 12, 127, 12);

        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, px, 23, "Seen");
        snprintf(buf, sizeof(buf), "%lu", (unsigned long)seen);
        canvas_draw_str_aligned(canvas, 127, 23, AlignRight, AlignBottom, buf);

        // Hits row inverts once anything matches, so it reads at a glance
        if(hits > 0) {
            canvas_draw_box(canvas, px - 1, 25, 128 - px + 1, 10);
            canvas_set_color(canvas, ColorWhite);
        }
        canvas_draw_str(canvas, px, 33, "Hits");
        snprintf(buf, sizeof(buf), "%lu", (unsigned long)hits);
        canvas_draw_str_aligned(canvas, 126, 33, AlignRight, AlignBottom, buf);
        canvas_set_color(canvas, ColorBlack);

        if(app->phonelink) {
            // Phone link replaces the BLE row (they never run together)
            PhoneLinkState st = app->link_state;
            bool live = st == PhoneLinkStateConnected && phonelink_ready(app->phonelink);
            const char* txt = st == PhoneLinkStateError     ? "err" :
                              live                          ? "live" :
                              st == PhoneLinkStateConnected ? "conn" :
                                                              "wait";
            if(live) {
                canvas_draw_box(canvas, px - 1, 35, 128 - px + 1, 10);
                canvas_set_color(canvas, ColorWhite);
            }
            canvas_draw_str(canvas, px, 43, "Phone");
            canvas_draw_str_aligned(canvas, 126, 43, AlignRight, AlignBottom, txt);
            canvas_set_color(canvas, ColorBlack);
        } else if(ble > 0) {
            canvas_draw_str(canvas, px, 43, "BLE");
            snprintf(buf, sizeof(buf), "%lu", (unsigned long)ble);
            canvas_draw_str_aligned(canvas, 127, 43, AlignRight, AlignBottom, buf);
        }
    }

    // ---- Key hints ----
    canvas_set_font(canvas, FontSecondary);
    draw_arrow(canvas, px, 52, true);
    canvas_draw_str(canvas, px + 7, 54, app->scan_running ? "stop" : "scan");
    draw_arrow(canvas, px + 33, 52, false);
    canvas_draw_str(canvas, px + 40, 54, "list");
    canvas_draw_rframe(canvas, px, 56, 13, 8, 2);
    canvas_draw_str(canvas, px + 2, 63, "ok");
    canvas_draw_str(canvas, px + 16, 63, "menu");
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

    // Sync every tick: Marauder confirms "Starting..." asynchronously on the UART
    // worker, after the flag was already consumed, so flag-gated sync went stale.
    model->scan_active = app->marauder.scan_active;
    app->flags &= ~AppFlagScanState;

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
