// FlipCop watch rules implementation.
#include "rules.h"
#include "flipcop_app_i.h"

#include <storage/storage.h>
#include <stdio.h>

// ---------------------------------------------------------------------------
// Built-in rules
//
// OUIs below are public IEEE registrations. Flock OUI list mirrors the
// community-maintained list used by ESP32 Marauder (WiFiScan.h), which is
// field-verified against Flock Safety ALPR cameras. The police vendor table
// (oui_police) covers body/in-car cameras (Axon, WatchGuard, Digital Ally,
// ICOP, PRO-VISION, Zepcam, Vievu, i-PRO, Safety Vision, IPT), gunshot
// detection (ShotSpotter), speed/red-light enforcement (Gatsometer, Redflex,
// Sensys, Idemia, Decatur), plate readers (Genetec, Adaptive Recognition,
// Ubicquia), police forensics/upfits (Cellebrite, Patrol Products) and more
// Motorola Solutions / Cradlepoint vehicle gear. Vendor OUIs:
//   Motorola Solutions Inc. (police/fire radios, vehicle routers)
//   CalAmp / Sierra Wireless / Cradlepoint / Digi (fleet LTE routers, telematics)
// ---------------------------------------------------------------------------

static const uint8_t oui_flock[] = {0x58, 0x8E, 0x81};
static const uint8_t oui_flock2[] = {0xCC, 0xCC, 0xCC};
static const uint8_t oui_flock3[] = {0xEC, 0x1B, 0xBD};
static const uint8_t oui_flock4[] = {0x90, 0x35, 0xEA};
static const uint8_t oui_flock5[] = {0x04, 0x0D, 0x84};
static const uint8_t oui_flock6[] = {0xF0, 0x82, 0xC0};
static const uint8_t oui_flock7[] = {0x1C, 0x34, 0xF1};
static const uint8_t oui_flock8[] = {0x38, 0x5B, 0x44};
static const uint8_t oui_flock9[] = {0x94, 0x34, 0x69};
static const uint8_t oui_flock10[] = {0xB4, 0xE3, 0xF9};
static const uint8_t oui_flock11[] = {0x70, 0xC9, 0x4E};
static const uint8_t oui_flock12[] = {0x3C, 0x91, 0x80};
static const uint8_t oui_flock13[] = {0xD8, 0xF3, 0xBC};
static const uint8_t oui_flock14[] = {0x80, 0x30, 0x49};
static const uint8_t oui_flock15[] = {0x14, 0x5A, 0xFC};
static const uint8_t oui_flock16[] = {0x74, 0x4C, 0xA1};
static const uint8_t oui_flock17[] = {0x08, 0x3A, 0x88};
static const uint8_t oui_flock18[] = {0x9C, 0x2F, 0x9D};
static const uint8_t oui_flock19[] = {0x94, 0x08, 0x53};
static const uint8_t oui_flock20[] = {0xE4, 0xAA, 0xEA};
static const uint8_t oui_flock21[] = {0xF4, 0x6A, 0xDD};
static const uint8_t oui_flock22[] = {0xF8, 0xA2, 0xD6};
static const uint8_t oui_flock23[] = {0xE0, 0x0A, 0xF6};
static const uint8_t oui_flock24[] = {0x00, 0xF4, 0x8D};
static const uint8_t oui_flock25[] = {0xD0, 0x39, 0x57};
static const uint8_t oui_flock26[] = {0xE8, 0xD0, 0xFC};
static const uint8_t oui_flock27[] = {0xB4, 0x1E, 0x52};

static const uint8_t oui_moto_sol1[] = {0x00, 0x04, 0x7D};
static const uint8_t oui_moto_sol2[] = {0x00, 0x18, 0x85};
static const uint8_t oui_moto_sol3[] = {0x00, 0x1F, 0x92};
static const uint8_t oui_calamp[] = {0x00, 0x0A, 0x99};
static const uint8_t oui_sierra1[] = {0x00, 0xA0, 0xD5};
static const uint8_t oui_sierra2[] = {0x28, 0xA3, 0x31};
static const uint8_t oui_sierra3[] = {0x50, 0x13, 0x9D};
static const uint8_t oui_sierra4[] = {0x64, 0xCE, 0x6E};
static const uint8_t oui_sierra5[] = {0x84, 0xDB, 0x2F};
static const uint8_t oui_sierra6[] = {0xCC, 0x93, 0x4A};
static const uint8_t oui_cradlepoint[] = {0x00, 0x30, 0x44};
static const uint8_t oui_digi[] = {0x00, 0x40, 0x9D};

// Police / surveillance vendor OUIs. Every entry is a 24-bit MA-L block with a
// single registrant, each verified against an IEEE registry snapshot (Wireshark
// manuf). Larger vendor blocks (MA-M/MA-S — e.g. Kustom Signals 58:E8:76:C,
// Applied Concepts/Stalker 1C:82:59:D, Fusus 7C:83:34:4) are deliberately
// excluded: their /24 prefix is shared with many unrelated companies, so
// truncating to 3 bytes would false-alert on ordinary gear. Vendor identities
// and field relevance cross-checked against public IEEE registrations and
// community signature research (all-cameras-are-beacons, flock-you,
// RFSentinel/OVERWATCH documentation).
static const uint8_t oui_police[][3] = {
    {0x00, 0x25, 0xDF}, // Axon Enterprise (body cams, TASER, holsters)
    {0xD8, 0x1F, 0x65}, // Axon equipment (field-attributed; IEEE: Private)
    {0x48, 0x46, 0x8D}, // Zepcam (dedicated body-worn cameras)
    {0xFC, 0x01, 0x9E}, // Vievu (body cams, now Axon)
    {0x00, 0x1C, 0x3F}, // International Police Technologies (in-car video)
    {0x00, 0x1D, 0x96}, // WatchGuard Video (in-car/body cams, Motorola)
    {0x00, 0x23, 0xBD}, // Digital Ally (in-car/body cams)
    {0x00, 0x1B, 0xBE}, // ICOP Digital (in-car video)
    {0x9C, 0x83, 0xBF}, // PRO-VISION (fleet/body cams)
    {0xD4, 0x2D, 0xC5}, // i-PRO (body/surveillance cams)
    {0x00, 0x22, 0xAF}, // Safety Vision (police/transit mobile video)
    {0xD4, 0x11, 0xD6}, // ShotSpotter / SoundThinking (gunshot sensors)
    {0x00, 0x18, 0x29}, // Gatsometer (speed/traffic enforcement)
    {0x00, 0x30, 0x7E}, // Redflex (red-light/speed cameras)
    {0x00, 0x22, 0x9F}, // Sensys Traffic (traffic enforcement)
    {0x00, 0x1D, 0x4D}, // Adaptive Recognition (ANPR/ALPR)
    {0x00, 0x24, 0xAE}, // Idemia Public Security (speed cameras)
    {0x94, 0x7B, 0xBE}, // Ubicquia (streetlight hubs feeding police ALPR)
    {0x00, 0x0A, 0xB1}, // Genetec (AutoVu ALPR)
    {0x00, 0xBF, 0x15}, // Genetec
    {0x0C, 0xBF, 0x15}, // Genetec
    {0x6C, 0x18, 0x11}, // Decatur Electronics (police speed radar)
    {0x38, 0x43, 0x69}, // Patrol Products Consortium (police vehicle upfits)
    {0x00, 0x16, 0x00}, // Cellebrite (phone forensics)
    {0x4C, 0xCC, 0x34}, // Motorola Solutions
    {0x10, 0x74, 0x6F}, // Motorola Solutions Malaysia
    {0x9C, 0x86, 0x2B}, // Motorola Solutions Malaysia
    {0xB8, 0xE2, 0x8C}, // Motorola Solutions Malaysia
    {0x00, 0xE0, 0x1C}, // Cradlepoint (vehicle routers)
};

static const BuiltinRule builtin_rules[] = {
    {"Flock ALPR", oui_flock, NULL},
    {"Flock ALPR", oui_flock2, NULL},
    {"Flock ALPR", oui_flock3, NULL},
    {"Flock ALPR", oui_flock4, NULL},
    {"Flock ALPR", oui_flock5, NULL},
    {"Flock ALPR", oui_flock6, NULL},
    {"Flock ALPR", oui_flock7, NULL},
    {"Flock ALPR", oui_flock8, NULL},
    {"Flock ALPR", oui_flock9, NULL},
    {"Flock ALPR", oui_flock10, NULL},
    {"Flock ALPR", oui_flock11, NULL},
    {"Flock ALPR", oui_flock12, NULL},
    {"Flock ALPR", oui_flock13, NULL},
    {"Flock ALPR", oui_flock14, NULL},
    {"Flock ALPR", oui_flock15, NULL},
    {"Flock ALPR", oui_flock16, NULL},
    {"Flock ALPR", oui_flock17, NULL},
    {"Flock ALPR", oui_flock18, NULL},
    {"Flock ALPR", oui_flock19, NULL},
    {"Flock ALPR", oui_flock20, NULL},
    {"Flock ALPR", oui_flock21, NULL},
    {"Flock ALPR", oui_flock22, NULL},
    {"Flock ALPR", oui_flock23, NULL},
    {"Flock ALPR", oui_flock24, NULL},
    {"Flock ALPR", oui_flock25, NULL},
    {"Flock ALPR", oui_flock26, NULL},
    {"Flock ALPR", oui_flock27, NULL},
    {"Motorola PS", oui_moto_sol1, NULL},
    {"Motorola PS", oui_moto_sol2, NULL},
    {"Motorola PS", oui_moto_sol3, NULL},
    {"CalAmp fleet", oui_calamp, NULL},
    {"Fleet LTE", oui_sierra1, NULL},
    {"Fleet LTE", oui_sierra2, NULL},
    {"Fleet LTE", oui_sierra3, NULL},
    {"Fleet LTE", oui_sierra4, NULL},
    {"Fleet LTE", oui_sierra5, NULL},
    {"Fleet LTE", oui_sierra6, NULL},
    {"Fleet router", oui_cradlepoint, NULL},
    {"Fleet router", oui_digi, NULL},
    // Police / surveillance vendor OUIs (IEEE-verified single-registrant blocks)
    {"Axon bodycam", oui_police[0], NULL},
    {"Axon (field)", oui_police[1], NULL},
    {"Zepcam bodycam", oui_police[2], NULL},
    {"Vievu bodycam", oui_police[3], NULL},
    {"IPT police video", oui_police[4], NULL},
    {"WatchGuard cam", oui_police[5], NULL},
    {"Digital Ally", oui_police[6], NULL},
    {"ICOP video", oui_police[7], NULL},
    {"Pro-Vision cam", oui_police[8], NULL},
    {"i-PRO cam", oui_police[9], NULL},
    {"Safety Vision", oui_police[10], NULL},
    {"ShotSpotter", oui_police[11], NULL},
    {"Gatsometer", oui_police[12], NULL},
    {"Redflex", oui_police[13], NULL},
    {"Sensys traffic", oui_police[14], NULL},
    {"Adaptive LPR", oui_police[15], NULL},
    {"Idemia PS", oui_police[16], NULL},
    {"Ubicquia ALPR", oui_police[17], NULL},
    {"Genetec", oui_police[18], NULL},
    {"Genetec", oui_police[19], NULL},
    {"Genetec", oui_police[20], NULL},
    {"Decatur radar", oui_police[21], NULL},
    {"Patrol Products", oui_police[22], NULL},
    {"Cellebrite", oui_police[23], NULL},
    {"Motorola PS", oui_police[24], NULL},
    {"Motorola PS", oui_police[25], NULL},
    {"Motorola PS", oui_police[26], NULL},
    {"Motorola PS", oui_police[27], NULL},
    {"Fleet router", oui_police[28], NULL},
    // SSID-name based clues (case-insensitive substrings)
    {"Flock ALPR", NULL, "flock"},
    {"Axon cam", NULL, "axon"},
    {"Axon cam", NULL, "ab2-"}, // Axon Body 2/3/4 pairing networks
    {"Axon cam", NULL, "ab3-"},
    {"Axon cam", NULL, "ab4-"},
    {"Flock battery", NULL, "fs ext battery"},
    {"Flock Penguin", NULL, "penguin"},
    {"Vigilant LPR", NULL, "vigilant"},
    {"Genetec LPR", NULL, "genetec"},
    {"FirstNet PS", NULL, "firstnet"},
    {"FirstNet PS", NULL, "band14"},
    {"Police?", NULL, "police"},
    {"Police?", NULL, "pd-"},
    {"Patrol?", NULL, "patrol"},
    {"Cruiser?", NULL, "cruiser"},
    {"Squad car", NULL, "squad"},
    {"ALPR?", NULL, "alpr"},
    {"LPR?", NULL, "lpr-"},
    {"Lightbar", NULL, "whelen"},
    {"Lightbar", NULL, "fedsig"},
};

#define BUILTIN_RULE_COUNT (sizeof(builtin_rules) / sizeof(builtin_rules[0]))

// ---------------------------------------------------------------------------
// Helpers

static void to_lower(char* dst, const char* src, size_t dst_len) {
    size_t i = 0;
    for(; src[i] != '\0' && i < dst_len - 1; i++) {
        dst[i] = (char)((src[i] >= 'A' && src[i] <= 'Z') ? (src[i] - 'A' + 'a') : src[i]);
    }
    dst[i] = '\0';
}

static bool str_ieq(const char* a, const char* b) {
    if(!a || !b) return false;
    char la[48], lb[48];
    to_lower(la, a, sizeof(la));
    to_lower(lb, b, sizeof(lb));
    return strcmp(la, lb) == 0;
}

static bool contains_ci(const char* haystack, const char* needle_lower) {
    if(!haystack || !needle_lower || needle_lower[0] == '\0') return false;
    char h[64];
    to_lower(h, haystack, sizeof(h));
    return strstr(h, needle_lower) != NULL;
}

// ---------------------------------------------------------------------------
// File I/O (simple line-based text files)

static bool read_lines_into(const char* path, char (*out)[40], size_t cap, size_t* count) {
    *count = 0;
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    bool ok = storage_file_open(file, path, FSAM_READ, FSOM_OPEN_EXISTING);
    if(ok) {
        char buf[1024];
        size_t left = 0;
        size_t n;
        while((n = storage_file_read(file, buf + left, sizeof(buf) - left)) > 0) {
            size_t total = left + n;
            size_t start = 0;
            for(size_t i = 0; i < total; i++) {
                if(buf[i] == '\n') {
                    size_t len = i - start;
                    if(len > 0 && buf[start] != '#' && *count < cap) {
                        if(len > 39) len = 39;
                        memcpy(out[*count], buf + start, len);
                        out[*count][len] = '\0';
                        // trim trailing \r and spaces
                        char* s = out[*count];
                        size_t l = strlen(s);
                        while(l > 0 && (s[l - 1] == '\r' || s[l - 1] == ' ')) s[--l] = '\0';
                        if(l > 0) (*count)++;
                    }
                    start = i + 1;
                }
            }
            left = total - start;
            if(left >= sizeof(buf) - 1) left = 0; // line too long, drop
            if(left > 0) memmove(buf, buf + start, left);
            if(*count >= cap) break;
        }
        // trailing line without newline
        if(left > 0 && *count < cap && buf[0] != '#') {
            size_t len = left > 39 ? 39 : left;
            memcpy(out[*count], buf, len);
            out[*count][len] = '\0';
            if(out[*count][0] != '\0') (*count)++;
        }
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
    return ok;
}

static bool write_lines_from(const char* path, const char (*arr)[40], size_t count) {
    Storage* storage = furi_record_open(RECORD_STORAGE);
    storage_common_mkdir(storage, FLIPCOP_DIR);
    File* file = storage_file_alloc(storage);
    bool ok = storage_file_open(file, path, FSAM_WRITE, FSOM_CREATE_ALWAYS);
    if(ok) {
        for(size_t i = 0; i < count; i++) {
            storage_file_write(file, arr[i], strlen(arr[i]));
            storage_file_write(file, "\n", 1);
        }
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
    return ok;
}

// ---------------------------------------------------------------------------
// Watch / mute management

static bool list_contains(const char (*arr)[40], size_t count, const char* entry) {
    for(size_t i = 0; i < count; i++) {
        if(str_ieq(arr[i], entry)) return true;
    }
    return false;
}

static bool list_remove(char (*arr)[40], size_t* count, const char* entry) {
    for(size_t i = 0; i < *count; i++) {
        if(str_ieq(arr[i], entry)) {
            for(size_t j = i + 1; j < *count; j++) {
                memcpy(arr[j - 1], arr[j], 40);
            }
            (*count)--;
            return true;
        }
    }
    return false;
}

bool rules_watch_add(Rules* rules, const char* entry) {
    if(rules->watch_count >= 24 || list_contains(rules->watch, rules->watch_count, entry))
        return false;
    strncpy(rules->watch[rules->watch_count], entry, 39);
    rules->watch[rules->watch_count][39] = '\0';
    rules->watch_count++;
    rules_save_watch(rules);
    return true;
}

bool rules_watch_remove(Rules* rules, const char* entry) {
    if(!list_remove(rules->watch, &rules->watch_count, entry)) return false;
    rules_save_watch(rules);
    return true;
}

bool rules_mute_add(Rules* rules, const char* entry) {
    if(rules->mute_count >= 24 || list_contains(rules->mute, rules->mute_count, entry))
        return false;
    strncpy(rules->mute[rules->mute_count], entry, 39);
    rules->mute[rules->mute_count][39] = '\0';
    rules->mute_count++;
    rules_save_mute(rules);
    return true;
}

bool rules_mute_remove(Rules* rules, const char* entry) {
    if(!list_remove(rules->mute, &rules->mute_count, entry)) return false;
    rules_save_mute(rules);
    return true;
}

bool rules_is_watched(const Rules* rules, const char* entry) {
    return list_contains(rules->watch, rules->watch_count, entry);
}

bool rules_is_muted(const Rules* rules, const char* entry) {
    return list_contains(rules->mute, rules->mute_count, entry);
}

// ---------------------------------------------------------------------------
// Rule evaluation

static bool match_user_rule(const UserRule* r, const uint8_t* mac, bool mac_known, const char* ssid) {
    if(r->has_oui && mac_known && memcmp(mac, r->oui, 3) == 0) return true;
    if(r->ssid_sub[0] != '\0' && contains_ci(ssid, r->ssid_sub)) return true;
    return false;
}

uint8_t rules_match(
    const Rules* rules,
    const uint8_t* mac,
    bool mac_known,
    const char* ssid,
    char* label_out,
    size_t label_len) {
    // User rules first (higher priority)
    for(size_t i = 0; i < rules->user_rule_count; i++) {
        const UserRule* r = &rules->user_rules[i];
        if(!r->used) continue;
        if(match_user_rule(r, mac, mac_known, ssid)) {
            strncpy(label_out, r->label, label_len - 1);
            label_out[label_len - 1] = '\0';
            return (uint8_t)(100 + i); // user rule ids start at 100
        }
    }
    // Built-in rules
    for(size_t i = 0; i < BUILTIN_RULE_COUNT; i++) {
        const BuiltinRule* r = &builtin_rules[i];
        bool hit = false;
        if(r->oui && mac_known && memcmp(mac, r->oui, 3) == 0) hit = true;
        if(!hit && r->ssid_sub && contains_ci(ssid, r->ssid_sub)) hit = true;
        if(hit) {
            strncpy(label_out, r->label, label_len - 1);
            label_out[label_len - 1] = '\0';
            return (uint8_t)(i + 1);
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// rules.txt format (user rules):
//   OUI:aa:bb:cc=My label
//   SSID:substring=My label
// Lines starting with # are ignored.

static void rules_load_user(Rules* rules) {
    rules->user_rule_count = 0;
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    if(storage_file_open(file, FLIPCOP_PATH("rules.txt"), FSAM_READ, FSOM_OPEN_EXISTING)) {
        static char buf[4096];
        size_t n = storage_file_read(file, buf, sizeof(buf) - 1);
        if((int)n > 0) {
            buf[n] = '\0';
            char* cursor = buf;
            while(cursor && *cursor && rules->user_rule_count < RULES_MAX_USER) {
                char* line = cursor;
                char* nl = strchr(cursor, '\n');
                if(nl) {
                    *nl = '\0';
                    cursor = nl + 1;
                } else {
                    cursor = NULL;
                }
                char* s = line;
                while(*s == ' ' || *s == '\r') s++;
                if(*s == '\0' || *s == '#') continue;
                UserRule* r = &rules->user_rules[rules->user_rule_count];
                memset(r, 0, sizeof(UserRule));
                if(strncmp(s, "OUI:", 4) == 0) {
                    unsigned int o0, o1, o2;
                    if(sscanf(s + 4, "%2x:%2x:%2x", &o0, &o1, &o2) != 3) continue;
                    r->has_oui = true;
                    r->oui[0] = (uint8_t)o0;
                    r->oui[1] = (uint8_t)o1;
                    r->oui[2] = (uint8_t)o2;
                    s += 4 + 8; // "OUI:" + "aa:bb:cc"
                } else if(strncmp(s, "SSID:", 5) == 0) {
                    s += 5;
                } else {
                    continue;
                }
                char* eq = strchr(s, '=');
                if(eq) {
                    size_t lab_len = strlen(eq + 1);
                    if(lab_len >= RULE_LABEL_MAX) lab_len = RULE_LABEL_MAX - 1;
                    strncpy(r->label, eq + 1, lab_len);
                    r->label[lab_len] = '\0';
                    *eq = '\0';
                } else {
                    strncpy(r->label, "Custom", RULE_LABEL_MAX - 1);
                }
                if(!r->has_oui) {
                    to_lower(r->ssid_sub, s, sizeof(r->ssid_sub));
                }
                r->used = true;
                rules->user_rule_count++;
            }
        }
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
}

void rules_load_files(Rules* rules) {
    read_lines_into(FLIPCOP_PATH("watch.txt"), rules->watch, 24, &rules->watch_count);
    read_lines_into(FLIPCOP_PATH("mute.txt"), rules->mute, 24, &rules->mute_count);
    rules_load_user(rules);
}

void rules_save_watch(const Rules* rules) {
    write_lines_from(FLIPCOP_PATH("watch.txt"), rules->watch, rules->watch_count);
}

void rules_save_mute(const Rules* rules) {
    write_lines_from(FLIPCOP_PATH("mute.txt"), rules->mute, rules->mute_count);
}
