/* wpu_a2pico2_slot1.h - standard A2Pico2 (RP2350B) Slot-1 WPU target.
 *
 * Pin constants and bus semantics are derived from the upstream MIT
 * a2pico project (standard A2Pico2, not Lite/WE/W):
 *
 *   MIT License
 *   Copyright (c) 2022 Oliver Schmidt (https://a2retro.de/) (a2pico.h)
 *   Copyright (c) 2026 Oliver Schmidt (https://a2retro.de/) (a2pico2.c/.pio)
 *   Upstream: https://github.com/oliverschmidt/a2pico
 *   Pinned commit: 3dde515a6b8d49f6dbe7855406b2f3e635e40a98
 *                 (a2pico.h, a2pico2.c, a2pico2.pio, boards/a2pico2.h)
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * Hardware facts used here (upstream a2pico2.pio / boards/a2pico2.h):
 *   - Standard A2Pico2 is RP2350B QFN-80 (`PICO_RP2350A=0`), 2 MiB
 *     W25Q080 flash, MicroSD; no Ethernet/Wi-Fi on the standard card.
 *   - One board-level enable, ENBL (GPIO26), replaces the separate
 *     DEVSEL/IOSEL/IOSTROBE inputs the Lite board routes to GPIOs
 *     26/27/28 via PIO1. The standard PIO0 `addr`/`read` programs wait
 *     on ENBL edges; which window a cycle belongs to is only known
 *     from the latched address bus. This target therefore qualifies
 *     every drive from the latched A0..A11 (window decode below) and
 *     drives D0..D7 only for Slot 1 DEVSEL reads - it can never drive
 *     the $Cn00-$CnFF IOSEL page or the $C800-$CFFF expansion ROM, so
 *     it can never boot-hijack Slot 5/7 or collide with other cards.
 *   - GPIO_RESET (GPIO27, standard board only) is an IRQ on both
 *     edges: falling disables the PIO state machines and forces
 *     D0..D7 pindirs to input (high-Z) unconditionally; rising
 *     re-initialises and re-enables them. Lite has no RESET pin and
 *     is rejected by wpu_a2pico2_slot1_supported().
 *   - Lite detection upstream: `sysinfo_hw->package_sel & 0b1`
 *     (QFN-60 package). Standard (QFN-80) clears that bit.
 *
 * The BSP board descriptor for this target stays UNPROBED until a
 * metered continuity record on the physical spare is compiled in
 * (see wpu_board_a2pico2_slot1()); the constants below are the
 * upstream-published map the PIO wrapper is built against.
 */
#ifndef WPU_A2PICO2_SLOT1_H
#define WPU_A2PICO2_SLOT1_H

#include <stdint.h>

#include "wpu_bsp.h"

/* --- Verified standard-A2Pico2 GPIO map (upstream a2pico2.pio) -------- */
#define WPU_A2P2_GPIO_IRQ    0u   /* a2pico.h, RP2350: GPIO_IRQ = 0     */
#define WPU_A2P2_GPIO_PHI0   1u
#define WPU_A2P2_GPIO_ADDR   2u   /* A0..A11 on GPIO 2..13             */
#define WPU_A2P2_ADDR_COUNT  12u
#define WPU_A2P2_GPIO_DATA   14u  /* D0..D7 on GPIO 14..21             */
#define WPU_A2P2_DATA_COUNT  8u
#define WPU_A2P2_GPIO_RW     22u
/* Standard board only (Lite routes DEVSEL/IOSEL/IOSTRB to 26/27/28): */
#define WPU_A2P2_GPIO_ENBL   26u  /* common slot-select enable         */
#define WPU_A2P2_GPIO_RESET  27u  /* active-low reset, both-edge IRQ   */
#define WPU_A2P2_GPIO_LED    28u  /* onboard LED (upstream a2pico_led) */

/* Slot 1 register window: $C080 + (1 << 4) = $C090, 16 bytes. */
#define WPU_A2P2_SLOT1_BASE  0xC090u
#define WPU_A2P2_WINDOW_LEN  16u

/* --- Board pinout descriptor ------------------------------------------ */
typedef struct {
    uint8_t irq;
    uint8_t phi0;
    uint8_t addr_base;   /* first address GPIO (A0) */
    uint8_t addr_count;  /* 12 */
    uint8_t data_base;   /* first data GPIO (D0) */
    uint8_t data_count;  /* 8 */
    uint8_t rw;
    uint8_t enbl;        /* standard board's common select enable */
    uint8_t reset;       /* standard board only */
} wpu_a2pico2_pinout_t;

const wpu_a2pico2_pinout_t *wpu_a2pico2_pinout(void);

/* --- Slot-1 target descriptor (BSP board record, slot byte 1) --------- */
/* Safe default: UNPROBED, bus-silent. Armed opt-in (A2-3627): the same
 * pinout with WPU_PINMAP_FLAG_CONTINUITY_VERIFIED asserted on the basis
 * of the upstream-published MIT oliverschmidt/a2pico @ 3dde515a
 * standard pinout plus the spare's live factory identity (chipid
 * REDACTED_DEVICE_ID, RP2350B QFN-80, 2 MiB W25Q080) -- NOT a metered
 * per-net continuity measurement. Both descriptors are always compiled;
 * wpu_a2pico2_slot1_active_board() selects the armed one only when
 * WPU_A2PICO2_SLOT1_ARMED=1. The default descriptor never changes, and
 * the armed image is never flashed without explicit owner sign-off. */
const wpu_board_t *wpu_board_a2pico2_slot1(void);
const wpu_board_t *wpu_board_a2pico2_slot1_armed(void);
const wpu_board_t *wpu_a2pico2_slot1_active_board(void);

/* --- Variant gate ------------------------------------------------------ */
/* 1 when the upstream package-select word marks the Lite (QFN-60)
 * package. Undefined/standard QFN-80 (RP2350B) clears bit 0. */
int wpu_a2pico2_is_lite_package(uint32_t package_sel);

/* 1 only for the standard card this target is built for: not Lite and
 * RP2350B (`PICO_RP2350A=0`). Lite/WE/W parts must never run the
 * Slot-1 image: their select/reset wiring differs (see header). */
int wpu_a2pico2_slot1_supported(uint32_t package_sel, int pico_rp2350a);

/* --- Window qualification ---------------------------------------------- */
typedef enum {
    WPU_A2P2_WIN_NONE = 0,     /* no/inactive/other-slot cycle */
    WPU_A2P2_WIN_DEVSEL,       /* Slot 1 $C090-$C09F register window */
    WPU_A2P2_WIN_IOSEL,        /* Slot 1 $C100-$C1FF card page */
    WPU_A2P2_WIN_IOSTROBE      /* $C800-$CFFF expansion ROM window */
} wpu_a2pico2_window_t;

/* Classify one latched cycle from A0..A11 (low 12 bits of $Cxxx) and
 * the ENBL level. Pure function: no state, no drive side effects. */
wpu_a2pico2_window_t wpu_a2pico2_slot1_window(uint16_t addr12, int enbl_active);

/* The only cycles that may ever drive D0..D7: DEVSEL reads of our own
 * 16-byte window. IOSEL, IOSTROBE, inactive ENBL, and every write
 * cycle keep D0..D7 high-Z inputs. */
int wpu_a2pico2_slot1_should_drive(wpu_a2pico2_window_t window, int rw_read);

/* --- Latched-cycle FIFO decode ----------------------------------------- */
/* RP2350 RW bit position in a latched addr word (upstream a2pico.h
 * RW_BIT=0x100000 on RP2350). `in pins, 21` (shift-left, autopush 21)
 * leaves the sample right-justified: bits 0..11 A0..A11, bits 12..19
 * D0..D7 (sampled at ENBL fall), bit 20 R/W. Confirmed by upstream
 * demo/board.c (`addr = pico & 0x0FFF`, `read = pico & RW_BIT`).
 * Note the latched data field is the ENBL-fall sample; write cycles
 * must use the separate delayed write-SM byte (BUS-01), not this. */
#define WPU_A2P2_RW_BIT 0x100000u

typedef struct {
    uint16_t addr12; /* A0..A11 */
    uint8_t data;    /* D0..D7 at ENBL fall (not valid for writes) */
    int rw_read;     /* 1 = read cycle, 0 = write cycle */
} wpu_a2pico2_latched_t;

wpu_a2pico2_latched_t wpu_a2pico2_decode_latched(uint32_t fifo_word);

/* --- Reset / bus-release model ----------------------------------------- */
/* Mirrors upstream a2_reset(): a falling GPIO_RESET disables the bus
 * state machines and forces D0..D7 to inputs immediately; rising
 * re-arms the state machines (data stays input-only until a DEVSEL
 * read drives it). Host tests drive this model directly. */
typedef struct {
    uint8_t sm_enabled;       /* PIO bus state machines armed */
    uint8_t data_driving;     /* a DEVSEL read is driving D0..D7 now */
    uint8_t data_pindirs_out; /* D0..D7 configured as outputs */
} wpu_a2pico2_bus_state_t;

void wpu_a2pico2_bus_reset_fall(wpu_a2pico2_bus_state_t *s);
void wpu_a2pico2_bus_reset_rise(wpu_a2pico2_bus_state_t *s);

#endif /* WPU_A2PICO2_SLOT1_H */
