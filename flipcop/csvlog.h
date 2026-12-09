// FlipCop CSV session logger.
#pragma once

#include <furi.h>
#include <storage/storage.h>
#include <stdbool.h>

struct DeviceRec;

typedef struct {
    File* file;
    bool open;
    uint32_t rows;
    char path[80];
} CsvLog;

// Opens a new timestamped CSV file in FLIPCOP_DIR and writes the header.
bool csvlog_open(CsvLog* log);
void csvlog_close(CsvLog* log);
// Appends one row for a device record (no-op when not open).
void csvlog_row(CsvLog* log, const struct DeviceRec* rec, const char* rule_label);
