#include "logger.h"
#include <furi.h>
#include <furi_hal_rtc.h>
#include <storage/storage.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

#define TAG                     "BeaconLogger"
#define LOGGER_RETRY_BACKOFF_MS 5000UL

struct BeaconLogger {
    FuriMutex* mutex;
    Storage* storage;
    File* file;
    bool enabled;
    bool is_open;
    uint32_t last_fail_tick;
    char current_path[96];
    char line_buf[320];
    char payload_buf[BEACON_SUMMARY_LEN];
    char sub_filename_buf[64];
    char sub_full_path_buf[112];
};

static const char* k_csv_header =
    "timestamp,frequency_mhz,modulation,protocol,label,rssi,hit_count,payload_info\n";

static void sanitize_csv_field(const char* src, char* dst, size_t dst_size) {
    if(!dst || dst_size == 0) return;
    if(!src) {
        dst[0] = '\0';
        return;
    }
    size_t j = 0;
    for(size_t i = 0; src[i] != '\0' && (j + 1) < dst_size; i++) {
        char c = src[i];
        if(c == ',' || c == '\r' || c == '\n' || c == '"') {
            dst[j++] = ' ';
        } else {
            dst[j++] = c;
        }
    }
    dst[j] = '\0';
}

static void beacon_logger_close_unlocked(BeaconLogger* logger) {
    if(logger->is_open) {
        if(storage_file_is_open(logger->file)) {
            storage_file_sync(logger->file);
            storage_file_close(logger->file);
        }
        logger->is_open = false;
        FURI_LOG_I(TAG, "Closed CSV log: %s", logger->current_path);
    }
}

static bool beacon_logger_open_unlocked(BeaconLogger* logger) {
    if(logger->is_open) return true;

    uint32_t now = furi_get_tick();
    if(logger->last_fail_tick != 0 && (now - logger->last_fail_tick) < LOGGER_RETRY_BACKOFF_MS) {
        return false;
    }

    if(storage_sd_status(logger->storage) != FSE_OK) {
        logger->last_fail_tick = now;
        FURI_LOG_W(TAG, "SD card not ready, deferring CSV logging");
        return false;
    }

    storage_simply_mkdir(logger->storage, "/ext/apps_data");
    storage_simply_mkdir(logger->storage, BEACON_LOG_DIR);

    DateTime dt;
    furi_hal_rtc_get_datetime(&dt);

    snprintf(
        logger->current_path,
        sizeof(logger->current_path),
        "%s/log_%04u%02u%02u_%02u%02u%02u.csv",
        BEACON_LOG_DIR,
        (unsigned)dt.year,
        (unsigned)dt.month,
        (unsigned)dt.day,
        (unsigned)dt.hour,
        (unsigned)dt.minute,
        (unsigned)dt.second);

    if(!storage_file_open(logger->file, logger->current_path, FSAM_WRITE, FSOM_CREATE_ALWAYS)) {
        FURI_LOG_E(TAG, "Failed to open log file: %s", logger->current_path);
        storage_file_close(logger->file);
        logger->last_fail_tick = now;
        return false;
    }

    size_t header_len = strlen(k_csv_header);
    size_t written = storage_file_write(logger->file, k_csv_header, header_len);
    bool synced = storage_file_sync(logger->file);

    if(written != header_len || !synced) {
        FURI_LOG_E(TAG, "Failed to write CSV header");
        storage_file_close(logger->file);
        logger->last_fail_tick = now;
        return false;
    }

    logger->is_open = true;
    logger->last_fail_tick = 0;
    FURI_LOG_I(TAG, "Opened CSV log: %s", logger->current_path);
    return true;
}

BeaconLogger* beacon_logger_alloc(void) {
    BeaconLogger* logger = malloc(sizeof(BeaconLogger));
    furi_check(logger != NULL);
    memset(logger, 0, sizeof(BeaconLogger));

    logger->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    furi_check(logger->mutex != NULL);

    logger->storage = furi_record_open(RECORD_STORAGE);
    logger->file = storage_file_alloc(logger->storage);
    logger->enabled = false;
    logger->is_open = false;
    return logger;
}

void beacon_logger_free(BeaconLogger* logger) {
    if(!logger) return;
    beacon_logger_close(logger);
    storage_file_free(logger->file);
    furi_record_close(RECORD_STORAGE);
    furi_mutex_free(logger->mutex);
    free(logger);
}

bool beacon_logger_set_enabled(BeaconLogger* logger, bool enabled) {
    if(!logger) return false;
    bool ok = true;

    furi_mutex_acquire(logger->mutex, FuriWaitForever);
    logger->enabled = enabled;
    logger->last_fail_tick = 0;
    if(enabled) {
        ok = beacon_logger_open_unlocked(logger);
    } else {
        beacon_logger_close_unlocked(logger);
    }
    furi_mutex_release(logger->mutex);
    return ok;
}

bool beacon_logger_is_active(BeaconLogger* logger) {
    if(!logger) return false;
    furi_mutex_acquire(logger->mutex, FuriWaitForever);
    bool active = logger->enabled && logger->is_open;
    furi_mutex_release(logger->mutex);
    return active;
}

bool beacon_logger_log_finding(BeaconLogger* logger, const BeaconFinding* finding) {
    if(!logger || !finding) return false;

    furi_mutex_acquire(logger->mutex, FuriWaitForever);
    if(!logger->enabled) {
        furi_mutex_release(logger->mutex);
        return false;
    }

    if(!logger->is_open) {
        if(!beacon_logger_open_unlocked(logger)) {
            furi_mutex_release(logger->mutex);
            return false;
        }
    }

    char ts_str[32];
    snprintf(
        ts_str,
        sizeof(ts_str),
        "%04u-%02u-%02u %02u:%02u:%02u",
        (unsigned)finding->last_seen.year,
        (unsigned)finding->last_seen.month,
        (unsigned)finding->last_seen.day,
        (unsigned)finding->last_seen.hour,
        (unsigned)finding->last_seen.minute,
        (unsigned)finding->last_seen.second);

    char freq_str[16];
    uint32_t mhz = finding->frequency_hz / 1000000UL;
    uint32_t khz_rem = (finding->frequency_hz % 1000000UL) / 10000UL;
    snprintf(freq_str, sizeof(freq_str), "%lu.%02lu", (unsigned long)mhz, (unsigned long)khz_rem);

    char mod_clean[BEACON_MOD_LEN];
    char proto_clean[BEACON_PROTO_LEN];
    char label_clean[BEACON_LABEL_LEN];
    sanitize_csv_field(finding->modulation, mod_clean, sizeof(mod_clean));
    sanitize_csv_field(finding->protocol, proto_clean, sizeof(proto_clean));
    sanitize_csv_field(finding->label, label_clean, sizeof(label_clean));
    sanitize_csv_field(finding->payload_summary, logger->payload_buf, sizeof(logger->payload_buf));

    int len = snprintf(
        logger->line_buf,
        sizeof(logger->line_buf),
        "%s,%s,%s,%s,%s,%d,%lu,%s\n",
        ts_str,
        freq_str,
        mod_clean,
        proto_clean,
        label_clean,
        (int)finding->rssi_last,
        (unsigned long)finding->hit_count,
        logger->payload_buf);

    bool ok = false;
    if(len > 0) {
        size_t to_write = (size_t)len;
        if(to_write >= sizeof(logger->line_buf)) to_write = sizeof(logger->line_buf) - 1;
        size_t written = storage_file_write(logger->file, logger->line_buf, to_write);
        bool synced = storage_file_sync(logger->file);
        ok = (written == to_write) && synced;

        if(!ok) {
            FURI_LOG_W(TAG, "SD write failed, closing file and backing off");
            if(storage_file_is_open(logger->file)) {
                storage_file_close(logger->file);
            }
            logger->is_open = false;
            logger->last_fail_tick = furi_get_tick();
        }
    }

    furi_mutex_release(logger->mutex);
    return ok;
}

void beacon_logger_close(BeaconLogger* logger) {
    if(!logger) return;
    furi_mutex_acquire(logger->mutex, FuriWaitForever);
    beacon_logger_close_unlocked(logger);
    furi_mutex_release(logger->mutex);
}

bool beacon_logger_save_sub_file(
    BeaconLogger* logger,
    const BeaconFinding* finding,
    const char* sub_data,
    char* out_name,
    size_t out_name_size) {
    if(!logger || !finding || !sub_data || sub_data[0] == '\0') {
        return false;
    }

    furi_mutex_acquire(logger->mutex, FuriWaitForever);

    if(storage_sd_status(logger->storage) != FSE_OK) {
        furi_mutex_release(logger->mutex);
        return false;
    }

    storage_simply_mkdir(logger->storage, BEACON_SUB_SAVE_DIR);

    /* Build safe filename: sweep_<Protocol>_<YYYYMMDD>_<HHMMSS>.sub */
    char clean_proto[16];
    size_t j = 0;
    for(size_t i = 0; finding->protocol[i] != '\0' && (j + 1) < sizeof(clean_proto); i++) {
        unsigned char c = (unsigned char)finding->protocol[i];
        if(isalnum(c)) {
            clean_proto[j++] = (char)c;
        } else if(c == ' ' || c == '-' || c == '_') {
            clean_proto[j++] = '_';
        }
    }
    if(j == 0) {
        strlcpy(clean_proto, "Signal", sizeof(clean_proto));
    } else {
        clean_proto[j] = '\0';
    }

    DateTime dt;
    furi_hal_rtc_get_datetime(&dt);

    snprintf(
        logger->sub_filename_buf,
        sizeof(logger->sub_filename_buf),
        "sweep_%s_%04u%02u%02u_%02u%02u%02u.sub",
        clean_proto,
        (unsigned)dt.year,
        (unsigned)dt.month,
        (unsigned)dt.day,
        (unsigned)dt.hour,
        (unsigned)dt.minute,
        (unsigned)dt.second);

    snprintf(
        logger->sub_full_path_buf,
        sizeof(logger->sub_full_path_buf),
        "%s/%s",
        BEACON_SUB_SAVE_DIR,
        logger->sub_filename_buf);

    /* Avoid overwriting if two distinct signals decode within the same second */
    for(unsigned suffix = 1;
        suffix <= 9 && storage_file_exists(logger->storage, logger->sub_full_path_buf);
        suffix++) {
        snprintf(
            logger->sub_filename_buf,
            sizeof(logger->sub_filename_buf),
            "sweep_%s_%04u%02u%02u_%02u%02u%02u_%u.sub",
            clean_proto,
            (unsigned)dt.year,
            (unsigned)dt.month,
            (unsigned)dt.day,
            (unsigned)dt.hour,
            (unsigned)dt.minute,
            (unsigned)dt.second,
            suffix);
        snprintf(
            logger->sub_full_path_buf,
            sizeof(logger->sub_full_path_buf),
            "%s/%s",
            BEACON_SUB_SAVE_DIR,
            logger->sub_filename_buf);
    }

    File* sub_file = storage_file_alloc(logger->storage);
    bool ok = false;
    if(sub_file) {
        if(storage_file_open(
               sub_file, logger->sub_full_path_buf, FSAM_WRITE, FSOM_CREATE_ALWAYS)) {
            size_t data_len = strlen(sub_data);
            size_t written = storage_file_write(sub_file, sub_data, data_len);
            bool synced = storage_file_sync(sub_file);
            ok = (written == data_len) && synced;
        }
        storage_file_close(sub_file);
        storage_file_free(sub_file);
    }

    if(ok) {
        FURI_LOG_I(TAG, "Saved .sub file: %s", logger->sub_full_path_buf);
        if(out_name && out_name_size > 0) {
            strlcpy(out_name, logger->sub_filename_buf, out_name_size);
        }
    } else {
        FURI_LOG_E(TAG, "Failed to save .sub file: %s", logger->sub_full_path_buf);
    }

    furi_mutex_release(logger->mutex);
    return ok;
}
