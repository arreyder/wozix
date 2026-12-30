/*
 * a2fpga_passive_tap.c — passive, cycle-timestamped bus-event tap model.
 * See include/a2fpga_passive_tap.h for the contract. No dynamic
 * allocation; the ring is caller-provided (in the RTL it is BRAM).
 */
#include "a2fpga_passive_tap.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Slot decode                                                         */
/* ------------------------------------------------------------------ */

int a2f_slot_io_lo(uint8_t slot, uint16_t *lo, uint16_t *hi)
{
    if (slot >= A2F_SLOT_COUNT || lo == NULL || hi == NULL) {
        return -1;
    }
    *lo = (uint16_t)(A2F_SLOT_IO_BASE + A2F_SLOT_IO_STRIDE * slot);
    *hi = (uint16_t)(*lo + A2F_SLOT_IO_STRIDE - 1u);
    return 0;
}

int a2f_slot_rom_lo(uint8_t slot, uint16_t *lo, uint16_t *hi)
{
    if (slot < 1u || slot >= A2F_SLOT_COUNT || lo == NULL || hi == NULL) {
        return -1;
    }
    *lo = (uint16_t)(A2F_SLOT_ROM_BASE + A2F_SLOT_ROM_STRIDE * (slot - 1u));
    *hi = (uint16_t)(*lo + A2F_SLOT_ROM_STRIDE - 1u);
    return 0;
}

int a2f_addr_is_slot_io(uint16_t addr, uint8_t slot)
{
    uint16_t lo, hi;
    if (a2f_slot_io_lo(slot, &lo, &hi) != 0) {
        return 0;
    }
    return (addr >= lo && addr <= hi) ? 1 : 0;
}

int a2f_addr_is_slot_rom(uint16_t addr, uint8_t slot)
{
    uint16_t lo, hi;
    if (a2f_slot_rom_lo(slot, &lo, &hi) != 0) {
        return 0;
    }
    return (addr >= lo && addr <= hi) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Raw pins -> normalized flags                                        */
/* ------------------------------------------------------------------ */

uint8_t a2f_tap_pins_to_flags(const a2f_tap_pins_t *pins)
{
    uint8_t flags = 0u;
    if (pins == NULL) {
        return 0u;
    }
    flags |= a2f_rw_pin_to_flags(pins->rw_pin);
    if (pins->ioselect != 0u) {
        flags |= A2F_FLAG_IOSEL;
    }
    if (pins->devsel != 0u) {
        flags |= A2F_FLAG_DEVSEL;
    }
    if (pins->irq != 0u) {
        flags |= A2F_FLAG_IRQ;
    }
    if (pins->res != 0u) {
        flags |= A2F_FLAG_RESET;
    }
    return flags;
}

int a2f_tap_flags_observable(uint8_t flags, int oracle_sync_en)
{
    uint8_t allowed = (uint8_t)(A2F_FLAG_WRITE | A2F_FLAG_IRQ |
                                A2F_FLAG_RESET | A2F_FLAG_IOSEL |
                                A2F_FLAG_DEVSEL);
    if (oracle_sync_en) {
        allowed |= A2F_FLAG_SYNC;
    }
    return ((flags & (uint8_t)~allowed) == 0u) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Hardware filter                                                     */
/* ------------------------------------------------------------------ */

static int tap_slot_passes(const a2f_tap_filter_t *f, uint16_t addr)
{
    int io, rom;

    if (f->slot_mode == A2F_TAP_SLOT_OFF) {
        return 1;
    }
    if (f->slot == 0xFFu) {
        io = (addr >= 0xC080u && addr <= 0xC0FFu) ? 1 : 0;
        rom = (addr >= 0xC100u && addr <= 0xC7FFu) ? 1 : 0;
    } else {
        io = a2f_addr_is_slot_io(addr, f->slot);
        rom = a2f_addr_is_slot_rom(addr, f->slot);
    }
    switch (f->slot_mode) {
    case A2F_TAP_SLOT_IO:
        return io;
    case A2F_TAP_SLOT_ROM:
        return rom;
    case A2F_TAP_SLOT_IO_OR_ROM:
        return (io || rom) ? 1 : 0;
    default:
        return 1;
    }
}

static int tap_filter_passes(const a2f_tap_filter_t *f, uint16_t addr,
                             uint8_t flags)
{
    if (f->addr_filter_en) {
        if (addr < f->addr_lo || addr > f->addr_hi) {
            return 0;
        }
    }
    if (f->rw_mode == A2F_TAP_RW_READ_ONLY && A2F_EV_IS_WRITE(flags)) {
        return 0;
    }
    if (f->rw_mode == A2F_TAP_RW_WRITE_ONLY && !A2F_EV_IS_WRITE(flags)) {
        return 0;
    }
    if (!tap_slot_passes(f, addr)) {
        return 0;
    }
    if (!a2f_flags_match(flags, f->required_mask, f->required_value)) {
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Tap                                                                 */
/* ------------------------------------------------------------------ */

int a2f_tap_init(a2f_tap_t *tap, a2f_tap_record_t *storage, size_t capacity,
                 const a2f_tap_filter_t *filter)
{
    static const a2f_tap_filter_t default_filter = {0};

    if (tap == NULL || storage == NULL || capacity == 0u) {
        return -1;
    }
    memset(tap, 0, sizeof(*tap));
    tap->storage = storage;
    tap->capacity = capacity;
    tap->filter = (filter != NULL) ? *filter : default_filter;
    return 0;
}

void a2f_tap_set_oracle_sync(a2f_tap_t *tap, int enable)
{
    if (tap != NULL) {
        tap->oracle_sync_en = (enable != 0) ? 1 : 0;
    }
}

int a2f_tap_sample(a2f_tap_t *tap, uint32_t cycle,
                   const a2f_tap_pins_t *pins, uint8_t oracle_sync)
{
    uint8_t flags;
    size_t idx;
    int is_trigger;

    if (tap == NULL || pins == NULL) {
        return -1;
    }
    tap->seen++;

    flags = a2f_tap_pins_to_flags(pins);
    if (oracle_sync != 0u && tap->oracle_sync_en) {
        flags |= A2F_FLAG_SYNC;
        tap->oracle_sync_used++;
    }
    if (!a2f_tap_flags_observable(flags, tap->oracle_sync_en)) {
        tap->filtered_out++;
        return A2F_TAP_FILTERED;
    }
    if (!tap_filter_passes(&tap->filter, pins->addr, flags)) {
        tap->filtered_out++;
        return A2F_TAP_FILTERED;
    }

    is_trigger = (tap->filter.trigger_mask != 0u) &&
                 a2f_flags_match(flags, tap->filter.trigger_mask,
                                 tap->filter.trigger_value);
    if (is_trigger) {
        tap->trigger_hits++;
    }

    switch (tap->filter.trigger_mode) {
    case A2F_TRIG_ONLY:
        if (!is_trigger) {
            tap->filtered_out++;
            return A2F_TAP_FILTERED;
        }
        break;
    case A2F_TRIG_WINDOW:
        if (is_trigger) {
            tap->window_remaining = tap->filter.window_events;
        }
        if (tap->window_remaining == 0u) {
            tap->filtered_out++;
            return A2F_TAP_FILTERED;
        }
        tap->window_remaining--;
        break;
    case A2F_TRIG_PRE:
        if (tap->pre_frozen) {
            tap->filtered_out++;
            return A2F_TAP_FILTERED;
        }
        if (!tap->pre_triggered) {
            if (is_trigger) {
                /* First trigger: capture this record, then arm the
                 * bounded post-trigger window (0 = freeze now). */
                tap->pre_triggered = 1;
                if (tap->filter.window_events == 0u) {
                    tap->post_remaining = 0u;
                    tap->pre_frozen = 1;
                } else {
                    tap->post_remaining = tap->filter.window_events;
                }
            }
        } else {
            /* Retriggers do not extend the frozen window. */
            tap->post_remaining--;
            if (tap->post_remaining == 0u) {
                tap->pre_frozen = 1;
            }
        }
        break;
    case A2F_TRIG_OFF:
    default:
        break;
    }

    if (tap->count < tap->capacity) {
        idx = (tap->head + tap->count) % tap->capacity;
        tap->count++;
    } else {
        idx = tap->head;
        tap->evicted_cycle = tap->storage[idx].cycle;
        tap->have_evicted = 1;
        tap->head = (tap->head + 1u) % tap->capacity;
        tap->overflow_count++;
        tap->overflow_sticky = 1;
    }
    tap->storage[idx].cycle = cycle;
    tap->storage[idx].address = pins->addr;
    tap->storage[idx].data = pins->data;
    tap->storage[idx].flags = flags;
    tap->last_captured_cycle = cycle;
    tap->have_last_cycle = 1;
    tap->captured++;
    return A2F_TAP_CAPTURED;
}

size_t a2f_tap_count(const a2f_tap_t *tap)
{
    return (tap != NULL) ? tap->count : 0u;
}

int a2f_tap_get(const a2f_tap_t *tap, size_t index, a2f_tap_record_t *out)
{
    if (tap == NULL || out == NULL || index >= tap->count) {
        return -1;
    }
    *out = tap->storage[(tap->head + index) % tap->capacity];
    return 0;
}

uint64_t a2f_tap_overflow_count(const a2f_tap_t *tap)
{
    return (tap != NULL) ? tap->overflow_count : 0u;
}

int a2f_tap_overflow_sticky(const a2f_tap_t *tap)
{
    return (tap != NULL) ? tap->overflow_sticky : 0;
}

int a2f_tap_pre_triggered(const a2f_tap_t *tap)
{
    if (tap == NULL || tap->filter.trigger_mode != A2F_TRIG_PRE) {
        return 0;
    }
    return tap->pre_triggered;
}

int a2f_tap_pre_frozen(const a2f_tap_t *tap)
{
    if (tap == NULL || tap->filter.trigger_mode != A2F_TRIG_PRE) {
        return 0;
    }
    return tap->pre_frozen;
}

/* Delta of record `index` (0 = oldest) exactly as a2f_capture_push
 * would have stored it: the first survivor uses the eviction shadow. */
static uint32_t tap_delta_at(const a2f_tap_t *tap, size_t index)
{
    const a2f_tap_record_t *r =
        &tap->storage[(tap->head + index) % tap->capacity];
    if (index == 0u) {
        return tap->have_evicted ? (uint32_t)(r->cycle - tap->evicted_cycle)
                                 : 0u;
    }
    {
        const a2f_tap_record_t *p =
            &tap->storage[(tap->head + index - 1u) % tap->capacity];
        return (uint32_t)(r->cycle - p->cycle);
    }
}

long a2f_tap_drain(const a2f_tap_t *tap, a2f_event_t *out, size_t out_cap)
{
    size_t i;

    if (tap == NULL || out == NULL || out_cap < tap->count) {
        return -1;
    }
    for (i = 0u; i < tap->count; i++) {
        const a2f_tap_record_t *r =
            &tap->storage[(tap->head + i) % tap->capacity];
        out[i].delta_cycles = tap_delta_at(tap, i);
        out[i].address = r->address;
        out[i].data = r->data;
        out[i].flags = r->flags;
    }
    return (long)tap->count;
}

void a2f_tap_header(const a2f_tap_t *tap, a2f_header_t *out)
{
    uint64_t total = 0u;
    size_t i;

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (tap == NULL) {
        return;
    }
    for (i = 0u; i < tap->count; i++) {
        total += tap_delta_at(tap, i);
    }
    out->version = A2F_FORMAT_VERSION;
    out->capacity_records = (uint32_t)tap->capacity;
    out->total_cycles = total;
    out->recorded = (uint64_t)tap->count;
    out->dropped = tap->overflow_count;
    out->trigger_hits = tap->trigger_hits;
}

static void tap_put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void tap_put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void tap_put_u64le(uint8_t *p, uint64_t v)
{
    tap_put_u32le(p, (uint32_t)(v & 0xFFFFFFFFu));
    tap_put_u32le(p + 4, (uint32_t)(v >> 32));
}

int a2f_tap_serialize(const a2f_tap_t *tap, uint8_t *out, size_t out_cap,
                      size_t *out_len)
{
    size_t needed;
    a2f_header_t hdr;
    size_t i;

    if (tap == NULL || out == NULL) {
        return -1;
    }
    needed = A2F_HEADER_SIZE + tap->count * A2F_RECORD_SIZE;
    if (out_len != NULL) {
        *out_len = needed;
    }
    if (out_cap < needed) {
        return -1;
    }

    a2f_tap_header(tap, &hdr);
    memset(out, 0, A2F_HEADER_SIZE);
    tap_put_u32le(out + 0, A2F_MAGIC_U32);
    tap_put_u16le(out + 4, A2F_FORMAT_VERSION);
    tap_put_u16le(out + 6, (uint16_t)A2F_HEADER_SIZE);
    tap_put_u16le(out + 8, (uint16_t)A2F_RECORD_SIZE);
    tap_put_u16le(out + 10, 0u); /* reserved */
    tap_put_u32le(out + 12, hdr.capacity_records);
    tap_put_u64le(out + 16, hdr.total_cycles);
    tap_put_u64le(out + 24, hdr.recorded);
    tap_put_u64le(out + 32, hdr.dropped);
    tap_put_u64le(out + 40, hdr.trigger_hits);

    for (i = 0u; i < tap->count; i++) {
        const a2f_tap_record_t *r =
            &tap->storage[(tap->head + i) % tap->capacity];
        uint8_t *rec = out + A2F_HEADER_SIZE + i * A2F_RECORD_SIZE;
        tap_put_u32le(rec + 0, tap_delta_at(tap, i));
        tap_put_u16le(rec + 4, r->address);
        rec[6] = r->data;
        rec[7] = r->flags;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Device headroom (verified baseline; see the header and the doc)    */
/* ------------------------------------------------------------------ */

int a2f_device_headroom_check(void)
{
    return (A2F_DEVICE_BASELINE_VERIFIED == 1 &&
            A2F_DEVICE_BASELINE_LOGIC <= A2F_DEVICE_LOGIC_TOTAL &&
            A2F_DEVICE_BASELINE_REG <= A2F_DEVICE_REG_TOTAL &&
            A2F_DEVICE_BASELINE_BSRAM <= A2F_DEVICE_BSRAM_BLOCKS &&
            A2F_DEVICE_BASELINE_DSP <= A2F_DEVICE_DSP_TOTAL &&
            A2F_TAP_FREE_LOGIC ==
                A2F_DEVICE_LOGIC_TOTAL - A2F_DEVICE_BASELINE_LOGIC &&
            A2F_TAP_FREE_REG == A2F_DEVICE_REG_TOTAL - A2F_DEVICE_BASELINE_REG &&
            A2F_TAP_FREE_BSRAM_BLOCKS ==
                A2F_DEVICE_BSRAM_BLOCKS - A2F_DEVICE_BASELINE_BSRAM &&
            A2F_TAP_FREE_BSRAM_BYTES ==
                A2F_TAP_FREE_BSRAM_BLOCKS * A2F_DEVICE_BSRAM_BLOCK_BYTES &&
            A2F_TAP_RING_RECORDS_MAX ==
                A2F_TAP_FREE_BSRAM_BYTES / A2F_RECORD_SIZE &&
            A2F_TAP_RING_RECORDS_MAX == 1728u &&
            A2F_TAP_RING_RECORDS_MAX * A2F_RECORD_SIZE <=
                A2F_TAP_FREE_BSRAM_BYTES &&
            /* the v0.1 64 KiB ring guess does NOT fit the free BSRAM */
            A2F_BUDGET_RING_RECORDS > A2F_TAP_RING_RECORDS_MAX) ? 1 : 0;
}
