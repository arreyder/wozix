/*
 * cogs_bus_model.h - deterministic host model of one Apple II bus cycle.
 *
 * Models the phase discipline the PIO program must keep: address
 * transceiver enabled only while A0-A11+R/W are latched, data
 * transceiver enabled only in the data phase, never both at once
 * (A0-A7 and D0-D7 share GPIO3-GPIO10). OE/DIR "active" here is the
 * logical enable state; GPIO active polarity stays UNPROBED until the
 * owner's DMM continuity record exists.
 */
#ifndef COGS_BUS_MODEL_H
#define COGS_BUS_MODEL_H

#include <stdbool.h>
#include <stdint.h>

#include "cogs_proto.h"

/*
 * PIO side-set mirror constants for pio/cogs_bus.pio. RP2350 PIO maps
 * side-set LSB-first from the side-set base (GPIO26 ADDR_OE):
 * bit0=ADDR_OE, bit1=DATA_OE, bit2=DATA_DIR. ADDR_OE and DATA_OE must
 * never be asserted together (shared A0-A7/D0-D7 pins).
 */
#define COGS_SIDE_OFF        0x0u
#define COGS_SIDE_ADDR_OE    (1u << 0)
#define COGS_SIDE_DATA_OE    (1u << 1)
#define COGS_SIDE_DATA_DIR   (1u << 2)
#define COGS_SIDE_ADDR_ONLY  COGS_SIDE_ADDR_OE
#define COGS_SIDE_WRITE      COGS_SIDE_DATA_OE
#define COGS_SIDE_READ_DRIVE (COGS_SIDE_DATA_OE | COGS_SIDE_DATA_DIR)

_Static_assert((COGS_SIDE_ADDR_ONLY & COGS_SIDE_DATA_OE) == 0,
               "side-set mirror asserts ADDR_OE with DATA_OE");
_Static_assert((COGS_SIDE_WRITE & COGS_SIDE_ADDR_OE) == 0 &&
                   (COGS_SIDE_READ_DRIVE & COGS_SIDE_ADDR_OE) == 0,
               "side-set mirror asserts DATA_OE with ADDR_OE");

typedef struct {
    uint16_t addr; /* latched A0-A11 (low 12 bits used) */
    bool is_write; /* latched R/W: true = host writes to card */
    bool cycle_active;
    bool addr_phase; /* address transceiver logically enabled */
    bool data_phase; /* data transceiver logically enabled */
    bool data_dir_to_slot; /* data direction toward the slot bus */
    uint8_t driven_byte; /* staged byte for a read data phase */
} cogs_bus_model_t;

void cogs_bus_model_init(cogs_bus_model_t *model);

/* Latch address+R/W at ENBL fall; enables the address phase only. */
int cogs_bus_model_begin(cogs_bus_model_t *model, uint16_t addr,
                         bool is_write);

/* End the address phase: address transceiver off, before data phase. */
int cogs_bus_model_latch_address(cogs_bus_model_t *model);

/*
 * Read data phase: requires the address phase to have ended. Stages
 * cogs_reg_read(dev, addr & 0xF) into driven_byte with the data
 * transceiver enabled toward the slot. Call end_cycle() to tri-state.
 */
int cogs_bus_model_drive_read(cogs_bus_model_t *model, cogs_dev_t *dev);

/*
 * Write data phase: requires the address phase to have ended. Samples
 * `byte` from the slot into cogs_reg_write(dev, addr & 0xF, byte) with
 * the data transceiver enabled toward the RP2350.
 */
int cogs_bus_model_sample_write(cogs_bus_model_t *model, cogs_dev_t *dev,
                                uint8_t byte);

/* Tri-state both transceivers and close the cycle. */
int cogs_bus_model_end_cycle(cogs_bus_model_t *model);

/* True iff both transceivers are ever enabled together (must be false). */
bool cogs_bus_model_conflict(const cogs_bus_model_t *model);

/*
 * /RESET asserted (pin low): abort any cycle, tri-state everything,
 * and hard-reset the bus interface in dev (FIFOs flushed, parser
 * reset, generation bumped; flash-backed settings are not modelled).
 */
void cogs_bus_model_reset_pin(cogs_bus_model_t *model, cogs_dev_t *dev);

/* Whole cycles spanned by `ns` at `clock_hz` (truncating, integer). */
uint32_t cogs_cycles_for_ns(uint32_t ns, uint32_t clock_hz);

#endif /* COGS_BUS_MODEL_H */
