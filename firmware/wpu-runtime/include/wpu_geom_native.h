/* Native geometry ABI entry point (A2-4098); see wpu_geom_ref.h. */
#ifndef WPU_GEOM_NATIVE_H
#define WPU_GEOM_NATIVE_H
#include <stddef.h>
#include <stdint.h>
/* Returns response bytes (N*4) or 0 on reject; out_cap >= 256. */
size_t wpu_geom_native_exec(const uint8_t *in, size_t in_len, uint8_t *out,
                            size_t out_cap);
#endif
