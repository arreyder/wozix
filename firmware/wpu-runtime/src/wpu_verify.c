/* Load-time verifier for wpu_mod_v1 modules. Zero dynamic allocation. */
#include "wpu_mod.h"

#include <string.h>

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t wpu_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xedb88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return crc ^ 0xffffffffu;
}

/* Required capability bit for a host-call id, or 0 if unknown. */
static uint32_t host_required_cap(uint32_t host_id)
{
    switch (host_id) {
    case WPU_HOST_CRC32: return WPU_CAP_CRC32;
    case WPU_HOST_XOR_FOLD: return WPU_CAP_XOR_FOLD;
    case WPU_HOST_MEM_READ: return WPU_CAP_MEM_READ;
    case WPU_HOST_MEM_WRITE: return WPU_CAP_MEM_WRITE;
    case WPU_HOST_REDUCE_SUM: return WPU_CAP_REDUCE;
    case WPU_HOST_INPUT_LEN: return WPU_CAP_INPUT_LEN;
    default: return 0;
    }
}

int wpu_parse_header(const uint8_t *mod, size_t len, wpu_header_t *hdr,
                     const uint8_t **code_out)
{
    if (mod == NULL || hdr == NULL || len < WPU_HEADER_LEN)
        return WPU_ERR_FORMAT;
    if (rd32(mod + 0) != WPU_MAGIC)
        return WPU_ERR_FORMAT;
    if (rd16(mod + 4) != WPU_VERSION)
        return WPU_ERR_FORMAT;
    if (rd16(mod + 6) != WPU_HEADER_LEN)
        return WPU_ERR_FORMAT;
    if (rd32(mod + 44) != 0)
        return WPU_ERR_FORMAT; /* reserved word must be zero (v1) */

    hdr->module_id = rd32(mod + 8);
    hdr->code_len = rd32(mod + 12);
    hdr->mem_ceiling = rd32(mod + 16);
    hdr->stack_ceiling = rd32(mod + 20);
    hdr->fuel_budget = rd32(mod + 24);
    hdr->caps = rd32(mod + 28);
    hdr->entrypoint = rd32(mod + 32);
    hdr->code_crc32 = rd32(mod + 36);
    hdr->import_count = rd32(mod + 40);

    if (hdr->code_len == 0 || hdr->code_len > WPU_CODE_MAX)
        return WPU_ERR_FORMAT;
    if (hdr->mem_ceiling == 0 || hdr->mem_ceiling > WPU_MEM_MAX)
        return WPU_ERR_FORMAT;
    if (hdr->stack_ceiling == 0 || hdr->stack_ceiling > WPU_STACK_MAX)
        return WPU_ERR_FORMAT;
    if (hdr->fuel_budget == 0 || hdr->fuel_budget > WPU_FUEL_MAX)
        return WPU_ERR_FORMAT;
    if (hdr->caps & ~WPU_CAP_KNOWN_MASK)
        return WPU_ERR_FORMAT;
    if (hdr->import_count > WPU_IMPORT_MAX)
        return WPU_ERR_FORMAT;
    if (hdr->entrypoint >= hdr->code_len)
        return WPU_ERR_FORMAT;

    size_t code_off = (size_t)WPU_HEADER_LEN +
                      (size_t)hdr->import_count * WPU_IMPORT_LEN;
    if (len != code_off + hdr->code_len)
        return WPU_ERR_FORMAT; /* truncated or trailing bytes */
    if (code_out != NULL)
        *code_out = mod + code_off;
    if (wpu_crc32(mod + code_off, hdr->code_len) != hdr->code_crc32)
        return WPU_ERR_FORMAT;
    return WPU_OK;
}

/* Read import-table entry i (caller bounds-checked import_count). */
static wpu_import_t get_import(const uint8_t *mod, uint32_t i)
{
    const uint8_t *p = mod + WPU_HEADER_LEN + (size_t)i * WPU_IMPORT_LEN;
    wpu_import_t imp;
    imp.host_id = rd32(p + 0);
    imp.required_cap = rd32(p + 4);
    return imp;
}

/* Validate the import table against the header caps. */
static int check_imports(const uint8_t *mod, const wpu_header_t *hdr)
{
    for (uint32_t i = 0; i < hdr->import_count; i++) {
        wpu_import_t imp = get_import(mod, i);
        uint32_t need = host_required_cap(imp.host_id);
        if (need == 0)
            return WPU_ERR_VERIFY; /* unknown host call */
        if (imp.required_cap != need)
            return WPU_ERR_VERIFY; /* import must name its exact cap */
        if ((hdr->caps & need) == 0)
            return WPU_ERR_CAP; /* cap not granted by this module */
        for (uint32_t j = 0; j < i; j++)
            if (get_import(mod, j).host_id == imp.host_id)
                return WPU_ERR_VERIFY; /* duplicate import */
    }
    return WPU_OK;
}

static int has_imm32(uint8_t op)
{
    return op == WPU_OP_PUSH || op == WPU_OP_JMP || op == WPU_OP_JZ ||
           op == WPU_OP_JNZ || op == WPU_OP_CALL_HOST;
}

static int op_valid(uint8_t op)
{
    return op <= WPU_OP_ROT;
}

/* Stack effect of an instruction: minimum depth required before it
 * and net depth change. Host calls depend on the host id. */
static void stack_effect(uint8_t op, uint32_t host_id, int32_t *need,
                         int32_t *net)
{
    *need = 0;
    *net = 0;
    switch (op) {
    case WPU_OP_NOP: break;
    case WPU_OP_PUSH: *net = 1; break;
    case WPU_OP_DROP: *need = 1; *net = -1; break;
    case WPU_OP_DUP: *need = 1; *net = 1; break;
    case WPU_OP_SWAP: *need = 2; break;
    case WPU_OP_ROT: *need = 3; break;
    case WPU_OP_LOAD8:
    case WPU_OP_LOAD32: *need = 1; break;
    case WPU_OP_STORE8:
    case WPU_OP_STORE32: *need = 2; *net = -2; break;
    case WPU_OP_JMP: break;
    case WPU_OP_JZ:
    case WPU_OP_JNZ: *need = 1; *net = -1; break;
    case WPU_OP_CALL_HOST:
        if (host_id == WPU_HOST_INPUT_LEN) {
            *need = 0; *net = 1;
        } else if (host_id == WPU_HOST_MEM_READ) {
            *need = 1;
        } else if (host_id == WPU_HOST_MEM_WRITE) {
            *need = 2; *net = -2;
        } else { /* crc32 / xor_fold / reduce_sum: (addr,len) -> val */
            *need = 2; *net = -1;
        }
        break;
    case WPU_OP_RET: break;
    default: /* remaining ops are binary ALU/compare/div/mod */
        *need = 2; *net = -1;
        break;
    }
}

static int is_jump(uint8_t op)
{
    return op == WPU_OP_JMP || op == WPU_OP_JZ || op == WPU_OP_JNZ;
}

int wpu_verify(const uint8_t *mod, size_t len)
{
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    int rc = wpu_parse_header(mod, len, &hdr, &code);
    if (rc != WPU_OK)
        return rc;
    rc = check_imports(mod, &hdr);
    if (rc != WPU_OK)
        return rc;

    /* Pass 1: decode the whole code region; it must tile exactly.
     * Record instruction boundaries and validate opcode/jump/host
     * operands for every instruction, reachable or not. */
    /* A2-1877/A2-1898: verifier scratch (36 KiB) lives in static storage,
     * not on the stack: the RP2350 main stack is 4 KiB (SCRATCH_Y,
     * WPU_PICO_STACK_SIZE in pico/CMakeLists.txt).  Every element read is
     * initialised first in this call; not reentrant/thread-safe. */
    static uint8_t boundary[WPU_CODE_MAX];
    memset(boundary, 0, sizeof(boundary));
    for (uint32_t pc = 0; pc < hdr.code_len;) {
        uint8_t op = code[pc];
        uint32_t ilen = has_imm32(op) ? 5u : 1u;
        if (!op_valid(op))
            return WPU_ERR_VERIFY;
        if (pc + ilen > hdr.code_len)
            return WPU_ERR_VERIFY;
        boundary[pc] = 1;
        if (is_jump(op)) {
            uint32_t target = rd32(code + pc + 1);
            if (target >= hdr.code_len)
                return WPU_ERR_VERIFY;
        }
        if (op == WPU_OP_CALL_HOST) {
            uint32_t hid = rd32(code + pc + 1);
            uint32_t need = host_required_cap(hid);
            int imported = 0;
            if (need == 0)
                return WPU_ERR_VERIFY;
            for (uint32_t i = 0; i < hdr.import_count; i++)
                if (get_import(mod, i).host_id == hid)
                    imported = 1;
            if (!imported)
                return WPU_ERR_VERIFY;
            if ((hdr.caps & need) == 0)
                return WPU_ERR_CAP;
        }
        pc += ilen;
    }
    if (boundary[hdr.entrypoint] == 0)
        return WPU_ERR_VERIFY;
    for (uint32_t pc = 0; pc < hdr.code_len;) {
        uint8_t op = code[pc];
        if (is_jump(op) && boundary[rd32(code + pc + 1)] == 0)
            return WPU_ERR_VERIFY; /* jump into mid-instruction */
        pc += has_imm32(op) ? 5u : 1u;
    }

    /* Pass 2: stack-depth dataflow from the entrypoint. Each reachable
     * pc must be reached with one consistent depth that never exceeds
     * the stack ceiling and never underflows an instruction. */
    /* A2-1898: static like pass 1's boundary (see above). */
    static int32_t depth[WPU_CODE_MAX];
    static uint32_t work[WPU_CODE_MAX];
    for (uint32_t i = 0; i < hdr.code_len; i++)
        depth[i] = -1;
    uint32_t nw = 0;
    depth[hdr.entrypoint] = 0;
    work[nw++] = hdr.entrypoint;
    while (nw > 0) {
        uint32_t pc = work[--nw];
        int32_t d = depth[pc];
        uint8_t op = code[pc];
        uint32_t ilen = has_imm32(op) ? 5u : 1u;
        uint32_t host_id = (op == WPU_OP_CALL_HOST) ? rd32(code + pc + 1) : 0;
        int32_t need = 0, net = 0;
        stack_effect(op, host_id, &need, &net);
        if (d < need)
            return WPU_ERR_VERIFY; /* reachable stack underflow */
        int32_t nd = d + net;
        if (nd < 0 || nd > (int32_t)hdr.stack_ceiling)
            return WPU_ERR_VERIFY; /* reachable stack overflow */
        if (op == WPU_OP_RET)
            continue;
        uint32_t succ[2];
        int nsucc = 0;
        if (is_jump(op))
            succ[nsucc++] = rd32(code + pc + 1);
        if (op != WPU_OP_JMP) {
            if (pc + ilen >= hdr.code_len)
                return WPU_ERR_VERIFY; /* falls off the end */
            succ[nsucc++] = pc + ilen;
        }
        for (int s = 0; s < nsucc; s++) {
            uint32_t t = succ[s];
            if (depth[t] == -1) {
                depth[t] = nd;
                if (nw >= WPU_CODE_MAX)
                    return WPU_ERR_VERIFY;
                work[nw++] = t;
            } else if (depth[t] != nd) {
                return WPU_ERR_VERIFY; /* inconsistent depth at join */
            }
        }
    }
    return WPU_OK;
}
