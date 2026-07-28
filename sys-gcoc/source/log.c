#include "log.h"

#include <stdarg.h>
#include <stdio.h>

#include "config.h"

#define LOG_PATH GCOC_CONFIG_DIR "/log.txt"

static bool g_enabled = false;

void gcoc_log_set(bool enabled) { g_enabled = enabled; }

void gcoc_log(const char *fmt, ...) {
    if (!g_enabled) return;

    FILE *f = fopen(LOG_PATH, "a");
    if (!f) return;

    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);

    fputc('\n', f);
    fclose(f);
}
