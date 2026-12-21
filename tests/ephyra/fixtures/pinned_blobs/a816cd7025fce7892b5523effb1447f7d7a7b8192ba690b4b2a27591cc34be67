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
        if (stats->irq_pending && !stats->irq_to_rti_valid) {
            stats->irq_to_rti_valid = 1;
            stats->irq_to_rti_cycles = absolute - stats->irq_first_cycle;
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
    if (stats != NULL && stats->total_cycles != hdr.total_cycles) {
        return -1; /* corrupt total */
    }
    return 0;
}
