#pragma once

#include <gui/view.h>
#include "../beacon_sweep_types.h"

typedef struct DetailView DetailView;

typedef void (*DetailViewSaveCallback)(void* context);

DetailView* detail_view_alloc(void);
void detail_view_free(DetailView* instance);

View* detail_view_get_view(DetailView* instance);

void detail_view_set_save_callback(
    DetailView* instance,
    DetailViewSaveCallback callback,
    void* context);

void detail_view_set_finding(
    DetailView* instance,
    const BeaconFinding* finding,
    bool can_save);

void detail_view_set_save_result(DetailView* instance, bool ok, const char* filename);
