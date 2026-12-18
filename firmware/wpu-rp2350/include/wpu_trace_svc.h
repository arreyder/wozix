/* wpu_trace_svc.h — WSP_SVC_TRACE: a2trace_v1 capture control + drain bridge.
 *
 * Bridges the passive A2FPGA bus-trace core (firmware/wpu-fpga:
 * a2fpga_trace.h/a2fpga_capture.h `a2trace_v1`) over the WPU wire
 * protocol (wpu_abi.h/wpu_bsp.h CRC-16/CCITT-FALSE frames on bounded
 * SPSC rings).  The service attaches to a wpu_proto_t through the proto
 * command hook, so legacy PING/CAPS/ECHO/RESET frames keep working on
 * the same rings.
 *
 *   TRACE_ARM          reset the capture ring, apply a filter/trigger
 *                      descriptor from the payload, start capturing
 *   TRACE_STATUS       armed state, ring/header counters, chunk budget
 *   TRACE_DRAIN_CHUNK  copy up to 31 a2trace_v1 records per response;
 *                      the host walks start_record until `last`
 *   TRACE_RESET        clear the ring/counters and disarm
 *
 * Zero dynamic allocation: the capture ring storage is caller-owned and
 * every service buffer is a bounded member of wpu_trace_svc_t or a
 * stack frame.  All multi-byte wire fields are little-endian.
 *
 * A drained stream is a consistent a2trace_v1 file only while the sample
 * source is quiescent (stop feeding cycles, then STATUS + drain); the
 * header `dropped` counter reports ring-overwrite loss if a drain raced
 * the source.  The host rebuilds the 48-byte header from TRACE_STATUS
 * (capacity/recorded/total_cycles/dropped/trigger_hits) and the record
 * bytes from the drained chunks, then a2f_trace_encode() re-creates the
 * exact file a2f_capture_serialize() would have written.
 */
#ifndef WPU_TRACE_SVC_H
#define WPU_TRACE_SVC_H

#include <stddef.h>
#include <stdint.h>

#include "wpu_bsp.h"
#include "a2fpga_capture.h"
#include "a2fpga_replay.h"

/* --- Request types (append-only block 0x30.. in the free type space) --- */
#define WPU_TR_T_ARM    0x30u /* TRACE_ARM: filter descriptor -> ACK     */
#define WPU_TR_T_STATUS 0x31u /* TRACE_STATUS: fixed 56-byte status      */
#define WPU_TR_T_DRAIN  0x32u /* TRACE_DRAIN_CHUNK: record-range -> data */
#define WPU_TR_T_RESET  0x33u /* TRACE_RESET: clear + disarm -> ACK      */

/* Single source of truth for the trace service's proto hook mask; the
 * composite harness hook ORs this with WPU_BR_HOOK_MASK. */
#define WPU_TRACE_HOOK_MASK                                                  \
    ((1ull << WPU_TR_T_ARM) | (1ull << WPU_TR_T_STATUS) |                    \
     (1ull << WPU_TR_T_DRAIN) | (1ull << WPU_TR_T_RESET))

/* Responses set WPU_T_RSP_BIT on the request type, like the built-ins. */
#define WPU_TR_RSP(t) ((uint8_t)(WPU_T_RSP_BIT | (t)))

/* --- Service status codes (append-only block; frame status byte) ------- */
#define WPU_TRST_OK          0x00u /* same value as WPU_ST_OK */
#define WPU_TRST_BAD_PAYLOAD 0x40u /* wrong length, inverted addr range, or
                                      trailing bytes on an empty command */
#define WPU_TRST_BAD_FILTER  0x41u /* io_mode / trigger_mode out of range */
#define WPU_TRST_BAD_INDEX   0x42u /* drain start_record past the tail */
#define WPU_TRST_BAD_CHUNK   0x43u /* want_records above the frame budget */

/* --- TRACE_ARM request payload (15 bytes) ------------------------------ */
#define WPU_TR_ARM_LEN 15u
#define WPU_TR_ARM_OFF_ADDR_EN   0u  /* u8: 0/1 */
#define WPU_TR_ARM_OFF_ADDR_LO   1u  /* u16 */
#define WPU_TR_ARM_OFF_ADDR_HI   3u  /* u16 */
#define WPU_TR_ARM_OFF_IO_MODE   5u  /* u8: a2f_io_mode_t */
#define WPU_TR_ARM_OFF_REQ_MASK  6u  /* u8 */
#define WPU_TR_ARM_OFF_REQ_VALUE 7u  /* u8 */
#define WPU_TR_ARM_OFF_TRIG_MODE 8u  /* u8: a2f_trigger_mode_t */
#define WPU_TR_ARM_OFF_TRIG_MASK 9u  /* u8 */
#define WPU_TR_ARM_OFF_TRIG_VAL  10u /* u8 */
#define WPU_TR_ARM_OFF_WINDOW    11u /* u32: window events */

/* Field ids in the TRACE_ARM error detail byte. */
#define WPU_TR_FIELD_ADDR_RANGE 1u
#define WPU_TR_FIELD_IO_MODE    2u
#define WPU_TR_FIELD_TRIG_MODE  3u

/* --- TRACE_STATUS response payload (56 bytes) --------------------------- */
#define WPU_TR_STATUS_LEN 56u
#define WPU_TR_ST_OFF_ARMED     0u  /* u8 */
#define WPU_TR_ST_OFF_LAST_ERR  1u  /* u8: WPU_TRST_* */
#define WPU_TR_ST_OFF_CAPACITY  2u  /* u16 records */
#define WPU_TR_ST_OFF_COUNT     4u  /* u16 ring records (header recorded) */
#define WPU_TR_ST_OFF_MAX_CHUNK 6u  /* u16 records per drain response */
#define WPU_TR_ST_OFF_TOTAL_CYC 8u  /* u64 sum of deltas */
#define WPU_TR_ST_OFF_DROPPED   16u /* u64 */
#define WPU_TR_ST_OFF_TRIGGERS  24u /* u64 */
#define WPU_TR_ST_OFF_SEEN      32u /* u64 pushes offered while armed */
#define WPU_TR_ST_OFF_FILTERED  40u /* u64 pushes rejected by filter */
#define WPU_TR_ST_OFF_CAPTURED  48u /* u64 records ever written */

/* --- TRACE_DRAIN_CHUNK request payload (5 bytes) ------------------------ */
#define WPU_TR_DRAIN_REQ_LEN 5u
/* u32 start_record (0-based, oldest first), u8 want_records
 * (0 = as many as fit, 1..WPU_TR_DRAIN_MAX_RECORDS). */

/* --- TRACE_DRAIN_CHUNK response payload -------------------------------- */
#define WPU_TR_DRAIN_RSP_HDR 8u
#define WPU_TR_DRAIN_MAX_RECORDS \
    ((WPU_PAYLOAD_MAX - WPU_TR_DRAIN_RSP_HDR) / A2F_RECORD_SIZE) /* 31 */
/* off 0: u32 start_record echo
 * off 4: u16 record_count
 * off 6: u8  last (1 = this chunk reaches the ring tail as of the drain)
 * off 7: u8  reserved (0)
 * off 8: record_count * A2F_RECORD_SIZE record bytes, oldest first
 */

typedef struct {
    a2f_capture_t cap;     /* ring over caller-owned storage */
    a2f_event_t  *storage; /* caller storage (kept across re-init) */
    size_t        capacity;
    a2f_filter_t  armed_filter;
    uint8_t       armed;
    uint8_t       last_error;
    uint16_t      reserved;
    uint32_t      arm_count;
    uint32_t      reset_count;
    uint32_t      drain_count;
    uint32_t      error_count;
    uint64_t      drained_records;
} wpu_trace_svc_t;

/* Initialise over caller storage.  Returns 0 on success, -1 on NULL
 * svc/storage or capacity 0 / above 65535 (the status wire field is u16).
 * The ring starts cleared and disarmed. */
int wpu_trace_svc_init(wpu_trace_svc_t *svc, a2f_event_t *storage,
                       size_t capacity);

/* Attach the service hook to a protocol instance.  Returns 0 on success,
 * -1 on NULL arguments.  After attach, wpu_proto_pump() drives legacy
 * commands and the trace service on the same rings. */
int wpu_trace_svc_attach(wpu_trace_svc_t *svc, wpu_proto_t *p);

/* Proto hook implementation (exposed for direct unit tests).  Handles
 * WPU_TR_T_* and always answers; returns 1 for handled types, 0 otherwise. */
int wpu_trace_svc_hook(void *ctx, wpu_proto_t *p, wpu_ring_t *tx,
                       uint8_t type, uint8_t seq, const uint8_t *payload,
                       uint16_t len);

/* Offer one already-sampled bus cycle to the armed capture.  Disarmed
 * pushes are dropped silently (the tap keeps running; nothing counts). */
void wpu_trace_svc_push(wpu_trace_svc_t *svc, uint32_t cycle, uint16_t addr,
                        uint8_t data, uint8_t flags);

/* Disarm without touching the ring or counters (resume via TRACE_ARM,
 * which restarts the capture). */
void wpu_trace_svc_disarm(wpu_trace_svc_t *svc);

/* Filter descriptor <-> TRACE_ARM payload.  encode writes exactly
 * WPU_TR_ARM_LEN bytes; decode validates the descriptor and returns
 * WPU_TRST_OK / WPU_TRST_BAD_PAYLOAD / WPU_TRST_BAD_FILTER with
 * *bad_field set to the offending WPU_TR_FIELD_* id (0 when none). */
void wpu_trace_arm_encode(const a2f_filter_t *f, uint8_t out[WPU_TR_ARM_LEN]);
uint8_t wpu_trace_arm_decode(const uint8_t *pl, uint16_t len,
                             a2f_filter_t *out, uint8_t *bad_field);

/* TRACE_STATUS payload encoder; returns WPU_TR_STATUS_LEN (0 on NULL). */
uint16_t wpu_trace_status_encode(const wpu_trace_svc_t *svc,
                                 uint8_t out[WPU_TR_STATUS_LEN]);

#endif /* WPU_TRACE_SVC_H */
