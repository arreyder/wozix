/*
 * a2fpga_flight_recorder.c — HOST reference model for the GitHub #51
 * A2FPGA flight recorder / hardware profiler. See
 * include/a2fpga_flight_recorder.h for the contract.
 */
#include "a2fpga_flight_recorder.h"

#include <string.h>

static int slot_window_of(uint16_t addr)
{
    if (addr >= 0xC080u && addr <= 0xC0FFu) {
        return (int)((addr - 0xC080u) >> 4);
    }
    if (addr >= 0xC100u && addr <= 0xC7FFu) {
        return (int)(((addr - 0xC100u) >> 8) + 1u);
    }
    return -1;
}

void a2fr_profile_init(a2fr_profile_t *p, int initial_bank_known,
                       uint8_t initial_bank)
{
    if (p == NULL) {
        return;
    }
    memset(p, 0, sizeof(*p));
    if (initial_bank_known != 0 && initial_bank <= 0x7Fu) {
        p->bank_known = 1u;
        p->bank = initial_bank;
    }
}

void a2fr_profile_sample(a2fr_profile_t *p, uint16_t addr, uint8_t data,
                         uint8_t flags)
{
    if (p == NULL) {
        return;
    }
    p->samples++;
    if ((flags & A2F_FLAG_MARKER) != 0u) {
        p->marker_events++;
        return;
    }
    p->bus_events++;
    if ((flags & A2F_FLAG_SYNC) != 0u) {
        p->instruction_fetches++;
    }
    if ((flags & A2F_FLAG_RESET) != 0u) {
        p->reset_events++;
    }
    if ((addr & 0xF000u) == 0xC000u) {
        p->io_page_events++;
    }
    p->range_hits[(addr >> A2FR_RANGE_SHIFT) & 0xFu]++;

    {
        int slot = slot_window_of(addr);
        if (slot >= 0) {
            if ((flags & A2F_FLAG_WRITE) != 0u) {
                p->slot_writes[slot]++;
            } else {
                p->slot_reads[slot]++;
            }
        }
    }

    if (addr == A2FR_RAMWORKS_ADDR &&
        (flags & A2F_FLAG_WRITE) != 0u) {
        if ((data & 0x80u) == 0u) {
            if (!p->bank_known || p->bank != data) {
                p->bank_changes++;
            }
            p->bank_known = 1u;
            p->bank = data;
        } else {
            p->unknown_bank_writes++;
            p->bank_known = 0u;
            p->bank = 0u;
        }
    }

    if (!p->bank_known && addr >= A2FR_RAMWORKS_LO &&
        addr <= A2FR_RAMWORKS_HI) {
        p->unknown_bank_accesses++;
    }
}

void a2fr_profile_event(a2fr_profile_t *p, const a2f_event_t *ev)
{
    if (p == NULL || ev == NULL) {
        return;
    }
    a2fr_profile_sample(p, ev->address, ev->data, ev->flags);
}

int a2fr_recorder_init(a2fr_recorder_t *r, a2f_tap_record_t *ring,
                       size_t capacity, const a2f_tap_filter_t *filter,
                       int initial_bank_known, uint8_t initial_bank)
{
    if (r == NULL) {
        return -1;
    }
    memset(r, 0, sizeof(*r));
    if (a2f_tap_init(&r->tap, ring, capacity, filter) != 0) {
        return -1;
    }
    a2fr_profile_init(&r->profile, initial_bank_known, initial_bank);
    return 0;
}

int a2fr_recorder_sample(a2fr_recorder_t *r, uint32_t cycle,
                         const a2f_tap_pins_t *pins, uint8_t oracle_sync)
{
    uint8_t flags;

    if (r == NULL || pins == NULL) {
        return -1;
    }
    flags = a2f_tap_pins_to_flags(pins);
    if (oracle_sync != 0u && r->tap.oracle_sync_en) {
        flags |= A2F_FLAG_SYNC;
    }
    a2fr_profile_sample(&r->profile, pins->addr, pins->data, flags);
    return a2f_tap_sample(&r->tap, cycle, pins, oracle_sync);
}
