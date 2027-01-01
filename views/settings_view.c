#include "settings_view.h"
#include <gui/modules/variable_item_list.h>
#include <string.h>

static const uint16_t k_dwell_options[] = {5, 10, 15, 30, 60};
static const char* k_dwell_labels[] = {"5s", "10s", "15s", "30s", "60s"};
#define DWELL_OPTION_COUNT (sizeof(k_dwell_options) / sizeof(k_dwell_options[0]))

static const int8_t k_thresh_options[] = {-90, -85, -82, -78, -72, -65};
static const char* k_thresh_labels[] = {"-90dB", "-85dB", "-82dB", "-78dB", "-72dB", "-65dB"};
#define THRESH_OPTION_COUNT (sizeof(k_thresh_options) / sizeof(k_thresh_options[0]))

static const char* k_scan_state_labels[] = {"Stopped", "Running", "Paused"};
static const char* k_auto_save_labels[] = {"OFF", "Static", "All"};
static const char* k_on_off_labels[] = {"OFF", "ON"};

#define SETTINGS_ROW_SCAN       0u
#define SETTINGS_ROW_DWELL      1u
#define SETTINGS_ROW_RAW_DETECT 2u
#define SETTINGS_ROW_RF_THRESH  3u
#define SETTINGS_ROW_BANDS_BASE 4u
#define SETTINGS_ROW_SOUND      (SETTINGS_ROW_BANDS_BASE + ScanTargetCount)
#define SETTINGS_ROW_REPEAT     (SETTINGS_ROW_SOUND + 1u)
#define SETTINGS_ROW_VIBRO      (SETTINGS_ROW_SOUND + 2u)
#define SETTINGS_ROW_SD_LOG     (SETTINGS_ROW_SOUND + 3u)
#define SETTINGS_ROW_AUTO_SAVE  (SETTINGS_ROW_SOUND + 4u)
#define SETTINGS_ROW_CLEAR      (SETTINGS_ROW_SOUND + 5u)

/**
 * NOTE: VariableItemList stores items in a growing dynamic array.
 * Pointers returned by variable_item_list_add() are invalidated when the array
 * grows (e.g. past 16 items). Therefore we NEVER cache VariableItem* pointers
 * across add calls; we configure each item immediately upon adding and rebuild
 * cleanly in settings_view_sync_state().
 */
struct SettingsView {
    VariableItemList* list;
    ScanState scan_state;
    BeaconSweepConfig config;

    SettingsViewCallbacks callbacks;
    void* cb_context;
};

static uint8_t dwell_to_index(uint16_t sec) {
    for(uint8_t i = 0; i < DWELL_OPTION_COUNT; i++) {
        if(k_dwell_options[i] == sec) return i;
    }
    return 1; /* 10s default */
}

static uint8_t thresh_to_index(int8_t dbm) {
    for(uint8_t i = 0; i < THRESH_OPTION_COUNT; i++) {
        if(k_thresh_options[i] == dbm) return i;
    }
    return 2; /* -82 dBm default */
}

static void settings_scan_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    if(idx > 2) idx = 0;
    instance->scan_state = (ScanState)idx;
    variable_item_set_current_value_text(item, k_scan_state_labels[idx]);
    if(instance->callbacks.on_scan_state_change) {
        instance->callbacks.on_scan_state_change(instance->scan_state, instance->cb_context);
    }
}

static void settings_dwell_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    if(idx >= DWELL_OPTION_COUNT) idx = 1;
    instance->config.dwell_time_sec = k_dwell_options[idx];
    variable_item_set_current_value_text(item, k_dwell_labels[idx]);
    if(instance->callbacks.on_config_change) {
        instance->callbacks.on_config_change(&instance->config, instance->cb_context);
    }
}

static void settings_raw_detect_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    bool enabled = (idx != 0);
    instance->config.raw_detect_enabled = enabled;
    variable_item_set_current_value_text(item, k_on_off_labels[enabled ? 1 : 0]);
    if(instance->callbacks.on_config_change) {
        instance->callbacks.on_config_change(&instance->config, instance->cb_context);
    }
}

static void settings_rf_thresh_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    if(idx >= THRESH_OPTION_COUNT) idx = 2;
    instance->config.subghz_raw_rssi_threshold = k_thresh_options[idx];
    variable_item_set_current_value_text(item, k_thresh_labels[idx]);
    if(instance->callbacks.on_config_change) {
        instance->callbacks.on_config_change(&instance->config, instance->cb_context);
    }
}

static void settings_band_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t row = variable_item_list_get_selected_item_index(instance->list);
    if(row < SETTINGS_ROW_BANDS_BASE) return;
    size_t band_idx = (size_t)(row - SETTINGS_ROW_BANDS_BASE);
    if(band_idx >= ScanTargetCount) return;

    uint8_t idx = variable_item_get_current_value_index(item);
    bool enabled = (idx != 0);
    instance->config.target_enabled[band_idx] = enabled;
    variable_item_set_current_value_text(item, k_on_off_labels[enabled ? 1 : 0]);
    if(instance->callbacks.on_config_change) {
        instance->callbacks.on_config_change(&instance->config, instance->cb_context);
    }
}

static void settings_sound_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    bool enabled = (idx != 0);
    instance->config.sound_enabled = enabled;
    variable_item_set_current_value_text(item, k_on_off_labels[enabled ? 1 : 0]);
    if(instance->callbacks.on_config_change) {
        instance->callbacks.on_config_change(&instance->config, instance->cb_context);
    }
}

static void settings_repeat_sound_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    bool enabled = (idx != 0);
    instance->config.repeat_sound_enabled = enabled;
    variable_item_set_current_value_text(item, k_on_off_labels[enabled ? 1 : 0]);
    if(instance->callbacks.on_config_change) {
        instance->callbacks.on_config_change(&instance->config, instance->cb_context);
    }
}

static void settings_vibro_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    bool enabled = (idx != 0);
    instance->config.vibro_enabled = enabled;
    variable_item_set_current_value_text(item, k_on_off_labels[enabled ? 1 : 0]);
    if(instance->callbacks.on_config_change) {
        instance->callbacks.on_config_change(&instance->config, instance->cb_context);
    }
}

static void settings_sd_log_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    bool enabled = (idx != 0);
    instance->config.sd_logging_enabled = enabled;
    variable_item_set_current_value_text(item, k_on_off_labels[enabled ? 1 : 0]);
    if(instance->callbacks.on_config_change) {
        instance->callbacks.on_config_change(&instance->config, instance->cb_context);
    }
}

static void settings_auto_save_changed(VariableItem* item) {
    SettingsView* instance = variable_item_get_context(item);
    uint8_t idx = variable_item_get_current_value_index(item);
    if(idx > AutoSaveAll) idx = AutoSaveOff;
    instance->config.auto_save_mode = (AutoSaveMode)idx;
    variable_item_set_current_value_text(item, k_auto_save_labels[idx]);
    if(instance->callbacks.on_config_change) {
        instance->callbacks.on_config_change(&instance->config, instance->cb_context);
    }
}

static void settings_view_populate(SettingsView* instance, uint8_t keep_selected) {
    variable_item_list_reset(instance->list);

    VariableItem* item =
        variable_item_list_add(instance->list, "Scan", 3, settings_scan_changed, instance);
    variable_item_set_current_value_index(item, (uint8_t)instance->scan_state);
    variable_item_set_current_value_text(item, k_scan_state_labels[instance->scan_state]);

    uint8_t d_idx = dwell_to_index(instance->config.dwell_time_sec);
    item = variable_item_list_add(
        instance->list, "Dwell Time", DWELL_OPTION_COUNT, settings_dwell_changed, instance);
    variable_item_set_current_value_index(item, d_idx);
    variable_item_set_current_value_text(item, k_dwell_labels[d_idx]);

    uint8_t raw_v = instance->config.raw_detect_enabled ? 1 : 0;
    item = variable_item_list_add(
        instance->list, "RAW Detect", 2, settings_raw_detect_changed, instance);
    variable_item_set_current_value_index(item, raw_v);
    variable_item_set_current_value_text(item, k_on_off_labels[raw_v]);

    uint8_t t_idx = thresh_to_index(instance->config.subghz_raw_rssi_threshold);
    item = variable_item_list_add(
        instance->list, "RF Thresh", THRESH_OPTION_COUNT, settings_rf_thresh_changed, instance);
    variable_item_set_current_value_index(item, t_idx);
    variable_item_set_current_value_text(item, k_thresh_labels[t_idx]);

    for(size_t i = 0; i < ScanTargetCount; i++) {
        uint8_t v = instance->config.target_enabled[i] ? 1 : 0;
        item = variable_item_list_add(
            instance->list,
            scan_target_short_name((ScanTargetId)i),
            2,
            settings_band_changed,
            instance);
        variable_item_set_current_value_index(item, v);
        variable_item_set_current_value_text(item, k_on_off_labels[v]);
    }

    uint8_t snd_v = instance->config.sound_enabled ? 1 : 0;
    item =
        variable_item_list_add(instance->list, "Sound Alerts", 2, settings_sound_changed, instance);
    variable_item_set_current_value_index(item, snd_v);
    variable_item_set_current_value_text(item, k_on_off_labels[snd_v]);

    uint8_t rep_v = instance->config.repeat_sound_enabled ? 1 : 0;
    item = variable_item_list_add(
        instance->list, "Repeat Beep", 2, settings_repeat_sound_changed, instance);
    variable_item_set_current_value_index(item, rep_v);
    variable_item_set_current_value_text(item, k_on_off_labels[rep_v]);

    uint8_t vib_v = instance->config.vibro_enabled ? 1 : 0;
    item = variable_item_list_add(instance->list, "Vibro", 2, settings_vibro_changed, instance);
    variable_item_set_current_value_index(item, vib_v);
    variable_item_set_current_value_text(item, k_on_off_labels[vib_v]);

    uint8_t log_v = instance->config.sd_logging_enabled ? 1 : 0;
    item =
        variable_item_list_add(instance->list, "SD Logging", 2, settings_sd_log_changed, instance);
    variable_item_set_current_value_index(item, log_v);
    variable_item_set_current_value_text(item, k_on_off_labels[log_v]);

    uint8_t auto_v = (uint8_t)instance->config.auto_save_mode;
    if(auto_v > AutoSaveAll) auto_v = AutoSaveOff;
    item = variable_item_list_add(
        instance->list, "Auto Save", 3, settings_auto_save_changed, instance);
    variable_item_set_current_value_index(item, auto_v);
    variable_item_set_current_value_text(item, k_auto_save_labels[auto_v]);

    item = variable_item_list_add(instance->list, "Clear List", 1, NULL, instance);
    variable_item_set_current_value_text(item, "[OK]");

    variable_item_list_set_selected_item(instance->list, keep_selected);
}

static void settings_enter_cb(void* context, uint32_t index) {
    SettingsView* instance = context;
    if(index == SETTINGS_ROW_CLEAR) {
        if(instance->callbacks.on_clear_list) {
            instance->callbacks.on_clear_list(instance->cb_context);
        }
    } else if(index == SETTINGS_ROW_SCAN) {
        ScanState next =
            (instance->scan_state == ScanStateRunning) ? ScanStatePaused : ScanStateRunning;
        instance->scan_state = next;
        settings_view_populate(instance, SETTINGS_ROW_SCAN);
        if(instance->callbacks.on_scan_state_change) {
            instance->callbacks.on_scan_state_change(next, instance->cb_context);
        }
    }
}

SettingsView* settings_view_alloc(const BeaconSweepConfig* initial_config) {
    SettingsView* instance = malloc(sizeof(SettingsView));
    furi_check(instance != NULL);
    memset(instance, 0, sizeof(SettingsView));

    if(initial_config) {
        instance->config = *initial_config;
    } else {
        beacon_config_set_defaults(&instance->config);
    }
    instance->scan_state = ScanStateRunning;

    instance->list = variable_item_list_alloc();
    variable_item_list_set_enter_callback(instance->list, settings_enter_cb, instance);

    settings_view_populate(instance, 0);
    return instance;
}

void settings_view_free(SettingsView* instance) {
    if(!instance) return;
    variable_item_list_free(instance->list);
    free(instance);
}

View* settings_view_get_view(SettingsView* instance) {
    return variable_item_list_get_view(instance->list);
}

void settings_view_set_callbacks(
    SettingsView* instance,
    const SettingsViewCallbacks* callbacks,
    void* context) {
    if(callbacks) {
        instance->callbacks = *callbacks;
    }
    instance->cb_context = context;
}

void settings_view_sync_state(
    SettingsView* instance,
    ScanState state,
    const BeaconSweepConfig* config) {
    if(!instance) return;
    uint8_t sel = variable_item_list_get_selected_item_index(instance->list);
    instance->scan_state = state;
    if(config) {
        instance->config = *config;
    }
    settings_view_populate(instance, sel);
}
