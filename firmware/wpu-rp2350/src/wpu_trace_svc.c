/* wpu_trace_svc.c — WSP_SVC_TRACE capture control + chunked drain.
 *
 * Properties (host-tested, also the firmware contract):
 *   - zero dynamic allocation: ring storage is caller-owned, every
 *     response is built in a bounded stack payload
 *   - every command is answered on the same rings; malformed frames are
 *     still answered by wpu_proto with WPU_T_FAULT, and a well-formed
 *     frame after any fault is served normally
 *   - TRACE_ARM restarts the capture with a validated filter descriptor
 *   - TRACE_DRAIN_CHUNK serves at most WPU_TR_DRAIN_MAX_RECORDS per
 *     response and reports `last` against the ring tail at drain time;
 *     the host rebuilds the a2trace_v1 file header from TRACE_STATUS
 *   - error responses carry a small detail payload (field id, start
 *     record or want count) so the host can tell bounds failures apart
 */
#include "wpu_trace_svc.h"

#include <string.h>

#define TRACE_HOOK_MASK                                              \
    ((1ull << WPU_TR_T_ARM) | (1ull << WPU_TR_T_STATUS) |            \
     (1ull << WPU_TR_T_DRAIN) | (1ull << WPU_TR_T_RESET))

/* --- Filter descriptor wire codec -------------------------------------- */

void wpu_trace_arm_encode(const a2f_filter_t *f, uint8_t out[WPU_TR_ARM_LEN])
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, WPU_TR_ARM_LEN);
    if (f == NULL) {
        return;
    }
    out[WPU_TR_ARM_OFF_ADDR_EN] = (uint8_t)(f->addr_filter_en != 0);
    wpu_wr16(&out[WPU_TR_ARM_OFF_ADDR_LO], f->addr_lo);
    wpu_wr16(&out[WPU_TR_ARM_OFF_ADDR_HI], f->addr_hi);
    out[WPU_TR_ARM_OFF_IO_MODE] = (uint8_t)f->io_mode;
    out[WPU_TR_ARM_OFF_REQ_MASK] = f->required_mask;
    out[WPU_TR_ARM_OFF_REQ_VALUE] = f->required_value;
    out[WPU_TR_ARM_OFF_TRIG_MODE] = (uint8_t)f->trigger_mode;
    out[WPU_TR_ARM_OFF_TRIG_MASK] = f->trigger_mask;
    out[WPU_TR_ARM_OFF_TRIG_VAL] = f->trigger_value;
    wpu_wr32(&out[WPU_TR_ARM_OFF_WINDOW], f->window_events);
}

uint8_t wpu_trace_arm_decode(const uint8_t *pl, uint16_t len,
                             a2f_filter_t *out, uint8_t *bad_field)
{
    a2f_filter_t f;

    if (bad_field != NULL) {
        *bad_field = 0u;
    }
    if (pl == NULL || out == NULL || len != WPU_TR_ARM_LEN) {
        return WPU_TRST_BAD_PAYLOAD;
    }
    memset(&f, 0, sizeof(f));

    if (pl[WPU_TR_ARM_OFF_ADDR_EN] > 1u) {
        if (bad_field != NULL) {
            *bad_field = WPU_TR_FIELD_ADDR_RANGE;
        }
        return WPU_TRST_BAD_PAYLOAD;
    }
    f.addr_filter_en = (int)pl[WPU_TR_ARM_OFF_ADDR_EN];
    f.addr_lo = wpu_rd16(&pl[WPU_TR_ARM_OFF_ADDR_LO]);
    f.addr_hi = wpu_rd16(&pl[WPU_TR_ARM_OFF_ADDR_HI]);
    if (f.addr_filter_en != 0 && f.addr_lo > f.addr_hi) {
        if (bad_field != NULL) {
            *bad_field = WPU_TR_FIELD_ADDR_RANGE;
        }
        return WPU_TRST_BAD_PAYLOAD;
    }

    if (pl[WPU_TR_ARM_OFF_IO_MODE] > (uint8_t)A2F_IO_EXCLUDE_C0XX) {
        if (bad_field != NULL) {
            *bad_field = WPU_TR_FIELD_IO_MODE;
        }
        return WPU_TRST_BAD_FILTER;
    }
    f.io_mode = (a2f_io_mode_t)pl[WPU_TR_ARM_OFF_IO_MODE];
    f.required_mask = pl[WPU_TR_ARM_OFF_REQ_MASK];
    f.required_value = pl[WPU_TR_ARM_OFF_REQ_VALUE];

    if (pl[WPU_TR_ARM_OFF_TRIG_MODE] > (uint8_t)A2F_TRIG_WINDOW) {
        if (bad_field != NULL) {
            *bad_field = WPU_TR_FIELD_TRIG_MODE;
        }
        return WPU_TRST_BAD_FILTER;
    }
    f.trigger_mode = (a2f_trigger_mode_t)pl[WPU_TR_ARM_OFF_TRIG_MODE];
    f.trigger_mask = pl[WPU_TR_ARM_OFF_TRIG_MASK];
    f.trigger_value = pl[WPU_TR_ARM_OFF_TRIG_VAL];
    f.window_events = wpu_rd32(&pl[WPU_TR_ARM_OFF_WINDOW]);

    *out = f;
    return WPU_TRST_OK;
}

/* --- Status encoding ---------------------------------------------------- */

uint16_t wpu_trace_status_encode(const wpu_trace_svc_t *svc,
                                 uint8_t out[WPU_TR_STATUS_LEN])
{
    a2f_header_t hdr;

    if (out == NULL) {
        return 0u;
    }
    memset(out, 0, WPU_TR_STATUS_LEN);
    if (svc == NULL) {
        return 0u;
    }
    a2f_capture_header(&svc->cap, &hdr);

    out[WPU_TR_ST_OFF_ARMED] = svc->armed;
    out[WPU_TR_ST_OFF_LAST_ERR] = svc->last_error;
    wpu_wr16(&out[WPU_TR_ST_OFF_CAPACITY], (uint16_t)hdr.capacity_records);
    wpu_wr16(&out[WPU_TR_ST_OFF_COUNT], (uint16_t)hdr.recorded);
    wpu_wr16(&out[WPU_TR_ST_OFF_MAX_CHUNK],
             (uint16_t)WPU_TR_DRAIN_MAX_RECORDS);
    wpu_wr64(&out[WPU_TR_ST_OFF_TOTAL_CYC], hdr.total_cycles);
    wpu_wr64(&out[WPU_TR_ST_OFF_DROPPED], hdr.dropped);
    wpu_wr64(&out[WPU_TR_ST_OFF_TRIGGERS], hdr.trigger_hits);
    wpu_wr64(&out[WPU_TR_ST_OFF_SEEN], svc->cap.seen);
    wpu_wr64(&out[WPU_TR_ST_OFF_FILTERED], svc->cap.filtered_out);
    wpu_wr64(&out[WPU_TR_ST_OFF_CAPTURED], svc->cap.captured);
    return WPU_TR_STATUS_LEN;
}

/* --- Service plumbing --------------------------------------------------- */

int wpu_trace_svc_init(wpu_trace_svc_t *svc, a2f_event_t *storage,
                       size_t capacity)
{
    if (svc == NULL || storage == NULL || capacity == 0u ||
        capacity > 0xFFFFu) {
        return -1;
    }
    memset(svc, 0, sizeof(*svc));
    svc->storage = storage;
    svc->capacity = capacity;
    if (a2f_capture_init(&svc->cap, storage, capacity, NULL) != 0) {
        return -1;
    }
    return 0;
}

void wpu_trace_svc_disarm(wpu_trace_svc_t *svc)
{
    if (svc != NULL) {
        svc->armed = 0u;
    }
}

void wpu_trace_svc_push(wpu_trace_svc_t *svc, uint32_t cycle, uint16_t addr,
                        uint8_t data, uint8_t flags)
{
    if (svc != NULL && svc->armed != 0u) {
        (void)a2f_capture_push(&svc->cap, cycle, addr, data, flags);
    }
}

static int emit_ok(wpu_proto_t *p, wpu_ring_t *tx, uint8_t req_type,
                   uint8_t seq, const uint8_t *payload, uint16_t len)
{
    (void)wpu_proto_send(p, tx, WPU_TR_RSP(req_type), seq, WPU_TRST_OK,
                         payload, len);
    return 1;
}

static int emit_err(wpu_trace_svc_t *svc, wpu_proto_t *p, wpu_ring_t *tx,
                    uint8_t req_type, uint8_t seq, uint8_t status,
                    const uint8_t *detail, uint16_t dlen)
{
    svc->last_error = status;
    svc->error_count++;
    (void)wpu_proto_send(p, tx, WPU_TR_RSP(req_type), seq, status, detail,
                         dlen);
    return 1;
}

/* Restart the capture with `f` (NULL = accept-all) and arm it. */
static int arm_with(wpu_trace_svc_t *svc, const a2f_filter_t *f)
{
    if (a2f_capture_init(&svc->cap, svc->storage, svc->capacity, f) != 0) {
        return -1;
    }
    if (f != NULL) {
        svc->armed_filter = *f;
    } else {
        memset(&svc->armed_filter, 0, sizeof(svc->armed_filter));
    }
    svc->armed = 1u;
    svc->arm_count++;
    return 0;
}

static int on_arm(wpu_trace_svc_t *svc, wpu_proto_t *p, wpu_ring_t *tx,
                  uint8_t seq, const uint8_t *pl, uint16_t len)
{
    a2f_filter_t f;
    uint8_t field = 0u;
    uint8_t code;

    code = wpu_trace_arm_decode(pl, len, &f, &field);
    if (code != WPU_TRST_OK) {
        if (code == WPU_TRST_BAD_FILTER) {
            return emit_err(svc, p, tx, WPU_TR_T_ARM, seq, code, &field, 1u);
        }
        return emit_err(svc, p, tx, WPU_TR_T_ARM, seq, code, NULL, 0u);
    }
    if (arm_with(svc, &f) != 0) {
        return emit_err(svc, p, tx, WPU_TR_T_ARM, seq, WPU_TRST_BAD_PAYLOAD,
                        NULL, 0u);
    }
    return emit_ok(p, tx, WPU_TR_T_ARM, seq, NULL, 0u);
}

static int on_status(wpu_trace_svc_t *svc, wpu_proto_t *p, wpu_ring_t *tx,
                     uint8_t seq, const uint8_t *pl, uint16_t len)
{
    uint8_t payload[WPU_TR_STATUS_LEN];

    (void)pl;
    if (len != 0u) {
        return emit_err(svc, p, tx, WPU_TR_T_STATUS, seq,
                        WPU_TRST_BAD_PAYLOAD, NULL, 0u);
    }
    (void)wpu_trace_status_encode(svc, payload);
    return emit_ok(p, tx, WPU_TR_T_STATUS, seq, payload,
                   (uint16_t)WPU_TR_STATUS_LEN);
}

static int on_drain(wpu_trace_svc_t *svc, wpu_proto_t *p, wpu_ring_t *tx,
                    uint8_t seq, const uint8_t *pl, uint16_t len)
{
    uint8_t payload[WPU_PAYLOAD_MAX];
    uint32_t start, count, n, i;
    uint8_t want;

    if (len != WPU_TR_DRAIN_REQ_LEN) {
        return emit_err(svc, p, tx, WPU_TR_T_DRAIN, seq,
                        WPU_TRST_BAD_PAYLOAD, NULL, 0u);
    }
    start = wpu_rd32(pl);
    want = pl[4];
    count = (uint32_t)a2f_capture_count(&svc->cap);

    if (start > count) {
        uint8_t detail[4];
        wpu_wr32(detail, start);
        return emit_err(svc, p, tx, WPU_TR_T_DRAIN, seq, WPU_TRST_BAD_INDEX,
                        detail, sizeof(detail));
    }
    if (want > (uint8_t)WPU_TR_DRAIN_MAX_RECORDS) {
        return emit_err(svc, p, tx, WPU_TR_T_DRAIN, seq, WPU_TRST_BAD_CHUNK,
                        &want, 1u);
    }

    n = count - start;
    if (n > WPU_TR_DRAIN_MAX_RECORDS) {
        n = WPU_TR_DRAIN_MAX_RECORDS;
    }
    if (want != 0u && n > (uint32_t)want) {
        n = (uint32_t)want;
    }

    memset(payload, 0, WPU_TR_DRAIN_RSP_HDR);
    wpu_wr32(&payload[0], start);
    wpu_wr16(&payload[4], (uint16_t)n);
    payload[6] = (uint8_t)((start + n) == count ? 1u : 0u);
    payload[7] = 0u;
    for (i = 0u; i < n; i++) {
        a2f_event_t ev;
        if (a2f_capture_get(&svc->cap, (size_t)(start + i), &ev) == 0) {
            a2f_event_encode(&ev,
                             &payload[WPU_TR_DRAIN_RSP_HDR + i * A2F_RECORD_SIZE]);
        }
    }
    svc->drain_count++;
    svc->drained_records += n;
    return emit_ok(p, tx, WPU_TR_T_DRAIN, seq, payload,
                   (uint16_t)(WPU_TR_DRAIN_RSP_HDR + n * A2F_RECORD_SIZE));
}

static int on_reset(wpu_trace_svc_t *svc, wpu_proto_t *p, wpu_ring_t *tx,
                    uint8_t seq, const uint8_t *pl, uint16_t len)
{
    (void)pl;
    if (len != 0u) {
        return emit_err(svc, p, tx, WPU_TR_T_RESET, seq,
                        WPU_TRST_BAD_PAYLOAD, NULL, 0u);
    }
    svc->armed = 0u;
    (void)a2f_capture_init(&svc->cap, svc->storage, svc->capacity,
                           &svc->armed_filter);
    svc->reset_count++;
    return emit_ok(p, tx, WPU_TR_T_RESET, seq, NULL, 0u);
}

int wpu_trace_svc_hook(void *ctx, wpu_proto_t *p, wpu_ring_t *tx,
                       uint8_t type, uint8_t seq, const uint8_t *payload,
                       uint16_t len)
{
    wpu_trace_svc_t *svc = (wpu_trace_svc_t *)ctx;

    if (svc == NULL || p == NULL || tx == NULL) {
        return 0;
    }
    switch (type) {
    case WPU_TR_T_ARM:
        return on_arm(svc, p, tx, seq, payload, len);
    case WPU_TR_T_STATUS:
        return on_status(svc, p, tx, seq, payload, len);
    case WPU_TR_T_DRAIN:
        return on_drain(svc, p, tx, seq, payload, len);
    case WPU_TR_T_RESET:
        return on_reset(svc, p, tx, seq, payload, len);
    default:
        return 0;
    }
}

int wpu_trace_svc_attach(wpu_trace_svc_t *svc, wpu_proto_t *p)
{
    if (svc == NULL || p == NULL) {
        return -1;
    }
    p->hook_ctx = svc;
    p->hook_mask = TRACE_HOOK_MASK;
    p->hook = wpu_trace_svc_hook;
    return 0;
}
