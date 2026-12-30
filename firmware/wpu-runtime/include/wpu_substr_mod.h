/* Dynamic literal substring-count WPU module builder (A2-3803 / gh#17).
 *
 * Builds a wpu_mod_v1 image for module_id 0xA270 that implements the
 * streaming overlapping literal substring-count contract of
 * docs/architecture/wpu-dynamic-runtime-abi.md §3.9:
 *
 *   EXEC_BEGIN(max_out_len >= 4) zeroes the module arena
 *   EXEC_CHUNK(input[1..4096]) accumulates count and trailing bytes
 *   EXEC_END(in_len == 0) writes count as 4-byte little-endian at
 *                         arena[0..3], returns count, RESULT = count
 *
 * The literal P (1..16 bytes) is embedded in the module image as immediate
 * data used by the bytecode. The module declares only CAP_CRC32 and
 * CAP_INPUT_LEN; CAP_OUT_LEN (bit 6) is clear so the host contract returns
 * the declared max_out_len (the demo declares 4).
 *
 * Zero dynamic allocation. This is a host-side image builder; it does not
 * execute untrusted images.
 */
#ifndef WPU_SUBSTR_MOD_H
#define WPU_SUBSTR_MOD_H

#include <stddef.h>
#include <stdint.h>

#include "wpu_mod.h"

#define WPU_SUBSTR_MODULE_ID 0xA270u
#define WPU_SUBSTR_MEM_CEILING 8192u
#define WPU_SUBSTR_STACK_CEILING 16u
#define WPU_SUBSTR_FUEL_BUDGET WPU_FUEL_MAX
#define WPU_SUBSTR_MAX_LITERAL 16u
#define WPU_SUBSTR_IMPORT_COUNT 2u

/* Arena layout for the module (all inside the 8192-byte ceiling, above the
 * 4096-byte streaming window):
 *   4096  count (u32 LE)
 *   4100  tail_len (u32 LE)
 *   4104  tail[15] bytes (last L-1 bytes of the stream so far)
 *   4120  pattern[16] literal copy written from code immediates each chunk
 *   4156+ scratch words used within one chunk (not carried across chunks)
 *   4200  prefix-CRC table array[17] (index r = pattern[0..r))
 *   4272  suffix-CRC table array[17] (index r = pattern[r..L))
 */
#define WPU_SUBSTR_OFF_COUNT 4096u
#define WPU_SUBSTR_OFF_TAILLEN 4100u
#define WPU_SUBSTR_OFF_TAIL 4104u
#define WPU_SUBSTR_OFF_PAT 4120u
#define WPU_SUBSTR_OFF_INLEN 4156u
#define WPU_SUBSTR_OFF_R 4160u
#define WPU_SUBSTR_OFF_REND 4164u
#define WPU_SUBSTR_OFF_BASE 4168u
#define WPU_SUBSTR_OFF_J 4172u
#define WPU_SUBSTR_OFF_TOTAL 4176u
#define WPU_SUBSTR_OFF_KEEP 4180u
#define WPU_SUBSTR_OFF_DROP 4184u
#define WPU_SUBSTR_OFF_K 4188u
#define WPU_SUBSTR_OFF_V 4192u
#define WPU_SUBSTR_OFF_CPRE 4200u
#define WPU_SUBSTR_OFF_CSUF 4272u
#define WPU_SUBSTR_OFF_INIT 4196u

/* Maximum module image bytes (header + max imports + max code). */
#define WPU_SUBSTR_MOD_MAX 4208u

enum {
    SB_L_FINALIZE = 0,
    SB_L_BMAX,
    SB_L_BSETUP,
    SB_L_BLOOP,
    SB_L_BDONE,
    SB_L_BNEXT,
    SB_L_TLOOP,
    SB_L_TDONE,
    SB_L_PLOOP,
    SB_L_POK,
    SB_L_NOINT,
    SB_L_ILOOP,
    SB_L_INEXT,
    SB_L_IDONE,
    SB_L_AFTERINT,
    SB_L_KMAX,
    SB_L_KDONE,
    SB_L_TCLOOP,
    SB_L_FROMCHUNK,
    SB_L_STORET,
    SB_L_TCDONE,
    SB_L_CHUNKEND,
    SB_L_INITDONE,
    SB_L_RSTART1,
    SB_L_SMALLTAIL,
    SB_L_GENERICTAIL,
    SB_L_APPEND1,
    SB_L_W1LOOP,
    SB_L_W1DONE,
    SB_L_TAIL1LOOP,
    SB_L_TAIL1NEXT,
    SB_L_TAIL1DONE,
    SB_L_COUNT_MAX
};

#define SB_FIX_MAX 180

typedef struct {
    uint8_t code[WPU_CODE_MAX];
    uint32_t len;
    int32_t label[SB_L_COUNT_MAX];
    struct {
        uint32_t at;
        uint32_t label;
    } fix[SB_FIX_MAX];
    uint32_t nfix;
    int err;
} wpu_substr_em_t;

static inline void sb_put8(wpu_substr_em_t *e, uint8_t v)
{
    if (e->len >= WPU_CODE_MAX) {
        e->err = 1;
        return;
    }
    e->code[e->len++] = v;
}

static inline void sb_put32(wpu_substr_em_t *e, uint32_t v)
{
    sb_put8(e, (uint8_t)(v & 0xffu));
    sb_put8(e, (uint8_t)((v >> 8) & 0xffu));
    sb_put8(e, (uint8_t)((v >> 16) & 0xffu));
    sb_put8(e, (uint8_t)((v >> 24) & 0xffu));
}

static inline void sb_op(wpu_substr_em_t *e, uint8_t op)
{
    sb_put8(e, op);
}

static inline void sb_push(wpu_substr_em_t *e, uint32_t imm)
{
    sb_put8(e, WPU_OP_PUSH);
    sb_put32(e, imm);
}

static inline void sb_call(wpu_substr_em_t *e, uint32_t host_id)
{
    sb_put8(e, WPU_OP_CALL_HOST);
    sb_put32(e, host_id);
}

static inline void sb_label(wpu_substr_em_t *e, uint32_t label)
{
    if (label >= SB_L_COUNT_MAX || e->label[label] >= 0) {
        e->err = 1;
        return;
    }
    e->label[label] = (int32_t)e->len;
}

static inline void sb_jump(wpu_substr_em_t *e, uint8_t op, uint32_t label)
{
    sb_put8(e, op);
    uint32_t at = e->len;
    sb_put32(e, 0u);
    if (e->nfix >= SB_FIX_MAX || label >= SB_L_COUNT_MAX) {
        e->err = 1;
        return;
    }
    e->fix[e->nfix].at = at;
    e->fix[e->nfix].label = label;
    e->nfix++;
}

static inline void sb_load32(wpu_substr_em_t *e, uint32_t addr)
{
    sb_push(e, addr);
    sb_op(e, WPU_OP_LOAD32);
}

static inline void sb_store32(wpu_substr_em_t *e, uint32_t addr)
{
    /* Value must already be on top of stack; STORE32 pops (addr, val). */
    sb_push(e, addr);
    sb_op(e, WPU_OP_STORE32);
}

static inline void sb_store8(wpu_substr_em_t *e, uint32_t addr)
{
    sb_push(e, addr);
    sb_op(e, WPU_OP_STORE8);
}

static inline void sb_inc32(wpu_substr_em_t *e, uint32_t addr)
{
    sb_load32(e, addr);
    sb_push(e, 1u);
    sb_op(e, WPU_OP_ADD);
    sb_store32(e, addr);
}

static inline uint32_t sb_leword(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t sb_pat_window(const uint8_t *lit, uint32_t L,
                                     uint32_t off)
{
    uint8_t b[4] = {0u, 0u, 0u, 0u};
    for (uint32_t i = 0; i < 4 && off + i < L; i++)
        b[i] = lit[off + i];
    return sb_leword(b);
}

/* Emit dynamic-table prefilter lookup: load u32 at base + (r << 2). */
static inline void sb_load_crc_entry(wpu_substr_em_t *e, uint32_t base)
{
    sb_push(e, base);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_push(e, 2u);
    sb_op(e, WPU_OP_SHL);
    sb_op(e, WPU_OP_ADD);
    sb_op(e, WPU_OP_LOAD32);
}

/* Emit the generic L >= 2 module code. */
static inline void sb_emit_generic(wpu_substr_em_t *e, const uint8_t *lit,
                                   uint32_t L)
{
    uint32_t i, r, nwin, offs[4];
    uint32_t mask = (L >= 4u) ? 0xffffffffu : ((1u << (8u * L)) - 1u);

    /* One-time per-session init (arena is zeroed at EXEC_BEGIN). */
    sb_load32(e, WPU_SUBSTR_OFF_INIT);
    sb_jump(e, WPU_OP_JNZ, SB_L_INITDONE);
    for (i = 0; i < L; i++) {
        sb_push(e, lit[i]);
        sb_store8(e, WPU_SUBSTR_OFF_PAT + i);
    }
    for (r = 1u; r < L; r++) {
        sb_push(e, wpu_crc32(lit, (size_t)r));
        sb_store32(e, WPU_SUBSTR_OFF_CPRE + 4u * r);
        sb_push(e, wpu_crc32(lit + r, (size_t)(L - r)));
        sb_store32(e, WPU_SUBSTR_OFF_CSUF + 4u * r);
    }
    sb_push(e, 1u);
    sb_store32(e, WPU_SUBSTR_OFF_INIT);
    sb_label(e, SB_L_INITDONE);

    /* ---- Boundary pass (stack depth 0, count in memory) ---- */
    /* r_end = min(L-1, tail_len) */
    sb_load32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_op(e, WPU_OP_DUP);
    sb_push(e, L - 1u);
    sb_op(e, WPU_OP_LT);
    sb_jump(e, WPU_OP_JZ, SB_L_BMAX);
    sb_store32(e, WPU_SUBSTR_OFF_REND);
    sb_jump(e, WPU_OP_JMP, SB_L_BSETUP);
    sb_label(e, SB_L_BMAX);
    sb_op(e, WPU_OP_DROP);
    sb_push(e, L - 1u);
    sb_store32(e, WPU_SUBSTR_OFF_REND);
    sb_label(e, SB_L_BSETUP);
    /* r_start = (in_len < L-1) ? (L - in_len) : 1; any r >= r_start
     * satisfies in_len >= L - r, so the old per-r length check is gone. */
    sb_load32(e, WPU_SUBSTR_OFF_INLEN);
    sb_op(e, WPU_OP_DUP);
    sb_push(e, L - 1u);
    sb_op(e, WPU_OP_LT);
    sb_jump(e, WPU_OP_JZ, SB_L_RSTART1);
    sb_push(e, L);
    sb_op(e, WPU_OP_SWAP);
    sb_op(e, WPU_OP_SUB);
    sb_store32(e, WPU_SUBSTR_OFF_R);
    sb_jump(e, WPU_OP_JMP, SB_L_BLOOP);
    sb_label(e, SB_L_RSTART1);
    sb_op(e, WPU_OP_DROP);
    sb_push(e, 1u);
    sb_store32(e, WPU_SUBSTR_OFF_R);
    sb_label(e, SB_L_BLOOP);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_load32(e, WPU_SUBSTR_OFF_REND);
    sb_op(e, WPU_OP_GT);
    sb_jump(e, WPU_OP_JNZ, SB_L_BDONE);

    /* base = TAIL + tail_len - r */
    sb_push(e, WPU_SUBSTR_OFF_TAIL);
    sb_load32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_op(e, WPU_OP_ADD);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_op(e, WPU_OP_SUB);
    sb_store32(e, WPU_SUBSTR_OFF_BASE);

    /* CRC32 exact-match prefilter: tail suffix matches pattern[0..r). */
    sb_load32(e, WPU_SUBSTR_OFF_BASE);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_call(e, WPU_HOST_CRC32);
    sb_load_crc_entry(e, WPU_SUBSTR_OFF_CPRE);
    sb_op(e, WPU_OP_EQ);
    sb_jump(e, WPU_OP_JZ, SB_L_BNEXT);

    /* CRC32 exact-match prefilter: chunk prefix matches pattern[r..L). */
    sb_push(e, 0u);
    sb_push(e, L);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_op(e, WPU_OP_SUB);
    sb_call(e, WPU_HOST_CRC32);
    sb_load_crc_entry(e, WPU_SUBSTR_OFF_CSUF);
    sb_op(e, WPU_OP_EQ);
    sb_jump(e, WPU_OP_JZ, SB_L_BNEXT);

    /* Exact tail suffix comparison (collision-proofs the prefilter). */
    sb_push(e, 0u);
    sb_store32(e, WPU_SUBSTR_OFF_J);
    sb_label(e, SB_L_TLOOP);
    sb_load32(e, WPU_SUBSTR_OFF_J);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_op(e, WPU_OP_LT);
    sb_jump(e, WPU_OP_JZ, SB_L_TDONE);
    sb_load32(e, WPU_SUBSTR_OFF_BASE);
    sb_load32(e, WPU_SUBSTR_OFF_J);
    sb_op(e, WPU_OP_ADD);
    sb_op(e, WPU_OP_LOAD8);
    sb_push(e, WPU_SUBSTR_OFF_PAT);
    sb_load32(e, WPU_SUBSTR_OFF_J);
    sb_op(e, WPU_OP_ADD);
    sb_op(e, WPU_OP_LOAD8);
    sb_op(e, WPU_OP_EQ);
    sb_jump(e, WPU_OP_JZ, SB_L_BNEXT);
    sb_inc32(e, WPU_SUBSTR_OFF_J);
    sb_jump(e, WPU_OP_JMP, SB_L_TLOOP);
    sb_label(e, SB_L_TDONE);

    /* Exact chunk prefix comparison. */
    sb_push(e, 0u);
    sb_store32(e, WPU_SUBSTR_OFF_J);
    sb_label(e, SB_L_PLOOP);
    sb_load32(e, WPU_SUBSTR_OFF_J);
    sb_push(e, L);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_op(e, WPU_OP_SUB);
    sb_op(e, WPU_OP_LT);
    sb_jump(e, WPU_OP_JZ, SB_L_POK);
    sb_load32(e, WPU_SUBSTR_OFF_J);
    sb_op(e, WPU_OP_LOAD8);
    sb_push(e, WPU_SUBSTR_OFF_PAT);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_op(e, WPU_OP_ADD);
    sb_load32(e, WPU_SUBSTR_OFF_J);
    sb_op(e, WPU_OP_ADD);
    sb_op(e, WPU_OP_LOAD8);
    sb_op(e, WPU_OP_EQ);
    sb_jump(e, WPU_OP_JZ, SB_L_BNEXT);
    sb_inc32(e, WPU_SUBSTR_OFF_J);
    sb_jump(e, WPU_OP_JMP, SB_L_PLOOP);
    sb_label(e, SB_L_POK);
    sb_inc32(e, WPU_SUBSTR_OFF_COUNT);
    sb_label(e, SB_L_BNEXT);
    sb_inc32(e, WPU_SUBSTR_OFF_R);
    sb_jump(e, WPU_OP_JMP, SB_L_BLOOP);
    sb_label(e, SB_L_BDONE);

    /* ---- Internal scan (fast path) ---- */
    sb_load32(e, WPU_SUBSTR_OFF_COUNT);
    sb_load32(e, WPU_SUBSTR_OFF_INLEN);
    sb_op(e, WPU_OP_DUP);
    sb_push(e, L);
    sb_op(e, WPU_OP_LT);
    sb_jump(e, WPU_OP_JNZ, SB_L_NOINT);
    sb_push(e, L - 1u);
    sb_op(e, WPU_OP_SUB);
    sb_jump(e, WPU_OP_JMP, SB_L_ILOOP);
    sb_label(e, SB_L_NOINT);
    sb_op(e, WPU_OP_DROP);
    sb_jump(e, WPU_OP_JMP, SB_L_AFTERINT);

    sb_label(e, SB_L_ILOOP);
    sb_op(e, WPU_OP_DUP);
    sb_jump(e, WPU_OP_JZ, SB_L_IDONE);
    sb_push(e, 1u);
    sb_op(e, WPU_OP_SUB);
    sb_op(e, WPU_OP_DUP);
    sb_op(e, WPU_OP_LOAD32);
    if (L <= 4u) {
        if (L < 4u) {
            sb_push(e, mask);
            sb_op(e, WPU_OP_AND);
        }
        sb_push(e, sb_pat_window(lit, L, 0u));
        sb_op(e, WPU_OP_EQ);
        sb_jump(e, WPU_OP_JZ, SB_L_INEXT);
    } else {
        nwin = 1u;
        offs[0] = 0u;
        while (offs[nwin - 1u] + 4u < L) {
            uint32_t next = offs[nwin - 1u] + 4u;
            if (next + 4u > L)
                next = L - 4u;
            if (next <= offs[nwin - 1u])
                break;
            offs[nwin++] = next;
        }
        sb_push(e, sb_pat_window(lit, L, offs[0]));
        sb_op(e, WPU_OP_EQ);
        sb_jump(e, WPU_OP_JZ, SB_L_INEXT);
        for (i = 1u; i < nwin; i++) {
            sb_op(e, WPU_OP_DUP);
            sb_push(e, offs[i]);
            sb_op(e, WPU_OP_ADD);
            sb_op(e, WPU_OP_LOAD32);
            sb_push(e, sb_pat_window(lit, L, offs[i]));
            sb_op(e, WPU_OP_EQ);
            sb_jump(e, WPU_OP_JZ, SB_L_INEXT);
        }
    }
    /* Full match: count++, preserving [count, addr]. */
    sb_op(e, WPU_OP_SWAP);
    sb_push(e, 1u);
    sb_op(e, WPU_OP_ADD);
    sb_op(e, WPU_OP_SWAP);
    sb_label(e, SB_L_INEXT);
    sb_jump(e, WPU_OP_JMP, SB_L_ILOOP);
    sb_label(e, SB_L_IDONE);
    sb_op(e, WPU_OP_DROP);
    sb_label(e, SB_L_AFTERINT);
    sb_store32(e, WPU_SUBSTR_OFF_COUNT);

    /* ---- Update trailing L-1 bytes ---- */
    /* Fast path A: in_len >= L-1 -> tail = last L-1 bytes of chunk. */
    sb_load32(e, WPU_SUBSTR_OFF_INLEN);
    sb_push(e, L - 1u);
    sb_op(e, WPU_OP_LT);
    sb_jump(e, WPU_OP_JNZ, SB_L_SMALLTAIL);
    sb_load32(e, WPU_SUBSTR_OFF_INLEN);
    sb_push(e, L - 1u);
    sb_op(e, WPU_OP_SUB);
    for (i = 0u; i + 1u < L; i++) {
        sb_op(e, WPU_OP_DUP);
        sb_push(e, i);
        sb_op(e, WPU_OP_ADD);
        sb_op(e, WPU_OP_LOAD8);
        sb_store8(e, WPU_SUBSTR_OFF_TAIL + i);
    }
    sb_op(e, WPU_OP_DROP);
    sb_push(e, L - 1u);
    sb_store32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_jump(e, WPU_OP_JMP, SB_L_CHUNKEND);

    /* Small chunks (1 <= in_len < L-1). */
    sb_label(e, SB_L_SMALLTAIL);
    /* Fast path B: in_len == 1. */
    sb_load32(e, WPU_SUBSTR_OFF_INLEN);
    sb_push(e, 1u);
    sb_op(e, WPU_OP_EQ);
    sb_jump(e, WPU_OP_JZ, SB_L_GENERICTAIL);
    sb_load32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_push(e, L - 1u);
    sb_op(e, WPU_OP_EQ);
    sb_jump(e, WPU_OP_JZ, SB_L_APPEND1);
    for (i = 0u; i + 2u < L; i++) {
        sb_push(e, WPU_SUBSTR_OFF_TAIL + i + 1u);
        sb_op(e, WPU_OP_LOAD8);
        sb_store8(e, WPU_SUBSTR_OFF_TAIL + i);
    }
    sb_push(e, 0u);
    sb_op(e, WPU_OP_LOAD8);
    sb_store8(e, WPU_SUBSTR_OFF_TAIL + (L - 2u));
    sb_jump(e, WPU_OP_JMP, SB_L_CHUNKEND);

    sb_label(e, SB_L_APPEND1);
    sb_push(e, 0u);
    sb_op(e, WPU_OP_LOAD8);
    sb_push(e, WPU_SUBSTR_OFF_TAIL);
    sb_load32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_op(e, WPU_OP_ADD);
    sb_op(e, WPU_OP_STORE8);
    sb_inc32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_jump(e, WPU_OP_JMP, SB_L_CHUNKEND);

    /* Fast path C: general 2..L-2 byte chunk. */
    sb_label(e, SB_L_GENERICTAIL);
    sb_load32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_load32(e, WPU_SUBSTR_OFF_INLEN);
    sb_op(e, WPU_OP_ADD);
    sb_store32(e, WPU_SUBSTR_OFF_TOTAL);

    sb_load32(e, WPU_SUBSTR_OFF_TOTAL);
    sb_op(e, WPU_OP_DUP);
    sb_push(e, L - 1u);
    sb_op(e, WPU_OP_LT);
    sb_jump(e, WPU_OP_JZ, SB_L_KMAX);
    sb_store32(e, WPU_SUBSTR_OFF_KEEP);
    sb_jump(e, WPU_OP_JMP, SB_L_KDONE);
    sb_label(e, SB_L_KMAX);
    sb_op(e, WPU_OP_DROP);
    sb_push(e, L - 1u);
    sb_store32(e, WPU_SUBSTR_OFF_KEEP);
    sb_label(e, SB_L_KDONE);

    sb_load32(e, WPU_SUBSTR_OFF_TOTAL);
    sb_load32(e, WPU_SUBSTR_OFF_KEEP);
    sb_op(e, WPU_OP_SUB);
    sb_store32(e, WPU_SUBSTR_OFF_DROP);

    sb_push(e, 0u);
    sb_store32(e, WPU_SUBSTR_OFF_K);
    sb_label(e, SB_L_TCLOOP);
    sb_load32(e, WPU_SUBSTR_OFF_K);
    sb_load32(e, WPU_SUBSTR_OFF_KEEP);
    sb_op(e, WPU_OP_LT);
    sb_jump(e, WPU_OP_JZ, SB_L_TCDONE);
    sb_load32(e, WPU_SUBSTR_OFF_DROP);
    sb_load32(e, WPU_SUBSTR_OFF_K);
    sb_op(e, WPU_OP_ADD);
    sb_store32(e, WPU_SUBSTR_OFF_V);
    sb_load32(e, WPU_SUBSTR_OFF_V);
    sb_load32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_op(e, WPU_OP_LT);
    sb_jump(e, WPU_OP_JZ, SB_L_FROMCHUNK);
    sb_push(e, WPU_SUBSTR_OFF_TAIL);
    sb_load32(e, WPU_SUBSTR_OFF_V);
    sb_op(e, WPU_OP_ADD);
    sb_op(e, WPU_OP_LOAD8);
    sb_jump(e, WPU_OP_JMP, SB_L_STORET);
    sb_label(e, SB_L_FROMCHUNK);
    sb_load32(e, WPU_SUBSTR_OFF_V);
    sb_load32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_op(e, WPU_OP_SUB);
    sb_op(e, WPU_OP_LOAD8);
    sb_label(e, SB_L_STORET);
    sb_push(e, WPU_SUBSTR_OFF_TAIL);
    sb_load32(e, WPU_SUBSTR_OFF_K);
    sb_op(e, WPU_OP_ADD);
    sb_op(e, WPU_OP_STORE8);
    sb_inc32(e, WPU_SUBSTR_OFF_K);
    sb_jump(e, WPU_OP_JMP, SB_L_TCLOOP);
    sb_label(e, SB_L_TCDONE);
    sb_load32(e, WPU_SUBSTR_OFF_KEEP);
    sb_store32(e, WPU_SUBSTR_OFF_TAILLEN);
    sb_jump(e, WPU_OP_JMP, SB_L_CHUNKEND);
}

/* Emit the specialized L == 1 SWAR scanner (counts bytes equal lit[0]). */
static inline void sb_emit_l1(wpu_substr_em_t *e, uint8_t p0)
{
    uint32_t rep = (uint32_t)p0 * 0x01010101u;

    sb_load32(e, WPU_SUBSTR_OFF_INLEN);
    sb_push(e, 2u);
    sb_op(e, WPU_OP_SHR);
    sb_label(e, SB_L_W1LOOP);
    sb_op(e, WPU_OP_DUP);
    sb_jump(e, WPU_OP_JZ, SB_L_W1DONE);
    sb_push(e, 1u);
    sb_op(e, WPU_OP_SUB);
    sb_op(e, WPU_OP_DUP);
    sb_push(e, 2u);
    sb_op(e, WPU_OP_SHL);
    sb_op(e, WPU_OP_LOAD32);
    sb_push(e, rep);
    sb_op(e, WPU_OP_XOR);
    /* Borrow-free zero-byte detector (WPU-01): Mycroft's
     * (x-0x01010101)&~x&0x80808080 leaks borrows into the next lane, so a
     * match followed by (p0^1) false-positives. Instead
     * m = ~(((x&0x7f7f7f7f)+0x7f7f7f7f)|x|0x7f7f7f7f) has bit7 set iff a
     * lane is 0x00; 0x7f+0x7f=0xfe never carries across lanes, and the
     * |0x7f7f7f7f term forces bits 0..6 of m to zero. */
    sb_op(e, WPU_OP_DUP);
    sb_push(e, 0x7f7f7f7fu);
    sb_op(e, WPU_OP_AND);
    sb_push(e, 0x7f7f7f7fu);
    sb_op(e, WPU_OP_ADD);
    sb_op(e, WPU_OP_SWAP);
    sb_op(e, WPU_OP_OR);
    sb_push(e, 0x7f7f7f7fu);
    sb_op(e, WPU_OP_OR);
    sb_push(e, 0xffffffffu);
    sb_op(e, WPU_OP_XOR);
    sb_push(e, 7u);
    sb_op(e, WPU_OP_SHR);
    sb_push(e, 0x01010101u);
    sb_op(e, WPU_OP_MUL);
    sb_push(e, 24u);
    sb_op(e, WPU_OP_SHR);
    sb_load32(e, WPU_SUBSTR_OFF_COUNT);
    sb_op(e, WPU_OP_ADD);
    sb_store32(e, WPU_SUBSTR_OFF_COUNT);
    sb_jump(e, WPU_OP_JMP, SB_L_W1LOOP);
    sb_label(e, SB_L_W1DONE);
    sb_op(e, WPU_OP_DROP);

    /* Tail bytes (in_len & 3) at addresses in_len - rem .. in_len - 1. */
    sb_load32(e, WPU_SUBSTR_OFF_INLEN);
    sb_op(e, WPU_OP_DUP);
    sb_push(e, 3u);
    sb_op(e, WPU_OP_AND);
    sb_store32(e, WPU_SUBSTR_OFF_REND);
    sb_load32(e, WPU_SUBSTR_OFF_REND);
    sb_op(e, WPU_OP_SUB);
    sb_store32(e, WPU_SUBSTR_OFF_J);
    sb_load32(e, WPU_SUBSTR_OFF_REND);
    sb_store32(e, WPU_SUBSTR_OFF_R);
    sb_label(e, SB_L_TAIL1LOOP);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_jump(e, WPU_OP_JZ, SB_L_TAIL1DONE);
    sb_load32(e, WPU_SUBSTR_OFF_J);
    sb_op(e, WPU_OP_LOAD8);
    sb_push(e, p0);
    sb_op(e, WPU_OP_EQ);
    sb_jump(e, WPU_OP_JZ, SB_L_TAIL1NEXT);
    sb_inc32(e, WPU_SUBSTR_OFF_COUNT);
    sb_label(e, SB_L_TAIL1NEXT);
    sb_inc32(e, WPU_SUBSTR_OFF_J);
    sb_load32(e, WPU_SUBSTR_OFF_R);
    sb_push(e, 1u);
    sb_op(e, WPU_OP_SUB);
    sb_store32(e, WPU_SUBSTR_OFF_R);
    sb_jump(e, WPU_OP_JMP, SB_L_TAIL1LOOP);
    sb_label(e, SB_L_TAIL1DONE);
    sb_jump(e, WPU_OP_JMP, SB_L_CHUNKEND);
}

static inline void sb_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void sb_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* Build a wpu_mod_v1 image for module_id 0xA270. Returns image length,
 * or 0 on invalid literal / buffer / emitter failure. */
static inline uint16_t wpu_substr_build(const uint8_t *lit, uint32_t lit_len,
                                        uint8_t *out, size_t out_cap)
{
    wpu_substr_em_t e;
    uint32_t i, code_off, total;
    uint32_t caps = WPU_CAP_CRC32 | WPU_CAP_INPUT_LEN;

    if (lit == NULL || out == NULL || lit_len < 1u ||
        lit_len > WPU_SUBSTR_MAX_LITERAL)
        return 0u;
    e.len = 0u;
    e.nfix = 0u;
    e.err = 0;
    for (i = 0; i < SB_L_COUNT_MAX; i++)
        e.label[i] = -1;

    /* Common entry: len == 0 selects EXEC_END finalization. */
    sb_call(&e, WPU_HOST_INPUT_LEN);
    sb_jump(&e, WPU_OP_JZ, SB_L_FINALIZE);
    sb_call(&e, WPU_HOST_INPUT_LEN);
    sb_store32(&e, WPU_SUBSTR_OFF_INLEN);

    if (lit_len == 1u)
        sb_emit_l1(&e, lit[0]);
    else
        sb_emit_generic(&e, lit, lit_len);

    /* Both EXEC_END (in_len==0) and the end of a chunk invocation write
     * the running count to arena[0..3] and return it, so one-shot RT_EXEC
     * (single invocation with in_len>0) also publishes the fixed output.
     * Streaming EXEC_CHUNK ignores output and re-zeroes the window. */
    sb_label(&e, SB_L_FINALIZE);
    sb_label(&e, SB_L_CHUNKEND);
    sb_load32(&e, WPU_SUBSTR_OFF_COUNT);
    sb_op(&e, WPU_OP_DUP);
    sb_push(&e, 0u);
    sb_op(&e, WPU_OP_STORE32);
    sb_op(&e, WPU_OP_RET);

    if (e.err)
        return 0u;
    for (i = 0; i < e.nfix; i++) {
        uint32_t lbl = e.fix[i].label;
        if (lbl >= SB_L_COUNT_MAX || e.label[lbl] < 0)
            return 0u;
        uint32_t pos = (uint32_t)e.label[lbl];
        if (e.fix[i].at + 4u > e.len)
            return 0u;
        e.code[e.fix[i].at + 0u] = (uint8_t)(pos & 0xffu);
        e.code[e.fix[i].at + 1u] = (uint8_t)((pos >> 8) & 0xffu);
        e.code[e.fix[i].at + 2u] = (uint8_t)((pos >> 16) & 0xffu);
        e.code[e.fix[i].at + 3u] = (uint8_t)((pos >> 24) & 0xffu);
    }
    code_off = WPU_HEADER_LEN + WPU_SUBSTR_IMPORT_COUNT * WPU_IMPORT_LEN;
    total = code_off + e.len;
    if (e.len == 0u || e.len > WPU_CODE_MAX || total > WPU_SUBSTR_MOD_MAX ||
        total > out_cap)
        return 0u;

    for (i = 0; i < total; i++)
        out[i] = 0u;
    sb_wr32(out + 0, WPU_MAGIC);
    sb_wr16(out + 4, WPU_VERSION);
    sb_wr16(out + 6, WPU_HEADER_LEN);
    sb_wr32(out + 8, WPU_SUBSTR_MODULE_ID);
    sb_wr32(out + 12, e.len);
    sb_wr32(out + 16, WPU_SUBSTR_MEM_CEILING);
    sb_wr32(out + 20, WPU_SUBSTR_STACK_CEILING);
    sb_wr32(out + 24, WPU_SUBSTR_FUEL_BUDGET);
    sb_wr32(out + 28, caps);
    sb_wr32(out + 32, 0u);
    sb_wr32(out + 36, wpu_crc32(e.code, e.len));
    sb_wr32(out + 40, WPU_SUBSTR_IMPORT_COUNT);
    sb_wr32(out + 44, 0u);

    /* Import table: CRC32 (1) and INPUT_LEN (6). */
    sb_wr32(out + 48 + 0, WPU_HOST_CRC32);
    sb_wr32(out + 48 + 4, WPU_CAP_CRC32);
    sb_wr32(out + 56 + 0, WPU_HOST_INPUT_LEN);
    sb_wr32(out + 56 + 4, WPU_CAP_INPUT_LEN);

    for (i = 0; i < e.len; i++)
        out[code_off + i] = e.code[i];
    return (uint16_t)total;
}

#endif /* WPU_SUBSTR_MOD_H */
