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

// Result of scanning usb's device-mapped memory for the live-looking adjacent
// xHCI contexts of the official adapter: interrupt IN 0x81 (37-byte packet)
// followed by interrupt OUT 0x02 (5-byte packet).
typedef enum {
    GcocEndpoint_Unknown = 0,
    GcocEndpoint_Programmed,  // only the configured target interval was found
    GcocEndpoint_Stock,       // only the stock 125 Hz interval was found
    GcocEndpoint_Mixed,       // target and stock/stale candidates both found
    GcocEndpoint_NotFound,    // no matching context pair (unplugged or unsupported)
    GcocEndpoint_Error,       // usb attach/read failed
} GcocEndpointState;

typedef struct {
    GcocState state;
    uint32_t  active_hz;        // rate currently written into usb (0 if none)
    uint64_t  site_addr;        // absolute address of the site in usb (0 if unknown)
    Result    last_rc;          // last libnx/kernel Result, for diagnostics
    GcocEndpointState endpoint_state;
    uint32_t  endpoint_hz;      // singular candidate rate, otherwise 0
    uint32_t  endpoint_mask;    // bit 3..6: all candidate xHCI intervals found
    Result    endpoint_rc;      // attach/read failure from the last verification
} GcocStatus;

// Attaches to the `usb` sysmodule and writes the targeted substitution for `rate_hz`
// (1000/500/250/125). Passing 125 or a disabled state restores Nintendo's
// original instructions byte-for-byte.
//
// Idempotent: recognises its own previous patch and rewrites in place. Verifies
// the bytes at the site are either stock or a prior patch before writing, and
// refuses on any mismatch. Always detaches from usb before returning.
//
// Returns the resulting status by value; also stores it for gcoc_patcher_status.
GcocStatus gcoc_patcher_apply(uint32_t rate_hz);

// Inspects device-mapped memory owned by usb for the adapter's xHCI endpoint
// context pair. This verifies the host-controller interval was programmed, not
// that every transfer completed at that cadence. Intended for an explicit
// post-replug diagnostic action because it briefly pauses only usb while reading.
GcocStatus gcoc_patcher_verify_endpoint(uint32_t configured_rate_hz);

// Returns the status of the most recent apply.
GcocStatus gcoc_patcher_status(void);

// Human-readable one-liner for a state, for logs and the overlay.
const char *gcoc_state_str(GcocState s);
const char *gcoc_endpoint_state_str(GcocEndpointState s);

#endif // GCOC_PATCHER_H
