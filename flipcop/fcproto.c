// FlipCop phone link protocol v1 (see fcproto.h).
#include "fcproto.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const char hexdig[] = "0123456789ABCDEF";

static bool needs_escape(unsigned char c) {
    return c < 0x20 || c == '%' || c == ',';
}

size_t fcp_escape(char* out, size_t out_len, const char* in) {
    if(out_len == 0) return 0;
    size_t o = 0;
    for(const unsigned char* p = (const unsigned char*)(in ? in : ""); *p; p++) {
        if(needs_escape(*p)) {
            if(o + 3 >= out_len) break;
            out[o++] = '%';
            out[o++] = hexdig[*p >> 4];
            out[o++] = hexdig[*p & 0x0F];
        } else {
            if(o + 1 >= out_len) break;
            out[o++] = (char)*p;
        }
    }
    out[o] = '\0';
    return o;
}

static int hexval(char c) {
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

size_t fcp_unescape(char* out, size_t out_len, const char* in) {
    if(out_len == 0) return 0;
    size_t o = 0;
    while(*in && o + 1 < out_len) {
        int hi, lo;
        if(in[0] == '%' && (hi = hexval(in[1])) >= 0 && (lo = hexval(in[2])) >= 0) {
            out[o++] = (char)((hi << 4) | lo);
            in += 3;
        } else {
            out[o++] = *in++;
        }
    }
    out[o] = '\0';
    return o;
}

// Small appender that tracks overflow instead of checking every snprintf.
typedef struct {
    char* buf;
    size_t len;
    size_t pos;
    bool overflow;
} Out;

static void out_fmt(Out* o, const char* fmt, ...) {
    if(o->overflow) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(o->buf + o->pos, o->len - o->pos, fmt, ap);
    va_end(ap);
    if(n < 0 || (size_t)n >= o->len - o->pos) {
        o->overflow = true;
    } else {
        o->pos += (size_t)n;
    }
}

// Append ",<escaped str>"; an escaped field that would not fit is an overflow,
// never a silently shortened value.
static void out_field(Out* o, const char* str) {
    char tmp[FCP_LINE_MAX];
    size_t n = fcp_escape(tmp, sizeof(tmp), str);
    size_t raw = 0;
    for(const unsigned char* p = (const unsigned char*)(str ? str : ""); *p; p++)
        raw += needs_escape(*p) ? 3 : 1;
    if(n != raw) {
        o->overflow = true;
        return;
    }
    out_fmt(o, ",%s", tmp);
}

static int out_done(Out* o) {
    if(o->overflow) {
        if(o->len) o->buf[0] = '\0';
        return -1;
    }
    return (int)o->pos;
}

int fcp_line_device(char* out, size_t len, const FcpDevice* d) {
    Out o = {out, len, 0, len == 0};
    out_fmt(&o, "D,%u,%c,", d->slot, d->type);
    if(d->mac) {
        out_fmt(
            &o,
            "%02x:%02x:%02x:%02x:%02x:%02x",
            d->mac[0],
            d->mac[1],
            d->mac[2],
            d->mac[3],
            d->mac[4],
            d->mac[5]);
    }
    if(d->rssi > -128) {
        out_fmt(&o, ",%d", d->rssi);
    } else {
        out_fmt(&o, ",");
    }
    if(d->channel) {
        out_fmt(&o, ",%u", d->channel);
    } else {
        out_fmt(&o, ",");
    }
    out_fmt(&o, ",%u,%s%s", d->rule_id, d->watched ? "W" : "", d->muted ? "M" : "");
    out_field(&o, d->ssid);
    out_field(&o, d->label);
    out_field(&o, d->brand);
    out_field(&o, d->sec);
    return out_done(&o);
}

int fcp_line_status(char* out, size_t len, const char* state, uint32_t seen, uint32_t hits) {
    Out o = {out, len, 0, len == 0};
    out_fmt(&o, "S,%s,%lu,%lu", state, (unsigned long)seen, (unsigned long)hits);
    return out_done(&o);
}

int fcp_line_alert(char* out, size_t len, uint8_t slot, const char* text) {
    Out o = {out, len, 0, len == 0};
    out_fmt(&o, "A,%u", slot);
    out_field(&o, text);
    return out_done(&o);
}

int fcp_line_hello(char* out, size_t len, const char* name) {
    Out o = {out, len, 0, len == 0};
    out_fmt(&o, "H,%d", FCP_VERSION);
    out_field(&o, name);
    return out_done(&o);
}

// Parse a non-negative decimal that must end the string. -1 if invalid.
static int parse_uint_end(const char* s, int max) {
    if(!*s) return -1;
    int v = 0;
    for(; *s; s++) {
        if(*s == '\r') return s[1] == '\0' ? v : -1;
        if(*s < '0' || *s > '9') return -1;
        v = v * 10 + (*s - '0');
        if(v > max) return -1;
    }
    return v;
}

FcpCmd fcp_parse_command(const char* line) {
    FcpCmd c = {FcpCmdNone, 0};
    int v;
    if(strncmp(line, "W,", 2) == 0 && (v = parse_uint_end(line + 2, 255)) >= 0) {
        c.kind = FcpCmdWatch;
        c.arg = v;
    } else if(strncmp(line, "M,", 2) == 0 && (v = parse_uint_end(line + 2, 255)) >= 0) {
        c.kind = FcpCmdMute;
        c.arg = v;
    } else if(strncmp(line, "SCAN,", 5) == 0 && (v = parse_uint_end(line + 5, 1)) >= 0) {
        c.kind = FcpCmdScan;
        c.arg = v;
    } else if(strcmp(line, "SYNC") == 0 || strcmp(line, "SYNC\r") == 0) {
        c.kind = FcpCmdSync;
    }
    return c;
}

void fcp_asm_init(FcpAssembler* a) {
    a->len = 0;
    a->overflow = false;
}

void fcp_asm_feed(FcpAssembler* a, const uint8_t* data, size_t n, FcpLineCb on_line, void* ctx) {
    for(size_t i = 0; i < n; i++) {
        char c = (char)data[i];
        if(c == '\n') {
            if(!a->overflow && a->len > 0) {
                a->buf[a->len] = '\0';
                on_line(ctx, a->buf);
            }
            a->len = 0;
            a->overflow = false;
        } else if(c == '\r') {
            continue;
        } else if(a->len < FCP_LINE_MAX) {
            a->buf[a->len++] = c;
        } else {
            a->overflow = true;
        }
    }
}
