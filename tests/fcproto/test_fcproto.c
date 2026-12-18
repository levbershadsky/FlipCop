// Host unit tests for the phone link protocol (flipcop/fcproto.c).
#include "fcproto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if(!(cond)) {                                                   \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                 \
        }                                                               \
    } while(0)

#define CHECK_STR(a, b)                                                             \
    do {                                                                            \
        const char* _a = (a);                                                       \
        const char* _b = (b);                                                       \
        if(strcmp(_a, _b) != 0) {                                                   \
            fprintf(stderr, "%s:%d: got \"%s\" want \"%s\"\n", __FILE__, __LINE__, _a, _b); \
            failures++;                                                             \
        }                                                                           \
    } while(0)

static void test_escape(void) {
    char out[64], back[64];
    fcp_escape(out, sizeof(out), "a,b%c\nd");
    CHECK_STR(out, "a%2Cb%25c%0Ad");
    fcp_unescape(back, sizeof(back), out);
    CHECK_STR(back, "a,b%c\nd");

    fcp_escape(out, sizeof(out), "tab\there\r");
    CHECK_STR(out, "tab%09here%0D");

    // UTF-8 passes through untouched
    fcp_escape(out, sizeof(out), "Caf\xc3\xa9 5G");
    CHECK_STR(out, "Caf\xc3\xa9 5G");

    // Truncation never splits an escape: "ab" + "%2C" needs 6 bytes incl NUL
    size_t n = fcp_escape(out, 5, "ab,c");
    CHECK_STR(out, "ab");
    CHECK(n == 2);

    // Malformed escapes decode literally
    fcp_unescape(back, sizeof(back), "50%ZZ%2");
    CHECK_STR(back, "50%ZZ%2");
    fcp_unescape(back, sizeof(back), "%2c%2C");
    CHECK_STR(back, ",,");
}

static void test_lines(void) {
    char line[256];
    FcpDevice d = {
        .slot = 7,
        .type = 'A',
        .mac = NULL,
        .rssi = -128,
        .channel = 0,
        .rule_id = 0,
        .watched = false,
        .muted = false,
        .ssid = "Home, Sweet",
        .label = "",
        .brand = "",
        .sec = "",
    };
    int n = fcp_line_device(line, sizeof(line), &d);
    CHECK_STR(line, "D,7,A,,,,0,,Home%2C Sweet,,,");
    CHECK(n == (int)strlen(line));

    static const uint8_t mac[6] = {0x00, 0x25, 0xdf, 0x01, 0xab, 0xff};
    FcpDevice s = {
        .slot = 12,
        .type = 'S',
        .mac = mac,
        .rssi = -61,
        .channel = 6,
        .rule_id = 3,
        .watched = true,
        .muted = true,
        .ssid = "CityNet",
        .label = "Axon body cam",
        .brand = "Axon",
        .sec = "WPA2",
    };
    fcp_line_device(line, sizeof(line), &s);
    CHECK_STR(line, "D,12,S,00:25:df:01:ab:ff,-61,6,3,WM,CityNet,Axon body cam,Axon,WPA2");

    // Overflow reports -1
    CHECK(fcp_line_device(line, 10, &s) == -1);

    fcp_line_status(line, sizeof(line), "scanning", 42, 3);
    CHECK_STR(line, "S,scanning,42,3");
    fcp_line_alert(line, sizeof(line), 5, "Flock: lot, B");
    CHECK_STR(line, "A,5,Flock: lot%2C B");
    fcp_line_hello(line, sizeof(line), "E4tane4s");
    CHECK_STR(line, "H,1,E4tane4s");
}

static void test_commands(void) {
    FcpCmd c;
    c = fcp_parse_command("W,12");
    CHECK(c.kind == FcpCmdWatch && c.arg == 12);
    c = fcp_parse_command("M,0");
    CHECK(c.kind == FcpCmdMute && c.arg == 0);
    c = fcp_parse_command("SCAN,1");
    CHECK(c.kind == FcpCmdScan && c.arg == 1);
    c = fcp_parse_command("SCAN,0");
    CHECK(c.kind == FcpCmdScan && c.arg == 0);
    c = fcp_parse_command("SYNC");
    CHECK(c.kind == FcpCmdSync);
    c = fcp_parse_command("SYNC\r");
    CHECK(c.kind == FcpCmdSync);
    CHECK(fcp_parse_command("W,").kind == FcpCmdNone);
    CHECK(fcp_parse_command("W,abc").kind == FcpCmdNone);
    CHECK(fcp_parse_command("W,300").kind == FcpCmdNone);
    CHECK(fcp_parse_command("W,-1").kind == FcpCmdNone);
    CHECK(fcp_parse_command("W,1x").kind == FcpCmdNone);
    CHECK(fcp_parse_command("SCAN,2").kind == FcpCmdNone);
    CHECK(fcp_parse_command("X,1").kind == FcpCmdNone);
    CHECK(fcp_parse_command("").kind == FcpCmdNone);
    CHECK(fcp_parse_command("SYNCX").kind == FcpCmdNone);
}

static char got[8][160];
static int got_n;

static void collect(void* ctx, const char* line) {
    (void)ctx;
    if(got_n < 8) {
        strncpy(got[got_n], line, sizeof(got[0]) - 1);
        got[got_n][sizeof(got[0]) - 1] = '\0';
    }
    got_n++;
}

static void feed_str(FcpAssembler* a, const char* s) {
    fcp_asm_feed(a, (const uint8_t*)s, strlen(s), collect, NULL);
}

static void test_assembler(void) {
    FcpAssembler a;
    fcp_asm_init(&a);
    got_n = 0;
    feed_str(&a, "SC");
    feed_str(&a, "AN,");
    CHECK(got_n == 0);
    feed_str(&a, "1\n");
    CHECK(got_n == 1);
    CHECK_STR(got[0], "SCAN,1");

    got_n = 0;
    feed_str(&a, "W,1\r\nM,2\n");
    CHECK(got_n == 2);
    CHECK_STR(got[0], "W,1");
    CHECK_STR(got[1], "M,2");

    // Empty lines are skipped
    got_n = 0;
    feed_str(&a, "\n\r\n");
    CHECK(got_n == 0);

    // Overlong line discarded whole, next line fine
    got_n = 0;
    char big[300];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    feed_str(&a, big);
    feed_str(&a, "\nSYNC\n");
    CHECK(got_n == 1);
    CHECK_STR(got[0], "SYNC");
}

int main(void) {
    test_escape();
    test_lines();
    test_commands();
    test_assembler();
    if(failures) {
        fprintf(stderr, "%d FAILURE(S)\n", failures);
        return 1;
    }
    printf("ALL FCPROTO TESTS PASSED\n");
    return 0;
}
