/* Benchmark-only native C/RP2350 reference for module id 0xA270 (A2-3803).
 *
 * RFC docs/architecture/wpu-dynamic-runtime-abi.md §3.9.2 tier 3:
 * compile-time firmware measurement variant selected by
 * -DWPU_RT_BENCH_NATIVE=1. It serves the same EXEC_BEGIN/CHUNK/END
 * lifecycle and input/output contract as the dynamic wpu_mod_v1 module so
 * the benchmark isolates VM interpreter overhead from native C work.
 * This is not a shipping ABI capability.
 */
#ifndef WPU_SUBSTR_NATIVE_H
#define WPU_SUBSTR_NATIVE_H

#include <stddef.h>
#include <stdint.h>

#ifndef WPU_SUBSTR_MODULE_ID
#define WPU_SUBSTR_MODULE_ID 0xA270u
#endif
#define WPU_SUBSTR_NATIVE_MAX_LITERAL 16u

typedef struct {
    uint8_t lit[WPU_SUBSTR_NATIVE_MAX_LITERAL];
    uint32_t lit_len;
    uint32_t count;
    uint8_t tail[WPU_SUBSTR_NATIVE_MAX_LITERAL];
    uint32_t tail_len;
} wpu_substr_native_t;

/* Return 0 on valid literal (1..16 bytes), -1 otherwise. */
int wpu_substr_native_begin(wpu_substr_native_t *s, const uint8_t *lit,
                            size_t lit_len);
void wpu_substr_native_chunk(wpu_substr_native_t *s, const uint8_t *in,
                             size_t len);
/* Writes count as 4-byte little-endian at out[0..3] when max_out_len >= 4,
 * matching the wpu_mod_v1 0xA270 output bytes, and returns count. */
uint32_t wpu_substr_native_end(wpu_substr_native_t *s, uint8_t *out,
                               size_t max_out_len);

#endif /* WPU_SUBSTR_NATIVE_H */
