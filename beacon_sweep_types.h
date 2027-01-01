#pragma once

#include <furi.h>
#include <datetime/datetime.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define BEACON_MAX_FINDINGS    48
#define BEACON_KEY_LEN         36
#define BEACON_MOD_LEN         8
#define BEACON_PROTO_LEN       24
#define BEACON_LABEL_LEN       24
#define BEACON_SUMMARY_LEN     64
#define BEACON_RAW_PAYLOAD_MAX 8
#define BEACON_SUB_DATA_MAX    384

#define BEACON_LOG_DIR         "/ext/apps_data/beacon_sweep"
#define BEACON_SUB_SAVE_DIR    "/ext/subghz"

typedef enum {
    ScanTargetSub315Am650 = 0,
    ScanTargetSub43342Am650,
    ScanTargetSub43392Am650,
    ScanTargetSub43392Am270,
    ScanTargetSub43392Fm238,
    ScanTargetSub43392Fm476,
    ScanTargetSub86835Am650,
    ScanTargetSub86835Fm238,
    ScanTargetSub86835Fm476,
    ScanTargetSub86880Fm238,
    ScanTargetSub91500Fm476,
    ScanTargetCount,
} ScanTargetId;

typedef enum {
    ScanStateStopped = 0,
    ScanStateRunning,
    ScanStatePaused,
} ScanState;

typedef enum {
    AutoSaveOff = 0,
    AutoSaveStatic,
    AutoSaveAll,
} AutoSaveMode;

typedef enum {
    SignalKindRaw = 0,
    SignalKindStatic,
    SignalKindDynamic,
    SignalKindSensor,
    SignalKindOther,
} SignalKind;

static inline const char* signal_kind_str(SignalKind kind) {
    switch(kind) {
    case SignalKindStatic:
        return "Static";
    case SignalKindDynamic:
        return "Dynamic";
    case SignalKindSensor:
        return "Sensor";
    case SignalKindRaw:
        return "RAW";
    default:
        return "Other";
    }
}

typedef struct {
    char key[BEACON_KEY_LEN];
    uint32_t frequency_hz;
    char modulation[BEACON_MOD_LEN];
    char protocol[BEACON_PROTO_LEN];
    char label[BEACON_LABEL_LEN];
    char payload_summary[BEACON_SUMMARY_LEN];
    uint8_t raw_payload[BEACON_RAW_PAYLOAD_MAX];
    uint8_t raw_payload_len;
    int8_t rssi_last;
    int8_t rssi_best;
    uint32_t hit_count;
    DateTime last_seen;
    SignalKind kind;
    /* Heap-allocated .sub text ONLY for decoded findings (NULL for RAW) */
    char* sub_data;
    bool sub_saved;
} BeaconFinding;

typedef struct {
    uint16_t dwell_time_sec;
    bool target_enabled[ScanTargetCount];
    bool sd_logging_enabled;
    AutoSaveMode auto_save_mode;
    bool sound_enabled;
    bool repeat_sound_enabled;
    bool vibro_enabled;
    bool raw_detect_enabled;
    int8_t subghz_raw_rssi_threshold;
} BeaconSweepConfig;

typedef struct {
    FuriMutex* mutex;
    BeaconFinding items[BEACON_MAX_FINDINGS];
    size_t count;
    uint32_t total_hits;
    uint32_t generation;
} BeaconStore;

static inline const char* scan_target_short_name(ScanTargetId id) {
    switch(id) {
    case ScanTargetSub315Am650:
        return "315.00 AM650";
    case ScanTargetSub43342Am650:
        return "433.42 AM650";
    case ScanTargetSub43392Am650:
        return "433.92 AM650";
    case ScanTargetSub43392Am270:
        return "433.92 AM270";
    case ScanTargetSub43392Fm238:
        return "433.92 FM238";
    case ScanTargetSub43392Fm476:
        return "433.92 FM476";
    case ScanTargetSub86835Am650:
        return "868.35 AM650";
    case ScanTargetSub86835Fm238:
        return "868.35 FM238";
    case ScanTargetSub86835Fm476:
        return "868.35 FM476";
    case ScanTargetSub86880Fm238:
        return "868.80 FM238";
    case ScanTargetSub91500Fm476:
        return "915.00 FM476";
    default:
        return "IDLE";
    }
}

static inline const char* frequency_band_tag(uint32_t frequency_hz) {
    if(frequency_hz < 380000000UL) return "315";
    if(frequency_hz < 700000000UL) return "433";
    if(frequency_hz < 900000000UL) return "868";
    return "915";
}

static inline void beacon_config_set_defaults(BeaconSweepConfig* cfg) {
    cfg->dwell_time_sec = 5;
    for(size_t i = 0; i < ScanTargetCount; i++) {
        cfg->target_enabled[i] = true;
    }
    /* Default to European ISM bands (433 / 868 MHz); 315 & 915 MHz can be enabled in Settings */
    cfg->target_enabled[ScanTargetSub315Am650] = false;
    cfg->target_enabled[ScanTargetSub91500Fm476] = false;

    cfg->sd_logging_enabled = true;
    cfg->auto_save_mode = AutoSaveStatic;
    cfg->sound_enabled = true;
    cfg->repeat_sound_enabled = true;
    cfg->vibro_enabled = true;
    cfg->raw_detect_enabled = false;
    cfg->subghz_raw_rssi_threshold = -82;
}

static inline char* beacon_dup_sub_data(const char* src) {
    if(!src || src[0] == '\0') return NULL;
    if(memmgr_get_free_heap() < 8192) return NULL;
    size_t len = strlen(src);
    if(len >= BEACON_SUB_DATA_MAX) len = BEACON_SUB_DATA_MAX - 1;
    char* copy = malloc(len + 1);
    if(!copy) return NULL;
    memcpy(copy, src, len);
    copy[len] = '\0';
    return copy;
}

static inline BeaconStore* beacon_store_alloc(void) {
    BeaconStore* store = malloc(sizeof(BeaconStore));
    furi_check(store != NULL);
    memset(store, 0, sizeof(BeaconStore));
    store->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    furi_check(store->mutex != NULL);
    return store;
}

static inline void beacon_store_clear(BeaconStore* store) {
    if(!store) return;
    furi_mutex_acquire(store->mutex, FuriWaitForever);
    for(size_t i = 0; i < store->count; i++) {
        if(store->items[i].sub_data) {
            free(store->items[i].sub_data);
            store->items[i].sub_data = NULL;
        }
    }
    store->count = 0;
    store->total_hits = 0;
    store->generation++;
    furi_mutex_release(store->mutex);
}

static inline void beacon_store_free(BeaconStore* store) {
    if(!store) return;
    beacon_store_clear(store);
    if(store->mutex) {
        furi_mutex_free(store->mutex);
    }
    free(store);
}

/**
 * Insert or update a deduplicated finding in RAM.
 * Copies incoming->sub_data (caller retains ownership of incoming->sub_data).
 */
static inline bool beacon_store_upsert(
    BeaconStore* store,
    const BeaconFinding* incoming,
    uint32_t* out_hit_count) {
    bool is_new = false;
    uint32_t hits = 1;

    furi_mutex_acquire(store->mutex, FuriWaitForever);

    int existing_idx = -1;
    for(size_t i = 0; i < store->count; i++) {
        if(strncmp(store->items[i].key, incoming->key, BEACON_KEY_LEN) == 0) {
            existing_idx = (int)i;
            break;
        }
    }

    if(existing_idx >= 0) {
        BeaconFinding* dst = &store->items[existing_idx];
        dst->hit_count++;
        dst->rssi_last = incoming->rssi_last;
        if(incoming->rssi_last > dst->rssi_best) {
            dst->rssi_best = incoming->rssi_last;
        }
        dst->last_seen = incoming->last_seen;
        if(incoming->payload_summary[0] != '\0') {
            strlcpy(dst->payload_summary, incoming->payload_summary, BEACON_SUMMARY_LEN);
        }
        if(incoming->raw_payload_len > 0) {
            uint8_t copy_len = incoming->raw_payload_len;
            if(copy_len > BEACON_RAW_PAYLOAD_MAX) copy_len = BEACON_RAW_PAYLOAD_MAX;
            memcpy(dst->raw_payload, incoming->raw_payload, copy_len);
            dst->raw_payload_len = copy_len;
        }
        if(incoming->sub_data && incoming->sub_data[0] != '\0') {
            char* dup = beacon_dup_sub_data(incoming->sub_data);
            if(dup) {
                if(dst->sub_data) free(dst->sub_data);
                dst->sub_data = dup;
            }
        }
        hits = dst->hit_count;
    } else {
        size_t insert_idx = store->count;
        if(store->count >= BEACON_MAX_FINDINGS) {
            if(store->items[0].sub_data) {
                free(store->items[0].sub_data);
                store->items[0].sub_data = NULL;
            }
            memmove(
                &store->items[0],
                &store->items[1],
                sizeof(BeaconFinding) * (BEACON_MAX_FINDINGS - 1));
            insert_idx = BEACON_MAX_FINDINGS - 1;
        } else {
            store->count++;
        }

        BeaconFinding* dst = &store->items[insert_idx];
        memcpy(dst, incoming, sizeof(BeaconFinding));
        dst->sub_data = beacon_dup_sub_data(incoming->sub_data);
        dst->sub_saved = incoming->sub_saved;
        dst->hit_count = 1;
        dst->rssi_best = incoming->rssi_last;
        is_new = true;
        hits = 1;
    }

    store->total_hits++;
    store->generation++;
    furi_mutex_release(store->mutex);

    if(out_hit_count) {
        *out_hit_count = hits;
    }
    return is_new;
}

static inline void beacon_store_mark_saved(BeaconStore* store, const char* key) {
    if(!store || !key) return;
    furi_mutex_acquire(store->mutex, FuriWaitForever);
    for(size_t i = 0; i < store->count; i++) {
        if(strncmp(store->items[i].key, key, BEACON_KEY_LEN) == 0) {
            store->items[i].sub_saved = true;
            break;
        }
    }
    furi_mutex_release(store->mutex);
}
