#include "a2fpga_capture.h"

#include <string.h>

int a2f_budget_check(void)
{
    uint32_t total = A2F_BUDGET_VIDEO_LUT + A2F_BUDGET_MOCKINGBOARD_LUT +
                     A2F_BUDGET_CAPTURE_LUT;
    return (total <= A2F_BUDGET_FABRIC_LUT &&
            A2F_BUDGET_RING_BYTES == A2F_BUDGET_RING_RECORDS * A2F_RECORD_SIZE &&
            A2F_BUDGET_RING_BYTES == (size_t)A2F_BUDGET_RING_BRAM_KIB * 1024u)
               ? 1
               : 0;
}

int a2f_flags_match(uint8_t flags, uint8_t mask, uint8_t value)
{
    return ((flags & mask) == (value & mask)) ? 1 : 0;
}

int a2f_addr_is_c0xx(uint16_t addr)
{
    return ((addr & 0xFF00u) == 0xC000u) ? 1 : 0;
}

a2f_visibility_t a2f_flag_visibility(uint8_t flag_bit)
{
    switch (flag_bit) {
    case A2F_FLAG_WRITE:  /* raw R/W pin 18, normalized */
    case A2F_FLAG_IRQ:    /* slot IRQ level */
    case A2F_FLAG_RESET:  /* slot RES level */
    case A2F_FLAG_IOSEL:  /* slot IOSEL / replica decode */
    case A2F_FLAG_DEVSEL: /* slot DEVSEL / replica decode */
        return A2F_VIS_PHYSICAL;
    case A2F_FLAG_SYNC:   /* never sensed (pin 19 is video sync) */
        return A2F_VIS_EMU_ORACLE;
    case A2F_FLAG_MARKER: /* capturer-synthesized, not a bus event */
        return A2F_VIS_HOST_SYNTH;
    default:
        return A2F_VIS_UNKNOWN;
    }
}

const char *a2f_visibility_name(a2f_visibility_t vis)
{
    switch (vis) {
    case A2F_VIS_PHYSICAL:   return "physical";
    case A2F_VIS_INFERRED:   return "inferred";
    case A2F_VIS_EMU_ORACLE: return "emu-oracle-only";
    case A2F_VIS_HOST_SYNTH: return "host-synthesized";
    default:                 return "unknown";
    }
}

static int filter_passes(const a2f_filter_t *f, uint16_t addr, uint8_t flags)
{
    if (f->addr_filter_en) {
        if (addr < f->addr_lo || addr > f->addr_hi) {
            return 0;
        }
    }
    if (f->io_mode == A2F_IO_ONLY_C0XX && !a2f_addr_is_c0xx(addr)) {
        return 0;
    }
    if (f->io_mode == A2F_IO_EXCLUDE_C0XX && a2f_addr_is_c0xx(addr)) {
        return 0;
    }
    if (!a2f_flags_match(flags, f->required_mask, f->required_value)) {
        return 0;
    }
    return 1;
}

int a2f_capture_init(a2f_capture_t *cap, a2f_event_t *storage,
                     size_t capacity, const a2f_filter_t *filter)
{
    static const a2f_filter_t default_filter = {0};
    if (cap == NULL || storage == NULL || capacity == 0) {
        return -1;
    }
    memset(cap, 0, sizeof(*cap));
    cap->storage = storage;
    cap->capacity = capacity;
    cap->filter = (filter != NULL) ? *filter : default_filter;
    return 0;
}

int a2f_capture_push(a2f_capture_t *cap, uint32_t cycle,
                     uint16_t address, uint8_t data, uint8_t flags)
{
    a2f_event_t ev;
    size_t idx;
    int is_trigger;

    if (cap == NULL) {
        return -1;
    }
    cap->seen++;

    if (!filter_passes(&cap->filter, address, flags)) {
        cap->filtered_out++;
        return A2F_PUSH_FILTERED;
    }

    is_trigger = a2f_flags_match(flags, cap->filter.trigger_mask,
                                 cap->filter.trigger_value) &&
                 cap->filter.trigger_mask != 0;
    if (is_trigger) {
        cap->trigger_hits++;
    }

    switch (cap->filter.trigger_mode) {
    case A2F_TRIG_ONLY:
        if (!is_trigger) {
            cap->filtered_out++;
            return A2F_PUSH_FILTERED;
        }
        break;
    case A2F_TRIG_WINDOW:
        if (is_trigger) {
            cap->window_remaining = cap->filter.window_events;
        }
        if (cap->window_remaining == 0) {
            cap->filtered_out++;
            return A2F_PUSH_FILTERED;
        }
        cap->window_remaining--;
        break;
    case A2F_TRIG_OFF:
    default:
        break;
    }

    ev.delta_cycles = cap->have_last_cycle
                          ? (uint32_t)(cycle - cap->last_captured_cycle)
                          : 0u;
    ev.address = address;
    ev.data = data;
    ev.flags = flags;

    if (cap->count < cap->capacity) {
        idx = (cap->head + cap->count) % cap->capacity;
        cap->count++;
    } else {
        idx = cap->head; /* overwrite oldest */
        cap->head = (cap->head + 1) % cap->capacity;
        cap->dropped++;
    }
    cap->storage[idx] = ev;
    cap->last_captured_cycle = cycle;
    cap->have_last_cycle = 1;
    cap->captured++;
    return A2F_PUSH_CAPTURED;
}

size_t a2f_capture_count(const a2f_capture_t *cap)
{
    return (cap != NULL) ? cap->count : 0;
}

int a2f_capture_get(const a2f_capture_t *cap, size_t index, a2f_event_t *out)
{
    if (cap == NULL || out == NULL || index >= cap->count) {
        return -1;
    }
    *out = cap->storage[(cap->head + index) % cap->capacity];
    return 0;
}

static void put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_u64le(uint8_t *p, uint64_t v)
{
    put_u32le(p, (uint32_t)(v & 0xFFFFFFFFu));
    put_u32le(p + 4, (uint32_t)(v >> 32));
}

void a2f_event_encode(const a2f_event_t *ev, uint8_t out[A2F_RECORD_SIZE])
{
    if (ev == NULL || out == NULL) {
        return;
    }
    put_u32le(out + 0, ev->delta_cycles);
    put_u16le(out + 4, ev->address);
    out[6] = ev->data;
    out[7] = ev->flags;
}

void a2f_capture_header(const a2f_capture_t *cap, a2f_header_t *out)
{
    uint64_t total = 0;
    size_t i;

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (cap == NULL) {
        return;
    }
    for (i = 0; i < cap->count; i++) {
        total += cap->storage[(cap->head + i) % cap->capacity].delta_cycles;
    }
    out->version = A2F_FORMAT_VERSION;
    out->capacity_records = (uint32_t)cap->capacity;
    out->total_cycles = total;
    out->recorded = (uint64_t)cap->count;
    out->dropped = cap->dropped;
    out->trigger_hits = cap->trigger_hits;
}

int a2f_capture_serialize(const a2f_capture_t *cap, uint8_t *out,
                          size_t out_cap, size_t *out_len)
{
    size_t needed = A2F_HEADER_SIZE + cap->count * A2F_RECORD_SIZE;
    a2f_header_t hdr;
    size_t i;

    if (cap == NULL || out == NULL) {
        if (out_len != NULL) {
            *out_len = needed;
        }
        return -1;
    }
    if (out_len != NULL) {
        *out_len = needed;
    }
    if (out_cap < needed) {
        return -1;
    }

    a2f_capture_header(cap, &hdr);
    memset(out, 0, A2F_HEADER_SIZE);
    put_u32le(out + 0, A2F_MAGIC_U32);
    put_u16le(out + 4, A2F_FORMAT_VERSION);
    put_u16le(out + 6, (uint16_t)A2F_HEADER_SIZE);
    put_u16le(out + 8, (uint16_t)A2F_RECORD_SIZE);
    put_u16le(out + 10, 0); /* reserved */
    put_u32le(out + 12, hdr.capacity_records);
    put_u64le(out + 16, hdr.total_cycles);
    put_u64le(out + 24, hdr.recorded);
    put_u64le(out + 32, hdr.dropped);
    put_u64le(out + 40, hdr.trigger_hits);

    for (i = 0; i < cap->count; i++) {
        const a2f_event_t *ev =
            &cap->storage[(cap->head + i) % cap->capacity];
        a2f_event_encode(ev, out + A2F_HEADER_SIZE + i * A2F_RECORD_SIZE);
    }
    return 0;
}

int a2f_trace_encode(const a2f_header_t *hdr, const a2f_event_t *events,
                     size_t count, uint8_t *out, size_t out_cap,
                     size_t *out_len)
{
    size_t needed;
    uint64_t total = 0;
    size_t i;

    if (count > (SIZE_MAX - A2F_HEADER_SIZE) / A2F_RECORD_SIZE) {
        if (out_len != NULL) {
            *out_len = 0;
        }
        return -1;
    }
    needed = A2F_HEADER_SIZE + count * A2F_RECORD_SIZE;
    if (out_len != NULL) {
        *out_len = needed;
    }
    if (hdr == NULL || out == NULL || (events == NULL && count != 0) ||
        hdr->version != A2F_FORMAT_VERSION ||
        hdr->recorded != (uint64_t)count) {
        return -1;
    }
    for (i = 0; i < count; i++) {
        total += events[i].delta_cycles;
    }
    if (total != hdr->total_cycles) {
        return -1;
    }
    if (out_cap < needed) {
        return -1;
    }

    memset(out, 0, A2F_HEADER_SIZE);
    put_u32le(out + 0, A2F_MAGIC_U32);
    put_u16le(out + 4, A2F_FORMAT_VERSION);
    put_u16le(out + 6, (uint16_t)A2F_HEADER_SIZE);
    put_u16le(out + 8, (uint16_t)A2F_RECORD_SIZE);
    put_u16le(out + 10, 0); /* reserved */
    put_u32le(out + 12, hdr->capacity_records);
    put_u64le(out + 16, hdr->total_cycles);
    put_u64le(out + 24, hdr->recorded);
    put_u64le(out + 32, hdr->dropped);
    put_u64le(out + 40, hdr->trigger_hits);

    for (i = 0; i < count; i++) {
        uint8_t *r = out + A2F_HEADER_SIZE + i * A2F_RECORD_SIZE;
        put_u32le(r + 0, events[i].delta_cycles);
        put_u16le(r + 4, events[i].address);
        r[6] = events[i].data;
        r[7] = events[i].flags;
    }
    return 0;
}
