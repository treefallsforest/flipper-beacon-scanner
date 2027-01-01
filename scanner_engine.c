#include "scanner_engine.h"

#include <furi.h>
#include <furi_hal.h>
#include <furi_hal_rtc.h>
#include <furi_hal_subghz.h>

#include <lib/subghz/devices/devices.h>
#include <lib/subghz/devices/cc1101_int/cc1101_int_interconnect.h>
#include <lib/subghz/environment.h>
#include <lib/subghz/receiver.h>
#include <lib/subghz/subghz_protocol_registry.h>
#include <lib/subghz/subghz_worker.h>
#include <lib/subghz/protocols/base.h>
#include <lib/flipper_format/flipper_format.h>
#include <lib/flipper_format/flipper_format_i.h>
#include <lib/toolbox/stream/stream.h>

#include <stdio.h>
#include <string.h>

#define TAG                     "ScannerEngine"
#define FINDING_QUEUE_DEPTH     8
#define SCANNER_THREAD_STACK_SZ 4096

typedef struct {
    uint32_t frequency_hz;
    FuriHalSubGhzPreset preset;
    const char* mod_name;
    const char* preset_name;
} SubGhzTargetSpec;

static const SubGhzTargetSpec k_subghz_specs[ScanTargetCount] = {
    [ScanTargetSub315Am650] =
        {315000000UL, FuriHalSubGhzPresetOok650Async, "AM650", "FuriHalSubGhzPresetOok650Async"},
    [ScanTargetSub43342Am650] =
        {433420000UL, FuriHalSubGhzPresetOok650Async, "AM650", "FuriHalSubGhzPresetOok650Async"},
    [ScanTargetSub43392Am650] =
        {433920000UL, FuriHalSubGhzPresetOok650Async, "AM650", "FuriHalSubGhzPresetOok650Async"},
    [ScanTargetSub43392Am270] =
        {433920000UL, FuriHalSubGhzPresetOok270Async, "AM270", "FuriHalSubGhzPresetOok270Async"},
    [ScanTargetSub43392Fm238] =
        {433920000UL,
         FuriHalSubGhzPreset2FSKDev238Async,
         "FM238",
         "FuriHalSubGhzPreset2FSKDev238Async"},
    [ScanTargetSub43392Fm476] =
        {433920000UL,
         FuriHalSubGhzPreset2FSKDev476Async,
         "FM476",
         "FuriHalSubGhzPreset2FSKDev476Async"},
    [ScanTargetSub86835Am650] =
        {868350000UL, FuriHalSubGhzPresetOok650Async, "AM650", "FuriHalSubGhzPresetOok650Async"},
    [ScanTargetSub86835Fm238] =
        {868350000UL,
         FuriHalSubGhzPreset2FSKDev238Async,
         "FM238",
         "FuriHalSubGhzPreset2FSKDev238Async"},
    [ScanTargetSub86835Fm476] =
        {868350000UL,
         FuriHalSubGhzPreset2FSKDev476Async,
         "FM476",
         "FuriHalSubGhzPreset2FSKDev476Async"},
    [ScanTargetSub86880Fm238] =
        {868800000UL,
         FuriHalSubGhzPreset2FSKDev238Async,
         "FM238",
         "FuriHalSubGhzPreset2FSKDev238Async"},
    [ScanTargetSub91500Fm476] =
        {915000000UL,
         FuriHalSubGhzPreset2FSKDev476Async,
         "FM476",
         "FuriHalSubGhzPreset2FSKDev476Async"},
};

struct ScannerEngine {
    BeaconStore* store;
    BeaconLogger* logger;
    BeaconNotifier* notifier;
    FuriMutex* mutex;
    FuriMessageQueue* finding_queue;
    FuriThread* thread;

    BeaconSweepConfig config;
    volatile ScanState desired_state;
    volatile bool exit_requested;

    ScannerStatus status;

    const SubGhzDevice* subghz_device;
    SubGhzEnvironment* subghz_env;
    SubGhzReceiver* subghz_receiver;
    SubGhzWorker* subghz_worker;
    volatile ScanTargetId active_subghz_target;
    volatile int8_t cached_subghz_rssi;
    volatile uint32_t last_subghz_decode_tick;
    bool subghz_rx_active;

    /* Heap-resident scratch buffer for SubGhzWorker callback (keeps worker stack tiny) */
    BeaconFinding cb_finding_scratch;
};

static void scanner_process_finding(ScannerEngine* engine, BeaconFinding* finding) {
    uint32_t hit_count = 1;
    bool is_new = beacon_store_upsert(engine->store, finding, &hit_count);
    finding->hit_count = hit_count;

    BeaconSweepConfig cfg;
    scanner_engine_get_config(engine, &cfg);

    if(engine->notifier) {
        beacon_notifier_alert_finding(
            engine->notifier,
            finding,
            is_new,
            cfg.sound_enabled,
            cfg.repeat_sound_enabled,
            cfg.vibro_enabled);
    }

    if(engine->logger && (is_new || (hit_count % 5 == 0))) {
        beacon_logger_log_finding(engine->logger, finding);
    }

    /* Auto-save newly discovered decoded findings according to AutoSaveMode */
    bool should_auto_save =
        (cfg.auto_save_mode == AutoSaveAll) ||
        (cfg.auto_save_mode == AutoSaveStatic && finding->kind == SignalKindStatic);
    if(engine->logger && should_auto_save && is_new && finding->sub_data &&
       finding->sub_data[0] != '\0') {
        if(beacon_logger_save_sub_file(engine->logger, finding, finding->sub_data, NULL, 0)) {
            beacon_store_mark_saved(engine->store, finding->key);
        }
    }
}

static void scanner_drain_queue(ScannerEngine* engine) {
    BeaconFinding queued;
    while(furi_message_queue_get(engine->finding_queue, &queued, 0) == FuriStatusOk) {
        scanner_process_finding(engine, &queued);
        if(queued.sub_data) {
            free(queued.sub_data);
            queued.sub_data = NULL;
        }
    }
}

/* ---------------- Sub-GHz Callbacks & Lifecycle ---------------- */

static void subghz_overrun_cb(void* context) {
    SubGhzReceiver* receiver = context;
    if(receiver) {
        subghz_receiver_reset(receiver);
    }
}

static void subghz_rx_decoded_cb(
    SubGhzReceiver* receiver,
    SubGhzProtocolDecoderBase* decoder_base,
    void* context) {
    UNUSED(receiver);
    ScannerEngine* engine = context;
    if(!engine || !decoder_base || !decoder_base->protocol) return;

    ScanTargetId tid = engine->active_subghz_target;
    if(tid >= ScanTargetCount) return;
    const SubGhzTargetSpec* spec = &k_subghz_specs[tid];

    const char* proto_name = decoder_base->protocol->name ? decoder_base->protocol->name : "Unknown";
    uint8_t hash = subghz_protocol_decoder_base_get_hash_data(decoder_base);

    FuriString* decoded_str = furi_string_alloc();
    if(!decoded_str) return;
    subghz_protocol_decoder_base_get_string(decoder_base, decoded_str);
    const char* raw_text = furi_string_get_cstr(decoded_str);

    BeaconFinding* finding = &engine->cb_finding_scratch;
    memset(finding, 0, sizeof(BeaconFinding));
    finding->frequency_hz = spec->frequency_hz;

    const SubGhzProtocol* proto = decoder_base->protocol;
    if(proto->type == SubGhzProtocolTypeStatic &&
       ((proto->flag & SubGhzProtocolFlag_Send) != 0) && proto->encoder != NULL) {
        finding->kind = SignalKindStatic;
    } else if(proto->type == SubGhzProtocolTypeDynamic) {
        finding->kind = SignalKindDynamic;
    } else if(proto->type == SubGhzProtocolWeatherStation) {
        finding->kind = SignalKindSensor;
    } else {
        finding->kind = SignalKindOther;
    }

    size_t j = 0;
    for(size_t i = 0; raw_text[i] != '\0' && (j + 1) < sizeof(finding->payload_summary); i++) {
        char c = raw_text[i];
        if(c == '\r') continue;
        if(c == '\n') {
            if(j > 0 && finding->payload_summary[j - 1] != ' ') {
                finding->payload_summary[j++] = ' ';
            }
        } else {
            finding->payload_summary[j++] = c;
        }
    }
    finding->payload_summary[j] = '\0';
    furi_string_free(decoded_str);

    /* Serialize exact native Flipper .sub payload for optional SD card saving */
    if(memmgr_get_free_heap() > 12288) {
        FlipperFormat* ff = flipper_format_string_alloc();
        if(ff) {
            SubGhzRadioPreset radio_preset = {
                .name = furi_string_alloc_set(spec->preset_name),
                .frequency = spec->frequency_hz,
                .data = NULL,
                .data_size = 0,
            };
            if(subghz_protocol_decoder_base_serialize(decoder_base, ff, &radio_preset) ==
               SubGhzProtocolStatusOk) {
                Stream* raw_stream = flipper_format_get_raw_stream(ff);
                stream_rewind(raw_stream);
                size_t total_sz = stream_size(raw_stream);
                if(total_sz > 0 && total_sz < BEACON_SUB_DATA_MAX) {
                    char* sub_buf = malloc(total_sz + 1);
                    if(sub_buf) {
                        size_t read_sz = stream_read(raw_stream, (uint8_t*)sub_buf, total_sz);
                        sub_buf[read_sz] = '\0';
                        if(read_sz > 0) {
                            finding->sub_data = sub_buf;
                        } else {
                            free(sub_buf);
                        }
                    }
                }
            }
            furi_string_free(radio_preset.name);
            flipper_format_free(ff);
        }
    }

    uint32_t mhz = spec->frequency_hz / 1000000UL;
    uint32_t khz = (spec->frequency_hz % 1000000UL) / 10000UL;
    snprintf(
        finding->key,
        sizeof(finding->key),
        "SUB:%lu.%02lu:%s:%s:%02X",
        (unsigned long)mhz,
        (unsigned long)khz,
        spec->mod_name,
        proto_name,
        hash);

    strlcpy(finding->modulation, spec->mod_name, sizeof(finding->modulation));
    strlcpy(finding->protocol, proto_name, sizeof(finding->protocol));
    strlcpy(finding->label, proto_name, sizeof(finding->label));

    finding->raw_payload[0] = hash;
    finding->raw_payload_len = 1;

    int8_t rssi = engine->cached_subghz_rssi;
    finding->rssi_last = rssi;
    finding->rssi_best = rssi;
    furi_hal_rtc_get_datetime(&finding->last_seen);

    engine->last_subghz_decode_tick = furi_get_tick();
    if(furi_message_queue_put(engine->finding_queue, finding, 0) != FuriStatusOk) {
        if(finding->sub_data) {
            free(finding->sub_data);
            finding->sub_data = NULL;
        }
    }
}

/**
 * Initialize Sub-GHz device, environment (with KeeLoq keystores & rainbow tables),
 * receiver, and worker ONCE for the scanner session to avoid repeated heap churn
 * and SD card I/O between bands. Gracefully tolerates missing SD card or assets.
 */
static void scanner_init_subghz_stack(ScannerEngine* engine) {
    subghz_devices_init();
    engine->subghz_device = subghz_devices_get_by_name(SUBGHZ_DEVICE_CC1101_INT_NAME);
    if(engine->subghz_device) {
        /* For cc1101_int, interconnect->begin is NULL (returns false); safe to call */
        subghz_devices_begin(engine->subghz_device);
    } else {
        FURI_LOG_E(TAG, "Internal CC1101 device not found");
        return;
    }

    engine->subghz_env = subghz_environment_alloc();
    subghz_environment_set_protocol_registry(engine->subghz_env, &subghz_protocol_registry);

    /* Load KeeLoq manufacturer keystores & rainbow tables only when ample heap is free */
    FURI_LOG_I(TAG, "Free heap before keystore: %u", (unsigned)memmgr_get_free_heap());
    if(memmgr_get_free_heap() > 36000) {
        if(!subghz_environment_load_keystore(engine->subghz_env, SUBGHZ_KEYSTORE_DIR_NAME)) {
            FURI_LOG_W(TAG, "Default KeeLoq keystore not loaded (SD missing or absent)");
        }
        subghz_environment_load_keystore(engine->subghz_env, SUBGHZ_KEYSTORE_DIR_USER_NAME);
    } else {
        FURI_LOG_W(TAG, "Skipping KeeLoq keystore due to low heap");
    }
    subghz_environment_set_came_atomo_rainbow_table_file_name(
        engine->subghz_env, SUBGHZ_CAME_ATOMO_DIR_NAME);
    subghz_environment_set_alutech_at_4n_rainbow_table_file_name(
        engine->subghz_env, SUBGHZ_ALUTECH_AT_4N_DIR_NAME);
    subghz_environment_set_nice_flor_s_rainbow_table_file_name(
        engine->subghz_env, SUBGHZ_NICE_FLOR_S_DIR_NAME);

    engine->subghz_receiver = subghz_receiver_alloc_init(engine->subghz_env);
    FURI_LOG_I(TAG, "Free heap after SubGhz init: %u", (unsigned)memmgr_get_free_heap());
    subghz_receiver_set_filter(engine->subghz_receiver, SubGhzProtocolFlag_Decodable);
    subghz_receiver_set_rx_callback(engine->subghz_receiver, subghz_rx_decoded_cb, engine);

    engine->subghz_worker = subghz_worker_alloc();
    subghz_worker_set_overrun_callback(engine->subghz_worker, subghz_overrun_cb);
    subghz_worker_set_pair_callback(
        engine->subghz_worker, (SubGhzWorkerPairCallback)subghz_receiver_decode);
    subghz_worker_set_context(engine->subghz_worker, engine->subghz_receiver);
}

static void scanner_stop_band_rx(ScannerEngine* engine) {
    if(!engine->subghz_rx_active) return;

    if(engine->subghz_device) {
        subghz_devices_stop_async_rx(engine->subghz_device);
    }
    if(engine->subghz_worker && subghz_worker_is_running(engine->subghz_worker)) {
        subghz_worker_stop(engine->subghz_worker);
    }
    if(engine->subghz_device) {
        subghz_devices_idle(engine->subghz_device);
        subghz_devices_sleep(engine->subghz_device);
    }
    if(engine->subghz_receiver) {
        subghz_receiver_reset(engine->subghz_receiver);
    }
    engine->subghz_rx_active = false;
}

static void scanner_deinit_subghz_stack(ScannerEngine* engine) {
    scanner_stop_band_rx(engine);

    if(engine->subghz_worker) {
        subghz_worker_free(engine->subghz_worker);
        engine->subghz_worker = NULL;
    }
    if(engine->subghz_receiver) {
        subghz_receiver_free(engine->subghz_receiver);
        engine->subghz_receiver = NULL;
    }
    if(engine->subghz_env) {
        subghz_environment_free(engine->subghz_env);
        engine->subghz_env = NULL;
    }
    if(engine->subghz_device) {
        subghz_devices_end(engine->subghz_device);
        engine->subghz_device = NULL;
    }
    subghz_devices_deinit();
}

static bool scanner_start_band_rx(ScannerEngine* engine, ScanTargetId target) {
    if(target >= ScanTargetCount || !engine->subghz_device || !engine->subghz_receiver ||
       !engine->subghz_worker) {
        return false;
    }
    const SubGhzTargetSpec* spec = &k_subghz_specs[target];

    scanner_stop_band_rx(engine);

    if(!subghz_devices_is_frequency_valid(engine->subghz_device, spec->frequency_hz)) {
        FURI_LOG_E(TAG, "Invalid SubGHz frequency: %lu", (unsigned long)spec->frequency_hz);
        return false;
    }

    subghz_devices_reset(engine->subghz_device);
    subghz_devices_load_preset(engine->subghz_device, spec->preset, NULL);
    subghz_devices_set_frequency(engine->subghz_device, spec->frequency_hz);
    subghz_devices_flush_rx(engine->subghz_device);
    subghz_receiver_reset(engine->subghz_receiver);

    engine->active_subghz_target = target;
    engine->cached_subghz_rssi = -100;
    engine->last_subghz_decode_tick = 0;

    subghz_worker_start(engine->subghz_worker);
    subghz_devices_start_async_rx(
        engine->subghz_device, subghz_worker_rx_callback, engine->subghz_worker);

    engine->subghz_rx_active = true;
    FURI_LOG_I(TAG, "SubGHz started: %lu Hz %s", (unsigned long)spec->frequency_hz, spec->mod_name);
    return true;
}

/* ---------------- Sweep Thread ---------------- */

static bool scanner_find_next_target(
    const BeaconSweepConfig* cfg,
    ScanTargetId current,
    ScanTargetId* out_next) {
    for(size_t step = 0; step < ScanTargetCount; step++) {
        ScanTargetId cand = (ScanTargetId)((current + step) % ScanTargetCount);
        if(cfg->target_enabled[cand]) {
            *out_next = cand;
            return true;
        }
    }
    return false;
}

static int32_t scanner_worker_thread(void* context) {
    ScannerEngine* engine = context;
    ScanTargetId next_search_start = ScanTargetSub43392Am650;

    scanner_init_subghz_stack(engine);

    while(!engine->exit_requested) {
        scanner_drain_queue(engine);

        if(engine->desired_state != ScanStateRunning) {
            scanner_stop_band_rx(engine);

            furi_mutex_acquire(engine->mutex, FuriWaitForever);
            engine->status.state = engine->desired_state;
            engine->status.dwell_remaining_sec = 0;
            furi_mutex_release(engine->mutex);

            if(engine->notifier) {
                beacon_notifier_set_scan_led(
                    engine->notifier, engine->desired_state, ScanTargetCount);
            }

            furi_delay_ms(50);
            continue;
        }

        BeaconSweepConfig cfg;
        scanner_engine_get_config(engine, &cfg);

        ScanTargetId target = ScanTargetSub43392Am650;
        if(!scanner_find_next_target(&cfg, next_search_start, &target)) {
            furi_mutex_acquire(engine->mutex, FuriWaitForever);
            engine->status.state = ScanStateRunning;
            engine->status.dwell_remaining_sec = 0;
            furi_mutex_release(engine->mutex);
            if(engine->notifier) {
                beacon_notifier_set_scan_led(engine->notifier, ScanStatePaused, ScanTargetCount);
            }
            furi_delay_ms(200);
            continue;
        }
        next_search_start = (ScanTargetId)((target + 1) % ScanTargetCount);

        uint32_t dwell_ms = (uint32_t)cfg.dwell_time_sec * 1000UL;
        if(dwell_ms < 1000UL) dwell_ms = 5000UL;

        furi_mutex_acquire(engine->mutex, FuriWaitForever);
        engine->status.state = ScanStateRunning;
        engine->status.current_target = target;
        engine->status.dwell_remaining_sec = cfg.dwell_time_sec;
        furi_mutex_release(engine->mutex);

        if(engine->notifier) {
            beacon_notifier_set_scan_led(engine->notifier, ScanStateRunning, target);
        }

        uint32_t start_tick = furi_get_tick();
        uint32_t last_raw_report_tick = 0;

        if(scanner_start_band_rx(engine, target)) {
            const SubGhzTargetSpec* spec = &k_subghz_specs[target];

            while(!engine->exit_requested && engine->desired_state == ScanStateRunning) {
                scanner_drain_queue(engine);

                uint32_t elapsed_ms = furi_get_tick() - start_tick;
                if(elapsed_ms >= dwell_ms) break;

                float rssi_f = subghz_devices_get_rssi(engine->subghz_device);
                int8_t rssi = (int8_t)rssi_f;
                engine->cached_subghz_rssi = rssi;

                uint16_t rem_sec = (uint16_t)((dwell_ms - elapsed_ms + 999UL) / 1000UL);
                furi_mutex_acquire(engine->mutex, FuriWaitForever);
                engine->status.dwell_remaining_sec = rem_sec;
                engine->status.live_rssi = rssi;
                furi_mutex_release(engine->mutex);

                BeaconSweepConfig live_cfg;
                scanner_engine_get_config(engine, &live_cfg);
                if(!live_cfg.target_enabled[target]) break;
                dwell_ms = (uint32_t)live_cfg.dwell_time_sec * 1000UL;

                /* Record RAW/Unknown carrier burst if enabled and RSSI exceeds threshold without protocol decode */
                uint32_t now_tick = furi_get_tick();
                if(live_cfg.raw_detect_enabled && rssi >= live_cfg.subghz_raw_rssi_threshold &&
                   (now_tick - engine->last_subghz_decode_tick) > 800UL &&
                   (now_tick - last_raw_report_tick) > 1200UL) {
                    last_raw_report_tick = now_tick;

                    DateTime dt;
                    furi_hal_rtc_get_datetime(&dt);

                    BeaconFinding raw_f;
                    memset(&raw_f, 0, sizeof(raw_f));
                    raw_f.frequency_hz = spec->frequency_hz;
                    raw_f.kind = SignalKindRaw;
                    uint32_t mhz = spec->frequency_hz / 1000000UL;
                    uint32_t khz = (spec->frequency_hz % 1000000UL) / 10000UL;
                    snprintf(
                        raw_f.key,
                        sizeof(raw_f.key),
                        "SUB:%lu.%02lu:%s:RAW",
                        (unsigned long)mhz,
                        (unsigned long)khz,
                        spec->mod_name);
                    strlcpy(raw_f.modulation, spec->mod_name, sizeof(raw_f.modulation));
                    strlcpy(raw_f.protocol, "RAW/Unknown", sizeof(raw_f.protocol));
                    snprintf(raw_f.label, sizeof(raw_f.label), "RAW %s", spec->mod_name);
                    snprintf(
                        raw_f.payload_summary,
                        sizeof(raw_f.payload_summary),
                        "Carrier/pulses > %d dBm (unrecognized protocol)",
                        (int)live_cfg.subghz_raw_rssi_threshold);
                    raw_f.rssi_last = rssi;
                    raw_f.rssi_best = rssi;
                    raw_f.last_seen = dt;

                    scanner_process_finding(engine, &raw_f);
                }

                furi_delay_ms(15);
            }

            scanner_stop_band_rx(engine);
            scanner_drain_queue(engine);
        } else {
            furi_delay_ms(200);
        }
    }

    scanner_drain_queue(engine);
    scanner_deinit_subghz_stack(engine);
    return 0;
}

/* ---------------- Public API ---------------- */

ScannerEngine* scanner_engine_alloc(
    BeaconStore* store,
    BeaconLogger* logger,
    BeaconNotifier* notifier,
    const BeaconSweepConfig* initial_config) {
    ScannerEngine* engine = malloc(sizeof(ScannerEngine));
    furi_check(engine != NULL);
    memset(engine, 0, sizeof(ScannerEngine));

    engine->store = store;
    engine->logger = logger;
    engine->notifier = notifier;
    engine->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    furi_check(engine->mutex != NULL);

    engine->finding_queue = furi_message_queue_alloc(FINDING_QUEUE_DEPTH, sizeof(BeaconFinding));
    furi_check(engine->finding_queue != NULL);

    if(initial_config) {
        engine->config = *initial_config;
    } else {
        beacon_config_set_defaults(&engine->config);
    }

    engine->desired_state = ScanStateStopped;
    engine->status.state = ScanStateStopped;
    engine->status.current_target = ScanTargetSub43392Am650;
    engine->status.live_rssi = -110;
    engine->cached_subghz_rssi = -110;

    engine->thread = furi_thread_alloc_ex(
        "BeaconSweepEng", SCANNER_THREAD_STACK_SZ, scanner_worker_thread, engine);
    furi_thread_start(engine->thread);
    return engine;
}

void scanner_engine_free(ScannerEngine* engine) {
    if(!engine) return;
    engine->desired_state = ScanStateStopped;
    engine->exit_requested = true;

    if(engine->thread) {
        furi_thread_join(engine->thread);
        furi_thread_free(engine->thread);
        engine->thread = NULL;
    }
    if(engine->finding_queue) {
        furi_message_queue_free(engine->finding_queue);
        engine->finding_queue = NULL;
    }
    if(engine->mutex) {
        furi_mutex_free(engine->mutex);
    }
    free(engine);
}

void scanner_engine_start(ScannerEngine* engine) {
    if(!engine) return;
    engine->desired_state = ScanStateRunning;
}

void scanner_engine_pause(ScannerEngine* engine) {
    if(!engine) return;
    if(engine->desired_state == ScanStateRunning) {
        engine->desired_state = ScanStatePaused;
    }
}

void scanner_engine_resume(ScannerEngine* engine) {
    if(!engine) return;
    if(engine->desired_state == ScanStatePaused) {
        engine->desired_state = ScanStateRunning;
    }
}

void scanner_engine_stop(ScannerEngine* engine) {
    if(!engine) return;
    engine->desired_state = ScanStateStopped;
}

void scanner_engine_set_config(ScannerEngine* engine, const BeaconSweepConfig* config) {
    if(!engine || !config) return;
    furi_mutex_acquire(engine->mutex, FuriWaitForever);
    engine->config = *config;
    furi_mutex_release(engine->mutex);
}

void scanner_engine_get_config(ScannerEngine* engine, BeaconSweepConfig* out_config) {
    if(!engine || !out_config) return;
    furi_mutex_acquire(engine->mutex, FuriWaitForever);
    *out_config = engine->config;
    furi_mutex_release(engine->mutex);
}

void scanner_engine_get_status(ScannerEngine* engine, ScannerStatus* out_status) {
    if(!engine || !out_status) return;
    furi_mutex_acquire(engine->mutex, FuriWaitForever);
    *out_status = engine->status;
    furi_mutex_release(engine->mutex);
}
