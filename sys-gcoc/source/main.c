// gcadapter-oc-nx sysmodule
//
// At boot it patches the `usb` sysmodule so the GameCube adapter's USB endpoint
// is configured at a higher polling rate (default 1000 Hz). It then stays
// resident to (a) re-apply the patch whenever the adapter is hot-plugged, as
// cheap insurance against usb having restarted, and (b) act on rate changes
// requested by the overlay through a small file-based command channel.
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

#define GC_VID 0x057E
#define GC_PID 0x0337

#define APPLY_TRIGGER GCOC_CONFIG_DIR "/apply"
#define STATUS_PATH   GCOC_CONFIG_DIR "/status.ini"

#define POLL_INTERVAL_NS 1000000000ULL // 1s command-file poll / event timeout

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

    // usb:hs for the hot-plug event. Not fatal if it fails - we degrade to the
    // boot patch plus command polling.
    usbHsInitialize();
}

void __appExit(void) {
    usbHsExit();
    fsdevUnmountAll();
    fsExit();
    smExit();
}

// ---------------------------------------------------------------------------

static void write_status(const GcocConfig *cfg, const GcocStatus *st, bool adapter_present) {
    FILE *f = fopen(STATUS_PATH, "w");
    if (!f) return;
    fprintf(f,
        "[status]\n"
        "state=%s\n"
        "enabled=%d\n"
        "configured_rate=%u\n"
        "active_rate=%u\n"
        "adapter_present=%d\n"
        "site_addr=0x%lx\n"
        "last_rc=0x%x\n",
        gcoc_state_str(st->state),
        cfg->enabled ? 1 : 0,
        cfg->rate_hz,
        st->active_hz,
        adapter_present ? 1 : 0,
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
static GcocStatus apply_now(const GcocConfig *cfg, bool adapter_present) {
    uint32_t rate = cfg->enabled ? cfg->rate_hz : 125; // disabled -> stock-equivalent
    GcocStatus st = gcoc_patcher_apply(rate);
    write_status(cfg, &st, adapter_present);
    return st;
}

static bool query_adapter_present(void) {
    UsbHsInterfaceFilter filter;
    memset(&filter, 0, sizeof(filter));
    filter.Flags = UsbHsInterfaceFilterFlags_idVendor | UsbHsInterfaceFilterFlags_idProduct;
    filter.idVendor = GC_VID;
    filter.idProduct = GC_PID;

    static UsbHsInterface ifaces[8];
    s32 total = 0;
    // QueryAll counts the adapter even while hid holds it, which is what we want
    // for "is it plugged in", independent of who owns it.
    Result rc = usbHsQueryAllInterfaces(&filter, ifaces, sizeof(ifaces), &total);
    return R_SUCCEEDED(rc) && total > 0;
}

int main(void) {
    GcocConfig cfg;
    gcoc_config_load(&cfg);
    gcoc_log_set(cfg.logging);
    gcoc_log("sys-gcoc start: enabled=%d rate=%u", cfg.enabled, cfg.rate_hz);

    bool present = query_adapter_present();

    // Boot patch. Even with no adapter connected we patch usb now, so an adapter
    // plugged later is configured at the target rate on first enumeration.
    if (cfg.apply_on_boot) {
        apply_now(&cfg, present);
    } else {
        GcocStatus st = gcoc_patcher_status();
        write_status(&cfg, &st, present);
    }

    // Hot-plug event for the adapter (best-effort).
    Event hotplug;
    bool have_event = false;
    {
        UsbHsInterfaceFilter filter;
        memset(&filter, 0, sizeof(filter));
        filter.Flags = UsbHsInterfaceFilterFlags_idVendor | UsbHsInterfaceFilterFlags_idProduct;
        filter.idVendor = GC_VID;
        filter.idProduct = GC_PID;
        have_event = R_SUCCEEDED(usbHsCreateInterfaceAvailableEvent(&hotplug, true, 0, &filter));
    }

    while (true) {
        bool did_apply = false;

        if (have_event && R_SUCCEEDED(eventWait(&hotplug, POLL_INTERVAL_NS))) {
            // Adapter (re)appeared. Refresh config in case it changed, re-apply
            // as insurance against usb having restarted, update presence.
            gcoc_config_load(&cfg);
            gcoc_log_set(cfg.logging);
            present = true;
            apply_now(&cfg, present);
            did_apply = true;
        } else if (!have_event) {
            svcSleepThread(POLL_INTERVAL_NS);
        }

        // Command channel: overlay dropped an apply trigger.
        if (file_exists(APPLY_TRIGGER)) {
            gcoc_config_load(&cfg);
            gcoc_log_set(cfg.logging);
            present = query_adapter_present();
            apply_now(&cfg, present);
            remove(APPLY_TRIGGER);
            did_apply = true;
        }

        // Keep presence/status reasonably fresh even on idle ticks.
        if (!did_apply) {
            bool now_present = query_adapter_present();
            if (now_present != present) {
                present = now_present;
                GcocStatus st = gcoc_patcher_status();
                write_status(&cfg, &st, present);
            }
        }
    }

    if (have_event) {
        usbHsDestroyInterfaceAvailableEvent(&hotplug, 0);
    }
    return 0;
}
