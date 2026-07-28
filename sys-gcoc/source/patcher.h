#ifndef GCOC_PATCHER_H
#define GCOC_PATCHER_H

#include <stdint.h>
#include <switch.h>

// Outcome of the last patch attempt. Kept as a small enum so the overlay can
// render a precise status instead of a boolean.
typedef enum {
    GcocState_Unknown = 0,      // not attempted yet this boot
    GcocState_Applied,          // our patch is live at the requested rate
    GcocState_Stock,            // site found, but left at 125 Hz (rate=125 or disabled)
    GcocState_PatternNotFound,  // usb code did not contain the site: unsupported firmware
    GcocState_Ambiguous,        // site matched more than once: refused to write
    GcocState_AttachFailed,     // could not debug the usb process
    GcocState_WriteFailed,      // read/verify/write against usb failed
    GcocState_VerifyMismatch,   // bytes at the site were neither stock nor our patch
} GcocState;

typedef struct {
    GcocState state;
    uint32_t  active_hz;        // rate currently written into usb (0 if none)
    uint64_t  site_addr;        // absolute address of the site in usb (0 if unknown)
    Result    last_rc;          // last libnx/kernel Result, for diagnostics
} GcocStatus;

// Attaches to the `usb` sysmodule and writes the clamp for `rate_hz`
// (1000/500/250/125). Passing 125 or a disabled state writes the stock-
// equivalent clamp, which is a safe no-op used to prove the writer works.
//
// Idempotent: recognises its own previous patch and rewrites in place. Verifies
// the bytes at the site are either stock or a prior patch before writing, and
// refuses on any mismatch. Always detaches from usb before returning.
//
// Returns the resulting status by value; also stores it for gcoc_patcher_status.
GcocStatus gcoc_patcher_apply(uint32_t rate_hz);

// Returns the status of the most recent apply.
GcocStatus gcoc_patcher_status(void);

// Human-readable one-liner for a state, for logs and the overlay.
const char *gcoc_state_str(GcocState s);

#endif // GCOC_PATCHER_H
