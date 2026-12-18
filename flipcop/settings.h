// FlipCop settings persistence (simple key=value text file).
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    AlertOff = 0,
    AlertVibro,
    AlertSound,
    AlertVibroSound,
} AlertMode;

typedef struct {
    uint8_t scan_mode;   // ScanMode: 0 = AP only, 1 = AP+stations
    uint8_t alert_mode;  // AlertMode
    bool csv_log;
    bool enrich;         // fetch BSSID/brand via "info -a" (recent Marauder)
    bool ble_scan;       // BLE observation via the Flipper's own radio (full stack only)
    uint16_t cooldown_s; // alert cooldown per device
    bool phone_link;     // stream to the phone dashboard over BLE (custom GATT profile)
} Settings;

void settings_load(Settings* s);
void settings_save(const Settings* s);
void settings_defaults(Settings* s);
