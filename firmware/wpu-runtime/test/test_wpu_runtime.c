/* Deterministic HOST unit + security tests for the wpu_mod_v1 runtime. */
#include "wpu_mod.h"

#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                    \
    } while (0)

/* --- tiny code builder ------------------------------------------------- */
typedef struct {
    uint8_t b[1024];
    size_t n;
} cb_t;

static void emit(cb_t *c, uint8_t op)
{
    c->b[c->n++] = op;
}
static void emit32(cb_t *c, uint32_t v)
{
    c->b[c->n++] = (uint8_t)(v & 0xffu);
    c->b[c->n++] = (uint8_t)((v >> 8) & 0xffu);
    c->b[c->n++] = (uint8_t)((v >> 16) & 0xffu);
    c->b[c->n++] = (uint8_t)((v >> 24) & 0xffu);
}
static void emit_imm(cb_t *c, uint8_t op, uint32_t v)
{
    emit(c, op);
    emit32(c, v);
}
/* Emit a jump with placeholder operand; returns operand offset. */
static size_t emit_jump(cb_t *c, uint8_t op)
{
    emit(c, op);
    size_t at = c->n;
    emit32(c, 0);
    return at;
}
static void patch32(cb_t *c, size_t at, uint32_t v)
{
    c->b[at] = (uint8_t)(v & 0xffu);
    c->b[at + 1] = (uint8_t)((v >> 8) & 0xffu);
    c->b[at + 2] = (uint8_t)((v >> 16) & 0xffu);
    c->b[at + 3] = (uint8_t)((v >> 24) & 0xffu);
}
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}
static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

/* Assemble a complete wpu_mod_v1 image. Returns total length. */
static size_t build(uint8_t *mod, const uint8_t *code, size_t code_len,
                    const wpu_import_t *imps, uint32_t nimp, uint32_t caps,
                    uint32_t mem_ceiling, uint32_t stack_ceiling,
                    uint32_t fuel, uint32_t entry)
{
    memset(mod, 0, WPU_HEADER_LEN);
    put32(mod + 0, WPU_MAGIC);
    put16(mod + 4, (uint16_t)WPU_VERSION);
    put16(mod + 6, (uint16_t)WPU_HEADER_LEN);
    put32(mod + 8, 0xC0FFEE01u);
    put32(mod + 12, (uint32_t)code_len);
    put32(mod + 16, mem_ceiling);
    put32(mod + 20, stack_ceiling);
    put32(mod + 24, fuel);
    put32(mod + 28, caps);
    put32(mod + 32, entry);
    put32(mod + 36, wpu_crc32(code, code_len));
    put32(mod + 40, nimp);
    put32(mod + 44, 0);
    size_t off = WPU_HEADER_LEN;
    for (uint32_t i = 0; i < nimp; i++) {
        put32(mod + off, imps[i].host_id);
        put32(mod + off + 4, imps[i].required_cap);
        off += WPU_IMPORT_LEN;
    }
    memcpy(mod + off, code, code_len);
    return off + code_len;
}

static wpu_vm_t vm;
static uint8_t mem[4096];

static void reset_mem(const uint8_t *seed, size_t n)
{
    memset(mem, 0, sizeof(mem));
    memcpy(mem, seed, n);
}

/* PUSH addr; PUSH len; CALL_HOST hid; RET */
static size_t host_range_prog(cb_t *c, uint32_t addr, uint32_t len, uint32_t hid)
{
    c->n = 0;
    emit_imm(c, WPU_OP_PUSH, addr);
    emit_imm(c, WPU_OP_PUSH, len);
    emit_imm(c, WPU_OP_CALL_HOST, hid);
    emit(c, WPU_OP_RET);
    return c->n;
}

int main(void)
{
    static uint8_t mod[8192];
    static cb_t c;
    uint32_t result = 0;
    int rc;

    /* CRC-32 known vector ("123456789" -> 0xCBF43926). */
    CHECK(wpu_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);

    const wpu_import_t imp_crc[] = {{WPU_HOST_CRC32, WPU_CAP_CRC32}};
    const wpu_import_t imp_xor[] = {{WPU_HOST_XOR_FOLD, WPU_CAP_XOR_FOLD}};
    const wpu_import_t imp_sum[] = {{WPU_HOST_REDUCE_SUM, WPU_CAP_REDUCE}};
    const wpu_import_t imp_rw[] = {{WPU_HOST_MEM_WRITE, WPU_CAP_MEM_WRITE},
                                   {WPU_HOST_MEM_READ, WPU_CAP_MEM_READ}};
    const wpu_import_t imp_badcap[] = {{WPU_HOST_CRC32, WPU_CAP_MEM_READ}};

    /* Workload 1: host CRC32 over "123456789". */
    size_t clen = host_range_prog(&c, 0, 9, WPU_HOST_CRC32);
    size_t mlen = build(mod, c.b, clen, imp_crc, 1, WPU_CAP_CRC32, 64, 8, 1000, 0);
    reset_mem((const uint8_t *)"123456789", 9);
    CHECK(wpu_verify(mod, mlen) == WPU_OK);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_OK && result == 0xCBF43926u);

    /* Workload 2: host XOR-fold and REDUCE_SUM over bytes 1..5. */
    const uint8_t five[] = {1, 2, 3, 4, 5};
    clen = host_range_prog(&c, 0, 5, WPU_HOST_XOR_FOLD);
    mlen = build(mod, c.b, clen, imp_xor, 1, WPU_CAP_XOR_FOLD, 64, 8, 1000, 0);
    reset_mem(five, 5);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_OK && result == (1u ^ 2u ^ 3u ^ 4u ^ 5u));

    clen = host_range_prog(&c, 0, 5, WPU_HOST_REDUCE_SUM);
    mlen = build(mod, c.b, clen, imp_sum, 1, WPU_CAP_REDUCE, 64, 8, 1000, 0);
    reset_mem(five, 5);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_OK && result == 15u);

    /* Host MEM_WRITE then MEM_READ round-trip at addr 40. */
    c.n = 0;
    emit_imm(&c, WPU_OP_PUSH, 0x5a);
    emit_imm(&c, WPU_OP_PUSH, 40);
    emit_imm(&c, WPU_OP_CALL_HOST, WPU_HOST_MEM_WRITE);
    emit_imm(&c, WPU_OP_PUSH, 40);
    emit_imm(&c, WPU_OP_CALL_HOST, WPU_HOST_MEM_READ);
    emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, imp_rw, 2,
                 WPU_CAP_MEM_WRITE | WPU_CAP_MEM_READ, 128, 8, 1000, 0);
    reset_mem(five, 5);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_OK && result == 0x5au && mem[40] == 0x5a);

    /* Host-call range past the ceiling: bounds trap. */
    clen = host_range_prog(&c, 60, 10, WPU_HOST_CRC32);
    mlen = build(mod, c.b, clen, imp_crc, 1, WPU_CAP_CRC32, 64, 8, 1000, 0);
    reset_mem(five, 5);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_ERR_BOUNDS);

    /* Workload 3: pure-bytecode sum loop. Vars: mem32[1024]=i,
     * mem32[1028]=acc. Sum mem[0..5). */
    c.n = 0;
    emit_imm(&c, WPU_OP_PUSH, 0); emit_imm(&c, WPU_OP_PUSH, 1024);
    emit(&c, WPU_OP_STORE32);
    emit_imm(&c, WPU_OP_PUSH, 0); emit_imm(&c, WPU_OP_PUSH, 1028);
    emit(&c, WPU_OP_STORE32);
    size_t loop_at = c.n;
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_LOAD32);
    emit_imm(&c, WPU_OP_PUSH, 5); emit(&c, WPU_OP_LT);
    size_t jz_end = emit_jump(&c, WPU_OP_JZ);
    emit_imm(&c, WPU_OP_PUSH, 1028); emit(&c, WPU_OP_LOAD32);
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_LOAD32);
    emit(&c, WPU_OP_LOAD8); emit(&c, WPU_OP_ADD);
    emit_imm(&c, WPU_OP_PUSH, 1028); emit(&c, WPU_OP_STORE32);
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_LOAD32);
    emit_imm(&c, WPU_OP_PUSH, 1); emit(&c, WPU_OP_ADD);
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_STORE32);
    emit_imm(&c, WPU_OP_JMP, (uint32_t)loop_at);
    patch32(&c, jz_end, (uint32_t)c.n);
    emit_imm(&c, WPU_OP_PUSH, 1028); emit(&c, WPU_OP_LOAD32);
    emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 2048, 8, 100000, 0);
    reset_mem(five, 5);
    CHECK(wpu_verify(mod, mlen) == WPU_OK);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_OK && result == 15u);

    /* Workload 4: in-place descending delta transform.
     * [10,13,20,20,7] -> [10,3,7,0,243]. i at mem32[1024], starts 4. */
    c.n = 0;
    emit_imm(&c, WPU_OP_PUSH, 4); emit_imm(&c, WPU_OP_PUSH, 1024);
    emit(&c, WPU_OP_STORE32);
    loop_at = c.n;
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_LOAD32);
    emit_imm(&c, WPU_OP_PUSH, 0); emit(&c, WPU_OP_GT);
    jz_end = emit_jump(&c, WPU_OP_JZ);
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_LOAD32);
    emit(&c, WPU_OP_LOAD8);
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_LOAD32);
    emit_imm(&c, WPU_OP_PUSH, 1); emit(&c, WPU_OP_SUB);
    emit(&c, WPU_OP_LOAD8); emit(&c, WPU_OP_SUB);
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_LOAD32);
    emit(&c, WPU_OP_STORE8);
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_LOAD32);
    emit_imm(&c, WPU_OP_PUSH, 1); emit(&c, WPU_OP_SUB);
    emit_imm(&c, WPU_OP_PUSH, 1024); emit(&c, WPU_OP_STORE32);
    emit_imm(&c, WPU_OP_JMP, (uint32_t)loop_at);
    patch32(&c, jz_end, (uint32_t)c.n);
    emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 2048, 8, 100000, 0);
    const uint8_t orig[] = {10, 13, 20, 20, 7};
    const uint8_t expect[] = {10, 3, 7, 0, 243};
    reset_mem(orig, 5);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_OK && memcmp(mem, expect, 5) == 0);
    (void)loop_at; (void)jz_end;

    /* --- Fuel exhaustion: self-loop with a tiny budget. --- */
    c.n = 0;
    emit_imm(&c, WPU_OP_JMP, 0);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 8, 10, 0);
    reset_mem(five, 5);
    CHECK(wpu_verify(mod, mlen) == WPU_OK);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_ERR_FUEL);
    /* Host scans also charge fuel (len bytes). */
    clen = host_range_prog(&c, 0, 9, WPU_HOST_CRC32);
    mlen = build(mod, c.b, clen, imp_crc, 1, WPU_CAP_CRC32, 64, 8, 5, 0);
    reset_mem((const uint8_t *)"123456789", 9);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_ERR_FUEL);

    /* --- Out-of-bounds load via bytecode. --- */
    c.n = 0;
    emit_imm(&c, WPU_OP_PUSH, 2048); /* == ceiling: first bad byte */
    emit(&c, WPU_OP_LOAD8); emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 2048, 8, 1000, 0);
    reset_mem(five, 5);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_ERR_BOUNDS);
    /* LOAD32 straddling the ceiling. */
    c.n = 0;
    emit_imm(&c, WPU_OP_PUSH, 2046);
    emit(&c, WPU_OP_LOAD32); emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 2048, 8, 1000, 0);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_ERR_BOUNDS);

    /* --- Stack overflow / underflow: load-time and runtime traps. --- */
    c.n = 0;
    emit_imm(&c, WPU_OP_PUSH, 1); emit_imm(&c, WPU_OP_PUSH, 2);
    emit_imm(&c, WPU_OP_PUSH, 3); emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 2, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);
    rc = wpu_vm_exec(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_ERR_TRAP);

    c.n = 0;
    emit(&c, WPU_OP_ADD); emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 8, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);
    rc = wpu_vm_exec(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_ERR_TRAP);

    /* Inconsistent stack depth at a join. */
    c.n = 0;
    emit_imm(&c, WPU_OP_PUSH, 1); emit_imm(&c, WPU_OP_JZ, 0); /* patched below */
    size_t jz_at = 6; /* operand offset of the JZ at pc 5 */
    emit_imm(&c, WPU_OP_PUSH, 2);
    /* target = the RET after a DROP-free path with a different depth */
    c.b[jz_at] = (uint8_t)c.n; /* RET: depth 0 via jump, 1 via fallthrough */
    emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 8, 1000, 0);
    (void)jz_at;
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);

    /* --- Format rejections: magic, version, CRC, truncation. --- */
    clen = host_range_prog(&c, 0, 9, WPU_HOST_CRC32);
    size_t good_len = build(mod, c.b, clen, imp_crc, 1, WPU_CAP_CRC32, 64, 8, 1000, 0);
    static uint8_t bad[8192];
    memcpy(bad, mod, good_len); bad[0] ^= 0xffu;
    CHECK(wpu_verify(bad, good_len) == WPU_ERR_FORMAT);
    memcpy(bad, mod, good_len); bad[4] ^= 0xffu; /* version */
    CHECK(wpu_verify(bad, good_len) == WPU_ERR_FORMAT);
    memcpy(bad, mod, good_len); bad[good_len - 1] ^= 0xffu; /* code byte: CRC */
    CHECK(wpu_verify(bad, good_len) == WPU_ERR_FORMAT);
    CHECK(wpu_verify(mod, good_len - 1) == WPU_ERR_FORMAT); /* truncated */
    CHECK(wpu_verify(mod, good_len + 1) == WPU_ERR_FORMAT); /* trailing */
    CHECK(wpu_verify(mod, 10) == WPU_ERR_FORMAT);
    CHECK(wpu_verify(NULL, good_len) == WPU_ERR_FORMAT);

    /* Ceiling/fuel header bounds. */
    mlen = build(mod, c.b, clen, imp_crc, 1, WPU_CAP_CRC32,
                 WPU_MEM_MAX + 1, 8, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_FORMAT);
    mlen = build(mod, c.b, clen, imp_crc, 1, WPU_CAP_CRC32, 64, 8, 0, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_FORMAT);
    mlen = build(mod, c.b, clen, imp_crc, 1, WPU_CAP_CRC32, 64, 0, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_FORMAT);

    /* --- Invalid opcode / jump targets / fall-off-end. --- */
    c.n = 0; emit(&c, 0xff); emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 8, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);

    c.n = 0; emit_imm(&c, WPU_OP_JMP, 999);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 8, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);

    c.n = 0;
    emit_imm(&c, WPU_OP_PUSH, 0x11223344u); /* 5 bytes */
    emit_imm(&c, WPU_OP_JMP, 2);            /* mid-instruction */
    emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 8, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);

    c.n = 0; emit_imm(&c, WPU_OP_PUSH, 1); /* no RET: falls off end */
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 8, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);

    /* Entrypoint mid-instruction. */
    c.n = 0; emit_imm(&c, WPU_OP_PUSH, 7); emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 8, 1000, 2);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);

    /* --- Capability gating. --- */
    clen = host_range_prog(&c, 0, 9, WPU_HOST_CRC32);
    /* Import present but cap not granted in the header. */
    mlen = build(mod, c.b, clen, imp_crc, 1, 0, 64, 8, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_CAP);
    reset_mem((const uint8_t *)"123456789", 9);
    rc = wpu_vm_exec(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_ERR_CAP);
    /* Cap granted but host call not imported. */
    mlen = build(mod, c.b, clen, NULL, 0, WPU_CAP_CRC32, 64, 8, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);
    /* Import names the wrong cap bit for its host id. */
    mlen = build(mod, c.b, clen, imp_badcap, 1, WPU_CAP_CRC32, 64, 8, 1000, 0);
    CHECK(wpu_verify(mod, mlen) == WPU_ERR_VERIFY);

    /* --- Runtime traps: divide by zero. --- */
    c.n = 0;
    emit_imm(&c, WPU_OP_PUSH, 1); emit_imm(&c, WPU_OP_PUSH, 0);
    emit(&c, WPU_OP_DIV); emit(&c, WPU_OP_RET);
    mlen = build(mod, c.b, c.n, NULL, 0, 0, 64, 8, 1000, 0);
    reset_mem(five, 5);
    rc = wpu_vm_run(mod, mlen, mem, sizeof(mem), &vm, 0u, &result);
    CHECK(rc == WPU_ERR_TRAP);

    /* --- Deterministic mutation sweep (no crash, known codes only).
     * Every single-byte flip of a code byte must fail the CRC. --- */
    clen = host_range_prog(&c, 0, 9, WPU_HOST_CRC32);
    size_t base_len = build(mod, c.b, clen, imp_crc, 1, WPU_CAP_CRC32, 64, 8, 1000, 0);
    size_t code_off = base_len - clen;
    for (size_t i = code_off; i < base_len; i++) {
        memcpy(bad, mod, base_len);
        bad[i] ^= 0xffu;
        CHECK(wpu_verify(bad, base_len) == WPU_ERR_FORMAT);
    }
    uint32_t lcg = 0x12345678u;
    int sweep_ok = 1;
    for (int iter = 0; iter < 500; iter++) {
        memcpy(bad, mod, base_len);
        lcg = lcg * 1664525u + 1013904223u;
        size_t pos = (lcg >> 8) % base_len;
        lcg = lcg * 1664525u + 1013904223u;
        bad[pos] ^= (uint8_t)(lcg >> 24);
        reset_mem((const uint8_t *)"123456789", 9);
        rc = wpu_vm_run(bad, base_len, mem, sizeof(mem), &vm, 0u, &result);
        if (rc < 0 || rc > WPU_ERR_CAP)
            sweep_ok = 0;
    }
    CHECK(sweep_ok);

    printf("wpu-runtime: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
