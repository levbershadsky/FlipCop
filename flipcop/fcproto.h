// FlipCop phone link protocol v1: text lines over BLE.
// Pure C (no furi): host-tested in tests/fcproto.
//
// Flipper -> phone: H,1,<name>  S,<state>,<seen>,<hits>  A,<slot>,<text>  C
//                   D,<slot>,<A|S|B>,<mac>,<rssi>,<ch>,<rule_id>,<flags>,<ssid>,<label>,<brand>,<sec>
// Phone -> Flipper: W,<slot>  M,<slot>  SCAN,1|0  SYNC
// String fields percent-encode '%', ',', and bytes < 0x20.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FCP_VERSION  1
#define FCP_LINE_MAX 200 // longest line either side emits/accepts (without '\n')

// Percent-encode `in` into `out` (always NUL-terminated when out_len > 0).
// Truncates on a whole-escape boundary. Returns chars written (excluding NUL).
size_t fcp_escape(char* out, size_t out_len, const char* in);
// Decode %XX escapes (case-insensitive hex); malformed escapes are kept literally.
size_t fcp_unescape(char* out, size_t out_len, const char* in);

typedef struct {
    uint8_t slot;
    char type;          // 'A' access point, 'S' station, 'B' BLE
    const uint8_t* mac; // NULL = unknown
    int rssi;           // -128 = unknown
    uint8_t channel;    // 0 = unknown
    uint8_t rule_id;    // 0 = no rule hit
    bool watched;
    bool muted;
    const char* ssid;
    const char* label;
    const char* brand;
    const char* sec;
} FcpDevice;

// Line builders: write a full line (no '\n'). Return its length, or -1 if it didn't fit.
int fcp_line_device(char* out, size_t len, const FcpDevice* d);
int fcp_line_status(char* out, size_t len, const char* state, uint32_t seen, uint32_t hits);
int fcp_line_alert(char* out, size_t len, uint8_t slot, const char* text);
int fcp_line_hello(char* out, size_t len, const char* name);

typedef enum {
    FcpCmdNone = 0, // unknown or malformed: ignore
    FcpCmdWatch,    // arg = slot
    FcpCmdMute,     // arg = slot
    FcpCmdScan,     // arg = 1 start, 0 stop
    FcpCmdSync,
} FcpCmdKind;

typedef struct {
    FcpCmdKind kind;
    int arg;
} FcpCmd;

FcpCmd fcp_parse_command(const char* line);

// Reassembles a byte stream into lines. CR is dropped, empty lines are skipped,
// lines longer than the buffer are discarded whole.
typedef struct {
    char buf[FCP_LINE_MAX + 1];
    size_t len;
    bool overflow;
} FcpAssembler;

typedef void (*FcpLineCb)(void* ctx, const char* line);

void fcp_asm_init(FcpAssembler* a);
void fcp_asm_feed(FcpAssembler* a, const uint8_t* data, size_t n, FcpLineCb on_line, void* ctx);
