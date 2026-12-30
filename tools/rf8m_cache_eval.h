/* rf8m_cache_eval.h - GH #81 RamFactor C Slice 1 HOST cache-policy evaluator.
 *
 * HOST-only C99 model (0 kernel/guest bytes). Replays deterministic Wozix-like
 * Minix block / executable traces through the existing RamWorks zone cache plus
 * one of four RamFactor policies under an identical RamFactor block budget, and
 * models the authoritative-SD invalidation and boot-safety contract.
 */
#ifndef RF8M_CACHE_EVAL_H
#define RF8M_CACHE_EVAL_H

#include <stddef.h>
#include <stdint.h>

#define RF_TOTAL_BLOCKS   16384u            /* 8 MiB / 512 B; bit-23 aliases above */
#define RF_GUARD_BLOCKS   2u                /* first 1 KiB (blocks 0..1) reserved  */
#define RF_USABLE_BLOCKS  (RF_TOTAL_BLOCKS - RF_GUARD_BLOCKS)
#define RF_MAX_ENTRIES    8192u
#define RF_MAX_INODES     256u
#define RF_MAX_ZONES      8192u             /* 1 KiB Minix zones = 2 x 512 B blocks */
#define RF_RW_ZONES_DEF   64u               /* modeled RamWorks zone cache: 64 KiB  */
#define RF_RW_ZONES_MAX   1024u

/* Cycle model @1.023 MHz. SP/RF numbers are measured (A2-4049/A2-4058);
 * RW copy and validation costs are modeled constants (Trusted). */
#define CYC_SP_READ_512   32800u
#define CYC_RF_READ_512   6747u
#define CYC_RF_WRITE_512  6175u
#define CYC_RW_READ_512   1100u
#define CYC_VALIDATE      48u

typedef enum { POL_DISABLED = 0, POL_EXEC, POL_BLOCK, POL_COMBINED, POL_COUNT } rf_policy_t;

typedef enum {
    EV_READ = 0,   /* zone read for inode                         */
    EV_EXEC,       /* exec image: inode, zone..zone+nzones-1      */
    EV_WRITE,      /* zone write for inode (write-through to SD)  */
    EV_TRUNC,      /* truncate inode                              */
    EV_UNLINK,     /* unlink (+recreate reuses inode number)      */
    EV_RENAME,     /* rename/replace onto inode                   */
    EV_MEDIA,      /* mount / media change                        */
    EV_OSUPDATE    /* OS image update                             */
} rf_op_t;

typedef struct {
    uint8_t op;
    uint8_t interactive;
    uint16_t inode;
    uint16_t zone;
    uint16_t nzones;
} rf_event_t;

enum { RF_KIND_BLOCK = 1, RF_KIND_EXEC = 2 };

typedef struct {
    uint8_t valid, filling, kind;
    uint16_t inode, zone, nzones;
    uint32_t gen;   /* inode generation at fill (validated on every hit) */
    uint32_t ver;   /* truth version at fill (stale-read oracle only)    */
    uint32_t base;  /* RamFactor block address                           */
    uint32_t nblk;
} rf_entry_t;

typedef struct {
    uint64_t hits, misses, evictions, duplicate_copies, avoided_smartport_reads;
    uint64_t saved_process_banks, fill_cycles, validation_cycles, total_cycles;
    uint64_t rw_hits, sp_reads, stale_reads, hw_rejects, invalidations;
    uint64_t tail_p95, tail_max, interactive_ops;
} rf_stats_t;

typedef struct {
    rf_policy_t policy;
    uint32_t budget_blocks;      /* RamFactor blocks usable by this policy */
    uint32_t rw_zones;           /* RamWorks zone capacity                 */
    int no_invalidate;           /* negative control: disable eager invalidation */
    int no_validate;             /* negative control: disable gen check on hit   */
} rf_cfg_t;

typedef struct {
    rf_cfg_t cfg;
    rf_entry_t ent[RF_MAX_ENTRIES];
    uint32_t nent;
    int32_t zone_idx[RF_MAX_ZONES];
    int32_t exec_idx[RF_MAX_INODES];
    uint32_t ring;                         /* next ring allocation block */
    uint32_t inode_gen[RF_MAX_INODES];     /* SD-authoritative generation */
    uint32_t inode_ver[RF_MAX_INODES];
    uint32_t zone_ver[RF_MAX_ZONES];
    uint16_t rw_zone[RF_RW_ZONES_MAX];
    uint32_t rw_age[RF_RW_ZONES_MAX];
    uint32_t rw_n, rw_tick;
    rf_stats_t st;
    uint64_t lat[4096];
    uint32_t nlat;
} rf_cache_t;

/* hardware address contract */
#define RF_OK        0
#define RF_E_RANGE  -1   /* block >= 16384 (bit-23 $800000 alias)  */
#define RF_E_GUARD  -2   /* write into blocks 0..1                 */
int rf_hw_check(uint32_t block, uint32_t nblk, int write);

void rf_init(rf_cache_t *c, const rf_cfg_t *cfg);
void rf_event(rf_cache_t *c, const rf_event_t *ev);
void rf_finish(rf_cache_t *c);   /* duplicate count + tail stats */
int  rf_lookup_block(rf_cache_t *c, uint16_t inode, uint16_t zone); /* 1 = served */
int  rf_begin_fill(rf_cache_t *c, uint8_t kind, uint16_t inode, uint16_t zone, uint16_t nz);
void rf_commit_fill(rf_cache_t *c, int idx);
void rf_drop_all(rf_cache_t *c);
uint32_t rf_valid_entries(const rf_cache_t *c);

/* boot-safety metadata (battery SRAM model) */
#define RF_META_MAGIC 0x31434652u /* "RFC1" */
#define RF_META_BYTES (16u + RF_MAX_ENTRIES * 20u)
enum { RF_BOOT_DROP_DEFAULT = 1, RF_BOOT_DROP_CORRUPT = 2, RF_BOOT_RESTORED = 3 };
uint32_t rf_crc32(const uint8_t *p, size_t n);
size_t rf_persist(const rf_cache_t *c, uint8_t *sram, uint32_t image_id);
int rf_boot(rf_cache_t *c, const uint8_t *sram, uint32_t image_id, int opt_in);

/* workloads */
enum { WL_SPAWN = 0, WL_LS_BIN, WL_LS_AL_ROOT, WL_DU_BIN, WL_FIND, WL_CONCURRENT, WL_COUNT };
extern const char *const rf_wl_name[WL_COUNT];
extern const char *const rf_pol_name[POL_COUNT];
size_t rf_workload(int wl, rf_event_t *out, size_t cap);
void rf_run(const rf_cfg_t *cfg, int wl, rf_stats_t *out);

#endif
