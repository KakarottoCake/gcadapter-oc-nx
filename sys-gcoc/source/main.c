// gcadapter-oc-nx sysmodule
//
// At boot it patches the `usb` sysmodule so the GameCube adapter's USB endpoint
// is configured at a higher polling rate (default 1000 Hz). It then stays
// resident only to act on rate changes requested by the overlay through a
// small file-based command channel. It deliberately does not open usb:hs,
// register adapter filters, or acquire/query the adapter; Horizon's hid process
// remains the adapter's only client.
//
// Communication with the overlay is deliberately file-based rather than a
// hand-rolled IPC service: it is trivial to reason about and needs no untested
// server code. The overlay writes config.ini and drops an `apply` trigger file;
// this module reads config, re-applies, and writes status.ini back.

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

#include "config.h"
#include "gcoc_patch.h"
#include "log.h"
#include "patcher.h"

#define APPLY_TRIGGER GCOC_CONFIG_DIR "/apply"
#define VERIFY_TRIGGER GCOC_CONFIG_DIR "/verify"
#define STATUS_PATH   GCOC_CONFIG_DIR "/status.ini"

#define POLL_INTERVAL_NS 1000000000ULL // 1s command-file poll

// ---- minimal sysmodule runtime plumbing -----------------------------------
// A sysmodule must keep its heap and service init small and explicit.

u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;

#define HEAP_SIZE 0x120000 // ~1.1 MiB: covers the 1 MiB scan buffer plus slack

char nx_inner_heap[HEAP_SIZE];
size_t nx_inner_heap_size = HEAP_SIZE;

void __libnx_initheap(void) {
    extern char *fake_heap_start;
    extern char *fake_heap_end;
    fake_heap_start = nx_inner_heap;
    fake_heap_end   = nx_inner_heap + nx_inner_heap_size;
}

void __appInit(void) {
    Result rc = smInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(rc);

    // Tell libnx which firmware we are on. Without this hosversionGet() is 0, and
    // version-gated IPC calls fall back to pre-5.0.0 command IDs. On modern
    // firmware that makes pmdmntGetProcessId() send the wrong pm:dmnt command
    // (HookToCreateProcess instead of GetProcessId), which fails with
    // pm::ResultDebugHookInUse (0x80f) and the patcher can never attach to usb.
    rc = setsysInitialize();
    if (R_SUCCEEDED(rc)) {
        SetSysFirmwareVersion fw;
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw)))
            hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        setsysExit();
    }

    rc = fsInitialize();
    if (R_FAILED(rc)) diagAbortWithResult(rc);
    fsdevMountSdmc();

}

void __appExit(void) {
    fsdevUnmountAll();
    fsExit();
    smExit();
}

// ---------------------------------------------------------------------------

static void write_status(const GcocConfig *cfg, const GcocStatus *st) {
    FILE *f = fopen(STATUS_PATH, "w");
    if (!f) return;
    fprintf(f,
        "[status]\n"
        "state=%s\n"
        "enabled=%d\n"
        "configured_rate=%u\n"
        "active_rate=%u\n"
        "endpoint_state=%s\n"
        "endpoint_rate=%u\n"
        "endpoint_mask=0x%x\n"
        "endpoint_rc=0x%x\n"
        "adapter_present=-1\n"
        "site_addr=0x%lx\n"
        "last_rc=0x%x\n",
        gcoc_state_str(st->state),
        cfg->enabled ? 1 : 0,
        cfg->rate_hz,
        st->active_hz,
        gcoc_endpoint_state_str(st->endpoint_state),
        st->endpoint_hz,
        st->endpoint_mask,
        st->endpoint_rc,
        st->site_addr,
        st->last_rc);
    fclose(f);
}

static bool file_exists(const char *path) {
    struct stat s;
    return stat(path, &s) == 0;
}

// Applies the configured rate (or a stock no-op if disabled) and refreshes
// status.ini. Centralised so boot, hot-plug and command paths behave identically.
static GcocStatus apply_now(const GcocConfig *cfg) {
    uint32_t rate = cfg->enabled ? cfg->rate_hz : 125; // disabled -> exact stock code
    GcocStatus st = gcoc_patcher_apply(rate);
    write_status(cfg, &st);
    return st;
}

int main(void) {
    GcocConfig cfg;
    gcoc_config_load(&cfg);
    gcoc_log_set(cfg.logging);
    gcoc_log("sys-gcoc start: enabled=%d rate=%u", cfg.enabled, cfg.rate_hz);

    // Boot patch. Even with no adapter connected we patch usb now, so an adapter
    // plugged later is configured at the target rate on first enumeration.
    if (cfg.apply_on_boot) {
        apply_now(&cfg);
    } else {
        GcocStatus st = gcoc_patcher_status();
        write_status(&cfg, &st);
    }

    while (true) {
        svcSleepThread(POLL_INTERVAL_NS);

        // Command channel: overlay dropped an apply trigger.
        if (file_exists(APPLY_TRIGGER)) {
            gcoc_config_load(&cfg);
            gcoc_log_set(cfg.logging);
            apply_now(&cfg);
            remove(APPLY_TRIGGER);
        }

        // Explicit post-replug diagnostic. This does not acquire the adapter;
        // it briefly pauses only usb and inspects its device-mapped xHCI contexts.
        if (file_exists(VERIFY_TRIGGER)) {
            gcoc_config_load(&cfg);
            gcoc_log_set(cfg.logging);
            uint32_t rate = cfg.enabled ? cfg.rate_hz : 125;
            GcocStatus st = gcoc_patcher_verify_endpoint(rate);
            write_status(&cfg, &st);
            remove(VERIFY_TRIGGER);
        }
    }

    return 0;
}
