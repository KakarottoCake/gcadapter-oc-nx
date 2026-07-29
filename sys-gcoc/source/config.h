#ifndef GCOC_CONFIG_H
#define GCOC_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

#define GCOC_CONFIG_DIR  "/config/sys-gcoc"
#define GCOC_CONFIG_PATH GCOC_CONFIG_DIR "/config.ini"

typedef struct {
    bool     enabled;       // master switch
    uint32_t rate_hz;       // 1000 | 500 | 250 | 125
    bool     apply_on_boot;
    bool     logging;
} GcocConfig;

// Fills cfg with safe defaults (disabled, 500 Hz selected, no boot apply/logging).
void gcoc_config_defaults(GcocConfig *cfg);

// Loads GCOC_CONFIG_PATH into cfg. Missing keys keep their default. If the file
// does not exist, writes one with defaults. Unknown/oversized input is ignored
// rather than fatal. Always leaves cfg in a valid state.
void gcoc_config_load(GcocConfig *cfg);

// Persists cfg to GCOC_CONFIG_PATH, creating the directory if needed.
// Returns true on success.
bool gcoc_config_save(const GcocConfig *cfg);

#endif // GCOC_CONFIG_H
