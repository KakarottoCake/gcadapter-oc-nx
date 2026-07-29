// Host-side verification of the gcadapter-oc-nx patch logic.
//
// This runs the EXACT scan/build/apply code from common/gcoc_patch.h against a
// real flattened `usb` sysmodule image on a PC. It is how the risky part of the
// project - finding the site and generating correct bytes - is validated
// without a console. What it cannot check (whether hid then delivers faster, or
// whether the console stays stable) is hardware-gated and is gcprobe's job.
//
// Build:  cc -std=c11 -I../common test_patch.c -o test_patch
// Run:    ./test_patch <usb.bin> [more_images...]
//
// For each image it: locates the pattern, confirms uniqueness, builds the patch
// for every supported rate, applies the 1000Hz patch to a copy, and writes the
// 32 pre/post bytes so they can be disassembled and eye-checked.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gcoc_patch.h"

static uint8_t *read_file(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }

    uint8_t *buf = malloc((size_t)n);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f); free(buf); return NULL;
    }
    fclose(f);
    *out_size = (size_t)n;
    return buf;
}

static void hexline(const char *label, const uint8_t *p, size_t n) {
    printf("    %s ", label);
    for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
    printf("\n");
}

static int test_patch_codec(void) {
    int ok = 1;

    for (uint8_t iv = GCOC_INTERVAL_MIN; iv <= GCOC_INTERVAL_MAX; iv++) {
        uint8_t p[GCOC_PATCH_LEN];
        if (gcoc_build_patch(iv, p) != 0) {
            printf("FAIL: build_patch rejected interval %u\n", iv);
            ok = 0;
            continue;
        }

        uint8_t decoded = 0;
        if (!gcoc_is_applied(p, &decoded) || decoded != iv) {
            printf("FAIL: patch recognition round-trip for interval %u (decoded=%u)\n",
                   iv, decoded);
            ok = 0;
        }

        uint32_t cmpw = p[4] | (p[5] << 8) | (p[6] << 16) | ((uint32_t)p[7] << 24);
        uint32_t movw = p[8] | (p[9] << 8) | (p[10] << 16) | ((uint32_t)p[11] << 24);
        uint8_t cmp_imm = (cmpw >> 10) & 0xFFF;
        uint8_t mov_imm = (movw >> 5) & 0xFFFF;
        if (cmp_imm != GCOC_INTERVAL_125HZ || mov_imm != iv) {
            printf("FAIL: targeted encoding for interval %u (cmp=%u mov=%u)\n",
                   iv, cmp_imm, mov_imm);
            ok = 0;
        }
    }

    uint8_t synthetic[GCOC_PATCH_LEN * 3];
    memset(synthetic, 0xA5, sizeof(synthetic));
    memcpy(synthetic + GCOC_PATCH_LEN, GCOC_PATTERN, GCOC_PATCH_LEN);

    size_t off = 0;
    uint8_t applied = 0xFF;
    if (gcoc_find_site(synthetic, sizeof(synthetic), &off, &applied) != 1 ||
        off != GCOC_PATCH_LEN || applied != 0) {
        printf("FAIL: synthetic stock-site scan\n");
        ok = 0;
    }

    uint8_t patch[GCOC_PATCH_LEN];
    gcoc_build_patch(GCOC_INTERVAL_500HZ, patch);
    memcpy(synthetic + GCOC_PATCH_LEN, patch, GCOC_PATCH_LEN);
    if (gcoc_find_site(synthetic, sizeof(synthetic), &off, &applied) != 1 ||
        off != GCOC_PATCH_LEN || applied != GCOC_INTERVAL_500HZ) {
        printf("FAIL: synthetic applied-site scan\n");
        ok = 0;
    }

    // Build synthetic 32-byte and 64-byte xHCI context pairs matching the
    // adapter's IN/OUT endpoints, then confirm the verifier distinguishes rates.
    uint8_t contexts[256];
    memset(contexts, 0, sizeof(contexts));
    const uint8_t intervals[] = {GCOC_INTERVAL_500HZ, GCOC_INTERVAL_125HZ};
    const size_t bases[] = {0, 128};
    const size_t strides[] = {32, 64};
    for (size_t i = 0; i < 2; i++) {
        uint32_t in_dw0 = 1u | ((uint32_t)intervals[i] << 16);
        uint32_t in_dw1 = (7u << 3) | (37u << 16);
        uint32_t out_dw0 = 1u | ((uint32_t)intervals[i] << 16);
        uint32_t out_dw1 = (3u << 3) | (5u << 16);
        memcpy(contexts + bases[i], &in_dw0, sizeof(in_dw0));
        memcpy(contexts + bases[i] + 4, &in_dw1, sizeof(in_dw1));
        memcpy(contexts + bases[i] + strides[i], &out_dw0, sizeof(out_dw0));
        memcpy(contexts + bases[i] + strides[i] + 4, &out_dw1, sizeof(out_dw1));
    }

    uint32_t context_mask = gcoc_scan_context_buffer(contexts, sizeof(contexts));
    uint32_t expected_mask = (1u << GCOC_INTERVAL_500HZ) |
                             (1u << GCOC_INTERVAL_125HZ);
    if (context_mask != expected_mask) {
        printf("FAIL: endpoint-context scan (mask=0x%x expected=0x%x)\n",
               context_mask, expected_mask);
        ok = 0;
    }

    // A wrong packet size must not be accepted.
    contexts[4 + 2] = 38;
    contexts[4 + 3] = 0;
    context_mask = gcoc_scan_context_buffer(contexts, 96);
    if (context_mask != 0) {
        printf("FAIL: endpoint-context scan accepted wrong packet size\n");
        ok = 0;
    }

    printf("codec self-test: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

static int test_image(const char *path) {
    printf("=== %s ===\n", path);

    size_t size = 0;
    uint8_t *image = read_file(path, &size);
    if (!image) return 1;
    printf("  %zu bytes\n", size);

    size_t off = 0;
    int rc = gcoc_find_pattern(image, size, &off);
    if (rc == 0) {
        printf("  FAIL: pattern not found (unsupported firmware)\n");
        free(image);
        return 1;
    }
    if (rc < 0) {
        printf("  FAIL: pattern found more than once (ambiguous, would refuse to patch)\n");
        free(image);
        return 1;
    }
    printf("  pattern found, unique, at 0x%zx\n", off);

    hexline("original:", image + off, GCOC_PATCH_LEN);

    // Build the patch for every rate and show the bytes.
    static const uint32_t rates[] = {1000, 500, 250, 125};
    int ok = 1;
    for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++) {
        uint8_t interval = gcoc_interval_for_hz(rates[r]);
        uint8_t patch[GCOC_PATCH_LEN];
        if (gcoc_build_patch(interval, patch) != 0) {
            printf("  FAIL: build_patch(%u) rejected interval %u\n", rates[r], interval);
            ok = 0;
            continue;
        }
        char label[32];
        snprintf(label, sizeof(label), "%4uHz (int=%u):", rates[r], interval);
        hexline(label, patch, GCOC_PATCH_LEN);
    }

    // Apply the 1000Hz patch to a copy and re-scan: the pattern must be gone,
    // proving the write landed and is not self-matching.
    uint8_t patch1000[GCOC_PATCH_LEN];
    gcoc_build_patch(GCOC_INTERVAL_1000HZ, patch1000);
    memcpy(image + off, patch1000, GCOC_PATCH_LEN);

    size_t off2 = 0;
    int rc2 = gcoc_find_pattern(image, size, &off2);
    if (rc2 == 0) {
        printf("  post-patch: pattern gone (as expected)\n");
    } else {
        printf("  WARN: pattern still present after patch (rc=%d)\n", rc2);
        ok = 0;
    }

    // Round-trip the encoder: rebuild each rate and confirm the target MOVZ
    // decodes back to the intended interval while the stock comparison stays 6.
    for (uint8_t iv = GCOC_INTERVAL_MIN; iv <= GCOC_INTERVAL_MAX; iv++) {
        uint8_t p[GCOC_PATCH_LEN];
        gcoc_build_patch(iv, p);
        uint32_t cmpw = p[4] | (p[5] << 8) | (p[6] << 16) | ((uint32_t)p[7] << 24);
        uint32_t movw = p[8] | (p[9] << 8) | (p[10] << 16) | ((uint32_t)p[11] << 24);
        uint8_t mov_imm = (movw >> 5) & 0xFFFF;
        uint8_t cmp_imm = (cmpw >> 10) & 0xFFF;
        if (mov_imm != iv || cmp_imm != GCOC_INTERVAL_125HZ) {
            printf("  FAIL: encode round-trip for interval %u (mov=%u cmp=%u)\n",
                   iv, mov_imm, cmp_imm);
            ok = 0;
        }
    }
    if (ok) printf("  encoder round-trip: all intervals OK\n");

    free(image);
    printf("  %s\n\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    int failures = test_patch_codec();

    if (argc < 2) {
        printf("No firmware image supplied; codec-only validation complete.\n");
        return failures ? 1 : 0;
    }

    for (int i = 1; i < argc; i++) failures += test_image(argv[i]);

    printf("%s: %d image(s), %d failure(s)\n",
           failures ? "RESULT FAIL" : "RESULT PASS", argc - 1, failures);
    return failures ? 1 : 0;
}
