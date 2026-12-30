/* Deterministic fuel-metered interpreter for wpu_mod_v1. Zero dynamic
 * allocation; every memory access is bounds-checked against the
 * module linear-memory ceiling (and the caller buffer capacity). */
#include "wpu_mod.h"

#include <string.h>

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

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

static int range_ok(uint32_t addr, uint32_t n, uint32_t ceiling,
                    size_t mem_cap)
{
    if (addr > ceiling || n > ceiling - addr)
        return 0;
    if ((size_t)addr + n > mem_cap)
        return 0;
    return 1;
}

/* Charge fuel for a host call that scans `len` bytes. */
static int charge_len(wpu_vm_t *vm, uint32_t len)
{
    if (len > vm->fuel_left)
        return WPU_ERR_FUEL;
    vm->fuel_left -= len;
    return WPU_OK;
}

static int do_host_call(uint32_t hid, wpu_vm_t *vm, uint8_t *mem,
                        uint32_t ceiling, size_t mem_cap, uint32_t *push_val,
                        int *pushes)
{
    *pushes = 1;
    *push_val = 0;
    if (hid == WPU_HOST_INPUT_LEN) {
        *push_val = vm->in_len; /* no operands, no fuel charge */
        return WPU_OK;
    }
    if (hid == WPU_HOST_MEM_READ) {
        if (vm->sp < 1)
            return WPU_ERR_TRAP;
        uint32_t addr = vm->stack[--vm->sp];
        if (!range_ok(addr, 1, ceiling, mem_cap))
            return WPU_ERR_BOUNDS;
        *push_val = mem[addr];
        return WPU_OK;
    }
    if (hid == WPU_HOST_MEM_WRITE) {
        *pushes = 0;
        if (vm->sp < 2)
            return WPU_ERR_TRAP;
        uint32_t addr = vm->stack[--vm->sp];
        uint32_t val = vm->stack[--vm->sp];
        if (!range_ok(addr, 1, ceiling, mem_cap))
            return WPU_ERR_BOUNDS;
        mem[addr] = (uint8_t)(val & 0xffu);
        return WPU_OK;
    }
    /* (addr,len) -> value helpers. Stack: addr below len on top is
     * pushed as (addr, len): pop len first, then addr. */
    if (vm->sp < 2)
        return WPU_ERR_TRAP;
    uint32_t len = vm->stack[--vm->sp];
    uint32_t addr = vm->stack[--vm->sp];
    if (!range_ok(addr, len, ceiling, mem_cap))
        return WPU_ERR_BOUNDS;
    int rc = charge_len(vm, len);
    if (rc != WPU_OK)
        return rc;
    if (hid == WPU_HOST_CRC32) {
        *push_val = wpu_crc32(mem + addr, len);
    } else if (hid == WPU_HOST_XOR_FOLD) {
        uint32_t x = 0;
        for (uint32_t i = 0; i < len; i++)
            x ^= mem[addr + i];
        *push_val = x;
    } else if (hid == WPU_HOST_REDUCE_SUM) {
        uint32_t s = 0;
        for (uint32_t i = 0; i < len; i++)
            s += mem[addr + i];
        *push_val = s;
    } else {
        return WPU_ERR_CAP;
    }
    return WPU_OK;
}

#define PUSH_OR_TRAP(v)                                                        \
    do {                                                                       \
        uint32_t push_v_ = (v);                                                \
        if (vm->sp >= hdr.stack_ceiling || vm->sp >= WPU_STACK_MAX)          \
            return WPU_ERR_TRAP;                                               \
        vm->stack[vm->sp] = push_v_;                                           \
        vm->sp++;                                                              \
    } while (0)
#define POP_OR_TRAP(v)                                                         \
    do {                                                                       \
        if (vm->sp == 0)                                                       \
            return WPU_ERR_TRAP;                                               \
        (v) = vm->stack[--vm->sp];                                             \
    } while (0)

static int vm_exec_parsed(const uint8_t *mod, wpu_header_t hdr,
                          const uint8_t *code, uint8_t *mem, size_t mem_cap,
                          wpu_vm_t *vm, uint32_t in_len, uint32_t fuel_budget,
                          uint32_t *result_out)
{
    int rc;
    memset(vm, 0, sizeof(*vm));
    vm->in_len = in_len;
    vm->pc = hdr.entrypoint;
    vm->fuel_left = fuel_budget;

    for (;;) {
        if (vm->pc >= hdr.code_len)
            return WPU_ERR_TRAP;
        if (vm->fuel_left == 0)
            return WPU_ERR_FUEL;
        vm->fuel_left--;
        vm->steps++;
        uint8_t op = code[vm->pc];
        uint32_t imm = 0;
        uint32_t ilen = 1;
        if (op == WPU_OP_PUSH || op == WPU_OP_JMP || op == WPU_OP_JZ ||
            op == WPU_OP_JNZ || op == WPU_OP_CALL_HOST) {
            if (vm->pc + 5 > hdr.code_len)
                return WPU_ERR_TRAP;
            imm = rd32(code + vm->pc + 1);
            ilen = 5;
        }
        uint32_t next_pc = vm->pc + ilen;
        uint32_t a, b;
        switch (op) {
        case WPU_OP_NOP: break;
        case WPU_OP_PUSH: PUSH_OR_TRAP(imm); break;
        case WPU_OP_DROP: POP_OR_TRAP(a); (void)a; break;
        case WPU_OP_DUP:
            if (vm->sp == 0) return WPU_ERR_TRAP;
            PUSH_OR_TRAP(vm->stack[vm->sp - 1]);
            break;
        case WPU_OP_SWAP:
            if (vm->sp < 2) return WPU_ERR_TRAP;
            a = vm->stack[vm->sp - 1];
            vm->stack[vm->sp - 1] = vm->stack[vm->sp - 2];
            vm->stack[vm->sp - 2] = a;
            break;
        case WPU_OP_ROT:
            if (vm->sp < 3) return WPU_ERR_TRAP;
            a = vm->stack[vm->sp - 3];
            vm->stack[vm->sp - 3] = vm->stack[vm->sp - 2];
            vm->stack[vm->sp - 2] = vm->stack[vm->sp - 1];
            vm->stack[vm->sp - 1] = a;
            break;
        case WPU_OP_ADD: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a + b); break;
        case WPU_OP_SUB: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a - b); break;
        case WPU_OP_MUL: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a * b); break;
        case WPU_OP_XOR: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a ^ b); break;
        case WPU_OP_AND: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a & b); break;
        case WPU_OP_OR: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a | b); break;
        case WPU_OP_SHL: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a << (b & 31u)); break;
        case WPU_OP_SHR: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a >> (b & 31u)); break;
        case WPU_OP_EQ: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a == b ? 1u : 0u); break;
        case WPU_OP_LT: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a < b ? 1u : 0u); break;
        case WPU_OP_GT: POP_OR_TRAP(b); POP_OR_TRAP(a); PUSH_OR_TRAP(a > b ? 1u : 0u); break;
        case WPU_OP_DIV:
            POP_OR_TRAP(b); POP_OR_TRAP(a);
            if (b == 0) return WPU_ERR_TRAP;
            PUSH_OR_TRAP(a / b);
            break;
        case WPU_OP_MOD:
            POP_OR_TRAP(b); POP_OR_TRAP(a);
            if (b == 0) return WPU_ERR_TRAP;
            PUSH_OR_TRAP(a % b);
            break;
        case WPU_OP_LOAD8:
            POP_OR_TRAP(a);
            if (!range_ok(a, 1, hdr.mem_ceiling, mem_cap)) return WPU_ERR_BOUNDS;
            PUSH_OR_TRAP(mem[a]);
            break;
        case WPU_OP_STORE8:
            POP_OR_TRAP(a); POP_OR_TRAP(b);
            if (!range_ok(a, 1, hdr.mem_ceiling, mem_cap)) return WPU_ERR_BOUNDS;
            mem[a] = (uint8_t)(b & 0xffu);
            break;
        case WPU_OP_LOAD32: {
            POP_OR_TRAP(a);
            if (!range_ok(a, 4, hdr.mem_ceiling, mem_cap)) return WPU_ERR_BOUNDS;
            uint32_t v = rd32(mem + a);
            PUSH_OR_TRAP(v);
            break;
        }
        case WPU_OP_STORE32:
            POP_OR_TRAP(a); POP_OR_TRAP(b);
            if (!range_ok(a, 4, hdr.mem_ceiling, mem_cap)) return WPU_ERR_BOUNDS;
            wr32le(mem + a, b);
            break;
        case WPU_OP_JMP: next_pc = imm; break;
        case WPU_OP_JZ: POP_OR_TRAP(a); if (a == 0) next_pc = imm; break;
        case WPU_OP_JNZ: POP_OR_TRAP(a); if (a != 0) next_pc = imm; break;
        case WPU_OP_CALL_HOST: {
            uint32_t need = host_required_cap(imm);
            if (need == 0 || (hdr.caps & need) == 0)
                return WPU_ERR_CAP;
            int imported = 0;
            for (uint32_t i = 0; i < hdr.import_count; i++) {
                const uint8_t *p = mod + WPU_HEADER_LEN + (size_t)i * WPU_IMPORT_LEN;
                if (rd32(p) == imm) imported = 1;
            }
            if (!imported)
                return WPU_ERR_CAP;
            uint32_t val = 0;
            int pushes = 0;
            rc = do_host_call(imm, vm, mem, hdr.mem_ceiling, mem_cap, &val, &pushes);
            if (rc != WPU_OK) return rc;
            if (pushes) PUSH_OR_TRAP(val);
            break;
        }
        case WPU_OP_RET:
            if (result_out != NULL)
                *result_out = (vm->sp > 0) ? vm->stack[vm->sp - 1] : 0;
            return WPU_OK;
        default:
            return WPU_ERR_TRAP;
        }
        vm->pc = next_pc;
    }
}

int wpu_vm_exec(const uint8_t *mod, size_t len, uint8_t *mem,
                size_t mem_cap, wpu_vm_t *vm, uint32_t in_len,
                uint32_t *result_out)
{
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    if (vm == NULL || mem == NULL)
        return WPU_ERR_TRAP;
    int rc = wpu_parse_header(mod, len, &hdr, &code);
    if (rc != WPU_OK)
        return rc;
    if (mem_cap < hdr.mem_ceiling)
        return WPU_ERR_BOUNDS;
    return vm_exec_parsed(mod, hdr, code, mem, mem_cap, vm, in_len,
                          hdr.fuel_budget, result_out);
}

int wpu_vm_exec_fuel(const uint8_t *mod, size_t len, uint8_t *mem,
                     size_t mem_cap, wpu_vm_t *vm, uint32_t in_len,
                     uint32_t fuel_budget, uint32_t *result_out)
{
    wpu_header_t hdr;
    const uint8_t *code = NULL;
    if (vm == NULL || mem == NULL)
        return WPU_ERR_TRAP;
    if (fuel_budget > WPU_FUEL_MAX)
        return WPU_ERR_FUEL;
    int rc = wpu_parse_header(mod, len, &hdr, &code);
    if (rc != WPU_OK)
        return rc;
    if (mem_cap < hdr.mem_ceiling)
        return WPU_ERR_BOUNDS;
    return vm_exec_parsed(mod, hdr, code, mem, mem_cap, vm, in_len,
                          fuel_budget, result_out);
}

int wpu_vm_run(const uint8_t *mod, size_t len, uint8_t *mem,
               size_t mem_cap, wpu_vm_t *vm, uint32_t in_len,
               uint32_t *result_out)
{
    int rc = wpu_verify(mod, len);
    if (rc != WPU_OK)
        return rc;
    return wpu_vm_exec(mod, len, mem, mem_cap, vm, in_len, result_out);
}
