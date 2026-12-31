#include "live_list_view.h"
#include <gui/elements.h>
#include <stdio.h>
#include <string.h>

#define LIVE_LIST_VISIBLE_ROWS 4
#define LIVE_LIST_ROW_HEIGHT   12
#define LIVE_LIST_HEADER_H     12

typedef struct {
    char band[6];
    char label[18];
    int8_t rssi;
} LiveListRowSnapshot;

typedef struct {
    ScannerStatus status;
    size_t total_count;
    size_t selected_idx;
    size_t scroll_offset;
    LiveListRowSnapshot rows[LIVE_LIST_VISIBLE_ROWS];
    size_t visible_count;
} LiveListModel;

struct LiveListView {
    View* view;
    LiveListSelectCallback on_select;
    LiveListActionCallback on_open_menu;
    LiveListActionCallback on_toggle_pause;
    LiveListActionCallback on_navigate;
    void* cb_context;
    size_t selected_idx;
    size_t scroll_offset;
};

static void live_list_draw_cb(Canvas* canvas, void* model_ptr) {
    LiveListModel* m = model_ptr;
    canvas_clear(canvas);

    /* Top inverted status header bar */
    canvas_set_color(canvas, ColorBlack);
    canvas_draw_box(canvas, 0, 0, 128, LIVE_LIST_HEADER_H);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontSecondary);

    char header_left[36];
    if(m->status.state == ScanStateRunning) {
        snprintf(
            header_left,
            sizeof(header_left),
            "%s [%us]",
            scan_target_short_name(m->status.current_target),
            (unsigned)m->status.dwell_remaining_sec);
    } else if(m->status.state == ScanStatePaused) {
        strlcpy(header_left, "PAUSED", sizeof(header_left));
    } else {
        strlcpy(header_left, "STOPPED", sizeof(header_left));
    }

    char header_right[16];
    snprintf(header_right, sizeof(header_right), "#%u", (unsigned)m->total_count);

    canvas_draw_str(canvas, 2, 9, header_left);
    canvas_draw_str_aligned(canvas, 126, 9, AlignRight, AlignBottom, header_right);

    /* List body */
    canvas_set_color(canvas, ColorBlack);
    if(m->total_count == 0) {
        canvas_set_font(canvas, FontPrimary);
        canvas_draw_str_aligned(
            canvas,
            64,
            23,
            AlignCenter,
            AlignCenter,
            (m->status.state == ScanStateRunning) ? "Sweeping..." : "No Signals");

        canvas_set_font(canvas, FontSecondary);
        if(m->status.state == ScanStateRunning) {
            char rssi_line[24];
            snprintf(rssi_line, sizeof(rssi_line), "Live RSSI: %d dBm", (int)m->status.live_rssi);
            canvas_draw_str_aligned(canvas, 64, 36, AlignCenter, AlignCenter, rssi_line);

            int clamped = m->status.live_rssi;
            if(clamped < -110) clamped = -110;
            if(clamped > -40) clamped = -40;
            uint8_t fill_w = (uint8_t)(((clamped + 110) * 80) / 70);
            canvas_draw_frame(canvas, 24, 42, 80, 5);
            if(fill_w > 0) {
                canvas_draw_box(canvas, 24, 42, fill_w, 5);
            }
        }
        canvas_draw_str_aligned(canvas, 64, 56, AlignCenter, AlignCenter, "< Menu   > Pause");
        return;
    }

    canvas_set_font(canvas, FontSecondary);
    bool has_scrollbar = (m->total_count > LIVE_LIST_VISIBLE_ROWS);
    uint8_t row_w = has_scrollbar ? 124 : 128;

    for(size_t i = 0; i < m->visible_count; i++) {
        size_t abs_idx = m->scroll_offset + i;
        bool is_sel = (abs_idx == m->selected_idx);
        uint8_t y_top = (uint8_t)(LIVE_LIST_HEADER_H + 2 + i * LIVE_LIST_ROW_HEIGHT);
        uint8_t y_text = (uint8_t)(y_top + 9);

        if(is_sel) {
            canvas_set_color(canvas, ColorBlack);
            canvas_draw_rbox(canvas, 0, y_top, row_w, LIVE_LIST_ROW_HEIGHT, 2);
            canvas_set_color(canvas, ColorWhite);
        } else {
            canvas_set_color(canvas, ColorBlack);
        }

        const LiveListRowSnapshot* row = &m->rows[i];
        canvas_draw_str(canvas, 2, y_text, row->band);
        canvas_draw_str(canvas, 24, y_text, row->label);

        char rssi_str[10];
        snprintf(rssi_str, sizeof(rssi_str), "%d", (int)row->rssi);
        canvas_draw_str_aligned(canvas, row_w - 2, y_text, AlignRight, AlignBottom, rssi_str);
    }

    if(has_scrollbar) {
        canvas_set_color(canvas, ColorBlack);
        elements_scrollbar_pos(
            canvas,
            127,
            LIVE_LIST_HEADER_H + 2,
            64 - (LIVE_LIST_HEADER_H + 2),
            m->selected_idx,
            m->total_count);
    }
}

static bool live_list_input_cb(InputEvent* event, void* context) {
    LiveListView* instance = context;
    if(!instance || !event) return false;

    if(event->type != InputTypeShort && event->type != InputTypeRepeat) {
        return false;
    }

    if(event->key == InputKeyUp) {
        if(instance->selected_idx > 0) {
            instance->selected_idx--;
            if(instance->selected_idx < instance->scroll_offset) {
                instance->scroll_offset = instance->selected_idx;
            }
            if(instance->on_navigate) {
                instance->on_navigate(instance->cb_context);
            }
        }
        return true;
    } else if(event->key == InputKeyDown) {
        size_t total = 0;
        with_view_model(
            instance->view,
            LiveListModel * m,
            { total = m->total_count; },
            false);
        if(total > 0 && (instance->selected_idx + 1) < total) {
            instance->selected_idx++;
            if(instance->selected_idx >= instance->scroll_offset + LIVE_LIST_VISIBLE_ROWS) {
                instance->scroll_offset = instance->selected_idx - LIVE_LIST_VISIBLE_ROWS + 1;
            }
            if(instance->on_navigate) {
                instance->on_navigate(instance->cb_context);
            }
        }
        return true;
    } else if(event->key == InputKeyOk && event->type == InputTypeShort) {
        size_t total = 0;
        with_view_model(
            instance->view,
            LiveListModel * m,
            { total = m->total_count; },
            false);
        if(total > 0 && instance->on_select) {
            instance->on_select(instance->selected_idx, instance->cb_context);
        }
        return true;
    } else if(event->key == InputKeyLeft && event->type == InputTypeShort) {
        if(instance->on_open_menu) {
            instance->on_open_menu(instance->cb_context);
        }
        return true;
    } else if(event->key == InputKeyRight && event->type == InputTypeShort) {
        if(instance->on_toggle_pause) {
            instance->on_toggle_pause(instance->cb_context);
        }
        return true;
    }

    return false;
}

LiveListView* live_list_view_alloc(void) {
    LiveListView* instance = malloc(sizeof(LiveListView));
    furi_check(instance != NULL);
    memset(instance, 0, sizeof(LiveListView));

    instance->view = view_alloc();
    view_allocate_model(instance->view, ViewModelTypeLocking, sizeof(LiveListModel));
    view_set_context(instance->view, instance);
    view_set_draw_callback(instance->view, live_list_draw_cb);
    view_set_input_callback(instance->view, live_list_input_cb);

    return instance;
}

void live_list_view_free(LiveListView* instance) {
    if(!instance) return;
    view_free(instance->view);
    free(instance);
}

View* live_list_view_get_view(LiveListView* instance) {
    return instance->view;
}

void live_list_view_set_callbacks(
    LiveListView* instance,
    LiveListSelectCallback on_select,
    LiveListActionCallback on_open_menu,
    LiveListActionCallback on_toggle_pause,
    LiveListActionCallback on_navigate,
    void* context) {
    instance->on_select = on_select;
    instance->on_open_menu = on_open_menu;
    instance->on_toggle_pause = on_toggle_pause;
    instance->on_navigate = on_navigate;
    instance->cb_context = context;
}

void live_list_view_refresh(
    LiveListView* instance,
    BeaconStore* store,
    const ScannerStatus* status) {
    if(!instance || !store || !status) return;

    furi_mutex_acquire(store->mutex, FuriWaitForever);

    size_t total = store->count;
    if(total == 0) {
        instance->selected_idx = 0;
        instance->scroll_offset = 0;
    } else {
        if(instance->selected_idx >= total) {
            instance->selected_idx = total - 1;
        }
        if(instance->scroll_offset > instance->selected_idx) {
            instance->scroll_offset = instance->selected_idx;
        }
        if(instance->selected_idx >= instance->scroll_offset + LIVE_LIST_VISIBLE_ROWS) {
            instance->scroll_offset = instance->selected_idx - LIVE_LIST_VISIBLE_ROWS + 1;
        }
    }

    with_view_model(
        instance->view,
        LiveListModel * m,
        {
            m->status = *status;
            m->total_count = total;
            m->selected_idx = instance->selected_idx;
            m->scroll_offset = instance->scroll_offset;
            m->visible_count = 0;

            for(size_t i = 0; i < LIVE_LIST_VISIBLE_ROWS; i++) {
                size_t idx = instance->scroll_offset + i;
                if(idx >= total) break;
                const BeaconFinding* f = &store->items[idx];
                snprintf(
                    m->rows[i].band,
                    sizeof(m->rows[i].band),
                    "[%s]",
                    frequency_band_tag(f->frequency_hz));
                m->rows[i].rssi = f->rssi_last;
                strlcpy(m->rows[i].label, f->label, sizeof(m->rows[i].label));
                if(strlen(m->rows[i].label) > 13) {
                    m->rows[i].label[12] = '.';
                    m->rows[i].label[13] = '\0';
                }
                m->visible_count++;
            }
        },
        true);

    furi_mutex_release(store->mutex);
}
