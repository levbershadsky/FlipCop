// FlipCop device detail view.
#pragma once

#include <furi.h>
#include <gui/view.h>

typedef struct FlipCopApp FlipCopApp;

typedef struct DetailView DetailView;

DetailView* detail_view_alloc(FlipCopApp* app);
void detail_view_free(DetailView* detail);
View* detail_view_get_view(DetailView* detail);
void detail_view_set_selection(DetailView* detail, size_t selection);
void detail_view_toggle_watch(DetailView* detail);
void detail_view_toggle_mute(DetailView* detail);
