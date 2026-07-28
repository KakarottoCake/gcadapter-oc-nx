#ifndef GCOC_LOG_H
#define GCOC_LOG_H

#include <stdbool.h>

// Enable/disable file logging to /config/sys-gcoc/log.txt. Off by default so a
// shipping sysmodule does no SD writes unless the user opts in.
void gcoc_log_set(bool enabled);

// Appends a timestamped line. No-op unless logging is enabled.
void gcoc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif // GCOC_LOG_H
