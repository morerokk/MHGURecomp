// The log: stderr (the terminal, or log.txt when nobody watches one: plat_standalone). Every line starts with the
// local time of day, 24-hour, to the millisecond: "[21:19:01.051] [main] ...". LOG / FATAL (rt.h) go through here.
#pragma once
#include <stdarg.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void rt_vlog(const char *fmt, va_list ap);
void rt_log_text(const char *s, size_t n);  // text already formatted (n bytes, no terminator needed)

#ifdef __cplusplus
}
#endif
