// FlipCop watch rules: built-in police/fleet/equipment signatures plus user rules.
#pragma once

#include <furi.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define RULES_MAX_USER 48
#define RULE_LABEL_MAX 20

// A matching rule entry. A rule matches by OUI prefix (on any known MAC),
// by SSID substring (case-insensitive, APs and BLE names), or both.
typedef struct {
    const char* label;
    const uint8_t* oui;      // NULL if ssid-only rule
    const char* ssid_sub;    // NULL if oui-only rule (stored lowercase)
} BuiltinRule;

typedef struct {
    bool used;
    bool has_oui;
    uint8_t oui[3];
    char ssid_sub[24];       // lowercase
    char label[RULE_LABEL_MAX];
} UserRule;

typedef struct Rules {
    // User watchlist / mute (exact match on MAC string or SSID)
    char watch[24][40];
    size_t watch_count;
    char mute[24][40];
    size_t mute_count;
    // User rules loaded from rules.txt
    UserRule user_rules[RULES_MAX_USER];
    size_t user_rule_count;
} Rules;

// Load watch/mute/rule files from FLIPCOP_DIR (missing files are fine)
void rules_load_files(Rules* rules);

// Persist watch/mute lists
void rules_save_watch(const Rules* rules);
void rules_save_mute(const Rules* rules);

// Watch/mute entry management. Entries are exact strings: MAC ("aa:bb:cc:dd:ee:ff") or SSID.
bool rules_watch_add(Rules* rules, const char* entry);
bool rules_watch_remove(Rules* rules, const char* entry);
bool rules_mute_add(Rules* rules, const char* entry);
bool rules_mute_remove(Rules* rules, const char* entry);
bool rules_is_watched(const Rules* rules, const char* entry);
bool rules_is_muted(const Rules* rules, const char* entry);

// Evaluate all rules against a device.
//   mac/mac_known: hardware MAC when available (OUI rules need it)
//   ssid: SSID or BLE name (may be NULL or empty)
// Writes the matching rule label into label_out and returns a rule id (>=1),
// or 0 when nothing matched.
uint8_t rules_match(
    const Rules* rules,
    const uint8_t* mac,
    bool mac_known,
    const char* ssid,
    char* label_out,
    size_t label_len);
