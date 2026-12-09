// FlipCop CSV session logger implementation.
#include "csvlog.h"
#include "flipcop_app_i.h"

#include <furi_hal_rtc.h>
#include <datetime/datetime.h>
#include <storage/storage.h>
#include <stdio.h>
#include <string.h>

bool csvlog_open(CsvLog* log) {
    memset(log, 0, sizeof(CsvLog));
    Storage* storage = furi_record_open(RECORD_STORAGE);
    storage_common_mkdir(storage, FLIPCOP_DIR);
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
    log->file = storage_file_alloc(storage);
    log->open = storage_file_open(log->file, log->path, FSAM_WRITE, FSOM_CREATE_ALWAYS);
    if(log->open) {
        const char* header =
            "utc_timestamp,epoch,type,mac,ssid,channel,rssi,brand,security,rule,watched\n";
        storage_file_write(log->file, header, strlen(header));
    }
    furi_record_close(RECORD_STORAGE);
    return log->open;
}

void csvlog_close(CsvLog* log) {
    if(!log->open) return;
    storage_file_close(log->file);
    storage_file_free(log->file);
    log->open = false;
}

void csvlog_row(CsvLog* log, const struct DeviceRec* rec, const char* rule_label) {
    if(!log->open || !rec) return;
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
        storage_file_write(log->file, line, (size_t)n);
        log->rows++;
    }
}
