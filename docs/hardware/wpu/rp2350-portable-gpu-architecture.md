# Portable RP2350 Graphics Coprocessor — Architecture & Phased Integration (Slice C1)

- **Task:** A2-4243 + A2-4279 + A2-4280 (gh#118, gh#99; A2-4283 doc sync; HOST-only, zero kernel bytes, zero flashing, no PR yet)
- **Code:** `firmware/wpu-gfx/` (`include/wpu_gfx_hal.h`, `include/wpu_gfx_core.h`, `src/wpu_gfx_core.c`)
- **Base:** `d53eec5cc221a41face44b00f8225547859da5cd`

## 1. HAL isolation: one core, three transports

The rendering core is board-agnostic C99 with zero heap and zero pin/electrical
assumptions. A board layer binds one `wpu_gfx_hal_t` (capabilities + submit/poll/cancel):

| Board | Caps | Transport truth source |
|---|---|---|
| A2Pico2 Slot-1 (reference target) | async submit, poll, event, optional IRQ, burst FIFO | `wpu_a2pico2_slot1_fast.h` register mailbox + FIFO page |
| Open CoGS Slot-6 (expanded target) | async submit, poll, burst FIFO | `docs/research/open-cogs-phase0-audit.md` — shared A/D bus PIO; **not** assumed identical wiring/electricals to A2Pico2 |
| Open CoGS net-FB (gh#119) | async submit, poll, event, remote-FB | W5500 packet sink; no slot IRQ involved. **Parked on Backlog per owner directive** until local CRT-first (#110/#118) is qualified. |

IRQ is an explicit capability bit, never assumed: CoGS GPIO18 is active-high at the
GPIO while the existing WPU BSP convention is active-low (phase-0 audit §2.1), so a
board binding must state polarity itself. Async pipelining contract: `submit` queues a
seq-tagged span batch and returns `BUSY` under backpressure (never overwrites);
`poll(seq)` reports completion; an optional event/IRQ (gh#106-class) may wake the
submitter, but polling alone is always correct. Double-buffered rendering lets frame
N+1 rasterize on the RP2350 while batch N drains.

## 2. Core pipeline (all elements host-proven in Slice C1)

- **Resources:** owner-scoped, generation-tagged 32-bit handles
  (`kind<<28 | gen<<8 | slot`, gh#102 discipline) for meshes
  (vertices/edges/triangles), 8-bit textures, and framebuffers. Stale or
  wrong-owner handles are rejected; `owner_exit` invalidates every handle of an
  owner (process-exit/cancel teardown). Storage is a caller-owned static arena:
  no malloc anywhere in the core. Default static pool limits are compile-time
  `#ifndef`-overridable (`WPU_GFX_MAX_SLOTS=16`, `WPU_GFX_MAX_MESH_VERTS=64`,
  `WPU_GFX_MAX_MESH_TRIS=128`, `WPU_GFX_MAX_TEXELS=1024` per slot; larger
  profiles can raise them at build time). Both 280×192 off-screen framebuffers
  are packed 4-bpp (`WPU_GFX_FB_BYTES=26,880` each; low nibble even pixel, high
  nibble odd) and the full 16-bit Z-buffer is retained.
- **Transform:** fixed-point rotation bit-identical in arithmetic to
  `wpu_geom_ref.h` (256-entry sin LUT, `>>7` per stage, depth `180+rz` clamped
  ≥ 40), then a 280×192 projection using the same 0.9/1.5 scale factors as the
  80×24 legacy path. Guard-band rejection skips primitives far outside the
  viewport; span/line rasterizers clip to the viewport.
- **Demo 1 (wireframe):** Bresenham edges — `torus32` (64 edges) is pixel-deterministic.
- **Demo 2 (solid):** scanline flat-shaded triangles with backface culling by
  rotated-normal sign, angle-normalized shading (independent of triangle area,
  integer-sqrt), 16-bit Z-buffer, optional 4×4 Bayer dithering.
- **Demo 3 (gh#94 foundation):** `wpu_gfx_render_maze` — synthetic receding
  corridor (nested wall rectangles + floor/ceiling diagonals) animated per frame;
  a real maze renderer consumes the same solid pipeline.
- **Native encoders (gh#99):** HGR 280×192 into the exact Apple II interleave
  (row offset = `(y&7)*1024 + ((y>>3)&1)*128 + ((y>>4)&3)*256 + (y>>6)*40 + x/7`,
  per `apps/common/hgrrow.inc` / `apps/diag/dhgrtest.s:row_addr`; bit7 = palette
  when any pixel in the byte has index ≥ 12; pixel bit set when index ≥ 8) and
  DLo-Res 80×48 nibble packing (1,920 B). The HGR dirty-span encoder is
  configurable: horizontal equal-byte gaps `0..6` (`merge_gap`) or `whole_row`
  40-byte flat-row mode, with measured default `merge_gap=4`
  (`SPAN_DEFAULT gap=4 whole_row=0`). Span wire record:
  `row u16le, byte_off u8, len u8, payload…`, ≤255 B/span; a 65C02 consumer
  applies it directly (Option C `FLUSH_SPANS` shape). Per-destination-page HGR
  shadows (Page 1 `$2000`, Page 2 `$4000`, 2 × 8,192 B = 16,384 B) make frame
  N diff against the actual destination page N-2; `wpu_gfx_invalidate_page()`
  and `wpu_gfx_invalidate_all()` force a full 8,192 B resync after dropped
  frames or provider switches so stale trails cannot persist.

## 3. SRAM map and total `copy_to_ram` fit (RP2350 520 KiB = 532,480 B)

`sizeof(wpu_gfx_ctx_t)` = **219,728 B** measured on host and ARM Cortex-M33
(A2-4280; down from 322,640 B in A2-4279 — 102,912 B saved without dropping
the 16-bit Z-buffer, dual HGR shadows, or any scene):

| Item | Bytes |
|---|---:|
| **`sizeof(wpu_gfx_ctx_t)` — total core arena (measured)** | **219,728** |
| └ packed 4-bpp framebuffers (2 × 280×192 / 2) | 53,760 |
| └ 16-bit Z-buffer (280×192) | 107,520 |
| └ mesh slot payloads (16 × 64 verts + 128 edges + 128 tris) | 13,312 |
| └ texture slot payloads (16 × 1,024 texels) | 16,384 |
| └ slot metadata (16 × 20 B) | 320 |
| └ HGR cur (8,192) + dual N-2 shadows (2 × 8,192) | 24,576 |
| └ DLo-Res cur+prev (2 × 1,920) | 3,840 |
| └ control/alignment (cur, shadow valid/flags, span mode, seq, frames, padding) | 16 |
| ARM Cortex-M33 core object `.text` / `.data` / `.bss` (includes `.rodata`; measured) | 6,851 / 0 / 0 |

Complete SRAM budget **including the live Slot-1 `A2Pico2` `copy_to_ram`
`.text` image** (Slot-1 ELF figures measured in A2-4279, unchanged
`firmware/wpu-rp2350/`, zero edits to Slot-1 bus-timing ISR paths):

| Component | Bytes |
|---|---:|
| Slot-1 `.text` (`copy_to_ram`) | 51,236 |
| Slot-1 `.data` | 7,152 |
| Slot-1 `.bss` | 153,088 |
| Slot-1 `.ram_vector_table` | 272 |
| Slot-1 `.heap` | 2,048 |
| Slot-1 Core0 stack (`__StackBottom`..`__StackTop`) | 4,096 |
| Slot-1 Core1 stack (`__StackOneBottom`..`__StackOneTop`) | 4,096 |
| **Slot-1 subtotal** | **221,988** |
| wpu-gfx `.text`/`.rodata` | 6,851 |
| `wpu_gfx_arena` (`wpu_gfx_ctx_t`) | 219,728 |
| wpu-gfx stack ceiling (measured deepest frame chain 1,724 B: `draw_solid` 1,688 + `transform` 36; 2,048 B budget) | 2,048 |
| **wpu-gfx subtotal** | **228,627** |
| **TOTAL combined `copy_to_ram` SRAM** | **450,615** |
| RP2350 SRAM ceiling (`520 KiB`) | 532,480 |
| **Real SRAM headroom** | **81,865 B (`79.95 KiB`, 15.37%)** |

**Total `copy_to_ram` SRAM alongside Slot-1 `A2Pico2` firmware:**
**450,615 / 532,480 B**, leaving **81,865 B** (**79.95 KiB**, 15.37%) real
headroom. This clears the `>= 40 KiB` (`40,960 B`) requirement by `40,905 B`
and the `>= 75 KiB` ideal by `5,065 B`. The ctx is caller-placed static storage,
deliberately not a TU `.bss` so multiple smaller contexts or a shared arena
remain possible.

## 4. Preservation of WPU compute/dynamic modules

This slice adds a new sibling directory only. It does not modify the WPU
compute path (`wpu_rt_fast.c`), the dynamic-module loader, or `wpu_res_store.c`
(gh#102 remains the system handle authority; the gfx core mirrors its
generation/owner discipline locally until a board integration chooses one
store). Stock fallback is untouched: with no gfx binding the 65C02 renders
exactly as before, and dirty spans are an optimization layer over the normal
framebuffer writes, never a new guest-visible requirement. Kernel bytes: **0**.
This hardening branch also leaves `firmware/wpu-rp2350/` untouched (zero
Slot-1 bus-timing ISR edits); the total-fit table above includes the Slot-1
`copy_to_ram` image.

## 5. Measured HOST results

### 5.1 32-frame rotating animations (default span mode gap=4)

Span bytes are HOST-measured from the C suite (including 4-byte span headers);
ratios are vs the 8,192 B full HGR image. Every frame:
`apply_spans(prev, spans) == encode(frame)` bit-for-bit.

| Scene (32 frames) | Avg span B | Max span B | Ratio vs 8,192 B |
|---|---:|---:|---:|
| Wireframe torus32 | 1,348.9 | 2,056 | 0.1647 |
| Solid torus32 (Bayer) | 1,091.9 | 1,959 | 0.1333 |
| Solid cube (Bayer) | 1,892.8 | 3,712 | 0.2311 |
| Maze corridor | 3,881.2 | 4,738 | 0.4738 |

### 5.2 A2-4279 gap-merge sweep vs whole-row (A2-4249 65C02 fits)

Steady-state frames 2..31 (4 scenes × 30 N-2 destination-diffed frames).
Default **gap=4** HGR dirty-span coalescing minimizes total FIFO blit cycles:
**5,703,662 FIFO cycles across 120 frames** (6,150,471 RAM cycles). Per-scene
default gap=4 FIFO max FPS at 1.023 MHz: wireframe torus32 **33.30**, solid
Z-buffered torus32 **41.59**, solid cube **20.10**, maze **12.19**. Full HGR
copy baseline is 131,748 cycles/frame (7.76 max FPS).

| Mode | Total FIFO cyc (120 fr) | Total RAM cyc (120 fr) | Mean FIFO max FPS |
|---|---:|---:|---:|
| gap=0 | 7,557,270 | 8,841,021 | 16.24 |
| gap=1 | 6,415,324 | 7,267,706 | 19.14 |
| gap=2 | 5,719,162 | 6,193,490 | 21.46 |
| gap=3 | 5,706,124 | 6,168,569 | 21.51 |
| **gap=4 (default)** | **5,703,662** | 6,150,471 | **21.52** |
| gap=5 | 5,705,880 | 6,147,347 | 21.51 |
| gap=6 | 5,712,542 | 6,148,379 | 21.49 |
| whole_row | 15,424,884 | 15,218,796 | 7.96 |

## 6. FPS ceilings — modeled, bounded, per card

Assumptions (explicit, **Modeled** — not silicon measurements): RP2350 render
budget 10 ms/frame at 150 MHz; transfer throughput A2Pico2 Slot-1 modeled
2,000 B/ms, Open CoGS Slot-6 modeled 1,000 B/ms, stock 65C02 `FLUSH_SPANS`
≈128 B/ms (~7.8 µs/B at 1.023 MHz). Wireframe torus32 (avg 1,348.9 B/frame):

| Path | Transfer ms | Single-buffered ceiling | Async double-buffered bound |
|---|---|---|---|
| A2Pico2 Slot-1 | 0.67 | 93.7 FPS | 100 FPS (render-bound) |
| Open CoGS Slot-6 | 1.35 | 88.1 FPS | 100 FPS (render-bound) |
| Stock 65C02 (no coprocessor) | 10.54 | 48.7 FPS | render on 65C02 not modeled |

These ceilings are only as good as the stated budgets; the transport HAL
reports its real `bytes_per_us_x1000` once a board binding measures it, and
the same arithmetic then yields measured ceilings without core changes.

## 7. Proven / Tested / Trusted / Out of Scope

- **Proven (source):** sin256 parity source (`wpu_geom_ref.h`), HGR interleave
  (`hgrrow.inc`, `dhgrtest.s`), CoGS pin/IRQ facts and their unverified
  electrical boundary (phase-0 audit), gh#102 handle discipline; packed 4-bpp
  framebuffer/Z/dual-shadow layout and complete `copy_to_ram` SRAM arithmetic
  (A2-4279 + A2-4280).
- **Tested (HOST, this branch):** ASan+UBSan suite — handle lifecycle/stale/
  owner cleanup, transform parity, wireframe determinism, Z-buffer occlusion
  in both draw orders, HGR 7-bit round-trip and right-edge `x=255/256/279`,
  DLo-Res span round-trip, 40-frame alternating Page 1/Page 2 N-2 bit-exact
  scenes, occlusion uncover/re-cover, stale-trail dropped-frame/transport/
  provider-switch resync, 32-frame dirty-span bit-for-bit reproduction for all
  four scenes, 8-mode gap sweep, HAL submit/poll path; Cortex-M33 compile,
  field layout, `size`, and stack usage (`-fstack-usage`); host qualifier PASS.
- **Trusted (modeled assumptions):** 150 MHz render budget and per-card
  transfer throughputs in §6; A2-4249 65C02 FIFO/RAM per-span fits and
  full-copy baseline; Slot-1 ELF data/bss/text/stack measurements from the
  A2-4279 scratch build (unchanged `firmware/wpu-rp2350/`); RP2350 520 KiB
  SRAM ceiling; default 1,024-texel pool covers existing tests/scenes (larger
  profiles can override at build time).
- **Out of Scope:** physical flashing, hardware/MAME runs, Slot-1/Slot-6
  board bindings, IRQ wiring, kernel/65C02 consumer bytes, remote-FB protocol
  on the wire (gh#119 parked on Backlog per owner directive), texture-mapped
  triangles (textures are stored/resident this slice), and any git-host PR
  (waiting for PR slot #209 to clear).

## 8. Phased integration

1. **C1 (this slice):** portable core + HAL + encoders + host qualification. ✔
2. **C2:** A2Pico2 Slot-1 binding (fast-reg/FIFO submit+poll) and Open CoGS
   Slot-6 binding behind the same HAL; measure real `bytes_per_us_x1000`.
3. **C3:** 65C02 `FLUSH_SPANS` consumer + optional gh#106 completion IRQ;
   stock fallback preserved when no binding is present.
4. **C4 (parked on Backlog per owner directive):** Open CoGS remote-FB sink
   (gh#119) and Demo 1–3 on-cartridge runs; local CRT-first (#110/#118) remains
   ahead of #119.
