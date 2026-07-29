// Shared patch definitions for gcadapter-oc-nx.
//
// This header is the single source of truth for *what* gets patched. It is
// compiled unchanged into both the sysmodule (which applies it to the live
// `usb` process) and the host-side test harness (which applies it to a firmware
// image on a PC and disassembles the result). Keeping one definition means the
// thing tested on PC is byte-for-byte the thing shipped.
//
// See docs/patches.md for the derivation. In short: the `usb` sysmodule writes
// an endpoint's xHCI Interval into Endpoint Context DWORD0 with a `ldrb`/`bfi`
// pair. We replace a 32-byte (8-instruction) window around it with a targeted
// substitution:
//
//     if (interval == 6) interval = TARGET
//
// Six is the xHCI interval exponent for the adapter's stock 8 ms period. The
// previous global clamp changed every slower periodic endpoint on the console,
// including unrelated interrupt and isochronous devices. Restricting the
// substitution to stock-8-ms endpoints is not as strong as a VID/PID check, but
// it is the narrowest safe condition available in this eight-instruction site.

#ifndef GCOC_PATCH_H
#define GCOC_PATCH_H

#include <stddef.h>
#include <stdint.h>

// xHCI interval exponents. period = 2^exp * 125us.
//   3 -> 1ms   -> 1000 Hz
//   4 -> 2ms   ->  500 Hz
//   5 -> 4ms   ->  250 Hz
//   6 -> 8ms   ->  125 Hz  (the GameCube adapter's stock bInterval)
#define GCOC_INTERVAL_1000HZ 3
#define GCOC_INTERVAL_500HZ  4
#define GCOC_INTERVAL_250HZ  5
#define GCOC_INTERVAL_125HZ  6

#define GCOC_INTERVAL_MIN 3  // full-speed USB floor: 1ms is the fastest a FS bus polls
#define GCOC_INTERVAL_MAX 6

#define GCOC_PATCH_LEN 32

// The unpatched 32-byte window in the `usb` sysmodule's .text. Verified
// byte-identical across firmware 16.0.3 and 20.5.4, and unique within each
// image (see docs/patches.md). The scanner requires an exact, unique match
// before it will write anything.
//
//   ldr  w11, [x22]              ; DWORD0 (endpoint context was just zeroed)
//   and  w11, w11, #0xfffffff8
//   orr  w11, w11, #0x1
//   str  w11, [x22]
//   ldrb w11, [x19, #6]          ; the endpoint's xHCI interval exponent
//   ldr  w12, [x22]
//   bfi  w12, w11, #16, #8       ; DWORD0[23:16] = Interval
//   str  w12, [x22]
static const uint8_t GCOC_PATTERN[GCOC_PATCH_LEN] = {
    0xcb, 0x02, 0x40, 0xb9, 0x6b, 0x71, 0x1d, 0x12,
    0x6b, 0x01, 0x00, 0x32, 0xcb, 0x02, 0x00, 0xb9,
    0x6b, 0x1a, 0x40, 0x39, 0xcc, 0x02, 0x40, 0xb9,
    0x6c, 0x1d, 0x10, 0x33, 0xcc, 0x02, 0x00, 0xb9,
};

// Optional wildcard mask for the pattern: 0xFF = must match, 0x00 = ignore.
// Currently fully exact because the window is stable; kept so a future firmware
// that shifts a register can be accommodated by masking a byte rather than
// forking the pattern.
static const uint8_t GCOC_PATTERN_MASK[GCOC_PATCH_LEN] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
};

// The replacement window, changing only stock 8 ms endpoints:
//
//   ldrb w12, [x19, #6]
//   cmp  w12, #6
//   mov  w11, #TARGET
//   csel w12, w11, w12, eq       ; only 6 (8 ms) becomes TARGET
//   mov  w11, #1                 ; reproduce the original DWORD0 = 1
//   bfi  w11, w12, #16, #8
//   str  w11, [x22]
//   nop
//
// Only w11/w12 are written, which are exactly the registers the original window
// already clobbers, so nothing downstream is disturbed. TARGET is encoded only
// in the `mov w11`; the comparison always remains the stock exponent 6.
//
// Base bytes are the assembled TARGET=6 form; gcoc_build_patch() replaces the
// MOVZ immediate.
static const uint8_t GCOC_REPLACE_BASE[GCOC_PATCH_LEN] = {
    0x6c, 0x1a, 0x40, 0x39, 0x9f, 0x19, 0x00, 0x71,
    0xcb, 0x00, 0x80, 0x52, 0x6c, 0x01, 0x8c, 0x1a,
    0x2b, 0x00, 0x80, 0x52, 0x8b, 0x1d, 0x10, 0x33,
    0xcb, 0x02, 0x00, 0xb9, 0x1f, 0x20, 0x03, 0xd5,
};

// Fills GCOC_REPLACE_BASE with `interval` and writes 32 bytes to out.
// Returns 0 on success, non-zero if interval is out of range.
//
// The encoded field:
//   offset 8  : `mov w11, #imm`  -> AArch64 MOVZ, imm16 at bits [20:5]
// Rather than re-derive the encodings, we patch the immediate fields of the
// known-good base instructions, which keeps this dependency-free and exact.
static inline int gcoc_build_patch(uint8_t interval, uint8_t out[GCOC_PATCH_LEN]) {
    if (interval < GCOC_INTERVAL_MIN || interval > GCOC_INTERVAL_MAX) return -1;

    for (size_t i = 0; i < GCOC_PATCH_LEN; i++) out[i] = GCOC_REPLACE_BASE[i];

    // Read the two 32-bit little-endian instructions, replace their immediate,
    // write them back. imm is 3..6, well within both fields.
    uint32_t movw = (uint32_t)out[8] | ((uint32_t)out[9] << 8) |
                    ((uint32_t)out[10] << 16) | ((uint32_t)out[11] << 24);
    movw = (movw & ~(0xFFFFu << 5)) | ((uint32_t)interval << 5);
    out[8] = movw & 0xFF; out[9] = (movw >> 8) & 0xFF;
    out[10] = (movw >> 16) & 0xFF; out[11] = (movw >> 24) & 0xFF;

    return 0;
}

// Scans `image` (size bytes) for the unique pattern. On success sets *out_off to
// the offset and returns 1. Returns 0 if not found, and -1 if found more than
// once (which must abort the patch: an ambiguous match means the pattern is no
// longer a safe anchor on this firmware).
static inline int gcoc_find_pattern(const uint8_t *image, size_t size, size_t *out_off) {
    if (size < GCOC_PATCH_LEN) return 0;

    size_t found_off = 0;
    int found = 0;

    for (size_t i = 0; i + GCOC_PATCH_LEN <= size; i++) {
        int match = 1;
        for (size_t j = 0; j < GCOC_PATCH_LEN; j++) {
            if ((image[i + j] & GCOC_PATTERN_MASK[j]) !=
                (GCOC_PATTERN[j] & GCOC_PATTERN_MASK[j])) {
                match = 0;
                break;
            }
        }
        if (match) {
            if (found) return -1; // ambiguous: refuse to patch
            found = 1;
            found_off = i;
        }
    }

    if (!found) return 0;
    *out_off = found_off;
    return 1;
}

// True if the 32 bytes at p look like a patch we previously applied: they match
// GCOC_REPLACE_BASE everywhere except the two immediate fields (bytes 4..11),
// which hold the rate. Lets the patcher recognise its own work and rewrite a
// different rate idempotently, without mistaking unrelated code for its site.
static inline int gcoc_is_applied(const uint8_t *p, uint8_t *out_interval) {
    for (size_t i = 0; i < GCOC_PATCH_LEN; i++) {
        if (i >= 8 && i < 12) continue; // the MOVZ immediate region
        if (p[i] != GCOC_REPLACE_BASE[i]) return 0;
    }
    // Recover the target interval from the MOVZ immediate.
    uint32_t movw = p[8] | (p[9] << 8) | (p[10] << 16) | ((uint32_t)p[11] << 24);
    uint8_t mov_imm = (movw >> 5) & 0xFFFF;
    if (mov_imm < GCOC_INTERVAL_MIN || mov_imm > GCOC_INTERVAL_MAX) return 0;
    if (out_interval) *out_interval = mov_imm;
    return 1;
}

// Finds our patch site in an image whether it is stock or already patched.
// Sets *out_off and, if already patched, *out_applied to the current interval
// (0 if stock). Returns 1 found, 0 not found, -1 ambiguous.
static inline int gcoc_find_site(const uint8_t *image, size_t size,
                                 size_t *out_off, uint8_t *out_applied) {
    // Prefer the stock pattern (the common case at boot).
    int rc = gcoc_find_pattern(image, size, out_off);
    if (rc == 1) { if (out_applied) *out_applied = 0; return 1; }
    if (rc == -1) return -1;

    // Not stock: look for our own applied patch.
    if (size < GCOC_PATCH_LEN) return 0;
    size_t found_off = 0; int found = 0; uint8_t iv = 0, cur = 0;
    for (size_t i = 0; i + GCOC_PATCH_LEN <= size; i++) {
        if (gcoc_is_applied(image + i, &cur)) {
            if (found) return -1;
            found = 1; found_off = i; iv = cur;
        }
    }
    if (!found) return 0;
    *out_off = found_off;
    if (out_applied) *out_applied = iv;
    return 1;
}

// Maps a Hz value to its xHCI interval exponent, or 0 if unsupported.
static inline uint8_t gcoc_interval_for_hz(uint32_t hz) {
    switch (hz) {
        case 1000: return GCOC_INTERVAL_1000HZ;
        case 500:  return GCOC_INTERVAL_500HZ;
        case 250:  return GCOC_INTERVAL_250HZ;
        case 125:  return GCOC_INTERVAL_125HZ;
        default:   return 0;
    }
}

static inline uint32_t gcoc_hz_for_interval(uint8_t interval) {
    switch (interval) {
        case GCOC_INTERVAL_1000HZ: return 1000;
        case GCOC_INTERVAL_500HZ:  return 500;
        case GCOC_INTERVAL_250HZ:  return 250;
        case GCOC_INTERVAL_125HZ:  return 125;
        default:                   return 0;
    }
}

// Portable helpers used by the on-console verifier and host tests. An xHCI
// endpoint context begins with DWORD0/DWORD1. For the official adapter, endpoint
// 0x81 is interrupt-IN (type 7, 37-byte max packet) and the adjacent 0x02 is
// interrupt-OUT (type 3, 5-byte max packet).
static inline uint32_t gcoc_load_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int gcoc_endpoint_context_matches(const uint8_t *p,
                                                uint32_t packet_size,
                                                uint32_t endpoint_type,
                                                uint8_t *out_interval) {
    uint32_t dw0 = gcoc_load_u32(p);
    uint32_t dw1 = gcoc_load_u32(p + 4);
    uint32_t state = dw0 & 0x7;
    uint32_t interval = (dw0 >> 16) & 0xFF;
    uint32_t type = (dw1 >> 3) & 0x7;
    uint32_t max_packet = (dw1 >> 16) & 0xFFFF;

    if (state != 1 || type != endpoint_type || max_packet != packet_size)
        return 0;
    if (interval < GCOC_INTERVAL_MIN || interval > GCOC_INTERVAL_MAX)
        return 0;
    if (out_interval) *out_interval = (uint8_t)interval;
    return 1;
}

// Returns a bitmask where bit N means a matching adapter context pair with
// xHCI interval N was found. Supports both xHCI context sizes.
static inline uint32_t gcoc_scan_context_buffer(const uint8_t *buf, size_t size) {
    uint32_t mask = 0;
    static const size_t strides[] = {32, 64};

    for (size_t off = 0; off + 40 <= size; off += 4) {
        uint8_t in_interval = 0;
        if (!gcoc_endpoint_context_matches(buf + off, 37, 7, &in_interval))
            continue;

        for (size_t i = 0; i < sizeof(strides) / sizeof(strides[0]); i++) {
            size_t stride = strides[i];
            if (off + stride + 8 > size) continue;

            uint8_t out_interval = 0;
            if (gcoc_endpoint_context_matches(buf + off + stride, 5, 3,
                                              &out_interval) &&
                out_interval == in_interval) {
                mask |= (1u << in_interval);
            }
        }
    }
    return mask;
}

#endif // GCOC_PATCH_H
