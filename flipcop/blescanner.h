// FlipCop BLE scanner: uses the Flipper's own radio (STM32WB55) to observe BLE
// advertisements. Only available when built against firmware with the BLE full
// stack + scanning API (Unleashed family): FCP_BLE_SCAN=1.
//
// On stock/official firmware the radio stack is "light" (peripheral-only) and
// cannot scan, so this module compiles to no-op stubs.
#pragma once

#include <furi.h>
#include <stdbool.h>
#include <stdint.h>

#include "devices.h"
#include "marauder.h"

typedef struct BleScanner BleScanner;

// Start/stop scanning. db/rules/db_mutex must outlive the scanner.
// device_cb is invoked from the scanner's worker thread like Marauder's.
BleScanner* blescanner_start(
    DevDB* db,
    const struct Rules* rules,
    FuriMutex* db_mutex,
    MarauderDeviceCb device_cb,
    void* cb_ctx);
void blescanner_stop(BleScanner* bs);

// True when the running radio stack supports scanning (full stack)
bool blescanner_supported(void);
