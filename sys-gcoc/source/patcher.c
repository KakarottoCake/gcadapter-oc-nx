#include "patcher.h"

#include <string.h>

#include "gcoc_patch.h"
#include "log.h"

// Program ID of the `usb` sysmodule (switchbrew Title_list). This is the process
// that programs the xHCI endpoint context, so it owns the polling interval.
#define USB_PROGRAM_ID 0x0100000000000006ULL

// Scan the target's code in bounded chunks so we never allocate the whole .text.
// 1 MiB with a small overlap comfortably covers usb's ~430 KiB .text in one go,
// but the loop is general.
#define SCAN_CHUNK 0x100000
#define SCAN_OVERLAP (GCOC_PATCH_LEN - 1)
#define VERIFY_OVERLAP 95 // 32-byte context + possible 64-byte stride - 1

static GcocStatus g_status = {
    .state = GcocState_Unknown,
    .endpoint_state = GcocEndpoint_Unknown,
};

const char *gcoc_state_str(GcocState s) {
    switch (s) {
        case GcocState_Applied:         return "applied";
        case GcocState_Stock:           return "stock (125 Hz)";
        case GcocState_PatternNotFound: return "unsupported firmware (pattern not found)";
        case GcocState_Ambiguous:       return "ambiguous match (refused)";
        case GcocState_AttachFailed:    return "could not attach to usb";
        case GcocState_WriteFailed:     return "write failed";
        case GcocState_VerifyMismatch:  return "unexpected bytes at site";
        case GcocState_Unknown:
        default:                        return "not attempted";
    }
}

const char *gcoc_endpoint_state_str(GcocEndpointState s) {
    switch (s) {
        case GcocEndpoint_Programmed: return "target programmed";
        case GcocEndpoint_Stock:      return "still stock (replug, then verify)";
        case GcocEndpoint_Mixed:      return "mixed candidates (inconclusive)";
        case GcocEndpoint_NotFound:   return "adapter context not found";
        case GcocEndpoint_Error:      return "verification failed";
        case GcocEndpoint_Unknown:
        default:                      return "not verified";
    }
}

GcocStatus gcoc_patcher_status(void) { return g_status; }

// Scans one CodeStatic region for the site. On a hit, reads the 32 bytes back
// from the process (the scan buffer may be stale after chunk reuse) and returns
// the absolute address plus whether it is already our patch.
static bool scan_region(Handle debug, u64 base, u64 size, u8 *buf,
                        u64 *out_addr, u8 *out_applied, Result *out_rc) {
    u64 pos = 0;
    while (pos < size) {
        u64 want = size - pos;
        if (want > SCAN_CHUNK) want = SCAN_CHUNK;

        Result rc = svcReadDebugProcessMemory(buf, debug, base + pos, want);
        if (R_FAILED(rc)) { *out_rc = rc; return false; }

        size_t off = 0;
        u8 applied = 0;
        int found = gcoc_find_site(buf, want, &off, &applied);
        if (found == -1) { *out_rc = 0; *out_addr = 0; *out_applied = 0xFF; return true; } // ambiguous sentinel
        if (found == 1) {
            *out_addr = base + pos + off;
            *out_applied = applied;
            *out_rc = 0;
            return true;
        }

        if (want < SCAN_CHUNK) break;
        pos += SCAN_CHUNK - SCAN_OVERLAP; // overlap so a straddling match is not missed
    }
    *out_rc = 0;
    return false; // not in this region
}

// Find usb without debug-attaching to every process. DebugActiveProcess pauses
// its target, so probing processes one-by-one could briefly stop hid while it
// owns the GameCube adapter. pm:info maps the kernel-sourced PID to a program ID
// without taking control of the process; we debug-attach only after finding usb.
static Result attach_usb(Handle *out_debug) {
    *out_debug = INVALID_HANDLE;

    static u64 pids[0x60];
    s32 num = 0;
    Result rc = svcGetProcessList(&num, pids, (s32)(sizeof(pids) / sizeof(pids[0])));
    if (R_FAILED(rc)) { gcoc_log("svcGetProcessList failed: 0x%x", rc); return rc; }

    rc = pminfoInitialize();
    if (R_FAILED(rc)) {
        gcoc_log("pminfoInitialize failed: 0x%x", rc);
        return rc;
    }

    u64 usb_pid = 0;
    for (s32 i = 0; i < num; i++) {
        u64 program_id = 0;
        if (R_SUCCEEDED(pminfoGetProgramId(&program_id, pids[i])) &&
            program_id == USB_PROGRAM_ID) {
            usb_pid = pids[i];
            break;
        }
    }
    pminfoExit();

    if (!usb_pid) {
        gcoc_log("usb process (0x%016llx) not found among %d processes", USB_PROGRAM_ID, num);
        return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    }

    rc = svcDebugActiveProcess(out_debug, usb_pid);
    if (R_FAILED(rc))
        gcoc_log("svcDebugActiveProcess(usb pid=0x%lx) failed: 0x%x", usb_pid, rc);
    else
        gcoc_log("attached only to usb: pid=0x%lx", usb_pid);
    return rc;
}

GcocStatus gcoc_patcher_apply(uint32_t rate_hz) {
    GcocStatus st = g_status;
    st.state = GcocState_Unknown;
    st.active_hz = 0;
    st.site_addr = 0;
    st.last_rc = 0;
    st.endpoint_state = GcocEndpoint_Unknown;
    st.endpoint_hz = 0;
    st.endpoint_mask = 0;
    st.endpoint_rc = 0;

    uint8_t interval = gcoc_interval_for_hz(rate_hz);
    if (interval == 0) {
        // Unsupported rate: treat as stock so we never write garbage.
        interval = GCOC_INTERVAL_125HZ;
        rate_hz = 125;
    }

    Handle debug = INVALID_HANDLE;
    Result rc = attach_usb(&debug);
    if (R_FAILED(rc)) {
        st.state = GcocState_AttachFailed; st.last_rc = rc; g_status = st; return st;
    }

    // Walk the address space, scanning CodeStatic (.text) regions for the site.
    static u8 buf[SCAN_CHUNK];
    u64 site = 0;
    bool located = false, ambiguous = false;

    u64 scan_addr = 0;
    while (true) {
        MemoryInfo mi = {0};
        u32 pageinfo = 0;
        rc = svcQueryDebugProcessMemory(&mi, &pageinfo, debug, scan_addr);
        if (R_FAILED(rc)) break;

        if ((mi.type & MemState_Type) == MemType_CodeStatic && mi.size > 0) {
            Result srrc = 0;
            u64 hit = 0; u8 ap = 0;
            if (scan_region(debug, mi.addr, mi.size, buf, &hit, &ap, &srrc)) {
                if (ap == 0xFF) { ambiguous = true; break; }
                site = hit; located = true; break;
            }
            if (R_FAILED(srrc)) { rc = srrc; }
        }

        u64 next = mi.addr + mi.size;
        if (next <= scan_addr) break; // no progress / wrapped: stop
        scan_addr = next;
    }

    if (ambiguous) {
        svcCloseHandle(debug);
        gcoc_log("pattern matched more than once - refusing to patch");
        st.state = GcocState_Ambiguous; st.last_rc = 0; g_status = st; return st;
    }
    if (!located) {
        svcCloseHandle(debug);
        gcoc_log("pattern not found in usb .text (rc=0x%x)", rc);
        st.state = GcocState_PatternNotFound; st.last_rc = rc; g_status = st; return st;
    }

    st.site_addr = site;

    // Re-read the exact site and verify it is stock or our own patch before writing.
    u8 cur[GCOC_PATCH_LEN];
    rc = svcReadDebugProcessMemory(cur, debug, site, GCOC_PATCH_LEN);
    if (R_FAILED(rc)) {
        svcCloseHandle(debug);
        st.state = GcocState_WriteFailed; st.last_rc = rc; g_status = st; return st;
    }

    bool is_stock = (memcmp(cur, GCOC_PATTERN, GCOC_PATCH_LEN) == 0);
    u8 cur_iv = 0;
    bool is_ours = gcoc_is_applied(cur, &cur_iv);
    if (!is_stock && !is_ours) {
        svcCloseHandle(debug);
        gcoc_log("site bytes are neither stock nor ours - aborting");
        st.state = GcocState_VerifyMismatch; st.last_rc = 0; g_status = st; return st;
    }

    // Build the targeted patch, or restore Nintendo's exact original code for
    // stock/disabled. A 125 Hz clamp is not equivalent to stock because it also
    // changes unrelated endpoints slower than 8 ms.
    u8 patch[GCOC_PATCH_LEN];
    if (interval == GCOC_INTERVAL_125HZ)
        memcpy(patch, GCOC_PATTERN, GCOC_PATCH_LEN);
    else
        gcoc_build_patch(interval, patch);

    if (memcmp(cur, patch, GCOC_PATCH_LEN) == 0) {
        // Already exactly what we want; nothing to write.
        svcCloseHandle(debug);
        st.active_hz = rate_hz;
        st.state = (interval == GCOC_INTERVAL_125HZ) ? GcocState_Stock : GcocState_Applied;
        g_status = st;
        gcoc_log("site already at %u Hz - no write needed", rate_hz);
        return st;
    }

    rc = svcWriteDebugProcessMemory(debug, patch, site, GCOC_PATCH_LEN);
    if (R_FAILED(rc)) {
        svcCloseHandle(debug);
        gcoc_log("svcWriteDebugProcessMemory failed: 0x%x", rc);
        st.state = GcocState_WriteFailed; st.last_rc = rc; g_status = st; return st;
    }

    // Read back to confirm the write landed.
    u8 check[GCOC_PATCH_LEN];
    rc = svcReadDebugProcessMemory(check, debug, site, GCOC_PATCH_LEN);
    svcCloseHandle(debug); // detach (and resume usb) regardless of readback result

    if (R_FAILED(rc) || memcmp(check, patch, GCOC_PATCH_LEN) != 0) {
        gcoc_log("write verify failed (rc=0x%x)", rc);
        st.state = GcocState_WriteFailed; st.last_rc = rc; g_status = st; return st;
    }

    st.active_hz = rate_hz;
    st.state = (interval == GCOC_INTERVAL_125HZ) ? GcocState_Stock : GcocState_Applied;
    g_status = st;
    gcoc_log("patched usb at 0x%lx -> %u Hz (interval %u)", site, rate_hz, interval);
    return st;
}

GcocStatus gcoc_patcher_verify_endpoint(uint32_t configured_rate_hz) {
    GcocStatus st = g_status;
    st.endpoint_state = GcocEndpoint_Unknown;
    st.endpoint_hz = 0;
    st.endpoint_mask = 0;
    st.endpoint_rc = 0;

    uint8_t target = gcoc_interval_for_hz(configured_rate_hz);
    if (!target) target = GCOC_INTERVAL_125HZ;

    Handle debug = INVALID_HANDLE;
    Result rc = attach_usb(&debug);
    if (R_FAILED(rc)) {
        st.endpoint_state = GcocEndpoint_Error;
        st.endpoint_rc = rc;
        g_status = st;
        return st;
    }

    static u8 buf[SCAN_CHUNK];
    uint64_t scan_addr = 0;
    uint32_t found_mask = 0;

    while (true) {
        MemoryInfo mi = {0};
        u32 pageinfo = 0;
        rc = svcQueryDebugProcessMemory(&mi, &pageinfo, debug, scan_addr);
        if (R_FAILED(rc)) break;

        // xHCI contexts are DMA-visible allocations: readable by usb and mapped
        // into the controller's device address space. Restricting the scan to
        // these mappings avoids mistaking ordinary heap data for a live context.
        if ((mi.perm & Perm_R) && (mi.attr & MemAttr_IsDeviceMapped) && mi.size > 0) {
            uint64_t pos = 0;
            while (pos < mi.size) {
                uint64_t want = mi.size - pos;
                if (want > SCAN_CHUNK) want = SCAN_CHUNK;

                rc = svcReadDebugProcessMemory(buf, debug, mi.addr + pos, want);
                if (R_FAILED(rc)) break;
                found_mask |= gcoc_scan_context_buffer(buf, (size_t)want);

                if (want < SCAN_CHUNK) break;
                pos += SCAN_CHUNK - VERIFY_OVERLAP;
            }
            if (R_FAILED(rc)) break;
        }

        uint64_t next = mi.addr + mi.size;
        if (next <= scan_addr) break;
        scan_addr = next;
    }

    svcCloseHandle(debug);

    st.endpoint_mask = found_mask;
    if (R_FAILED(rc)) {
        st.endpoint_state = GcocEndpoint_Error;
        st.endpoint_rc = rc;
    } else if (!found_mask) {
        st.endpoint_state = GcocEndpoint_NotFound;
    } else if (found_mask == (1u << target)) {
        st.endpoint_state = GcocEndpoint_Programmed;
        st.endpoint_hz = gcoc_hz_for_interval(target);
    } else if (found_mask == (1u << GCOC_INTERVAL_125HZ)) {
        st.endpoint_state = GcocEndpoint_Stock;
        st.endpoint_hz = 125;
    } else {
        st.endpoint_state = GcocEndpoint_Mixed;
    }

    g_status = st;
    gcoc_log("endpoint verify: state=%s mask=0x%x rate=%u rc=0x%x",
             gcoc_endpoint_state_str(st.endpoint_state), found_mask,
             st.endpoint_hz, st.endpoint_rc);
    return st;
}
