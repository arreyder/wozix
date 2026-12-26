/* wpu_mod_v1: bounded dynamically loadable offload module format and
 * portable C11 verifier/interpreter for RP2350/WPU coprocessors.
 *
 * All multi-byte fields are little-endian and encoded explicitly; no
 * struct is ever cast onto the module image. The loader, verifier, and
 * VM perform zero dynamic allocation: linear memory, the operand stack,
 * and all work buffers are caller-owned or fixed-size.
 */
#ifndef WPU_MOD_H
#define WPU_MOD_H

#include <stddef.h>
#include <stdint.h>

#define WPU_MAGIC 0x31555057u /* "WPU1" little-endian */
#define WPU_VERSION 1u
#define WPU_HEADER_LEN 48u
#define WPU_IMPORT_LEN 8u
#define WPU_IMPORT_MAX 8u

#define WPU_CODE_MAX 4096u
#define WPU_MEM_MAX (64u * 1024u)
#define WPU_STACK_MAX 256u
#define WPU_FUEL_MAX 1000000u

/* Error codes. */
enum {
    WPU_OK = 0,
    WPU_ERR_FORMAT = 1, /* magic/version/length/CRC/ceilings malformed */
    WPU_ERR_VERIFY = 2, /* opcode/jump/stack-depth/host-call unsafe */
    WPU_ERR_FUEL = 3,   /* instruction fuel budget exhausted */
    WPU_ERR_BOUNDS = 4, /* linear-memory access out of bounds */
    WPU_ERR_TRAP = 5,   /* runtime trap: stack, divide-by-zero, pc */
    WPU_ERR_CAP = 6     /* capability not granted for a host call */
};

/* Capability bits (header `caps` and each import's required cap). */
#define WPU_CAP_CRC32 (1u << 0)
#define WPU_CAP_XOR_FOLD (1u << 1)
#define WPU_CAP_MEM_READ (1u << 2)
#define WPU_CAP_MEM_WRITE (1u << 3)
#define WPU_CAP_REDUCE (1u << 4)
#define WPU_CAP_INPUT_LEN (1u << 5) /* host call 6: staged EXEC input length */
#define WPU_CAP_OUT_LEN (1u << 6) /* A2-1607: the module result is the actual
                                     staged output length (<= the EXEC_BEGIN
                                     max_out_len); without it the declared
                                     max_out_len bytes are returned */
#define WPU_CAP_KNOWN_MASK 0x7fu

/* Sandboxed host calls. Operands are popped from the operand stack;
 * raw host pointers never cross the boundary -- only offsets into the
 * caller's bounded linear memory are accepted. */
enum {
    WPU_HOST_CRC32 = 1,     /* (addr,len) -> crc32(mem[addr..addr+len]) */
    WPU_HOST_XOR_FOLD = 2,  /* (addr,len) -> xor of all bytes */
    WPU_HOST_MEM_READ = 3,  /* (addr) -> mem8[addr] */
    WPU_HOST_MEM_WRITE = 4, /* (addr,val) -> (nothing) */
    WPU_HOST_REDUCE_SUM = 5, /* (addr,len) -> sum of all bytes */
    WPU_HOST_INPUT_LEN = 6   /* () -> staged EXEC input length (A2-1598) */
};

/* Bytecode opcodes. PUSH/JMP/JZ/JNZ/CALL_HOST carry one little-endian
 * u32 operand; all other instructions are a single opcode byte. */
enum {
    WPU_OP_NOP = 0x00,
    WPU_OP_PUSH = 0x01,   /* push imm32 */
    WPU_OP_DROP = 0x02,
    WPU_OP_DUP = 0x03,
    WPU_OP_SWAP = 0x04,
    WPU_OP_ADD = 0x05,    /* binary ops pop rhs, then lhs */
    WPU_OP_SUB = 0x06,
    WPU_OP_MUL = 0x07,
    WPU_OP_XOR = 0x08,
    WPU_OP_AND = 0x09,
    WPU_OP_OR = 0x0a,
    WPU_OP_SHL = 0x0b,    /* shift count masked to 5 bits */
    WPU_OP_SHR = 0x0c,    /* logical */
    WPU_OP_LOAD8 = 0x0d,  /* (addr) -> mem8[addr] */
    WPU_OP_STORE8 = 0x0e, /* (val,addr) -> (nothing) */
    WPU_OP_LOAD32 = 0x0f, /* (addr) -> le32 at addr */
    WPU_OP_STORE32 = 0x10,/* (val,addr) -> (nothing) */
    WPU_OP_JMP = 0x11,    /* imm32 absolute code offset */
    WPU_OP_JZ = 0x12,     /* pop cond; jump if zero */
    WPU_OP_JNZ = 0x13,    /* pop cond; jump if nonzero */
    WPU_OP_CALL_HOST = 0x14, /* imm32 host-call id */
    WPU_OP_RET = 0x15,    /* return top of stack, or 0 if empty */
    WPU_OP_EQ = 0x16,
    WPU_OP_LT = 0x17,     /* unsigned lhs < rhs */
    WPU_OP_GT = 0x18,     /* unsigned lhs > rhs */
    WPU_OP_DIV = 0x19,    /* unsigned; divisor 0 traps */
    WPU_OP_MOD = 0x1a,    /* unsigned; divisor 0 traps */
    WPU_OP_ROT = 0x1b     /* (a,b,c) -> (b,c,a) */
};

/* Decoded header fields (host order), filled by wpu_parse_header(). */
typedef struct {
    uint32_t module_id;
    uint32_t code_len;
    uint32_t mem_ceiling;
    uint32_t stack_ceiling;
    uint32_t fuel_budget;
    uint32_t caps;
    uint32_t entrypoint;
    uint32_t code_crc32;
    uint32_t import_count;
} wpu_header_t;

/* One host-call import-table entry. */
typedef struct {
    uint32_t host_id;
    uint32_t required_cap;
} wpu_import_t;

/* CRC-32 (IEEE 802.3, reflected) -- used for the code checksum and by
 * the HOST_CRC32 helper. */
uint32_t wpu_crc32(const uint8_t *data, size_t len);

/* Parse and structurally validate the header and import table.
 * Returns WPU_OK, WPU_ERR_FORMAT, or WPU_ERR_CAP. */
int wpu_parse_header(const uint8_t *mod, size_t len, wpu_header_t *hdr,
                     const uint8_t **code_out);

/* Load-time structural and safety verifier: header/CRC/bounds, opcode
 * validity, exact code tiling, jump-target bounds and alignment,
 * capability gating, and a stack-depth dataflow proving no reachable
 * stack underflow or overflow. Returns a WPU_ERR_* code. */
int wpu_verify(const uint8_t *mod, size_t len);

/* VM state. Caller-owned; no allocation. `mem` capacity must be at
 * least the module's mem_ceiling. */
typedef struct {
    uint32_t stack[WPU_STACK_MAX];
    uint32_t sp;
    uint32_t pc;
    uint32_t fuel_left;
    uint64_t steps;
    /* Staged EXEC input length (A2-1598); set from the in_len argument
     * of wpu_vm_exec()/wpu_vm_run() and returned by WPU_HOST_INPUT_LEN. */
    uint32_t in_len;
} wpu_vm_t;

/* Execute a module already accepted by wpu_verify(). Traps are still
 * enforced at runtime (fuel, bounds, stack, divide-by-zero) as
 * defence in depth. `in_len` is the staged EXEC input length exposed to
 * WPU_HOST_INPUT_LEN (0 for direct/standalone runs). On WPU_OK,
 * *result_out receives the RET value. */
int wpu_vm_exec(const uint8_t *mod, size_t len, uint8_t *mem,
                size_t mem_cap, wpu_vm_t *vm, uint32_t in_len,
                uint32_t *result_out);

/* Same as wpu_vm_exec(), but uses caller-supplied fuel_budget instead of
 * the module header's fuel_budget (0..WPU_FUEL_MAX). Used by the streaming
 * host runtime model to enforce the ABI v1 WPUF perimeter across
 * EXEC_CHUNK/EXEC_END calls. vm->fuel_left reports the remainder. */
int wpu_vm_exec_fuel(const uint8_t *mod, size_t len, uint8_t *mem,
                     size_t mem_cap, wpu_vm_t *vm, uint32_t in_len,
                     uint32_t fuel_budget, uint32_t *result_out);

/* Verify, then execute. This is the normal entry point. */
int wpu_vm_run(const uint8_t *mod, size_t len, uint8_t *mem,
               size_t mem_cap, wpu_vm_t *vm, uint32_t in_len,
               uint32_t *result_out);

#endif /* WPU_MOD_H */
