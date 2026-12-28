/* A2-4098 stock 65C02 geometry benchmark driver (LLVM-MOS -Oz, a2emu65).
 * Parameter block at main:0x4000 (u8 fields):
 *   +0 mode (0 = geometry frames, 1 = Slot-1 FIFO bus transfer only)
 *   +1 mesh id  +2 frames  +3 vp (0 80x24, 2 280x192)
 *   +4 bus in bytes  +5..6 bus out bytes (u16 LE)
 * Geometry mode runs wpu_geom_ref_project() (the wpu_geom_ref.h CPU
 * reference, == wozcube_geom.h math) with the bench_geom_host angle
 * schedule. Bus mode writes/reads $C096 (WPU_RT_REG_FIFO) like the SDK
 * client. Halt marker: jmp $0780. Output: g_out[256]. */
#include <stdint.h>

#include "wpu_geom_ref.h"

volatile uint8_t g_out[256];
#define FIFO (*(volatile uint8_t *)0xC096u)

int main(void)
{
    const volatile uint8_t *par = (const volatile uint8_t *)0x4000u;
    uint8_t mode = par[0], mesh = par[1], frames = par[2], vp = par[3];
    uint8_t nin = par[4];
    uint16_t nout = (uint16_t)par[5] | ((uint16_t)par[6] << 8);
    uint8_t f;
    if (mode == 0) {
        const wpu_geom_mesh_t *m = &wpu_geom_meshes[mesh];
        int w = vp == 2 ? 280 : 80, h = vp == 2 ? 192 : 24;
        for (f = 0; f < frames; f++)
            wpu_geom_ref_project(m->v, m->nv, (uint8_t)(f * 2u),
                                 (uint8_t)(f * 4u), (uint8_t)(f + 1u), w, h,
                                 1, 1, (uint8_t *)g_out);
    } else {
        for (f = 0; f < frames; f++) {
            uint16_t i;
            for (i = 0; i < nin; i++)
                FIFO = g_out[i];
            for (i = 0; i < nout; i++)
                g_out[i & 255u] = FIFO;
        }
    }
    __asm__ volatile("jmp $0780");
    return 0;
}
