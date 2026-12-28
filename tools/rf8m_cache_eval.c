/* rf8m_cache_eval.c - GH #81 RamFactor C Slice 1 HOST trace replay & policy evaluator.
 * Build: cc -std=c99 -O2 -Wall -Wextra -Werror tools/rf8m_cache_eval.c -o rf8m_cache_eval
 * Usage: rf8m_cache_eval [--summary|--full]
 * HOST model only: no hardware access, no guest bytes.
 */
#include "rf8m_cache_eval.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const rf_wl_name[WL_COUNT] = {
    "shell-spawn", "ls-/bin", "ls-al-/", "du-/bin", "find", "concurrent"};
const char *const rf_pol_name[POL_COUNT] = {
    "disabled", "exec-only", "clean-block-only", "combined"};

int rf_hw_check(uint32_t block, uint32_t nblk, int write)
{
    if (nblk == 0 || block >= RF_TOTAL_BLOCKS || nblk > RF_TOTAL_BLOCKS - block)
        return RF_E_RANGE;
    if (write && block < RF_GUARD_BLOCKS)
        return RF_E_GUARD;
    return RF_OK;
}

static int hw_access(rf_cache_t *c, uint32_t base, uint32_t nblk, int write)
{
    int e = rf_hw_check(base, nblk, write);
    if (e != RF_OK)
        c->st.hw_rejects++;
    return e;
}

void rf_drop_all(rf_cache_t *c)
{
    uint32_t i;
    for (i = 0; i < c->nent; ++i)
        c->ent[i].valid = c->ent[i].filling = 0;
    c->nent = 0;
    for (i = 0; i < RF_MAX_ZONES; ++i)
        c->zone_idx[i] = -1;
    for (i = 0; i < RF_MAX_INODES; ++i)
        c->exec_idx[i] = -1;
    c->ring = RF_GUARD_BLOCKS;
}

void rf_init(rf_cache_t *c, const rf_cfg_t *cfg)
{
    memset(c, 0, sizeof *c);
    c->cfg = *cfg;
    if (c->cfg.budget_blocks > RF_USABLE_BLOCKS)
        c->cfg.budget_blocks = RF_USABLE_BLOCKS;
    if (c->cfg.rw_zones > RF_RW_ZONES_MAX)
        c->cfg.rw_zones = RF_RW_ZONES_MAX;
    rf_drop_all(c);
}

uint32_t rf_valid_entries(const rf_cache_t *c)
{
    uint32_t i, n = 0;
    for (i = 0; i < c->nent; ++i)
        n += c->ent[i].valid;
    return n;
}

static void kill_entry(rf_cache_t *c, int32_t i)
{
    rf_entry_t *e = &c->ent[i];
    if (!e->valid && !e->filling)
        return;
    if (e->kind == RF_KIND_BLOCK && c->zone_idx[e->zone] == i)
        c->zone_idx[e->zone] = -1;
    if (e->kind == RF_KIND_EXEC && c->exec_idx[e->inode] == i)
        c->exec_idx[e->inode] = -1;
    e->valid = e->filling = 0;
}

static void invalidate_inode(rf_cache_t *c, uint16_t inode)
{
    uint32_t i;
    for (i = 0; i < c->nent; ++i)
        if ((c->ent[i].valid || c->ent[i].filling) && c->ent[i].inode == inode) {
            kill_entry(c, (int32_t)i);
            c->st.invalidations++;
        }
}

/* ---- RamWorks zone LRU (existing cache model; write-through, never stale) ---- */
static int rw_has(const rf_cache_t *c, uint16_t z)
{
    uint32_t i;
    for (i = 0; i < c->rw_n; ++i)
        if (c->rw_zone[i] == z)
            return (int)i;
    return -1;
}

static int rw_touch(rf_cache_t *c, uint16_t z)
{
    int i = rw_has(c, z);
    if (i >= 0) {
        c->rw_age[i] = ++c->rw_tick;
        return 1;
    }
    return 0;
}

static void rw_insert(rf_cache_t *c, uint16_t z)
{
    uint32_t i, v = 0;
    if (c->cfg.rw_zones == 0 || rw_touch(c, z))
        return;
    if (c->rw_n < c->cfg.rw_zones) {
        v = c->rw_n++;
    } else {
        for (i = 1; i < c->rw_n; ++i)
            if (c->rw_age[i] < c->rw_age[v])
                v = i;
    }
    c->rw_zone[v] = z;
    c->rw_age[v] = ++c->rw_tick;
}

/* ---- RamFactor ring allocator (log-structured; evicts overlapped entries) ---- */
static int alloc_entry(rf_cache_t *c, uint32_t nblk, uint32_t *base)
{
    uint32_t end = RF_GUARD_BLOCKS + c->cfg.budget_blocks, i;
    int32_t slot = -1;
    if (nblk == 0 || nblk > c->cfg.budget_blocks)
        return -1;
    if (c->ring + nblk > end)
        c->ring = RF_GUARD_BLOCKS;
    *base = c->ring;
    c->ring += nblk;
    for (i = 0; i < c->nent; ++i) {
        rf_entry_t *e = &c->ent[i];
        if (e->valid || e->filling) {
            if (e->base < *base + nblk && *base < e->base + e->nblk) {
                kill_entry(c, (int32_t)i);
                c->st.evictions++;
            }
        }
        if (slot < 0 && !e->valid && !e->filling)
            slot = (int32_t)i;
    }
    if (slot < 0) {
        if (c->nent >= RF_MAX_ENTRIES)
            return -1;
        slot = (int32_t)c->nent++;
    }
    return slot;
}

int rf_begin_fill(rf_cache_t *c, uint8_t kind, uint16_t inode, uint16_t zone, uint16_t nz)
{
    uint32_t base = 0, nblk = (uint32_t)nz * 2u;
    int idx;
    rf_entry_t *e;
    if (inode >= RF_MAX_INODES || zone >= RF_MAX_ZONES)
        return -1;
    idx = alloc_entry(c, nblk, &base);
    if (idx < 0 || hw_access(c, base, nblk, 1) != RF_OK)
        return -1;
    e = &c->ent[idx];
    memset(e, 0, sizeof *e);
    e->filling = 1; /* never served until commit */
    e->kind = kind;
    e->inode = inode;
    e->zone = zone;
    e->nzones = nz;
    e->base = base;
    e->nblk = nblk;
    e->gen = c->inode_gen[inode];
    e->ver = kind == RF_KIND_BLOCK ? c->zone_ver[zone] : c->inode_ver[inode];
    return idx;
}

void rf_commit_fill(rf_cache_t *c, int idx)
{
    rf_entry_t *e = &c->ent[idx];
    if (!e->filling)
        return;
    e->filling = 0;
    e->valid = 1;
    if (e->kind == RF_KIND_BLOCK) {
        if (c->zone_idx[e->zone] >= 0 && c->zone_idx[e->zone] != idx)
            kill_entry(c, c->zone_idx[e->zone]);
        c->zone_idx[e->zone] = idx;
    } else {
        if (c->exec_idx[e->inode] >= 0 && c->exec_idx[e->inode] != idx)
            kill_entry(c, c->exec_idx[e->inode]);
        c->exec_idx[e->inode] = idx;
    }
    c->st.fill_cycles += (uint64_t)e->nblk * CYC_RF_WRITE_512;
    c->st.total_cycles += (uint64_t)e->nblk * CYC_RF_WRITE_512;
}

/* Validate & serve. Returns 1 if served from RamFactor. */
static int serve(rf_cache_t *c, int32_t idx, uint32_t truth)
{
    rf_entry_t *e;
    if (idx < 0)
        return 0;
    e = &c->ent[idx];
    if (!e->valid || e->filling)
        return 0;
    if (!c->cfg.no_validate) {
        c->st.validation_cycles += CYC_VALIDATE;
        c->st.total_cycles += CYC_VALIDATE;
        if (e->gen != c->inode_gen[e->inode]) {
            kill_entry(c, idx);
            c->st.invalidations++;
            return 0;
        }
    }
    if (hw_access(c, e->base, e->nblk, 0) != RF_OK)
        return 0;
    if (e->ver != truth)
        c->st.stale_reads++;
    c->st.total_cycles += (uint64_t)e->nblk * CYC_RF_READ_512;
    c->st.avoided_smartport_reads += e->nblk;
    c->st.hits++;
    return 1;
}

int rf_lookup_block(rf_cache_t *c, uint16_t inode, uint16_t zone)
{
    (void)inode;
    if (zone >= RF_MAX_ZONES)
        return 0;
    return serve(c, c->zone_idx[zone], c->zone_ver[zone]);
}

static int pol_block(const rf_cache_t *c)
{
    return c->cfg.policy == POL_BLOCK || c->cfg.policy == POL_COMBINED;
}

static int pol_exec(const rf_cache_t *c)
{
    return c->cfg.policy == POL_EXEC || c->cfg.policy == POL_COMBINED;
}

static void read_zone(rf_cache_t *c, uint16_t inode, uint16_t z, int fill_block)
{
    if (rw_touch(c, z)) {
        c->st.rw_hits++;
        c->st.total_cycles += 2u * CYC_RW_READ_512;
        return;
    }
    if (pol_block(c)) {
        if (rf_lookup_block(c, inode, z)) {
            rw_insert(c, z);
            return;
        }
        c->st.misses++;
    }
    c->st.sp_reads += 2;
    c->st.total_cycles += 2u * CYC_SP_READ_512;
    if (pol_block(c) && fill_block) {
        int idx = rf_begin_fill(c, RF_KIND_BLOCK, inode, z, 1);
        if (idx >= 0)
            rf_commit_fill(c, idx);
    }
    rw_insert(c, z);
}

static void do_exec(rf_cache_t *c, const rf_event_t *ev)
{
    uint16_t k;
    if (pol_exec(c)) {
        /* RamWorks-resident image is cheaper than a RamFactor copy: use it */
        for (k = 0; k < ev->nzones; ++k)
            if (rw_has(c, (uint16_t)(ev->zone + k)) < 0)
                break;
        if (k == ev->nzones) {
            for (k = 0; k < ev->nzones; ++k)
                read_zone(c, ev->inode, (uint16_t)(ev->zone + k), 0);
            return;
        }
        if (serve(c, c->exec_idx[ev->inode], c->inode_ver[ev->inode])) {
            c->st.saved_process_banks++; /* image lands in its process bank directly */
            return;
        }
        c->st.misses++;
        for (k = 0; k < ev->nzones; ++k)
            read_zone(c, ev->inode, (uint16_t)(ev->zone + k), c->cfg.policy != POL_COMBINED);
        {
            int idx = rf_begin_fill(c, RF_KIND_EXEC, ev->inode, ev->zone, ev->nzones);
            if (idx >= 0)
                rf_commit_fill(c, idx);
        }
        return;
    }
    for (k = 0; k < ev->nzones; ++k)
        read_zone(c, ev->inode, (uint16_t)(ev->zone + k), 1);
}

static void sd_change(rf_cache_t *c, uint16_t inode)
{
    c->inode_gen[inode]++;
    c->inode_ver[inode]++;
    if (!c->cfg.no_invalidate)
        invalidate_inode(c, inode);
}

void rf_event(rf_cache_t *c, const rf_event_t *ev)
{
    uint64_t before = c->st.total_cycles;
    uint32_t i;
    if (ev->inode >= RF_MAX_INODES || ev->zone >= RF_MAX_ZONES ||
        (uint32_t)ev->zone + ev->nzones > RF_MAX_ZONES)
        return;
    switch (ev->op) {
    case EV_READ:
        read_zone(c, ev->inode, ev->zone, 1);
        break;
    case EV_EXEC:
        do_exec(c, ev);
        break;
    case EV_WRITE:
        c->zone_ver[ev->zone]++;
        sd_change(c, ev->inode);
        break;
    case EV_TRUNC:
    case EV_UNLINK:
    case EV_RENAME:
        for (i = 0; i < ev->nzones; ++i)
            c->zone_ver[ev->zone + i]++;
        sd_change(c, ev->inode);
        break;
    case EV_MEDIA:
    case EV_OSUPDATE:
        for (i = 0; i < RF_MAX_INODES; ++i) {
            c->inode_gen[i]++;
            c->inode_ver[i]++;
        }
        for (i = 0; i < RF_MAX_ZONES; ++i)
            c->zone_ver[i]++;
        if (!c->cfg.no_invalidate)
            rf_drop_all(c);
        c->rw_n = 0;
        break;
    default:
        break;
    }
    if (ev->op == EV_EXEC && ev->interactive && c->nlat < 4096)
        c->lat[c->nlat++] = c->st.total_cycles - before;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

void rf_finish(rf_cache_t *c)
{
    uint32_t i;
    c->st.duplicate_copies = 0;
    for (i = 0; i < c->rw_n; ++i) {
        int32_t idx = c->zone_idx[c->rw_zone[i]];
        if (idx >= 0 && c->ent[idx].valid)
            c->st.duplicate_copies++;
    }
    for (i = 0; i < RF_MAX_INODES; ++i) {
        int32_t idx = c->exec_idx[i];
        uint16_t k;
        if (idx < 0 || !c->ent[idx].valid)
            continue;
        for (k = 0; k < c->ent[idx].nzones; ++k)
            if (rw_has(c, (uint16_t)(c->ent[idx].zone + k)) >= 0)
                c->st.duplicate_copies++;
    }
    c->st.interactive_ops = c->nlat;
    if (c->nlat) {
        uint32_t r;
        qsort(c->lat, c->nlat, sizeof c->lat[0], cmp_u64);
        r = (c->nlat * 95u + 99u) / 100u; /* nearest rank */
        c->st.tail_p95 = c->lat[r - 1];
        c->st.tail_max = c->lat[c->nlat - 1];
    }
}

/* ---- boot-safety metadata ---- */
uint32_t rf_crc32(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    int k;
    for (i = 0; i < n; ++i) {
        crc ^= p[i];
        for (k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* header: magic, image_id, n, crc32(table); record: kind|filling, inode, zone, nzones, gen, base */
size_t rf_persist(const rf_cache_t *c, uint8_t *sram, uint32_t image_id)
{
    uint32_t i, n = 0;
    uint8_t *t = sram + 16;
    for (i = 0; i < c->nent; ++i) {
        const rf_entry_t *e = &c->ent[i];
        if (!e->valid && !e->filling)
            continue;
        t[0] = e->kind; t[1] = e->filling; t[2] = (uint8_t)e->inode; t[3] = (uint8_t)(e->inode >> 8);
        put32(t + 4, e->zone);
        put32(t + 8, e->nzones);
        put32(t + 12, e->gen);
        put32(t + 16, e->base);
        t += 20;
        n++;
    }
    put32(sram, RF_META_MAGIC);
    put32(sram + 4, image_id);
    put32(sram + 8, n);
    put32(sram + 12, rf_crc32(sram + 16, (size_t)n * 20u));
    return 16u + (size_t)n * 20u;
}

int rf_boot(rf_cache_t *c, const uint8_t *sram, uint32_t image_id, int opt_in)
{
    uint32_t n, i, ring_end = RF_GUARD_BLOCKS;
    const uint8_t *t;
    rf_drop_all(c);
    if (!opt_in)
        return RF_BOOT_DROP_DEFAULT;
    n = get32(sram + 8);
    if (get32(sram) != RF_META_MAGIC || get32(sram + 4) != image_id || n == 0 ||
        n > RF_MAX_ENTRIES || get32(sram + 12) != rf_crc32(sram + 16, (size_t)n * 20u))
        return RF_BOOT_DROP_CORRUPT;
    /* full pass validation before any restore: fail closed on any bad record */
    for (i = 0, t = sram + 16; i < n; ++i, t += 20) {
        uint32_t inode = t[2] | (uint32_t)t[3] << 8, zone = get32(t + 4), nz = get32(t + 8);
        if ((t[0] != RF_KIND_BLOCK && t[0] != RF_KIND_EXEC) || t[1] != 0 ||
            inode >= RF_MAX_INODES || nz == 0 || zone >= RF_MAX_ZONES ||
            nz > RF_MAX_ZONES - zone ||
            rf_hw_check(get32(t + 16), nz * 2u, 1) != RF_OK ||
            get32(t + 16) + nz * 2u > RF_GUARD_BLOCKS + c->cfg.budget_blocks ||
            get32(t + 12) != c->inode_gen[inode])
            return RF_BOOT_DROP_CORRUPT;
    }
    for (i = 0, t = sram + 16; i < n; ++i, t += 20) {
        rf_entry_t *e = &c->ent[c->nent];
        memset(e, 0, sizeof *e);
        e->kind = t[0];
        e->inode = (uint16_t)(t[2] | t[3] << 8);
        e->zone = (uint16_t)get32(t + 4);
        e->nzones = (uint16_t)get32(t + 8);
        e->gen = get32(t + 12);
        e->base = get32(t + 16);
        e->nblk = (uint32_t)e->nzones * 2u;
        e->ver = e->kind == RF_KIND_BLOCK ? c->zone_ver[e->zone] : c->inode_ver[e->inode];
        e->valid = 1;
        if (e->kind == RF_KIND_BLOCK)
            c->zone_idx[e->zone] = (int32_t)c->nent;
        else
            c->exec_idx[e->inode] = (int32_t)c->nent;
        if (e->base + e->nblk > ring_end)
            ring_end = e->base + e->nblk;
        c->nent++;
    }
    c->ring = ring_end == RF_GUARD_BLOCKS + c->cfg.budget_blocks
                  ? RF_GUARD_BLOCKS : ring_end;
    return RF_BOOT_RESTORED;
}

/* ---- deterministic Wozix-like workloads ----
 * inode table zones 2..33, root dir 40, /bin dir 41..44, 30 dirs 45..74,
 * /etc/passwd 80, 40 binaries (inode 10..49, 8..46 KiB) contiguous from zone 100,
 * indirect zone 2000+inode for images > 7 zones, bulk file inode 200 at 3000 (2 MiB). */
static uint16_t bin_kib(int k)
{
    static const uint16_t fixed[5] = {30, 12, 14, 20, 8}; /* sh ls du find cat */
    return k < 5 ? fixed[k] : (uint16_t)(8 + (k * 13) % 39);
}

static uint16_t bin_zone(int k)
{
    uint16_t z = 100;
    int i;
    for (i = 0; i < k; ++i)
        z = (uint16_t)(z + bin_kib(i));
    return z;
}

typedef struct { rf_event_t *o; size_t n, cap; } wb_t;

static void put(wb_t *w, uint8_t op, uint8_t inter, uint16_t ino, uint16_t z, uint16_t nz)
{
    if (w->n < w->cap) {
        rf_event_t *e = &w->o[w->n];
        e->op = op; e->interactive = inter; e->inode = ino; e->zone = z; e->nzones = nz;
    }
    w->n++;
}

static void ex(wb_t *w, int k, uint8_t inter)
{
    put(w, EV_READ, 0, (uint16_t)(10 + k), (uint16_t)(2 + (10 + k) / 16), 1);
    put(w, EV_EXEC, inter, (uint16_t)(10 + k), bin_zone(k), bin_kib(k));
}

size_t rf_workload(int wl, rf_event_t *out, size_t cap)
{
    wb_t w = {out, 0, cap};
    int r, k, z;
    switch (wl) {
    case WL_SPAWN:
        for (r = 0; r < 20; ++r) {
            put(&w, EV_READ, 0, 1, 41, 1);
            ex(&w, 0, 1);
        }
        break;
    case WL_LS_BIN:
        for (r = 0; r < 10; ++r) {
            ex(&w, 1, 1);
            for (z = 41; z <= 44; ++z) put(&w, EV_READ, 0, 2, (uint16_t)z, 1);
            for (z = 2; z <= 4; ++z) put(&w, EV_READ, 0, 0, (uint16_t)z, 1);
        }
        break;
    case WL_LS_AL_ROOT:
        for (r = 0; r < 10; ++r) {
            ex(&w, 1, 1);
            put(&w, EV_READ, 0, 1, 40, 1);
            put(&w, EV_READ, 0, 0, 2, 1);
            put(&w, EV_READ, 0, 0, 3, 1);
            put(&w, EV_READ, 0, 5, 80, 1);
        }
        break;
    case WL_DU_BIN:
        for (r = 0; r < 5; ++r) {
            ex(&w, 2, 1);
            for (z = 41; z <= 44; ++z) put(&w, EV_READ, 0, 2, (uint16_t)z, 1);
            for (k = 0; k < 40; ++k) {
                put(&w, EV_READ, 0, 0, (uint16_t)(2 + (10 + k) / 16), 1);
                if (bin_kib(k) > 7)
                    put(&w, EV_READ, 0, (uint16_t)(10 + k), (uint16_t)(2000 + 10 + k), 1);
            }
        }
        break;
    case WL_FIND:
        for (r = 0; r < 5; ++r) {
            ex(&w, 3, 1);
            for (k = 0; k < 30; ++k) {
                put(&w, EV_READ, 0, (uint16_t)(60 + k), (uint16_t)(45 + k), 1);
                put(&w, EV_READ, 0, 0, (uint16_t)(2 + k), 1);
            }
        }
        break;
    case WL_CONCURRENT:
        for (r = 0; r < 4; ++r)
            for (z = 0; z < 2048; ++z) {
                put(&w, EV_READ, 0, 200, (uint16_t)(3000 + z), 1);
                if (z % 64 == 0) {
                    ex(&w, (z / 64) % 2 ? 4 : 0, 1);
                    put(&w, EV_READ, 0, 2, 41, 1);
                }
            }
        break;
    default:
        break;
    }
    return w.n;
}

void rf_run(const rf_cfg_t *cfg, int wl, rf_stats_t *out)
{
    static rf_event_t evs[16384];
    rf_cache_t *c = malloc(sizeof *c);
    size_t n, i;
    if (!c) {
        memset(out, 0, sizeof *out);
        return;
    }
    n = rf_workload(wl, evs, sizeof evs / sizeof evs[0]);
    rf_init(c, cfg);
    for (i = 0; i < n && i < sizeof evs / sizeof evs[0]; ++i)
        rf_event(c, &evs[i]);
    rf_finish(c);
    *out = c->st;
    free(c);
}

#ifndef RF_EVAL_NO_MAIN
static const uint32_t budgets[4] = {512u, 2048u, 8192u, RF_USABLE_BLOCKS};
static const char *const bname[4] = {"256 KiB", "1 MiB", "4 MiB", "7.99 MiB"};

int main(int argc, char **argv)
{
    int full = argc > 1 && strcmp(argv[1], "--full") == 0;
    int b, p, wl;
    printf("| budget | policy | workload | hits | misses | evictions | duplicate_copies | "
           "avoided_smartport_reads | saved_process_banks | fill_cycles | validation_cycles | "
           "net_cycles_saved | tail_p95 | tail_max | stale |\n");
    printf("|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|\n");
    for (b = 0; b < 4; ++b)
        for (p = 0; p < POL_COUNT; ++p) {
            rf_stats_t tot;
            long long tn = 0;
            memset(&tot, 0, sizeof tot);
            for (wl = 0; wl < WL_COUNT; ++wl) {
                rf_cfg_t cfg = {(rf_policy_t)p, budgets[b], RF_RW_ZONES_DEF, 0, 0};
                rf_cfg_t base = {POL_DISABLED, budgets[b], RF_RW_ZONES_DEF, 0, 0};
                rf_stats_t s, s0;
                long long net;
                rf_run(&cfg, wl, &s);
                rf_run(&base, wl, &s0);
                net = (long long)s0.total_cycles - (long long)s.total_cycles;
                tot.hits += s.hits; tot.misses += s.misses; tot.evictions += s.evictions;
                tot.duplicate_copies += s.duplicate_copies;
                tot.avoided_smartport_reads += s.avoided_smartport_reads;
                tot.saved_process_banks += s.saved_process_banks;
                tot.fill_cycles += s.fill_cycles; tot.validation_cycles += s.validation_cycles;
                tot.stale_reads += s.stale_reads;
                if (s.tail_max > tot.tail_max) tot.tail_max = s.tail_max;
                if (s.tail_p95 > tot.tail_p95) tot.tail_p95 = s.tail_p95;
                tn += net;
                if (full)
                    printf("| %s | %s | %s | %llu | %llu | %llu | %llu | %llu | %llu | %llu | %llu | %lld | %llu | %llu | %llu |\n",
                           bname[b], rf_pol_name[p], rf_wl_name[wl],
                           (unsigned long long)s.hits, (unsigned long long)s.misses,
                           (unsigned long long)s.evictions, (unsigned long long)s.duplicate_copies,
                           (unsigned long long)s.avoided_smartport_reads,
                           (unsigned long long)s.saved_process_banks,
                           (unsigned long long)s.fill_cycles, (unsigned long long)s.validation_cycles,
                           net, (unsigned long long)s.tail_p95, (unsigned long long)s.tail_max,
                           (unsigned long long)s.stale_reads);
            }
            printf("| %s | %s | ALL | %llu | %llu | %llu | %llu | %llu | %llu | %llu | %llu | %lld | %llu | %llu | %llu |\n",
                   bname[b], rf_pol_name[p], (unsigned long long)tot.hits,
                   (unsigned long long)tot.misses, (unsigned long long)tot.evictions,
                   (unsigned long long)tot.duplicate_copies,
                   (unsigned long long)tot.avoided_smartport_reads,
                   (unsigned long long)tot.saved_process_banks,
                   (unsigned long long)tot.fill_cycles, (unsigned long long)tot.validation_cycles,
                   tn, (unsigned long long)tot.tail_p95, (unsigned long long)tot.tail_max,
                   (unsigned long long)tot.stale_reads);
        }
    return 0;
}
#endif
