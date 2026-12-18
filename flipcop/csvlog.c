// FlipCop CSV session logger implementation.
#include "csvlog.h"
#include "flipcop_app_i.h"

#include <furi_hal_rtc.h>
#include <datetime/datetime.h>
#include <storage/storage.h>
#include <stdio.h>
#include <string.h>

#define CSVLOG_FLUSH_MS 3000

// Appends the buffer to the file. Caller holds log->mutex.
static void csvlog_flush_locked(CsvLog* log) {
    if(log->len == 0) return;
    File* file = storage_file_alloc(log->storage);
    if(storage_file_open(file, log->path, FSAM_WRITE, FSOM_OPEN_APPEND)) {
        storage_file_write(file, log->buf, log->len);
    }
    storage_file_close(file);
    storage_file_free(file);
    log->len = 0; // on failure (card removed) drop the rows rather than retry forever
    log->last_flush = furi_get_tick();
}

void csvlog_init(CsvLog* log) {
    memset(log, 0, sizeof(CsvLog));
    log->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
}

void csvlog_free(CsvLog* log) {
    csvlog_close(log);
    furi_mutex_free(log->mutex);
    log->mutex = NULL;
}

bool csvlog_open(CsvLog* log) {
    furi_mutex_acquire(log->mutex, FuriWaitForever);
    if(!log->open) {
        log->len = 0;
        log->rows = 0;
        log->storage = furi_record_open(RECORD_STORAGE);
        storage_common_mkdir(log->storage, FLIPCOP_DIR);
        DateTime dt;
        furi_hal_rtc_get_datetime(&dt);
        snprintf(
            log->path,
            sizeof(log->path),
            FLIPCOP_PATH("log_%04d%02d%02d_%02d%02d%02d.csv"),
            dt.year,
            dt.month,
            dt.day,
            dt.hour,
            dt.minute,
            dt.second);
        File* file = storage_file_alloc(log->storage);
        log->open = storage_file_open(file, log->path, FSAM_WRITE, FSOM_CREATE_ALWAYS);
        if(log->open) {
            const char* header =
                "utc_timestamp,epoch,type,mac,ssid,channel,rssi,brand,security,rule,watched\n";
            storage_file_write(file, header, strlen(header));
        }
        storage_file_close(file);
        storage_file_free(file);
        log->last_flush = furi_get_tick();
        if(!log->open) {
            furi_record_close(RECORD_STORAGE);
            log->storage = NULL;
        }
    }
    bool ok = log->open;
    furi_mutex_release(log->mutex);
    return ok;
}

void csvlog_close(CsvLog* log) {
    furi_mutex_acquire(log->mutex, FuriWaitForever);
    if(log->open) {
        csvlog_flush_locked(log);
        log->open = false;
        furi_record_close(RECORD_STORAGE);
        log->storage = NULL;
    }
    furi_mutex_release(log->mutex);
}

void csvlog_tick(CsvLog* log) {
    furi_mutex_acquire(log->mutex, FuriWaitForever);
    if(log->open && log->len > 0 && furi_get_tick() - log->last_flush >= CSVLOG_FLUSH_MS) {
        csvlog_flush_locked(log);
    }
    furi_mutex_release(log->mutex);
}

void csvlog_row(CsvLog* log, const struct DeviceRec* rec, const char* rule_label) {
    if(!rec) return;
    furi_mutex_acquire(log->mutex, FuriWaitForever);
    if(!log->open) {
        furi_mutex_release(log->mutex);
        return;
    }
    DateTime dt;
    furi_hal_rtc_get_datetime(&dt);
    uint32_t epoch = datetime_datetime_to_timestamp(&dt);
    char mac[18] = "-";
    if(rec->mac_known) {
        snprintf(
            mac,
            sizeof(mac),
            "%02x:%02x:%02x:%02x:%02x:%02x",
            rec->mac[0],
            rec->mac[1],
            rec->mac[2],
            rec->mac[3],
            rec->mac[4],
            rec->mac[5]);
    }
    const char* type = rec->type == DevTypeAP ? "AP" :
                       rec->type == DevTypeStation ? "STA" :
                                                     "BLE";
    // sanitize fields that may contain commas (SSIDs are arbitrary bytes)
    static char ssid_s[DEV_SSID_MAX], brand_s[DEV_BRAND_MAX], label_s[RULE_LABEL_MAX];
    strncpy(ssid_s, rec->ssid, sizeof(ssid_s) - 1);
    ssid_s[sizeof(ssid_s) - 1] = '\0';
    strncpy(brand_s, rec->brand, sizeof(brand_s) - 1);
    brand_s[sizeof(brand_s) - 1] = '\0';
    strncpy(label_s, rule_label ? rule_label : "-", sizeof(label_s) - 1);
    label_s[sizeof(label_s) - 1] = '\0';
    for(char* p = ssid_s; *p; p++)
        if(*p == ',' || *p == '\n' || *p == '\r') *p = ';';
    for(char* p = brand_s; *p; p++)
        if(*p == ',' || *p == '\n' || *p == '\r') *p = ';';
    for(char* p = label_s; *p; p++)
        if(*p == ',' || *p == '\n' || *p == '\r') *p = ';';
    char line[320];
    int n = snprintf(
        line,
        sizeof(line),
        "%04u-%02u-%02u %02u:%02u:%02u,%lu,%s,%s,%s,%u,%d,%s,%s,%s,%u\n",
        dt.year,
        dt.month,
        dt.day,
        dt.hour,
        dt.minute,
        dt.second,
        (unsigned long)epoch,
        type,
        mac,
        ssid_s,
        rec->channel,
        (int)rec->rssi,
        brand_s[0] ? brand_s : "-",
        rec->security[0] ? rec->security : "-",
        label_s,
        rec->watched ? 1u : 0u);
    if(n > 0) {
        if((size_t)n >= sizeof(line)) n = sizeof(line) - 1; // truncated by snprintf
        if(log->len + (size_t)n > sizeof(log->buf)) csvlog_flush_locked(log);
        memcpy(log->buf + log->len, line, (size_t)n);
        log->len += (size_t)n;
        log->rows++;
    }
    furi_mutex_release(log->mutex);
}
