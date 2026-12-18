// FlipCop CSV session logger.
#pragma once

#include <furi.h>
#include <storage/storage.h>
#include <stdbool.h>

struct DeviceRec;

#define CSVLOG_BUF_SIZE 2048

// Rows are buffered in RAM and appended with a short open/write/close, so the log
// file is never held open: other readers (qFlipper, CLI, file browser) would
// otherwise block in storage_file_open until FlipCop exits, and a crash would
// lose the whole session (FAT only records the size on close).
typedef struct {
    Storage* storage;
    FuriMutex* mutex; // rows arrive from the Marauder worker and the BLE scanner
    bool open;
    uint32_t rows;
    uint32_t last_flush;
    size_t len;
    char buf[CSVLOG_BUF_SIZE];
    char path[80];
} CsvLog;

// Lifetime of the logger object (mutex); free only after every row producer stopped.
void csvlog_init(CsvLog* log);
void csvlog_free(CsvLog* log);
// Starts a new timestamped CSV file in FLIPCOP_DIR with the header.
bool csvlog_open(CsvLog* log);
// Flushes pending rows and stops logging (safe while producers run).
void csvlog_close(CsvLog* log);
// Buffers one row for a device record (no-op when not open).
void csvlog_row(CsvLog* log, const struct DeviceRec* rec, const char* rule_label);
// Call periodically: appends buffered rows once they are CSVLOG_FLUSH_MS old.
void csvlog_tick(CsvLog* log);
