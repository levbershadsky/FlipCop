// FlipCop radar view: rotating sweep + blips for nearby devices.
#pragma once

#include <furi.h>
#include <gui/view.h>

typedef struct FlipCopApp FlipCopApp;

typedef struct RadarView RadarView;

#define RADAR_PERIOD_MS 66

RadarView* radar_view_alloc(FlipCopApp* app);
void radar_view_free(RadarView* radar);
View* radar_view_get_view(RadarView* radar);
void radar_view_timer_start(RadarView* radar);
void radar_view_timer_stop(RadarView* radar);
