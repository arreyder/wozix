/* Native Cortex-M33 (benchmark/oracle) implementation of the A2-4098
 * geometry request ABI: the same wpu_geom_ref.h C99 code compiled for
 * the RP2350 (arm-none-eabi-gcc -Os -mcpu=cortex-m33) or the host. */
#include "wpu_geom_native.h"

#include "wpu_geom_ref.h"

size_t wpu_geom_native_exec(const uint8_t *in, size_t in_len, uint8_t *out,
                            size_t out_cap)
{
    if (out == NULL || out_cap < 4u * WPU_GEOM_MAX_VERTS)
        return 0;
    return wpu_geom_ref_exec(in, in_len, out);
}
