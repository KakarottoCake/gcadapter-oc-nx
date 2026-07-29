#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "gcoc_patch.h"

void gcoc_config_defaults(GcocConfig *cfg) {
    cfg->enabled = false;
    cfg->rate_hz = 500;       // safer first hardware test; opt-in only
    cfg->apply_on_boot = false;
    cfg->logging = false;
}

// A deliberately tiny ini reader: `key=value`, one per line, [sections] and
// #/; comments ignored. Values are trimmed. Good enough for four keys and has
// no dependency on a parser library.
static void parse_line(char *line, GcocConfig *cfg) {
    // Strip comments.
    for (char *p = line; *p; p++) {
        if (*p == '#' || *p == ';') { *p = '\0'; break; }
    }

    char *eq = strchr(line, '=');
    if (!eq) return;
    *eq = '\0';

    char *key = line;
    char *val = eq + 1;

    // Trim whitespace on both.
    while (*key == ' ' || *key == '\t') key++;
    char *kend = key + strlen(key);
    while (kend > key && (kend[-1] == ' ' || kend[-1] == '\t' || kend[-1] == '\r' || kend[-1] == '\n')) *--kend = '\0';

    while (*val == ' ' || *val == '\t') val++;
    char *vend = val + strlen(val);
    while (vend > val && (vend[-1] == ' ' || vend[-1] == '\t' || vend[-1] == '\r' || vend[-1] == '\n')) *--vend = '\0';

    if (strcmp(key, "enabled") == 0) {
        cfg->enabled = (atoi(val) != 0);
    } else if (strcmp(key, "rate") == 0) {
        uint32_t hz = (uint32_t)strtoul(val, NULL, 10);
        if (gcoc_interval_for_hz(hz) != 0) cfg->rate_hz = hz; // ignore unsupported
    } else if (strcmp(key, "apply_on_boot") == 0) {
        cfg->apply_on_boot = (atoi(val) != 0);
    } else if (strcmp(key, "logging") == 0) {
        cfg->logging = (atoi(val) != 0);
    }
}

void gcoc_config_load(GcocConfig *cfg) {
    gcoc_config_defaults(cfg);

    FILE *f = fopen(GCOC_CONFIG_PATH, "r");
    if (!f) {
        gcoc_config_save(cfg); // first run: materialise a default file
        return;
    }

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        parse_line(line, cfg);
    }
    fclose(f);
}

bool gcoc_config_save(const GcocConfig *cfg) {
    mkdir("/config", 0777);          // harmless if it already exists
    mkdir(GCOC_CONFIG_DIR, 0777);

    FILE *f = fopen(GCOC_CONFIG_PATH, "w");
    if (!f) return false;

    fprintf(f,
        "; gcadapter-oc-nx configuration\n"
        "; rate is the USB polling rate in Hz for the GameCube adapter.\n"
        ";   1000 | 500 | 250 | 125   (only these; see docs/patches.md for why)\n"
        "; On Switch the possible benefit is reduced input JITTER, not lower average lag.\n"
        "; This is experimental. Start at 500 Hz; see README.md before enabling.\n"
        "\n"
        "[general]\n"
        "enabled=%d\n"
        "rate=%u\n"
        "apply_on_boot=%d\n"
        "logging=%d\n",
        cfg->enabled ? 1 : 0,
        cfg->rate_hz,
        cfg->apply_on_boot ? 1 : 0,
        cfg->logging ? 1 : 0);

    fclose(f);
    return true;
}
