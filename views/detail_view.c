#include "detail_view.h"
#include <gui/modules/widget.h>
#include <stdio.h>
#include <string.h>

struct DetailView {
    Widget* widget;
    FuriString* text;
    DetailViewSaveCallback on_save;
    void* cb_context;
    bool can_save;
    bool saved;
};

static void format_hex(const uint8_t* data, size_t len, char* out, size_t out_size) {
    if(!out || out_size == 0) return;
    out[0] = '\0';
    if(!data || len == 0) return;
    size_t pos = 0;
    for(size_t i = 0; i < len && (pos + 2) < out_size; i++) {
        int written = snprintf(out + pos, out_size - pos, "%02X", data[i]);
        if(written <= 0) break;
        pos += (size_t)written;
    }
}

static void detail_save_button_cb(GuiButtonType result, InputType type, void* context) {
    DetailView* instance = context;
    if(!instance || result != GuiButtonTypeCenter || type != InputTypeShort) return;
    if(instance->can_save && !instance->saved && instance->on_save) {
        instance->on_save(instance->cb_context);
    }
}

static void detail_view_rebuild_widget(DetailView* instance, const char* button_label) {
    widget_reset(instance->widget);

    uint8_t text_h = instance->can_save ? 50 : 64;
    widget_add_text_scroll_element(
        instance->widget, 0, 0, 128, text_h, furi_string_get_cstr(instance->text));

    if(instance->can_save && button_label) {
        widget_add_button_element(
            instance->widget, GuiButtonTypeCenter, button_label, detail_save_button_cb, instance);
    }
}

DetailView* detail_view_alloc(void) {
    DetailView* instance = malloc(sizeof(DetailView));
    furi_check(instance != NULL);
    memset(instance, 0, sizeof(DetailView));

    instance->widget = widget_alloc();
    instance->text = furi_string_alloc();

    return instance;
}

void detail_view_free(DetailView* instance) {
    if(!instance) return;
    widget_free(instance->widget);
    furi_string_free(instance->text);
    free(instance);
}

View* detail_view_get_view(DetailView* instance) {
    return widget_get_view(instance->widget);
}

void detail_view_set_save_callback(
    DetailView* instance,
    DetailViewSaveCallback callback,
    void* context) {
    if(!instance) return;
    instance->on_save = callback;
    instance->cb_context = context;
}

void detail_view_set_finding(
    DetailView* instance,
    const BeaconFinding* finding,
    bool can_save) {
    if(!instance || !finding) return;

    furi_string_reset(instance->text);

    uint32_t mhz = finding->frequency_hz / 1000000UL;
    uint32_t khz = (finding->frequency_hz % 1000000UL) / 10000UL;

    furi_string_cat_printf(
        instance->text,
        "Proto: %s\n"
        "Kind: %s\n"
        "Freq: %lu.%02lu MHz\n"
        "Mod: %s\n"
        "RSSI: %d dBm (Max %d)\n"
        "Hits: %lu\n"
        "Seen: %04u-%02u-%02u %02u:%02u:%02u\n",
        finding->protocol,
        signal_kind_str(finding->kind),
        (unsigned long)mhz,
        (unsigned long)khz,
        finding->modulation,
        (int)finding->rssi_last,
        (int)finding->rssi_best,
        (unsigned long)finding->hit_count,
        (unsigned)finding->last_seen.year,
        (unsigned)finding->last_seen.month,
        (unsigned)finding->last_seen.day,
        (unsigned)finding->last_seen.hour,
        (unsigned)finding->last_seen.minute,
        (unsigned)finding->last_seen.second);

    if(finding->payload_summary[0] != '\0') {
        furi_string_cat_printf(instance->text, "Info: %s\n", finding->payload_summary);
    }

    if(finding->raw_payload_len > 0) {
        char hex[BEACON_RAW_PAYLOAD_MAX * 2 + 1];
        format_hex(finding->raw_payload, finding->raw_payload_len, hex, sizeof(hex));
        furi_string_cat_printf(instance->text, "Hash: 0x%s\n", hex);
    }

    instance->can_save = can_save;
    instance->saved = finding->sub_saved;
    detail_view_rebuild_widget(
        instance, instance->can_save ? (instance->saved ? "Saved!" : "Save") : NULL);
}

void detail_view_set_save_result(DetailView* instance, bool ok, const char* filename) {
    if(!instance) return;
    if(ok) {
        instance->saved = true;
        if(filename && filename[0] != '\0') {
            furi_string_cat_printf(instance->text, "Saved: %s\n", filename);
        }
        detail_view_rebuild_widget(instance, "Saved!");
    } else {
        detail_view_rebuild_widget(instance, "SD Err");
    }
}
