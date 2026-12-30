/*
 * a2fpga_tap_guest.c — 65C02 guest control/drain helper (A2-1871).
 * Portable C11, no dynamic allocation, no 64-bit arithmetic.
 */
#include "a2fpga_tap_guest.h"

#include "a2fpga_tap_mmio.h"

/* A2-1913: the tap registers are only visible in the tap page of the
 * shared single-slot window.  Every public entry selects it first so the
 * helper cannot inherit the proactive SDK's page. */
static uint8_t reg_read(const a2f_guest_t *g, uint8_t off)
{
    return g->bus.peek(g->bus.ctx, (uint16_t)(g->base + off));
}

static void reg_write(const a2f_guest_t *g, uint8_t off, uint8_t val)
{
    g->bus.poke(g->bus.ctx, (uint16_t)(g->base + off), val);
}

/* A2-1913: the tap registers are only visible in the tap page of the
 * shared single-slot window.  Every public entry selects it first so the
 * helper cannot inherit the proactive SDK's page. */
static void tap_page(const a2f_guest_t *g)
{
    reg_write(g, A2F_MMIO_BANK, A2F_MMIO_BANK_TAP);
}

uint8_t a2f_guest_id(a2f_guest_t *g)
{
    if (g == NULL) {
        return 0u;
    }
    tap_page(g);
    return reg_read(g, A2F_MMIO_ID);
}

int a2f_guest_init(a2f_guest_t *g, const a2f_guest_bus_t *bus, uint8_t slot)
{
    if (g == NULL || bus == NULL || bus->peek == NULL || bus->poke == NULL) {
        return A2F_GUEST_ERR_ARG;
    }
    if (slot > 7u) {
        return A2F_GUEST_ERR_SLOT;
    }
    g->bus = *bus;
    g->slot = slot;
    g->base = (uint16_t)(A2F_MMIO_SLOT_BASE + A2F_MMIO_SLOT_STRIDE * slot);
    g->armed = 0u;
    tap_page(g);
    if (reg_read(g, A2F_MMIO_ID) != A2F_MMIO_ID_VALUE) {
        return A2F_GUEST_ERR_CARD;
    }
    return A2F_GUEST_OK;
}

int a2f_guest_set_filter(a2f_guest_t *g, const a2f_guest_filter_t *f)
{
    uint8_t filt;

    if (g == NULL || f == NULL) {
        return A2F_GUEST_ERR_ARG;
    }
    tap_page(g);
    if (f->rw_mode > (uint8_t)A2F_TAP_RW_WRITE_ONLY ||
        f->slot_mode > (uint8_t)A2F_TAP_SLOT_IO_OR_ROM ||
        f->trig_mode > (uint8_t)A2F_TRIG_PRE) {
        return A2F_GUEST_ERR_FILTER;
    }
    if (!f->slot_any && f->slot > 7u) {
        return A2F_GUEST_ERR_SLOT;
    }
    if (f->addr_en && f->addr_lo > f->addr_hi) {
        return A2F_GUEST_ERR_FILTER;
    }
    if ((f->trig_mode == (uint8_t)A2F_TRIG_ONLY ||
         f->trig_mode == (uint8_t)A2F_TRIG_PRE) &&
        f->trig_mask == 0u) {
        return A2F_GUEST_ERR_FILTER;
    }

    reg_write(g, A2F_MMIO_ADDR_LO, (uint8_t)(f->addr_lo & 0xFFu));
    reg_write(g, A2F_MMIO_ADDR_HI, (uint8_t)((f->addr_lo >> 8) & 0xFFu));
    reg_write(g, A2F_MMIO_SLOT, (uint8_t)(f->slot & 0x07u));
    reg_write(g, A2F_MMIO_REQ_MASK, f->req_mask);
    reg_write(g, A2F_MMIO_REQ_VALUE, f->req_value);
    reg_write(g, A2F_MMIO_TRIG_MASK, f->trig_mask);
    reg_write(g, A2F_MMIO_TRIG_VALUE, f->trig_value);
    reg_write(g, A2F_MMIO_WINDOW_LO, (uint8_t)(f->window & 0xFFu));
    reg_write(g, A2F_MMIO_WINDOW_HI, (uint8_t)((f->window >> 8) & 0xFFu));
    filt = (uint8_t)(((f->rw_mode & A2F_MMIO_FILT_RW_MASK) << A2F_MMIO_FILT_RW_SHIFT) |
                     ((f->slot_mode & 0x03u) << A2F_MMIO_FILT_SLOT_SHIFT) |
                     (f->addr_en ? A2F_MMIO_FILT_ADDR_EN : 0u) |
                     (f->slot_any ? A2F_MMIO_FILT_SLOT_ANY : 0u) |
                     ((f->trig_mode & 0x03u) << A2F_MMIO_FILT_TRIG_SHIFT));
    reg_write(g, A2F_MMIO_FILT, filt);
    return A2F_GUEST_OK;
}

int a2f_guest_reset(a2f_guest_t *g)
{
    if (g == NULL) {
        return A2F_GUEST_ERR_ARG;
    }
    tap_page(g);
    reg_write(g, A2F_MMIO_CTRL, A2F_MMIO_CTRL_RING_RESET);
    g->armed = 0u;
    return A2F_GUEST_OK;
}

int a2f_guest_arm(a2f_guest_t *g)
{
    if (g == NULL) {
        return A2F_GUEST_ERR_ARG;
    }
    tap_page(g);
    reg_write(g, A2F_MMIO_CTRL, A2F_MMIO_CTRL_ARM);
    g->armed = 1u;
    if ((reg_read(g, A2F_MMIO_STATUS) & A2F_MMIO_ST_ARMED) == 0u) {
        g->armed = 0u;
        return A2F_GUEST_ERR_STATE;
    }
    return A2F_GUEST_OK;
}

int a2f_guest_clear_overflow(a2f_guest_t *g)
{
    if (g == NULL) {
        return A2F_GUEST_ERR_ARG;
    }
    tap_page(g);
    reg_write(g, A2F_MMIO_CTRL, A2F_MMIO_CTRL_STICKY_CLR);
    return A2F_GUEST_OK;
}

static void vr_start(a2f_guest_t *g, uint8_t idx)
{
    reg_write(g, A2F_MMIO_IDX, (uint8_t)(idx % A2F_MMIO_VR_MAX));
}

static uint32_t vr_read32(a2f_guest_t *g)
{
    uint32_t v = reg_read(g, A2F_MMIO_DATA);
    v |= (uint32_t)reg_read(g, A2F_MMIO_DATA) << 8;
    v |= (uint32_t)reg_read(g, A2F_MMIO_DATA) << 16;
    v |= (uint32_t)reg_read(g, A2F_MMIO_DATA) << 24;
    return v;
}

static uint16_t vr_read16(a2f_guest_t *g)
{
    uint16_t v = reg_read(g, A2F_MMIO_DATA);
    v |= (uint16_t)((uint16_t)reg_read(g, A2F_MMIO_DATA) << 8);
    return v;
}

int a2f_guest_status(a2f_guest_t *g, a2f_guest_status_t *out)
{
    uint8_t st;

    if (g == NULL || out == NULL) {
        return A2F_GUEST_ERR_ARG;
    }
    tap_page(g);
    st = reg_read(g, A2F_MMIO_STATUS);
    out->armed = (uint8_t)((st & A2F_MMIO_ST_ARMED) ? 1u : 0u);
    out->overflow_sticky = (uint8_t)((st & A2F_MMIO_ST_OVERFLOW) ? 1u : 0u);
    out->have_evicted = (uint8_t)((st & A2F_MMIO_ST_HAVE_EVICTED) ? 1u : 0u);
    out->ring_full = (uint8_t)((st & A2F_MMIO_ST_RING_FULL) ? 1u : 0u);
    out->triggered = (uint8_t)((st & A2F_MMIO_ST_TRIGGERED) ? 1u : 0u);
    out->frozen = (uint8_t)((st & A2F_MMIO_ST_FROZEN) ? 1u : 0u);
    vr_start(g, A2F_MMIO_VR_COUNT);
    out->count = vr_read16(g);
    vr_start(g, A2F_MMIO_VR_OVERFLOW);
    out->overflow = vr_read32(g);
    vr_start(g, A2F_MMIO_VR_CYCLE);
    out->cycle = vr_read32(g);
    vr_start(g, A2F_MMIO_VR_CAPTURED);
    out->captured = vr_read16(g);
    vr_start(g, A2F_MMIO_VR_FILTERED);
    out->filtered = vr_read16(g);
    vr_start(g, A2F_MMIO_VR_TRIGGERS);
    out->triggers = vr_read16(g);
    return A2F_GUEST_OK;
}

long a2f_guest_drain(a2f_guest_t *g, a2f_tap_record_t *out, size_t max_records)
{
    a2f_guest_status_t st;
    uint16_t n, i;
    int rc;

    if (g == NULL) {
        return A2F_GUEST_ERR_ARG;
    }
    rc = a2f_guest_status(g, &st);
    if (rc != A2F_GUEST_OK) {
        return rc;
    }
    n = st.count;
    if ((size_t)n > max_records) {
        n = (uint16_t)max_records;
    }
    if (n == 0u) {
        return 0;
    }
    if (out == NULL) {
        return A2F_GUEST_ERR_BOUNDS;
    }
    /* Start at the oldest record; the data port advances through the
     * ring one 8-byte record at a time. */
    reg_write(g, A2F_MMIO_IDX, A2F_MMIO_DRAIN_START);
    for (i = 0u; i < n; i++) {
        uint32_t cyc;
        uint16_t addr;
        cyc = reg_read(g, A2F_MMIO_DATA);
        cyc |= (uint32_t)reg_read(g, A2F_MMIO_DATA) << 8;
        cyc |= (uint32_t)reg_read(g, A2F_MMIO_DATA) << 16;
        cyc |= (uint32_t)reg_read(g, A2F_MMIO_DATA) << 24;
        addr = reg_read(g, A2F_MMIO_DATA);
        addr |= (uint16_t)((uint16_t)reg_read(g, A2F_MMIO_DATA) << 8);
        out[i].cycle = cyc;
        out[i].address = addr;
        out[i].data = reg_read(g, A2F_MMIO_DATA);
        out[i].flags = reg_read(g, A2F_MMIO_DATA);
    }
    return (long)n;
}
