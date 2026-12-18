// FlipCop device list view: scrollable, sorted (hits first, then signal).
#pragma once

#include <furi.h>
#include <gui/view.h>

typedef struct FlipCopApp FlipCopApp;

typedef struct ListView ListView;

#define LIST_REFRESH_MS 500

ListView* list_view_alloc(FlipCopApp* app);
void list_view_free(ListView* list);
View* list_view_get_view(ListView* list);
void list_view_timer_start(ListView* list);
void list_view_timer_stop(ListView* list);
// db slot of the selected device (DEVDB_NO_SLOT if none), stable across re-sorts.
size_t list_view_get_selection(ListView* list);
