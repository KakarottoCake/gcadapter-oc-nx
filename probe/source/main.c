// gcprobe - GameCube adapter (WUP-028) USB probe for Nintendo Switch
//
// One run answers every open question about whether the adapter's 8 ms polling
// rate can be raised on Horizon:
//
//   Q1  Does the `hid` sysmodule exclusively acquire the adapter's USB
//       interface, or can a homebrew client acquire it?
//   Q2  What bInterval does the adapter actually report? (expected: 8 -> 125Hz)
//   Q3  Does the `usb` sysmodule honour the bInterval a client passes to
//       usbHsIfOpenUsbEp, or does it use its own cached descriptor?
//   Q4  Can a homebrew process register an interface-available filter for the
//       adapter at all, and can it win the acquire race against hid on hotplug?
//
// Note what Q3 does and does not buy. If hid owns the adapter then *some*
// sysmodule has to be patched either way, because hid is the client that opens
// the endpoint. Q3 only decides which patch:
//
//   honoured     -> patch hid, where it builds the descriptor it passes to
//                   OpenUsbEp. Small and targetable by VID/PID.
//   not honoured -> patch usb, where it caches descriptors during enumeration.
//
// Q3 is testable against any USB input device that hid ignores, so section [6]
// can answer it even while hid is holding the GameCube adapter hostage.

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#define GC_VID 0x057E
#define GC_PID 0x0337

// The adapter sends nothing until it receives this byte on its OUT endpoint.
#define GC_CMD_START 0x13
#define GC_REPORT_SIZE 37

#define EP_TYPE_INTERRUPT 0x03

#define LOG_PATH "/switch/gcprobe.log"

#define SAMPLE_COUNT 1000
#define XFER_TIMEOUT_NS 2000000000ULL // 2s
#define MAX_INTERFACES 8
#define RACE_TRIALS 3

static FILE *g_log;
static PadState g_pad;

// usbHs transfer buffers must be page aligned.
static u8 g_in_buf[0x1000] __attribute__((aligned(0x1000)));
static u8 g_out_buf[0x1000] __attribute__((aligned(0x1000)));

static UsbHsInterface g_ifaces[MAX_INTERFACES];
static u64 g_deltas_ns[SAMPLE_COUNT];

// ---------------------------------------------------------------- output ---

static void lprintf(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    fputs(buf, stdout);
    consoleUpdate(NULL);

    if (g_log) {
        fputs(buf, g_log);
        fflush(g_log);
    }
}

static void cleanup_and_exit(int code) {
    if (g_log) fclose(g_log);
    usbHsExit();
    consoleExit(NULL);
    exit(code);
}

// Returns the button pressed, restricted to `mask`. Exits on +.
static u64 wait_for_buttons(const char *prompt, u64 mask) {
    lprintf("\n%s\n", prompt);
    while (appletMainLoop()) {
        padUpdate(&g_pad);
        u64 down = padGetButtonsDown(&g_pad);
        if (down & HidNpadButton_Plus) {
            lprintf("\nAborted by user.\n");
            cleanup_and_exit(0);
        }
        if (down & mask) return down & mask;
        consoleUpdate(NULL);
    }
    cleanup_and_exit(0);
    return 0;
}

static void wait_for_a(const char *prompt) {
    wait_for_buttons(prompt, HidNpadButton_A);
}

static bool confirm(const char *prompt) {
    u64 b = wait_for_buttons(prompt, HidNpadButton_A | HidNpadButton_B);
    return (b & HidNpadButton_A) != 0;
}

// ------------------------------------------------------------ enumeration ---

static void dump_endpoint(const char *label, const struct usb_endpoint_descriptor *ep) {
    if (ep->bLength == 0) return;

    const char *type;
    switch (ep->bmAttributes & USB_TRANSFER_TYPE_MASK) {
        case 0:  type = "control";     break;
        case 1:  type = "isochronous"; break;
        case 2:  type = "bulk";        break;
        default: type = "interrupt";   break;
    }

    lprintf("    %s ep 0x%02X %-11s max=%u bInterval=%u",
            label, ep->bEndpointAddress, type,
            (unsigned)ep->wMaxPacketSize, (unsigned)ep->bInterval);

    if ((ep->bmAttributes & USB_TRANSFER_TYPE_MASK) == EP_TYPE_INTERRUPT && ep->bInterval > 0) {
        // Full-speed interrupt endpoints express bInterval directly in frames (ms).
        lprintf(" (%u Hz)", 1000u / ep->bInterval);
    }
    lprintf("\n");
}

static void dump_interface(const UsbHsInterface *iface) {
    lprintf("  bus=%u dev=%u  %04X:%04X bcdDevice=%04X\n",
            (unsigned)iface->busID, (unsigned)iface->deviceID,
            (unsigned)iface->device_desc.idVendor,
            (unsigned)iface->device_desc.idProduct,
            (unsigned)iface->device_desc.bcdDevice);
    lprintf("    ifNum=%u class=%02X sub=%02X proto=%02X numEp=%u\n",
            (unsigned)iface->inf.interface_desc.bInterfaceNumber,
            (unsigned)iface->inf.interface_desc.bInterfaceClass,
            (unsigned)iface->inf.interface_desc.bInterfaceSubClass,
            (unsigned)iface->inf.interface_desc.bInterfaceProtocol,
            (unsigned)iface->inf.interface_desc.bNumEndpoints);

    for (int i = 0; i < 15; i++) dump_endpoint("IN ", &iface->inf.input_endpoint_descs[i]);
    for (int i = 0; i < 15; i++) dump_endpoint("OUT", &iface->inf.output_endpoint_descs[i]);
}

// NOTE: usbHsQueryAllInterfaces sets ID to -1, so its output must never be fed
// to usbHsAcquireUsbIf. Only the available-query results are acquirable.
static s32 query(bool available_only, const UsbHsInterfaceFilter *filter) {
    s32 total = 0;
    Result rc = available_only
        ? usbHsQueryAvailableInterfaces(filter, g_ifaces, sizeof(g_ifaces), &total)
        : usbHsQueryAllInterfaces(filter, g_ifaces, sizeof(g_ifaces), &total);

    if (R_FAILED(rc)) {
        lprintf("  query failed: 0x%X\n", (unsigned)rc);
        return -1;
    }
    return total;
}

static const struct usb_endpoint_descriptor *find_interrupt_ep(
        const struct usb_endpoint_descriptor *list) {
    for (int i = 0; i < 15; i++) {
        if (list[i].bLength &&
            (list[i].bmAttributes & USB_TRANSFER_TYPE_MASK) == EP_TYPE_INTERRUPT) {
            return &list[i];
        }
    }
    return NULL;
}

// ------------------------------------------------------------- measurement ---

// usbHsEpPostBuffer blocks forever if the device never sends anything, which
// would leave the probe wedged with no way out but a console reboot. This is
// the same thing with a deadline.
static Result post_with_timeout(UsbHsClientEpSession *ep, void *buf, u32 size,
                                u64 timeout_ns, u32 *out_size) {
    u32 xfer_id = 0;
    Result rc = usbHsEpPostBufferAsync(ep, buf, size, 0, &xfer_id);
    if (R_FAILED(rc)) return rc;

    Event *ev = usbHsEpGetXferEvent(ep);
    rc = eventWait(ev, timeout_ns);
    if (R_FAILED(rc)) return rc;
    eventClear(ev); // autoclear is false on this one

    UsbHsXferReport report;
    u32 count = 0;
    rc = usbHsEpGetXferReport(ep, &report, 1, &count);
    if (R_FAILED(rc)) return rc;
    if (count < 1) return MAKERESULT(Module_Libnx, LibnxError_IoError);
    if (R_FAILED(report.res)) return report.res;

    if (out_size) *out_size = report.transferredSize;
    return 0;
}

static int cmp_u64(const void *a, const void *b) {
    u64 x = *(const u64 *)a, y = *(const u64 *)b;
    return (x > y) - (x < y);
}

// Opens the IN endpoint with `forced_interval` (0 = leave the adapter's own
// value alone), runs SAMPLE_COUNT blocking transfers and reports the timing.
// Returns the median interval in microseconds, or 0 on failure.
static u64 measure(UsbHsClientIfSession *ifs,
                   const struct usb_endpoint_descriptor *in_ep_template,
                   const struct usb_endpoint_descriptor *out_ep_template,
                   u8 forced_interval,
                   bool send_gc_start) {
    struct usb_endpoint_descriptor in_desc = *in_ep_template;
    u8 requested = forced_interval ? forced_interval : in_desc.bInterval;
    if (requested == 0) requested = 1; // a malformed descriptor must not divide by zero
    in_desc.bInterval = requested;

    lprintf("\n--- bInterval = %u (%u Hz nominal) ---\n",
            (unsigned)requested, 1000u / requested);

    UsbHsClientEpSession ep_in;
    Result rc = usbHsIfOpenUsbEp(ifs, &ep_in, 8, 0x1000, &in_desc);
    if (R_FAILED(rc)) {
        lprintf("  OpenUsbEp(IN) failed: 0x%X\n", (unsigned)rc);
        if (forced_interval) lprintf("  -> usb REJECTED the forged descriptor.\n");
        return 0;
    }

    // Kick the adapter into streaming. Re-sending is harmless and covers the
    // case where reopening the endpoint reset it.
    if (send_gc_start && out_ep_template->bLength != 0) {
        UsbHsClientEpSession ep_out;
        struct usb_endpoint_descriptor out_desc = *out_ep_template;
        if (R_SUCCEEDED(usbHsIfOpenUsbEp(ifs, &ep_out, 8, 0x1000, &out_desc))) {
            g_out_buf[0] = GC_CMD_START;
            u32 xferd = 0;
            rc = post_with_timeout(&ep_out, g_out_buf, 1, 1000000000ULL, &xferd);
            if (R_FAILED(rc)) lprintf("  warning: start cmd failed: 0x%X\n", (unsigned)rc);
            usbHsEpClose(&ep_out);
        } else {
            lprintf("  warning: could not open OUT endpoint\n");
        }
    }

    // The first completions after configuring an endpoint are not
    // representative of the steady-state period.
    u32 xferd = 0;
    for (int i = 0; i < 8; i++) {
        if (R_FAILED(post_with_timeout(&ep_in, g_in_buf, in_desc.wMaxPacketSize,
                                       XFER_TIMEOUT_NS, &xferd))) {
            lprintf("  device is not sending anything (warmup timed out).\n");
            if (send_gc_start) {
                lprintf("  Is a controller connected to the adapter, and is the\n");
                lprintf("  grey USB plug powered?\n");
            } else {
                lprintf("  Keep the device moving so it generates reports.\n");
            }
            usbHsEpClose(&ep_in);
            return 0;
        }
    }

    u32 failures = 0, short_reads = 0;
    u32 samples = 0;
    u64 prev = armGetSystemTick();

    for (int i = 0; i < SAMPLE_COUNT; i++) {
        rc = post_with_timeout(&ep_in, g_in_buf, in_desc.wMaxPacketSize,
                               XFER_TIMEOUT_NS, &xferd);
        u64 now = armGetSystemTick();

        if (R_FAILED(rc)) {
            failures++;
            g_deltas_ns[i] = 0;
            // A timeout means the stream stopped; further samples are noise.
            if (failures > 8) {
                lprintf("  transfers stopped after %d samples (rc=0x%X)\n",
                        i, (unsigned)rc);
                break;
            }
        } else {
            if (send_gc_start && xferd < GC_REPORT_SIZE) short_reads++;
            g_deltas_ns[i] = armTicksToNs(now - prev);
        }
        prev = now;
        samples = i + 1;

        // Screen only: progress would otherwise fill the log with carriage returns.
        if ((i % 100) == 0) {
            printf("  sampling %d/%d\r", i, SAMPLE_COUNT);
            consoleUpdate(NULL);
        }
    }

    usbHsEpClose(&ep_in);

    u32 n = 0;
    for (u32 i = 0; i < samples; i++) {
        if (g_deltas_ns[i]) g_deltas_ns[n++] = g_deltas_ns[i];
    }
    if (n == 0) {
        lprintf("  no successful transfers\n");
        return 0;
    }
    qsort(g_deltas_ns, n, sizeof(u64), cmp_u64);

    u64 sum = 0;
    for (u32 i = 0; i < n; i++) sum += g_deltas_ns[i];

    unsigned long long min_us  = g_deltas_ns[0] / 1000;
    unsigned long long med_us  = g_deltas_ns[n / 2] / 1000;
    unsigned long long p99_us  = g_deltas_ns[(n * 99) / 100] / 1000;
    unsigned long long max_us  = g_deltas_ns[n - 1] / 1000;
    unsigned long long mean_us = (sum / n) / 1000;

    lprintf("  samples=%u failed=%u%s\n", (unsigned)n, (unsigned)failures,
            short_reads ? "  (some reports were short)" : "");
    lprintf("  us: min=%llu med=%llu mean=%llu p99=%llu max=%llu\n",
            min_us, med_us, mean_us, p99_us, max_us);
    if (med_us) lprintf("  => effective rate ~%llu Hz\n", 1000000ull / med_us);

    return med_us;
}

static const u8 kCandidates[] = {4, 2, 1};

// Baseline, then each shorter interval, then the verdict.
static void run_timing_suite(UsbHsClientIfSession *ifs,
                             const struct usb_endpoint_descriptor *in_ep,
                             const struct usb_endpoint_descriptor *out_ep,
                             bool gc) {
    lprintf("\n  baseline at the device's own bInterval (%u)\n",
            (unsigned)in_ep->bInterval);
    u64 baseline_us = measure(ifs, in_ep, out_ep, 0, gc);

    u64 results[3] = {0};
    for (int i = 0; i < 3; i++) {
        if (kCandidates[i] >= in_ep->bInterval) continue;
        results[i] = measure(ifs, in_ep, out_ep, kCandidates[i], gc);
    }

    lprintf("\n------------------------------------\n");
    lprintf("  reported bInterval : %u\n", (unsigned)in_ep->bInterval);
    lprintf("  baseline median    : %lluus\n", (unsigned long long)baseline_us);

    u64 best = baseline_us;
    for (int i = 0; i < 3; i++) {
        if (!results[i]) continue;
        lprintf("  forced bInterval %u : %lluus\n",
                (unsigned)kCandidates[i], (unsigned long long)results[i]);
        if (results[i] < best) best = results[i];
    }

    lprintf("\n");
    if (baseline_us && best < (baseline_us * 3) / 4) {
        lprintf("  Q3: usb HONOURS the client bInterval.\n");
        lprintf("  The patch target is hid, where it builds the descriptor it\n");
        lprintf("  hands to OpenUsbEp - small, and scopeable to one VID/PID.\n");
    } else if (baseline_us) {
        lprintf("  Q3: the interval did NOT improve. usb uses its own cached\n");
        lprintf("  descriptor, so the patch target is usb's enumeration path.\n");
    } else {
        lprintf("  Q3: inconclusive - no usable baseline was measured.\n");
    }
}

// --------------------------------------------------------------- race test ---

// If hid owns the adapter, the only way homebrew could ever drive it is by
// acquiring the interface first on hotplug. This measures whether that is
// winnable, and how often.
static void race_test(const UsbHsInterfaceFilter *filter) {
    lprintf("\n[5] Hotplug acquire race\n");
    lprintf("  This competes with hid for the adapter. If this program wins,\n");
    lprintf("  your GameCube controllers will NOT work in games until you\n");
    lprintf("  unplug and replug the adapter.\n");

    if (!confirm("  A = run the race test, B = skip")) {
        lprintf("  skipped.\n");
        return;
    }

    Event ev;
    Result rc = usbHsCreateInterfaceAvailableEvent(&ev, true, 0, filter);
    if (R_FAILED(rc)) {
        lprintf("  CreateInterfaceAvailableEvent failed: 0x%X\n", (unsigned)rc);
        lprintf("  On [7.0.0+] a filter must be unique across the whole system,\n");
        lprintf("  so this failing is itself evidence that hid already registered\n");
        lprintf("  this exact VID/PID filter.\n");
        return;
    }
    lprintf("  filter registered OK (hid is not using this exact filter)\n");

    int wins = 0, trials = 0;
    for (int t = 0; t < RACE_TRIALS; t++) {
        lprintf("\n  trial %d/%d: unplug the adapter, then plug it back in...\n",
                t + 1, RACE_TRIALS);

        rc = eventWait(&ev, 30000000000ULL); // 30s
        if (R_FAILED(rc)) {
            lprintf("  timed out waiting for hotplug.\n");
            break;
        }
        u64 t0 = armGetSystemTick();
        trials++;

        s32 avail = 0;
        rc = usbHsQueryAvailableInterfaces(filter, g_ifaces, sizeof(g_ifaces), &avail);
        if (R_FAILED(rc) || avail <= 0) {
            lprintf("  lost: hid acquired it before we could query\n");
            continue;
        }

        UsbHsClientIfSession ifs;
        rc = usbHsAcquireUsbIf(&ifs, &g_ifaces[0]);
        u64 dt_us = armTicksToNs(armGetSystemTick() - t0) / 1000;

        if (R_SUCCEEDED(rc)) {
            wins++;
            lprintf("  WON after %lluus - releasing immediately\n",
                    (unsigned long long)dt_us);
            usbHsIfClose(&ifs);
        } else {
            lprintf("  lost after %lluus (acquire = 0x%X)\n",
                    (unsigned long long)dt_us, (unsigned)rc);
        }
    }

    usbHsDestroyInterfaceAvailableEvent(&ev, 0);

    lprintf("\n  race result: won %d of %d trials\n", wins, trials);
    if (wins == trials && trials > 0) {
        lprintf("  A resident sysmodule could reliably claim the adapter, but it\n");
        lprintf("  would then have to reimplement GC input itself via hiddbg.\n");
    } else if (wins > 0) {
        lprintf("  Winnable but not reliable - unacceptable for a shipping driver.\n");
    } else {
        lprintf("  hid always wins. Homebrew cannot drive this adapter.\n");
    }
    lprintf("\n  Replug the adapter now to be safe.\n");
}

// ------------------------------------------------------ generic Q3 fallback ---

// hid holding the adapter blocks the Q3 test on the adapter itself, but Q3 is a
// property of the usb sysmodule, not of the device. Any interrupt-IN device hid
// ignores answers it just as well.
static void run_generic_test(void) {
    lprintf("\n[6] Q3 test on another USB device\n");
    lprintf("  Any USB input device hid ignores will do: a third-party HID\n");
    lprintf("  gamepad, an Xbox 360 pad, a USB mouse.\n");

    if (!confirm("  A = scan for a usable device, B = skip")) {
        lprintf("  skipped.\n");
        return;
    }

    UsbHsInterfaceFilter f;
    memset(&f, 0, sizeof(f));

    s32 total = 0;
    Result rc = usbHsQueryAvailableInterfaces(&f, g_ifaces, sizeof(g_ifaces), &total);
    if (R_FAILED(rc)) {
        // [7.0.0+] can reject an empty filter; fall back to the HID class.
        memset(&f, 0, sizeof(f));
        f.Flags = UsbHsInterfaceFilterFlags_bInterfaceClass;
        f.bInterfaceClass = 0x03;
        rc = usbHsQueryAvailableInterfaces(&f, g_ifaces, sizeof(g_ifaces), &total);
    }
    if (R_FAILED(rc)) {
        lprintf("  query failed: 0x%X\n", (unsigned)rc);
        return;
    }
    if (total <= 0) {
        lprintf("  no unclaimed USB interfaces found. Plug in a third-party\n");
        lprintf("  controller or a USB mouse and run this again.\n");
        return;
    }

    lprintf("  %d unclaimed interface(s) found.\n", (int)total);

    for (s32 i = 0; i < total && i < MAX_INTERFACES; i++) {
        const struct usb_endpoint_descriptor *in_p =
            find_interrupt_ep(g_ifaces[i].inf.input_endpoint_descs);
        if (!in_p) continue;

        lprintf("\n");
        dump_interface(&g_ifaces[i]);

        if (!confirm("  A = test this device, B = next")) continue;

        struct usb_endpoint_descriptor in_ep = *in_p;
        struct usb_endpoint_descriptor out_ep;
        memset(&out_ep, 0, sizeof(out_ep));

        UsbHsClientIfSession ifs;
        rc = usbHsAcquireUsbIf(&ifs, &g_ifaces[i]);
        if (R_FAILED(rc)) {
            lprintf("  acquire failed: 0x%X\n", (unsigned)rc);
            continue;
        }

        lprintf("\n  NOTE: an idle input device only reports when you use it.\n");
        lprintf("  Keep moving it during sampling or the timings are meaningless.\n");
        wait_for_a("  Press A to start.");

        run_timing_suite(&ifs, &in_ep, &out_ep, false);
        usbHsIfClose(&ifs);
        return;
    }

    lprintf("\n  no interrupt-IN device was selected.\n");
}

// -------------------------------------------------------------------- main ---

int main(int argc, char **argv) {
    (void)argc; (void)argv;

    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);

    g_log = fopen(LOG_PATH, "w");

    lprintf("gcprobe - GameCube adapter USB probe\n");
    lprintf("====================================\n");
    lprintf("log: %s\n", g_log ? LOG_PATH : "(unavailable, screen only)");
    lprintf("+ exits at any prompt.\n\n");

    Result rc = usbHsInitialize();
    if (R_FAILED(rc)) {
        lprintf("usbHsInitialize failed: 0x%X\n", (unsigned)rc);
        wait_for_a("Press A to exit.");
        cleanup_and_exit(0);
    }

    UsbHsInterfaceFilter filter;
    memset(&filter, 0, sizeof(filter));
    filter.Flags = UsbHsInterfaceFilterFlags_idVendor | UsbHsInterfaceFilterFlags_idProduct;
    filter.idVendor = GC_VID;
    filter.idProduct = GC_PID;

    // -- Q1/Q2: is the adapter there, and who owns it? ------------------------

    lprintf("[1] Looking for %04X:%04X ...\n", GC_VID, GC_PID);

    s32 total_all = 0;
    while (appletMainLoop()) {
        total_all = query(false, &filter);
        if (total_all > 0) break;

        padUpdate(&g_pad);
        if (padGetButtonsDown(&g_pad) & HidNpadButton_Plus) cleanup_and_exit(0);
        lprintf("  waiting for adapter (dock/hub port, BLACK plug, Wii U mode)...\r");
        svcSleepThread(500000000ULL);
    }

    lprintf("\nFound %d matching interface(s).\n\n", (int)total_all);
    for (s32 i = 0; i < total_all && i < MAX_INTERFACES; i++) dump_interface(&g_ifaces[i]);

    // Keep a copy: the next query overwrites the shared buffer.
    UsbHsInterface target = g_ifaces[0];
    const struct usb_endpoint_descriptor *in_p =
        find_interrupt_ep(target.inf.input_endpoint_descs);
    const struct usb_endpoint_descriptor *out_p =
        find_interrupt_ep(target.inf.output_endpoint_descs);

    if (!in_p) {
        lprintf("\nNo interrupt IN endpoint found - cannot continue.\n");
        wait_for_a("Press A to exit.");
        cleanup_and_exit(0);
    }

    struct usb_endpoint_descriptor in_ep = *in_p;
    struct usb_endpoint_descriptor out_ep;
    memset(&out_ep, 0, sizeof(out_ep));
    if (out_p) out_ep = *out_p;

    lprintf("\n[2] Ownership\n");
    s32 total_avail = query(true, &filter);
    lprintf("  all=%d available=%d\n", (int)total_all, (int)total_avail);

    if (total_avail <= 0) {
        lprintf("\n  Q1: interface is ACQUIRED by another process (hid).\n");
        lprintf("  Homebrew cannot open its endpoints, so a sys-con style\n");
        lprintf("  driver is impossible unless it wins the hotplug race.\n");
        lprintf("  Q3 cannot be tested while hid holds the adapter.\n");

        race_test(&filter);
        run_generic_test();
        wait_for_a("\nPress A to exit.");
        cleanup_and_exit(0);
    }

    lprintf("\n  Q1: interface is AVAILABLE - hid has not claimed it.\n");

    // -- Q3: does usb honour a client-supplied bInterval? ---------------------

    wait_for_a("Press A to acquire the adapter and start timing.");

    UsbHsClientIfSession ifs;
    rc = usbHsAcquireUsbIf(&ifs, &g_ifaces[0]);
    if (R_FAILED(rc)) {
        lprintf("\nusbHsAcquireUsbIf failed: 0x%X\n", (unsigned)rc);
        wait_for_a("Press A to exit.");
        cleanup_and_exit(0);
    }

    lprintf("\n[3] Timing\n");
    run_timing_suite(&ifs, &in_ep, &out_ep, true);
    usbHsIfClose(&ifs);

    lprintf("\n  hid never claimed the adapter, so a homebrew driver could own\n");
    lprintf("  it outright and pick its own polling interval.\n");

    wait_for_a("\nPress A to exit.");
    cleanup_and_exit(0);
    return 0;
}
