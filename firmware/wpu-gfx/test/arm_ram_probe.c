/* A2-4279 SRAM footprint probe: one caller-owned arena with dual HGR shadows. */
#include "wpu_gfx_core.h"
wpu_gfx_ctx_t wpu_gfx_arena;
int main(void) { return (int)wpu_gfx_ctx_bytes(); }
