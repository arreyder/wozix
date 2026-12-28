/*
 * cogs_pinmap.h - clean-room RP2350A (Pico 2 W) pin map for Open CoGS.
 *
 * Derived solely from the published CoGS Technical Reference Rev 52
 * (Appendix/Chapter 11 pin tables), as consolidated in
 * docs/research/open-cogs-phase0-audit.md section 2.1. No proprietary
 * firmware source was consulted or copied.
 *
 * ELECTRICAL BOUNDARY: the mapping below is the documented logical pin
 * assignment, NOT a physical continuity record. Transceiver OE/DIR
 * active polarities are not stated by the Technical Reference and are
 * deliberately left symbolic (COGS_PIN_FLAG_UNPROBED). No firmware may
 * drive ADDR_OE/DATA_OE/DATA_DIR on real hardware until an unpowered
 * DMM continuity record exists (Phase 0 audit section 2.1/7.3).
 */
#ifndef COGS_PINMAP_H
#define COGS_PINMAP_H

#include <stdint.h>

/* RP2350A on Pico 2 W exposes GPIO0-GPIO29 only. */
#define COGS_GPIO_COUNT 30u

/* Apple II bus / control group (three 74LVC245 transceivers). */
#define COGS_GPIO_ENBL 2u /* in: /DEVSEL AND /IOSEL AND /IOSTRB */
#define COGS_ADDR_FIRST_GPIO 3u /* A0 */
#define COGS_ADDR_COUNT 12u /* A0-A11 on GPIO3-GPIO14 */
#define COGS_GPIO_RW 15u /* R/W */
#define COGS_DATA_FIRST_GPIO 3u /* D0; shared with A0-A7 */
#define COGS_DATA_COUNT 8u /* D0-D7 on GPIO3-GPIO10 */
#define COGS_GPIO_PHI1 16u /* in: bus phase clock */
#define COGS_GPIO_RESET 17u /* in: /RESET, active-low name */
#define COGS_GPIO_IRQ 18u /* out: active high at GPIO, not asserted */
#define COGS_GPIO_ADDR_OE 26u /* out: address transceiver enable */
#define COGS_GPIO_DATA_OE 27u /* out: data transceiver enable */
#define COGS_GPIO_DATA_DIR 28u /* out: data transceiver direction */

/* W5500 SPI0 group. No GPIO overlap with the bus group. */
#define COGS_GPIO_W5500_CS 0u
#define COGS_GPIO_W5500_INT 1u
#define COGS_GPIO_W5500_MOSI 19u
#define COGS_GPIO_W5500_MISO 20u
#define COGS_GPIO_W5500_SCK 22u
/* W5500 /RST is an RC power-on reset on the carrier, not a GPIO. */

/* Reserved: GPIO21 is absent from the Technical Reference pin table.
 * GPIO23-GPIO25 and GPIO29 are the on-module CYW43439 radio pins and
 * must not be repurposed without explicit radio handling. */
#define COGS_GPIO_UNLISTED 21u
#define COGS_GPIO_RADIO_FIRST 23u
#define COGS_GPIO_RADIO_LAST 25u
#define COGS_GPIO_RADIO_CLK 29u

/* GPIO bitmasks (bit n set means GPIO n is in the group). */
#define COGS_BUS_GPIO_MASK ((0x7FFFFu & ~0x3u) | (7u << 26)) /* 2-18,26-28 */
#define COGS_SPI_GPIO_MASK \
    ((1u << 0) | (1u << 1) | (1u << 19) | (1u << 20) | (1u << 22))
#define COGS_RADIO_GPIO_MASK ((7u << 23) | (1u << 29))
#define COGS_UNLISTED_GPIO_MASK (1u << COGS_GPIO_UNLISTED)
#define COGS_ALL_MAPPED_MASK \
    (COGS_BUS_GPIO_MASK | COGS_SPI_GPIO_MASK | COGS_RADIO_GPIO_MASK | \
     COGS_UNLISTED_GPIO_MASK)

/* Compile-time zero-overlap proof, except the one legal alias:
 * A0-A7 (GPIO3-GPIO10) are the same physical pins as D0-D7. That alias
 * is inside the bus group and is sequenced by the transceiver OEs; it
 * is not an overlap between independent groups. */
_Static_assert((COGS_BUS_GPIO_MASK & COGS_SPI_GPIO_MASK) == 0,
               "bus and W5500 SPI GPIO groups overlap");
_Static_assert((COGS_BUS_GPIO_MASK & COGS_RADIO_GPIO_MASK) == 0,
               "bus and radio GPIO groups overlap");
_Static_assert((COGS_SPI_GPIO_MASK & COGS_RADIO_GPIO_MASK) == 0,
               "SPI and radio GPIO groups overlap");
_Static_assert((COGS_UNLISTED_GPIO_MASK & COGS_BUS_GPIO_MASK) == 0,
               "unlisted GPIO21 overlaps the bus group");
_Static_assert((COGS_UNLISTED_GPIO_MASK & COGS_SPI_GPIO_MASK) == 0,
               "unlisted GPIO21 overlaps the SPI group");
_Static_assert((COGS_UNLISTED_GPIO_MASK & COGS_RADIO_GPIO_MASK) == 0,
               "unlisted GPIO21 overlaps the radio group");
_Static_assert(COGS_ALL_MAPPED_MASK == ((1u << 30) - 1u),
               "every GPIO0-GPIO29 must be owned by exactly one group");
_Static_assert(COGS_GPIO_ENBL < COGS_GPIO_COUNT, "ENBL out of range");
_Static_assert(COGS_ADDR_FIRST_GPIO + COGS_ADDR_COUNT - 1u == 14u,
               "address group must be GPIO3-GPIO14");
_Static_assert(COGS_GPIO_RW == 15u, "R/W must be GPIO15");
_Static_assert(COGS_DATA_FIRST_GPIO == COGS_ADDR_FIRST_GPIO &&
                   COGS_DATA_COUNT == 8u,
               "legal shared A/D alias: D0-D7 must equal A0-A7 pins");
_Static_assert(COGS_GPIO_PHI1 == 16u && COGS_GPIO_RESET == 17u &&
                   COGS_GPIO_IRQ == 18u,
               "PHI1/RESET/IRQ pin drift");
_Static_assert(COGS_GPIO_ADDR_OE == 26u && COGS_GPIO_DATA_OE == 27u &&
                   COGS_GPIO_DATA_DIR == 28u,
               "transceiver control pin drift");
_Static_assert(COGS_GPIO_ADDR_OE != COGS_GPIO_DATA_OE &&
                   COGS_GPIO_DATA_OE != COGS_GPIO_DATA_DIR &&
                   COGS_GPIO_ADDR_OE != COGS_GPIO_DATA_DIR,
               "transceiver control pins must be distinct");
_Static_assert(COGS_GPIO_W5500_SCK == 22u, "W5500 SCK drift");

/*
 * Verification flags. UNPROBED means the documented logical mapping is
 * not yet confirmed by an unpowered DMM continuity record and the
 * active polarity is not stated by the Technical Reference. Every
 * driven/control signal starts UNPROBED; clearing a flag requires the
 * owner's continuity record (Phase 0 audit section 7.3).
 */
#define COGS_PIN_FLAG_UNPROBED 0x01u
#define COGS_PIN_FLAG_SHARED_ALIAS 0x04u

#define COGS_PIN_ENBL_FLAGS COGS_PIN_FLAG_UNPROBED
#define COGS_PIN_ADDR_FLAGS 0u
#define COGS_PIN_RW_FLAGS 0u
#define COGS_PIN_DATA_FLAGS COGS_PIN_FLAG_SHARED_ALIAS
#define COGS_PIN_PHI1_FLAGS COGS_PIN_FLAG_UNPROBED
#define COGS_PIN_RESET_FLAGS COGS_PIN_FLAG_UNPROBED
#define COGS_PIN_IRQ_FLAGS COGS_PIN_FLAG_UNPROBED
#define COGS_PIN_ADDR_OE_FLAGS COGS_PIN_FLAG_UNPROBED
#define COGS_PIN_DATA_OE_FLAGS COGS_PIN_FLAG_UNPROBED
#define COGS_PIN_DATA_DIR_FLAGS COGS_PIN_FLAG_UNPROBED

/* 1 while the pin map still lacks a DMM continuity record. */
#define COGS_PINMAP_UNPROBED 1
#define COGS_PINMAP_PROBED 0
#define COGS_PINMAP_STATE COGS_PINMAP_UNPROBED

/*
 * Bus timing at the documented 1 MHz-class slot rate. One bus phase is
 * about 489 ns; the read deadline is about 500 ns from select fall to
 * valid data. At a 150 MHz PIO clock (1 cycle = 6.67 ns) that is
 * roughly 73 cycles per phase and 75 cycles to the deadline.
 * The 489 ns / 150 MHz figures are the Phase 1 design point from
 * A2-3942; bench timing remains Trusted pending scope checks.
 */
#define COGS_BUS_PHASE_NS 489u
#define COGS_BUS_READ_DEADLINE_NS 500u
#define COGS_PIO_CLOCK_HZ 150000000u
#define COGS_PHASE_CYCLES_150MHZ 73u
#define COGS_DEADLINE_CYCLES_150MHZ 75u

_Static_assert((COGS_BUS_PHASE_NS * (COGS_PIO_CLOCK_HZ / 1000000u)) / 1000u ==
                   COGS_PHASE_CYCLES_150MHZ,
               "phase cycle budget drift");
_Static_assert((COGS_BUS_READ_DEADLINE_NS *
                    (COGS_PIO_CLOCK_HZ / 1000000u)) /
                   1000u ==
                   COGS_DEADLINE_CYCLES_150MHZ,
               "read deadline cycle budget drift");

#endif /* COGS_PINMAP_H */
