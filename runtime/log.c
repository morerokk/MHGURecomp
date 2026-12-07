// The log's time stamps (log.h). A call's text is stamped at each line start and written with one fwrite, so lines
// from different threads don't split between a stamp and its text. Text that ends inside a line (a LOG without "\n",
// continued by the next) leaves the next call unstamped: g_mid. Called from the crash handlers too, so no locks:
// Windows asks GetLocalTime, the others call localtime_r once a minute only (time zones are whole minutes apart).
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "log.h"

#define STAMP_LEN 15  // "[21:19:01.051] "

static int g_mid;  // 1: the log's last text ended inside a line

static void two(char *p, int v) { p[0] = (char)('0' + v / 10 % 10), p[1] = (char)('0' + v % 10); }

static void stamp(char *out) {
    int h, m, s, ms;
#ifdef _WIN32
    SYSTEMTIME st;
    GetLocalTime(&st);
    h = st.wHour, m = st.wMinute, s = st.wSecond, ms = st.wMilliseconds;
#else
    static uint64_t cache;  // (UTC minute + 1) << 16 | local hour << 8 | local minute
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t key = (uint64_t)ts.tv_sec / 60 + 1, c = __atomic_load_n(&cache, __ATOMIC_RELAXED);
    if (c >> 16 != key) {
        time_t t = ts.tv_sec;
        struct tm tm;
        if (!localtime_r(&t, &tm)) tm.tm_hour = (int)(t / 3600 % 24), tm.tm_min = (int)(t / 60 % 60);
        c = key << 16 | (uint64_t)tm.tm_hour << 8 | (uint64_t)tm.tm_min;
        __atomic_store_n(&cache, c, __ATOMIC_RELAXED);
    }
    h = (int)(c >> 8 & 0xff), m = (int)(c & 0xff), s = (int)(ts.tv_sec % 60), ms = (int)(ts.tv_nsec / 1000000);
#endif
    out[0] = '[';
    two(out + 1, h), out[3] = ':', two(out + 4, m), out[6] = ':', two(out + 7, s), out[9] = '.';
    out[10] = (char)('0' + ms / 100 % 10), two(out + 11, ms % 100);
    out[13] = ']', out[14] = ' ';
}

void rt_log_text(const char *s, size_t n) {
    if (!n) return;
    size_t lines = 1;
    for (size_t i = 0; i < n; i++) lines += s[i] == '\n';
    size_t cap = n + lines * STAMP_LEN;
    char local[2048], *out = cap <= sizeof local ? local : malloc(cap);
    if (!out) { fwrite(s, 1, n, stderr); return; }
    char st[STAMP_LEN];
    bool stamped = false, bol = !__atomic_load_n(&g_mid, __ATOMIC_RELAXED);
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (bol && s[i] != '\n') {  // (an empty line stays empty)
            if (!stamped) stamp(st), stamped = true;
            memcpy(out + o, st, STAMP_LEN);
            o += STAMP_LEN;
        }
        bol = s[i] == '\n';
        out[o++] = s[i];
    }
    __atomic_store_n(&g_mid, !bol, __ATOMIC_RELAXED);
    fwrite(out, 1, o, stderr);
    if (out != local) free(out);
}

void rt_vlog(const char *fmt, va_list ap) {
    char buf[1024], *s = buf;
    va_list again;
    va_copy(again, ap);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    if (n >= (int)sizeof buf) {
        if ((s = malloc((size_t)n + 1))) vsnprintf(s, (size_t)n + 1, fmt, again);
        else s = buf, n = sizeof buf - 1;  // (out of memory: the start of it)
    }
    va_end(again);
    if (n > 0) rt_log_text(s, (size_t)n);
    if (s != buf) free(s);
}

void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    rt_vlog(fmt, ap);
    va_end(ap);
}
