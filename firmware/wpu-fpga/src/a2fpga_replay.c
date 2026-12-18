#include "a2fpga_replay.h"

#include <string.h>

static uint16_t get_u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get_u64le(const uint8_t *p)
{
    return (uint64_t)get_u32le(p) | ((uint64_t)get_u32le(p + 4) << 32);
}

int a2f_replay_header(const uint8_t *buf, size_t len, a2f_header_t *out)
{
    if (buf == NULL || out == NULL || len < A2F_HEADER_SIZE) {
        return -1;
    }
    if (get_u32le(buf + 0) != A2F_MAGIC_U32) {
        return -1;
    }
    if (get_u16le(buf + 4) != A2F_FORMAT_VERSION) {
        return -1;
    }
    if (get_u16le(buf + 6) != A2F_HEADER_SIZE) {
        return -1;
    }
    if (get_u16le(buf + 8) != A2F_RECORD_SIZE) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->version = get_u16le(buf + 4);
    out->capacity_records = get_u32le(buf + 12);
    out->total_cycles = get_u64le(buf + 16);
    out->recorded = get_u64le(buf + 24);
    out->dropped = get_u64le(buf + 32);
    out->trigger_hits = get_u64le(buf + 40);
    return 0;
}

void a2f_replay_accumulate(a2f_replay_stats_t *stats, const a2f_event_t *ev)
{
    uint64_t absolute;
    int is_rti;

    if (stats == NULL || ev == NULL) {
        return;
    }
    stats->total_cycles += ev->delta_cycles;
    absolute = stats->total_cycles;
    stats->records++;

    if (ev->flags & A2F_FLAG_MARKER) {
        stats->marker_records++;
        if (ev->data == A2F_MARKER_OVERFLOW) {
            stats->overflow_markers++;
        }
        return;
    }
    if (ev->flags & A2F_FLAG_SYNC) {
        stats->opcode_fetches++;
    }
    if (ev->flags & A2F_FLAG_WRITE) {
        stats->write_count++;
    } else {
        stats->read_count++;
    }
    if (a2f_addr_is_c0xx(ev->address)) {
        stats->c0xx_total++;
        stats->c0xx_hist[(ev->address >> 4) & 0xFu]++;
        if (ev->address < 0xC080u) {
            stats->softswitch_count++;
            if (stats->have_last_softswitch &&
                stats->last_softswitch_addr != ev->address) {
                stats->softswitch_transitions++;
            }
            stats->last_softswitch_addr = ev->address;
            stats->have_last_softswitch = 1;
        } else {
            stats->slot_io_count++;
        }
    }

    if (ev->flags & A2F_FLAG_IRQ) {
        if (stats->irq_events > 0) {
            uint64_t gap = absolute - stats->last_irq_cycle;
            if (gap > stats->max_irq_gap_cycles) {
                stats->max_irq_gap_cycles = gap;
            }
        }
        if (!stats->irq_pending) {
            stats->irq_pending = 1;
            stats->irq_first_cycle = absolute;
        }
        stats->last_irq_cycle = absolute;
        stats->irq_events++;
    }

    is_rti = ((ev->flags & A2F_FLAG_SYNC) != 0 && ev->data == 0x40u);
    if (is_rti) {
        stats->rti_fetches++;
        if (stats->irq_pending) {
            uint64_t lat = absolute - stats->irq_first_cycle;
            stats->irq_rti_count++;
            stats->irq_rti_sum_cycles += lat;
            if (stats->irq_rti_count == 1u ||
                lat < stats->irq_rti_min_cycles) {
                stats->irq_rti_min_cycles = lat;
            }
            if (lat > stats->irq_rti_max_cycles) {
                stats->irq_rti_max_cycles = lat;
            }
            if (!stats->irq_to_rti_valid) {
                stats->irq_to_rti_valid = 1;
                stats->irq_to_rti_cycles = lat;
            }
            stats->irq_pending = 0;
        }
    }
}

int a2f_replay_decode(const uint8_t *buf, size_t len,
                      a2f_event_t *events_out, size_t events_cap,
                      a2f_replay_stats_t *stats)
{
    a2f_header_t hdr;
    size_t payload, count, i;

    if (a2f_replay_header(buf, len, &hdr) != 0) {
        return -1;
    }
    payload = len - A2F_HEADER_SIZE;
    if ((payload % A2F_RECORD_SIZE) != 0) {
        return -1; /* truncated record */
    }
    count = payload / A2F_RECORD_SIZE;
    if (hdr.recorded != (uint64_t)count) {
        return -1; /* header/payload disagreement: corrupt */
    }
    {
        uint64_t sum = 0;
        size_t j;
        for (j = 0; j < count; j++) {
            sum += get_u32le(buf + A2F_HEADER_SIZE + j * A2F_RECORD_SIZE);
        }
        if (sum != hdr.total_cycles) {
            return -1; /* corrupt total, checked with or without stats */
        }
    }
    if (events_out != NULL && events_cap < count) {
        return -1;
    }
    if (stats != NULL) {
        memset(stats, 0, sizeof(*stats));
        stats->dropped = hdr.dropped;
        stats->trigger_hits = hdr.trigger_hits;
    }
    for (i = 0; i < count; i++) {
        const uint8_t *r = buf + A2F_HEADER_SIZE + i * A2F_RECORD_SIZE;
        a2f_event_t ev;
        ev.delta_cycles = get_u32le(r + 0);
        ev.address = get_u16le(r + 4);
        ev.data = r[6];
        ev.flags = r[7];
        if (events_out != NULL) {
            events_out[i] = ev;
        }
        if (stats != NULL) {
            a2f_replay_accumulate(stats, &ev);
        }
    }
    return 0;
}

uint32_t a2f_crc32(uint32_t seed, const uint8_t *buf, size_t len)
{
    uint32_t crc = seed ^ 0xFFFFFFFFu;
    size_t i;
    int k;

    if (buf == NULL) {
        return seed;
    }
    for (i = 0; i < len; i++) {
        crc ^= buf[i];
        for (k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(0u - (crc & 1u)));
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

const char *a2f_check_name(a2f_check_t code)
{
    switch (code) {
    case A2F_CHECK_OK:            return "ok";
    case A2F_CHECK_TRUNC_HEADER:  return "trunc-header";
    case A2F_CHECK_BAD_MAGIC:     return "bad-magic";
    case A2F_CHECK_BAD_VERSION:   return "bad-version";
    case A2F_CHECK_BAD_HEADER_LEN: return "bad-header-len";
    case A2F_CHECK_BAD_RECORD_SIZE: return "bad-record-size";
    case A2F_CHECK_BAD_RESERVED:  return "bad-reserved";
    case A2F_CHECK_TRUNC_RECORD:  return "trunc-record";
    case A2F_CHECK_COUNT_MISMATCH: return "count-mismatch";
    case A2F_CHECK_BAD_CAPACITY:  return "bad-capacity";
    case A2F_CHECK_BAD_FLAGS:     return "bad-flags";
    case A2F_CHECK_BAD_MARKER:    return "bad-marker";
    case A2F_CHECK_TOTAL_MISMATCH: return "total-mismatch";
    default:                      return "unknown";
    }
}

a2f_check_result_t a2f_trace_check(const uint8_t *buf, size_t len,
                                   a2f_header_t *hdr_out,
                                   a2f_replay_stats_t *stats_out)
{
    a2f_check_result_t res;
    a2f_header_t hdr;
    a2f_replay_stats_t st;
    size_t payload, count, i;

    memset(&res, 0, sizeof(res));
    if (hdr_out != NULL) {
        memset(hdr_out, 0, sizeof(*hdr_out));
    }
    if (stats_out != NULL) {
        memset(stats_out, 0, sizeof(*stats_out));
    }

#define CHECK_FAIL(c) do { res.code = (c); return res; } while (0)

    if (buf == NULL || len < A2F_HEADER_SIZE) {
        CHECK_FAIL(A2F_CHECK_TRUNC_HEADER);
    }
    if (get_u32le(buf + 0) != A2F_MAGIC_U32) {
        CHECK_FAIL(A2F_CHECK_BAD_MAGIC);
    }
    if (get_u16le(buf + 4) != A2F_FORMAT_VERSION) {
        CHECK_FAIL(A2F_CHECK_BAD_VERSION);
    }
    if (get_u16le(buf + 6) != A2F_HEADER_SIZE) {
        CHECK_FAIL(A2F_CHECK_BAD_HEADER_LEN);
    }
    if (get_u16le(buf + 8) != A2F_RECORD_SIZE) {
        CHECK_FAIL(A2F_CHECK_BAD_RECORD_SIZE);
    }
    if (get_u16le(buf + 10) != 0) {
        CHECK_FAIL(A2F_CHECK_BAD_RESERVED);
    }

    payload = len - A2F_HEADER_SIZE;
    if ((payload % A2F_RECORD_SIZE) != 0) {
        CHECK_FAIL(A2F_CHECK_TRUNC_RECORD);
    }
    count = payload / A2F_RECORD_SIZE;

    memset(&hdr, 0, sizeof(hdr));
    hdr.version = get_u16le(buf + 4);
    hdr.capacity_records = get_u32le(buf + 12);
    hdr.total_cycles = get_u64le(buf + 16);
    hdr.recorded = get_u64le(buf + 24);
    hdr.dropped = get_u64le(buf + 32);
    hdr.trigger_hits = get_u64le(buf + 40);

    if (hdr.recorded != (uint64_t)count) {
        CHECK_FAIL(A2F_CHECK_COUNT_MISMATCH);
    }
    if (hdr.capacity_records == 0 || hdr.recorded > hdr.capacity_records) {
        CHECK_FAIL(A2F_CHECK_BAD_CAPACITY);
    }

    memset(&st, 0, sizeof(st));
    st.dropped = hdr.dropped;
    st.trigger_hits = hdr.trigger_hits;
    for (i = 0; i < count; i++) {
        const uint8_t *r = buf + A2F_HEADER_SIZE + i * A2F_RECORD_SIZE;
        a2f_event_t ev;
        int iosel, devsel, in_io_page;

        ev.delta_cycles = get_u32le(r + 0);
        ev.address = get_u16le(r + 4);
        ev.data = r[6];
        ev.flags = r[7];

        if (ev.flags & A2F_FLAG_MARKER) {
            /* A synthesized marker is not a sampled cycle: its data
             * byte must be a known marker kind and it cannot carry
             * SYNC (which would claim an opcode fetch). */
            if ((ev.flags & A2F_FLAG_SYNC) ||
                (ev.data != A2F_MARKER_OVERFLOW &&
                 ev.data != A2F_MARKER_TRIGGER)) {
                res.code = A2F_CHECK_BAD_MARKER;
                res.record_index = (uint64_t)i;
                res.address = ev.address;
                res.data = ev.data;
                res.flags = ev.flags;
                return res;
            }
        } else {
            /* Replica-decode tags must agree with the sensed address:
             * IOSEL only in the $C000-$CFFF I/O page, DEVSEL only with
             * IOSEL (a subset of the same page). */
            iosel = (ev.flags & A2F_FLAG_IOSEL) != 0;
            devsel = (ev.flags & A2F_FLAG_DEVSEL) != 0;
            in_io_page = ((ev.address & 0xF000u) == 0xC000u);
            if ((iosel && !in_io_page) || (devsel && !iosel)) {
                res.code = A2F_CHECK_BAD_FLAGS;
                res.record_index = (uint64_t)i;
                res.address = ev.address;
                res.data = ev.data;
                res.flags = ev.flags;
                return res;
            }
        }
        a2f_replay_accumulate(&st, &ev);
    }

    if (st.total_cycles != hdr.total_cycles) {
        CHECK_FAIL(A2F_CHECK_TOTAL_MISMATCH);
    }
    if (hdr_out != NULL) {
        *hdr_out = hdr;
    }
    if (stats_out != NULL) {
        *stats_out = st;
    }
    res.code = A2F_CHECK_OK;
    return res;

#undef CHECK_FAIL
}
