/*
 * cogs_bus_model.c - deterministic cycle-phase model (see header).
 * Host-testable stand-in for the PIO state machines: the same phase
 * order the hardware program keeps, with OE conflict made checkable.
 */
#include "cogs_bus_model.h"

#include <string.h>

void cogs_bus_model_init(cogs_bus_model_t *model)
{
    memset(model, 0, sizeof(*model));
}

int cogs_bus_model_begin(cogs_bus_model_t *model, uint16_t addr,
                         bool is_write)
{
    if (model->cycle_active) {
        return COGS_ERR_STATE;
    }
    model->addr = (uint16_t)(addr & 0x0FFFu);
    model->is_write = is_write;
    model->cycle_active = true;
    model->addr_phase = true; /* address transceiver on, data off */
    model->data_phase = false;
    model->data_dir_to_slot = false;
    model->driven_byte = 0;
    return COGS_OK;
}

int cogs_bus_model_latch_address(cogs_bus_model_t *model)
{
    if (!model->cycle_active || !model->addr_phase) {
        return COGS_ERR_STATE;
    }
    /* Address transceiver off BEFORE the data phase can start: A0-A7
     * and D0-D7 share GPIO3-GPIO10, so overlap would contend. */
    model->addr_phase = false;
    return COGS_OK;
}

int cogs_bus_model_drive_read(cogs_bus_model_t *model, cogs_dev_t *dev)
{
    if (!model->cycle_active || model->addr_phase || model->is_write) {
        return COGS_ERR_STATE;
    }
    model->data_phase = true;
    model->data_dir_to_slot = true; /* RP2350 drives the slot bus */
    model->driven_byte =
        cogs_reg_read(dev, (unsigned)(model->addr & 0xFu));
    return COGS_OK;
}

int cogs_bus_model_sample_write(cogs_bus_model_t *model, cogs_dev_t *dev,
                                uint8_t byte)
{
    if (!model->cycle_active || model->addr_phase || !model->is_write) {
        return COGS_ERR_STATE;
    }
    model->data_phase = true;
    model->data_dir_to_slot = false; /* slot drives, RP2350 samples */
    return cogs_reg_write(dev, (unsigned)(model->addr & 0xFu), byte);
}

int cogs_bus_model_end_cycle(cogs_bus_model_t *model)
{
    if (!model->cycle_active) {
        return COGS_ERR_STATE;
    }
    model->addr_phase = false;
    model->data_phase = false;
    model->data_dir_to_slot = false;
    model->cycle_active = false;
    return COGS_OK;
}

bool cogs_bus_model_conflict(const cogs_bus_model_t *model)
{
    return model->addr_phase && model->data_phase;
}

void cogs_bus_model_reset_pin(cogs_bus_model_t *model, cogs_dev_t *dev)
{
    /* /RESET falling edge: tri-state first, then reset the bus core. */
    model->addr_phase = false;
    model->data_phase = false;
    model->data_dir_to_slot = false;
    model->cycle_active = false;
    cogs_dev_reset(dev);
}

uint32_t cogs_cycles_for_ns(uint32_t ns, uint32_t clock_hz)
{
    return (uint32_t)(((uint64_t)ns * (uint64_t)clock_hz) / 1000000000ull);
}
