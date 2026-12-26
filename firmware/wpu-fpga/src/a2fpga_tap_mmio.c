/*
 * a2fpga_tap_mmio.c — slot-register wrapper model (A2-1871).
 * Mirrors rtl/a2fpga_tap_mmio.v register for register; the golden
 * vectors emitted by test/test_a2fpga_tap_guest.c are replayed by
 * rtl/tb_a2fpga_tap_mmio.v for C-vs-RTL parity.
 */
#include "a2fpga_tap_mmio.h"

#include <string.h>

static uint8_t log2_floor(size_t v)
{
    uint8_t n = 0u;
    while (v > 1u && n < 31u) {
        v >>= 1;
        n++;
    }
    return n;
}

static void build_filter(const a2f_mmio_t *m, a2f_tap_filter_t *f)
{
    memset(f, 0, sizeof(*f));
    f->addr_filter_en = m->addr_en ? 1 : 0;
    f->addr_lo = m->addr_lo;
    f->addr_hi = m->addr_hi;
    /* Reserved encodings fall back to the most permissive safe value. */
    f->rw_mode = (m->rw_mode <= (uint8_t)A2F_TAP_RW_WRITE_ONLY)
                     ? (a2f_tap_rw_mode_t)m->rw_mode
                     : A2F_TAP_RW_ANY;
    f->slot_mode = (m->slot_mode <= (uint8_t)A2F_TAP_SLOT_IO_OR_ROM)
                       ? (a2f_tap_slot_mode_t)m->slot_mode
                       : A2F_TAP_SLOT_OFF;
    f->slot = (m->slot_any || m->slot > 7u) ? 0xFFu : m->slot;
    f->required_mask = m->req_mask;
    f->required_value = m->req_value;
    f->trigger_mode = (m->trig_mode <= (uint8_t)A2F_TRIG_PRE)
                          ? (a2f_trigger_mode_t)m->trig_mode
                          : A2F_TRIG_OFF;
    f->trigger_mask = m->trig_mask;
    f->trigger_value = m->trig_value;
    f->window_events = m->window;
}

static void reinit_tap(a2f_mmio_t *m)
{
    a2f_tap_filter_t f;
    build_filter(m, &f);
    (void)a2f_tap_init(&m->tap, m->ring, m->capacity, &f);
    a2f_tap_set_oracle_sync(&m->tap, 0);
}

int a2f_mmio_init(a2f_mmio_t *m, a2f_tap_record_t *ring, size_t capacity)
{
    if (m == NULL || ring == NULL || capacity == 0u) {
        return -1;
    }
    memset(m, 0, sizeof(*m));
    m->ring = ring;
    m->capacity = capacity;
    reinit_tap(m);
    return 0;
}

int a2f_mmio_armed(const a2f_mmio_t *m)
{
    return (m != NULL) ? m->armed : 0;
}

size_t a2f_mmio_count(const a2f_mmio_t *m)
{
    return (m != NULL) ? a2f_tap_count(&m->tap) : 0u;
}

uint64_t a2f_mmio_overflow(const a2f_mmio_t *m)
{
    return (m != NULL) ? a2f_tap_overflow_count(&m->tap) : 0u;
}

const a2f_tap_t *a2f_mmio_tap(const a2f_mmio_t *m)
{
    return (m != NULL) ? &m->tap : NULL;
}

int a2f_mmio_drain(const a2f_mmio_t *m, a2f_event_t *out, size_t out_cap)
{
    if (m == NULL) {
        return -1;
    }
    return (int)a2f_tap_drain(&m->tap, out, out_cap);
}

int a2f_mmio_sample(a2f_mmio_t *m, const a2f_tap_pins_t *pins, uint8_t oracle)
{
    int r;
    if (m == NULL || pins == NULL) {
        return -1;
    }
    uint32_t stamp = m->cycle;
    m->cycle++;
    if (!m->armed) {
        return A2F_TAP_FILTERED; /* disarmed: dropped silently */
    }
    r = a2f_tap_sample(&m->tap, stamp, pins, oracle);
    return r;
}

/* ------------------------------------------------------------------ */
/* Virtual register space                                              */
/* ------------------------------------------------------------------ */

static uint8_t vr_byte(const a2f_mmio_t *m, uint8_t idx)
{
    switch (idx) {
    case A2F_MMIO_VR_COUNT + 0u:
        return (uint8_t)(a2f_tap_count(&m->tap) & 0xFFu);
    case A2F_MMIO_VR_COUNT + 1u:
        return (uint8_t)((a2f_tap_count(&m->tap) >> 8) & 0xFFu);
    case A2F_MMIO_VR_OVERFLOW + 0u:
        return (uint8_t)(m->tap.overflow_count & 0xFFu);
    case A2F_MMIO_VR_OVERFLOW + 1u:
        return (uint8_t)((m->tap.overflow_count >> 8) & 0xFFu);
    case A2F_MMIO_VR_OVERFLOW + 2u:
        return (uint8_t)((m->tap.overflow_count >> 16) & 0xFFu);
    case A2F_MMIO_VR_OVERFLOW + 3u:
        return (uint8_t)((m->tap.overflow_count >> 24) & 0xFFu);
    case A2F_MMIO_VR_CYCLE + 0u:
        return (uint8_t)(m->cycle & 0xFFu);
    case A2F_MMIO_VR_CYCLE + 1u:
        return (uint8_t)((m->cycle >> 8) & 0xFFu);
    case A2F_MMIO_VR_CYCLE + 2u:
        return (uint8_t)((m->cycle >> 16) & 0xFFu);
    case A2F_MMIO_VR_CYCLE + 3u:
        return (uint8_t)((m->cycle >> 24) & 0xFFu);
    case A2F_MMIO_VR_CAPTURED + 0u:
        return (uint8_t)(m->tap.captured & 0xFFu);
    case A2F_MMIO_VR_CAPTURED + 1u:
        return (uint8_t)((m->tap.captured >> 8) & 0xFFu);
    case A2F_MMIO_VR_FILTERED + 0u:
        return (uint8_t)(m->tap.filtered_out & 0xFFu);
    case A2F_MMIO_VR_FILTERED + 1u:
        return (uint8_t)((m->tap.filtered_out >> 8) & 0xFFu);
    case A2F_MMIO_VR_TRIGGERS + 0u:
        return (uint8_t)(m->tap.trigger_hits & 0xFFu);
    case A2F_MMIO_VR_TRIGGERS + 1u:
        return (uint8_t)((m->tap.trigger_hits >> 8) & 0xFFu);
    default:
        return 0u;
    }
}

static uint8_t drain_byte(a2f_mmio_t *m)
{
    a2f_tap_record_t rec;
    uint8_t b = 0u;

    if (!m->drain_active || m->drain_index >= a2f_tap_count(&m->tap)) {
        m->drain_active = 0;
        return 0u;
    }
    if (a2f_tap_get(&m->tap, (size_t)m->drain_index, &rec) != 0) {
        m->drain_active = 0;
        return 0u;
    }
    switch (m->drain_phase) {
    case 0u: b = (uint8_t)(rec.cycle & 0xFFu); break;
    case 1u: b = (uint8_t)((rec.cycle >> 8) & 0xFFu); break;
    case 2u: b = (uint8_t)((rec.cycle >> 16) & 0xFFu); break;
    case 3u: b = (uint8_t)((rec.cycle >> 24) & 0xFFu); break;
    case 4u: b = (uint8_t)(rec.address & 0xFFu); break;
    case 5u: b = (uint8_t)((rec.address >> 8) & 0xFFu); break;
    case 6u: b = rec.data; break;
    default: b = rec.flags; break;
    }
    m->drain_phase++;
    if (m->drain_phase >= 8u) {
        m->drain_phase = 0u;
        m->drain_index++;
        if (m->drain_index >= a2f_tap_count(&m->tap)) {
            m->drain_active = 0;
        }
    }
    return b;
}

/* ------------------------------------------------------------------ */
/* Register access                                                     */
/* ------------------------------------------------------------------ */

uint8_t a2f_mmio_read(a2f_mmio_t *m, uint8_t off)
{
    if (m == NULL || off >= A2F_MMIO_WINDOW_SIZE) {
        return 0u;
    }
    switch (off) {
    case A2F_MMIO_STATUS: {
        uint8_t st = 0u;
        if (m->armed) {
            st |= A2F_MMIO_ST_ARMED;
        }
        if (m->tap.overflow_sticky) {
            st |= A2F_MMIO_ST_OVERFLOW;
        }
        if (m->tap.have_evicted) {
            st |= A2F_MMIO_ST_HAVE_EVICTED;
        }
        if (a2f_tap_count(&m->tap) == m->capacity) {
            st |= A2F_MMIO_ST_RING_FULL;
        }
        if (a2f_tap_pre_triggered(&m->tap)) {
            st |= A2F_MMIO_ST_TRIGGERED;
        }
        if (a2f_tap_pre_frozen(&m->tap)) {
            st |= A2F_MMIO_ST_FROZEN;
        }
        return st;
    }
    case A2F_MMIO_ID:
        return A2F_MMIO_ID_VALUE;
    case A2F_MMIO_CAPS:
        return (uint8_t)((A2F_MMIO_VERSION << 4) | (log2_floor(m->capacity) & 0x0Fu));
    case A2F_MMIO_ADDR_LO:
        return (uint8_t)(m->addr_lo & 0xFFu);
    case A2F_MMIO_ADDR_HI:
        return (uint8_t)((m->addr_lo >> 8) & 0xFFu);
    case A2F_MMIO_FILT:
        return (uint8_t)(((m->rw_mode & A2F_MMIO_FILT_RW_MASK) << A2F_MMIO_FILT_RW_SHIFT) |
                         ((m->slot_mode & 0x03u) << A2F_MMIO_FILT_SLOT_SHIFT) |
                         (m->addr_en ? A2F_MMIO_FILT_ADDR_EN : 0u) |
                         (m->slot_any ? A2F_MMIO_FILT_SLOT_ANY : 0u) |
                         ((m->trig_mode & 0x03u) << A2F_MMIO_FILT_TRIG_SHIFT));
    case A2F_MMIO_SLOT:
        return (uint8_t)(m->slot & 0x07u);
    case A2F_MMIO_REQ_MASK:
        return m->req_mask;
    case A2F_MMIO_REQ_VALUE:
        return m->req_value;
    case A2F_MMIO_TRIG_MASK:
        return m->trig_mask;
    case A2F_MMIO_TRIG_VALUE:
        return m->trig_value;
    case A2F_MMIO_WINDOW_LO:
        return (uint8_t)(m->window & 0xFFu);
    case A2F_MMIO_WINDOW_HI:
        return (uint8_t)((m->window >> 8) & 0xFFu);
    case A2F_MMIO_IDX:
        return m->idx;
    case A2F_MMIO_DATA:
        if (m->drain_active) {
            return drain_byte(m);
        } else {
            uint8_t b = vr_byte(m, m->idx);
            m->idx = (uint8_t)((m->idx + 1u) % A2F_MMIO_VR_MAX);
            return b;
        }
    default:
        return 0u; /* CTRL is write-only */
    }
}

void a2f_mmio_write(a2f_mmio_t *m, uint8_t off, uint8_t val)
{
    if (m == NULL || off >= A2F_MMIO_WINDOW_SIZE) {
        return;
    }
    switch (off) {
    case A2F_MMIO_CTRL:
        if ((val & A2F_MMIO_CTRL_STICKY_CLR) != 0u) {
            m->tap.overflow_sticky = 0;
        }
        if ((val & A2F_MMIO_CTRL_RING_RESET) != 0u) {
            reinit_tap(m);
            m->armed = 0;
            m->drain_active = 0;
            m->cycle = 0u; /* the RTL clear pulse resets the tap counter */
        }
        if ((val & A2F_MMIO_CTRL_ARM) != 0u) {
            reinit_tap(m);
            m->armed = 1;
            m->cycle = 0u;
        }
        break;
    case A2F_MMIO_ADDR_LO:
        m->addr_lo = (uint16_t)((m->addr_lo & 0xFF00u) | val);
        break;
    case A2F_MMIO_ADDR_HI:
        m->addr_lo = (uint16_t)((m->addr_lo & 0x00FFu) | ((uint16_t)val << 8));
        break;
    case A2F_MMIO_FILT:
        m->rw_mode = (uint8_t)((val & A2F_MMIO_FILT_RW_MASK) >> A2F_MMIO_FILT_RW_SHIFT);
        m->slot_mode = (uint8_t)((val & A2F_MMIO_FILT_SLOT_MASK) >> A2F_MMIO_FILT_SLOT_SHIFT);
        m->addr_en = (uint8_t)((val & A2F_MMIO_FILT_ADDR_EN) ? 1u : 0u);
        m->slot_any = (uint8_t)((val & A2F_MMIO_FILT_SLOT_ANY) ? 1u : 0u);
        m->trig_mode = (uint8_t)((val & A2F_MMIO_FILT_TRIG_MASK) >> A2F_MMIO_FILT_TRIG_SHIFT);
        break;
    case A2F_MMIO_SLOT:
        m->slot = (uint8_t)(val & 0x07u);
        break;
    case A2F_MMIO_REQ_MASK:
        m->req_mask = val;
        break;
    case A2F_MMIO_REQ_VALUE:
        m->req_value = val;
        break;
    case A2F_MMIO_TRIG_MASK:
        m->trig_mask = val;
        break;
    case A2F_MMIO_TRIG_VALUE:
        m->trig_value = val;
        break;
    case A2F_MMIO_WINDOW_LO:
        m->window = (uint16_t)((m->window & 0xFF00u) | val);
        break;
    case A2F_MMIO_WINDOW_HI:
        m->window = (uint16_t)((m->window & 0x00FFu) | ((uint16_t)val << 8));
        break;
    case A2F_MMIO_IDX:
        if ((val & A2F_MMIO_DRAIN_START) != 0u) {
            m->drain_active = 1;
            m->drain_index = (uint16_t)(val & A2F_MMIO_DRAIN_INDEX_MASK);
            m->drain_phase = 0u;
        } else {
            m->idx = (uint8_t)(val % A2F_MMIO_VR_MAX);
        }
        break;
    case A2F_MMIO_DATA:
    default:
        break; /* virtual writes are fail-closed */
    }
}
