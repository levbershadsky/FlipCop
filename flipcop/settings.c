// FlipCop settings persistence implementation.
#include "settings.h"
#include "flipcop_app_i.h"

#include <storage/storage.h>
#include <stdio.h>
#include <string.h>

void settings_defaults(Settings* s) {
    s->scan_mode = ScanModeAPSta;
    s->alert_mode = AlertVibroSound;
    s->csv_log = true;
    s->enrich = true;
    s->ble_scan = true;
    s->cooldown_s = 60;
    s->phone_link = false;
}

void settings_load(Settings* s) {
    settings_defaults(s);
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    if(storage_file_open(file, FLIPCOP_PATH("settings.conf"), FSAM_READ, FSOM_OPEN_EXISTING)) {
        static char buf[512];
        size_t n = storage_file_read(file, buf, sizeof(buf) - 1);
        if((int)n > 0) {
            buf[n] = '\0';
            char* cursor = buf;
            while(cursor && *cursor) {
                char* line = cursor;
                char* nl = strchr(cursor, '\n');
                if(nl) {
                    *nl = '\0';
                    cursor = nl + 1;
                } else {
                    cursor = NULL;
                }
                char* eq = strchr(line, '=');
                if(!eq) continue;
                *eq = '\0';
                const char* key = line;
                const char* val = eq + 1;
                if(strcmp(key, "scan_mode") == 0) {
                    s->scan_mode = (uint8_t)atoi(val);
                } else if(strcmp(key, "alert_mode") == 0) {
                    s->alert_mode = (uint8_t)atoi(val);
                } else if(strcmp(key, "csv_log") == 0) {
                    s->csv_log = atoi(val) != 0;
                } else if(strcmp(key, "enrich") == 0) {
                    s->enrich = atoi(val) != 0;
                } else if(strcmp(key, "ble_scan") == 0) {
                    s->ble_scan = atoi(val) != 0;
                } else if(strcmp(key, "cooldown_s") == 0) {
                    s->cooldown_s = (uint16_t)atoi(val);
                } else if(strcmp(key, "phone_link") == 0) {
                    s->phone_link = atoi(val) != 0;
                }
            }
        }
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
}

void settings_save(const Settings* s) {
    Storage* storage = furi_record_open(RECORD_STORAGE);
    storage_common_mkdir(storage, FLIPCOP_DIR);
    File* file = storage_file_alloc(storage);
    if(storage_file_open(file, FLIPCOP_PATH("settings.conf"), FSAM_WRITE, FSOM_CREATE_ALWAYS)) {
        static char buf[256];
        int n = snprintf(
            buf,
            sizeof(buf),
            "scan_mode=%u\nalert_mode=%u\ncsv_log=%u\nenrich=%u\nble_scan=%u\ncooldown_s=%u\nphone_link=%u\n",
            s->scan_mode,
            s->alert_mode,
            s->csv_log ? 1 : 0,
            s->enrich ? 1 : 0,
            s->ble_scan ? 1 : 0,
            s->cooldown_s,
            s->phone_link ? 1 : 0);
        if(n > 0) storage_file_write(file, buf, (size_t)n);
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
}
