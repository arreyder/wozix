/* pdos.c -- ProDOS 8 MLI calls on Minix v2 (A2-879). See pdos.h.
 *
 * Runs in the VFS RamWorks bank, or on the host under test: Main memory is
 * reached only through pd_cin/pd_cout. Size matters here (the bank also holds
 * the Minix library): one global state, helpers kept out of line.
 */
#include <stddef.h>
#include "pdos.h"
#include "kbind.h"       /* where the kernel keeps what whoami() reads */

/* ProDOS error codes, and the maux-private ones (osmaperrno) at $EC-$EF */
#define E_CALL      0x01
#define E_PCOUNT    0x04
#define E_IO        0x27
#define E_NODEV     0x28
#define E_PATH      0x40
#define E_TOOMANY   0x42
#define E_REFNUM    0x43
#define E_NOTFOUND  0x46
#define E_DUPLICATE 0x47
#define E_FULL      0x48
#define E_EOF       0x4C
#define E_ACCESS    0x4E
#define E_NOTMINIX  0x52
#define E_PARAM     0x53
#define E_NOTDIR    0xEC
#define E_ISDIR     0xED
#define E_NOTEMPTY  0xEE
#define E_ROFS      0xEF
#define E_DIRTY     0xDD        /* PD_MOUNT: mounted, but not clean */
#define E_BUSY      0x50        /* a mount in use (A2-1391, osmaperrno -> EBUSY) */

/* Direct POSIX errno values returned by the native opcodes (A2-3860). */
#define N_EPERM     1
#define N_ENOENT    2
#define N_EIO       5
#define N_EBADF     9
#define N_EACCES    13
#define N_EBUSY     16
#define N_EEXIST    17
#define N_ENODEV    19
#define N_ENOTDIR   20
#define N_EISDIR    21
#define N_EINVAL    22
#define N_EMFILE    24
#define N_ENOSPC    28
#define N_EROFS     30
#define N_ENOSYS    38
#define N_ENOTEMPTY 39

/* A2-1391: where the SmartPort upcall (Main vfsp1_asm.s:up_args) reads the
 * unit. The VFS bank sets it before every (re)mount. Pinned by
 * scripts/check-direct-mount.py against build/direct/obj/direct.map. */
#define SP_VFS_UNIT 0x12FC

#define PD_F_DIR     0x01
#define PD_F_WRITTEN 0x02
#define PD_F_EXEC    0x04       /* opened by the loader: read without r */

/* A2-1920: a Minix v2 name can reach 30 characters, but the standard ProDOS
 * entry has room for 15.  The synthesized entries are therefore always the
 * wide shape: the standard 39 bytes plus a 17-byte continuation (e[39] =
 * the full length 16..30, e[40..54] = characters 16..30, e[55] reserved).
 * The header publishes the geometry (entry length $23, entries per block
 * $24), so a reader that only knows the standard 15 characters still walks
 * every block correctly and just sees a shorter name. */
#define DIR_ENTRY 56            /* one wide ProDOS directory entry */
#define DIR_PER   9             /* entries in a 512-byte block */
#define NAME15    15
#define EXT_LEN   39            /* e[39]: full name length 16..30 */
#define EXT_NAME  40            /* e[40..54]: characters 16..30 */
#define NOINLINE  __attribute__((noinline))
/* A2-1029/A2-3646: zero-page promotion (proof-first, a2zp-advisor). Only
 * per-call transient scalars written before read are promoted, into the
 * $A0-$CF Bank-59 ZP region of b59.ld (outside the SmartPort $60-$9F
 * clobber zone and below kernel high ZP $D0-$FF); persistent or escaping
 * state stays in RAM. Clang-only so the host test build is unchanged. */
#if defined(__clang__)
#define PD_ZP __attribute__((section(".zp.bss")))
#else
#define PD_ZP
#endif
#define STAGE     512

pd_t pd;

/* Path operations do not use the directory block or I/O staging buffer.
 * path_arg may parse a second path while the first remains live.
 *
 * A2-3648/A2-3660 alias contract (os/maux/direct/vfs/0022-*.patch): on
 * __mos__, minix_rw.c aliases its 130 B rw_ppath onto pd_scratch + 324
 * (scratch.path bytes 324..453, above path1/path2 and inside the 512 B
 * scratch union) and its 31 B rw_pname/rw_oldname pair onto
 * pd_resolved_ram[0..61] (the first two resolved[] slots). The Minix
 * writer fills those buffers on entry before its error checks
 * (ENOENT/EEXIST/ENOTEMPTY/EISDIR), so resolved[] is dead for the entire
 * path-mutator call: every path-mutator handler drops it with
 * drop_paths() on entry and again through commit_path() after the VFS
 * call, including every error return. The patch's _Static_asserts and
 * the b59.ld ASSERTs plus the build's llvm-nm check enforce the bounds
 * and layout. */
static union {
    uint8_t block[STAGE];
    struct {
        uint8_t input[PD_PATH_MAX];
        char first[2 * PD_PATH_MAX + 2];
        char second[2 * PD_PATH_MAX + 2];
    } path;
} scratch;
#define stage scratch.block
#define path1 scratch.path.first
#define path2 scratch.path.second
/* A2-3680: guard the real pdos.c objects behind the patch-0022 aliases, not
 * only the extern array sizes declared there.  PD_ALIAS_PATH_MAX mirrors
 * minix_rw.c's direct-vfs RW_PATH_MAX (0012); patch 0022 asserts that
 * actual constant against the 512 B extern. */
#define PD_ALIAS_PATH_MAX 130
_Static_assert(sizeof(scratch) >= 324 + PD_ALIAS_PATH_MAX,
               "scratch smaller than path buffers plus aliased rw_ppath");
_Static_assert(sizeof scratch.path <= 324,
               "scratch.path end overlaps the rw_ppath alias at byte 324");
/* A2-1073 wave 2: more pdos scalars into the b59 ZP region. The bank's ZP
 * is not zeroed at load, so only state written before it is read moves:
 * drop_lookup() (run by the boot PD_MOUNT) zeroes rc_next/ref_ino,
 * find()/pd_who() write before their readers, and the read-before-write
 * cases (mx_lookup_dirty self-heals; mx_uid only costs a drop_paths) are
 * benign. Buffers whose address reaches the b59_copy_in/out hooks (arg,
 * caller, mx_gid) stay in RAM: those hooks require $0200 <= p <= $C000. */
static uint8_t arg[18];         /* the parameter list (copy target: stays RAM) */
#ifndef A2_TMPFS
static
#endif
PD_ZP uint16_t parms;    /* its Main address (set in pd_call) */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static NOINLINE void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static NOINLINE void wr24(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
}

static uint32_t rd24(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

#ifdef __mos__
/* A2-3697: mx_zero clears in 8-byte groups with interrupt gaps and
 * already exists in b59asm.s; the C byte loop straddled $3F/$40 after
 * do_getdents moved .text (an extra page-cross cycle per byte) and cost
 * ~4x the cycles. */
extern void mx_zero(uint8_t *p, unsigned from, unsigned to);
#define clear(p, n) mx_zero((p), 0u, (n))
#else
static NOINLINE void clear(uint8_t *p, unsigned n)
{
    while (n--)
        *p++ = 0;
}
#endif

/* write n bytes of the parameter list at off (pd_call has read it into arg) */
static NOINLINE uint8_t reply(uint8_t off, const void *src, uint8_t n)
{
    return pd_cout((uint16_t)(parms + off), src, n) ? E_PARAM : 0;
}

static NOINLINE uint8_t errmap(int e)
{
    switch (e) {
    case MX_OK:        return 0;
    case MX_ENOENT:    return E_NOTFOUND;
    case MX_EEXIST:    return E_DUPLICATE;
    case MX_ENOSPC:    return E_FULL;
    case MX_ENOTDIR:   return E_NOTDIR;
    case MX_EISDIR:    return E_ISDIR;
    case MX_ENOTEMPTY: return E_NOTEMPTY;
    case MX_EROFS:     return E_ROFS;
    case MX_EINVAL:    return E_PARAM;
    case MX_EPERM:
    case MX_EACCES:    return E_ACCESS;
    default:           return E_IO;
    }
}

/* Legacy ProDOS/VFS codes to the direct POSIX errno space (A2-3860). */
static NOINLINE uint8_t native_err(uint8_t e)
{
    switch (e) {
    case 0:           return 0;
    case E_CALL:      return N_ENOSYS;
    case E_PCOUNT:    return N_EINVAL;
    case E_IO:        return N_EIO;
    case E_NODEV:     return N_ENODEV;
    case E_PATH:      return N_ENOENT;
    case E_TOOMANY:   return N_EMFILE;
    case E_REFNUM:    return N_EBADF;
    case E_NOTFOUND:  return N_ENOENT;
    case E_DUPLICATE: return N_EEXIST;
    case E_FULL:      return N_ENOSPC;
    case E_EOF:       return N_EIO;
    case E_ACCESS:    return N_EACCES;
    case E_NOTMINIX:  return N_EINVAL;
    case E_PARAM:     return N_EINVAL;
    case E_NOTDIR:    return N_ENOTDIR;
    case E_ISDIR:     return N_EISDIR;
    case E_NOTEMPTY:  return N_ENOTEMPTY;
    case E_ROFS:      return N_EROFS;
    case E_BUSY:      return N_EBUSY;
    default:          return N_EIO;
    }
}

/* Native opcodes return legacy codes except PD_STAT, whose wire errors are
 * the direct POSIX errno space. do_stat and do_getdents both hand back
 * legacy codes; this single out-of-line hook maps only PD_STAT. */
static NOINLINE uint8_t native_result(uint8_t cmd, uint8_t e)
{
    return cmd == PD_STAT ? native_err(e) : e;
}

/* -- times: Unix seconds -> ProDOS date and time words ------------------- */

#ifdef __mos__
/* A2-2961: the compiler's 16-bit date loops and save frame cost 653 B;
 * b59asm.s has the same conversion in 65C02 assembly (tested on mos-sim
 * against this C reference by test-b59-asm.sh). A2-3624: b59asm.s also
 * provides the compact 32-bit / 60 and / 86400 divisions used by that
 * conversion and by secs_up, replacing the 351 B __udivsi3 helper. */
extern void pd_to_prodos(uint32_t t, uint8_t *out);
extern uint32_t pd_div60(uint32_t t);
#define to_prodos pd_to_prodos
#else
/* No clock set: zero stays zero. Guest writes carry no time, so only this
 * direction is needed (SET_FILE_INFO and CREATE leave mtime alone). */
static const uint16_t before_month[12] = {
    0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334
};

static NOINLINE void to_prodos(uint32_t t, uint8_t *out)
{
    uint16_t days, mins, year = 1970, len, before;
    uint8_t month = 11, leap;
    uint32_t m;

    clear(out, 4);
    if (!t)
        return;
    m = t / 60;
    days = (uint16_t)(m / 1440);
    mins = (uint16_t)((uint16_t)m - days * 1440);
    for (;;) {
        leap = (year & 3) == 0;
        len = (uint16_t)(365 + leap);
        if (days < len)
            break;
        days -= len;
        year++;
    }
    for (;;) {
        before = before_month[month];
        if (month > 1)
            before += leap;
        if (days >= before)
            break;
        month--;
    }
    year -= 1900;                       /* uint32 seconds end at 2106 */
    if (year >= 200)
        year -= 200;
    else if (year >= 100)
        year -= 100;
    wr16(out, (uint16_t)(year << 9 | (month + 1) << 5 | (days - before + 1)));
    for (days = 0; mins >= 60; days++)
        mins -= 60;
    out[2] = (uint8_t)mins;
    out[3] = (uint8_t)days;
}
#endif

/* -- the clock (A2-902) ---------------------------------------------------
 * The kernel counts 60 Hz ticks from boot; PD_SETTIME says what the second
 * is, and from then mx_now (the library's clock) is that plus the ticks.
 * ProDOS refreshes its Global Page date and time only at GET_TIME, CLOSE and
 * FLUSH; so does this, which is where SYS_CLOCK (date) reads them. */

static uint32_t clk_base;       /* Unix seconds at tick 0; top byte 0 = not set */

static NOINLINE uint32_t secs_up(void)
{
    uint32_t t;

    pd_cin(&t, KB_TICKS, 4);
#ifdef __mos__
    return pd_div60(t);
#else
    return t / 60;
#endif
}

static NOINLINE void clock_now(void)
{
    mx_now = ((uint8_t *)&clk_base)[3] ? clk_base + secs_up() : 0;
}

/* Caller constraint (A2-3624/A2-3646): gpage runs only at the top of
 * pd_call, before any parameter list is copied into arg; GET_TIME (0x82)
 * returns immediately after it and CLOSE/FLUSH reach it before pd_cin(arg).
 * No caller therefore has a live parameter list in arg while gpage reuses
 * arg as its 4-byte Global Page date/time buffer (the separate gp[] is gone). */
static NOINLINE void gpage(void)
{
    to_prodos(mx_now, arg);
    pd_cout(0xBF90, arg, 4);
}

/* -- paths --------------------------------------------------------------- */

/* The Pascal string whose address is at arg[off], as an absolute Minix path
 * in out (at least 2 * PD_PATH_MAX + 2). */
static NOINLINE uint8_t path_arg(uint8_t off, char *out)
{
    uint16_t a = rd16(arg + off);
    uint8_t len, i, n = 0;

    if (pd_cin(&len, a, 1))
        return E_PARAM;
    if (!len || len > PD_PATH_MAX)
        return E_PATH;
    if (pd_cin(scratch.path.input, (uint16_t)(a + 1), len))
        return E_PARAM;
    if ((scratch.path.input[0] & 0x7F) != '/')
        for (i = 0; pd.prefix[i]; i++)
            out[n++] = pd.prefix[i];
    for (i = 0; i < len; i++) {
        char c = (char)(scratch.path.input[i] & 0x7F);

        if (!c)
            return E_PATH;
        if (c == '/' && n && out[n - 1] == '/')
            continue;
        out[n++] = c;
    }
    while (n > 1 && out[n - 1] == '/')
        n--;
    out[n] = 0;
    return 0;
}

#ifdef __mos__
/* A2-2961: find() walks the parent directory from a cached zone; the scan
 * body is 65C02 assembly in b59asm.s (Bank 59 has no room for the C
 * version) and the host build below has the C twin. */
mx_inode_t node;
PD_ZP uint16_t ino;      /* what find() found (A2-1073: set before read) */
PD_ZP uint16_t lk_ino;   /* parent inode the hint belongs to */
PD_ZP uint16_t lk_blk;   /* directory 1 KiB block to start at */
extern uint8_t lookup_child(char *path);
#else
static PD_ZP uint16_t ino;      /* what find() found (A2-1073: set before read) */
static mx_inode_t node;
static PD_ZP uint16_t lk_ino;
static PD_ZP uint16_t lk_blk;
#endif

/* Short resolved paths share the caller's search permissions. Replacement is
 * round robin so hits do not need to update an age or a generation.
 * A2-1568: RC_NEG in ino latches a missing path (negative cache) with the
 * same 28-char path limit; drop_paths() clears it with the positives, so
 * every mutating VFS call still flushes it.
 * A2-3648/A2-3660: on __mos__, minix_rw.c aliases rw_pname/rw_oldname over
 * this array's first 62 bytes (see the scratch alias contract above). Its
 * path mutators overwrite that area before checking errors, so every
 * path-mutator handler drops resolved[] on entry and after the call
 * through commit_path(); never let those aliased bytes stay live here. */
#define RC_LEN 27   /* A2-1820: 28 -> 27 (4 B of BSS) for the tmpfs cd
                     * copy-back in tmpfs_route: Bank 59 keeps its 16 B
                     * below the fixed page.  A 26-character path is no
                     * longer cached; the cache is a speed-up only, and an
                     * uncached path goes to mx_lookup as before. */
#define RC_SLOTS 4
#define RC_NEG 0xFFFF
struct resolved_path {
    uint16_t ino;
    char path[RC_LEN];
};
static struct resolved_path resolved[RC_SLOTS];
_Static_assert(sizeof(resolved) >= 2 * (MX_NAME_MAX + 1),
               "resolved[] smaller than aliased rw_pname/rw_oldname");
/* A2-3624: array index scaling (29-byte target struct * slot; host pads
 * it to 30) called __mulhi3; a 4-byte offset table replaces that 16x16
 * multiply helper (also used by pddate). sizeof keeps both layouts right. */
static const uint8_t rc_off[RC_SLOTS] = {
    0, sizeof(struct resolved_path),
    2 * sizeof(struct resolved_path), 3 * sizeof(struct resolved_path)
};
_Static_assert(RC_SLOTS == 4, "rc_off must have one entry per RC_SLOTS");
static PD_ZP uint8_t rc_next;   /* A2-1073: zeroed by drop_paths at PD_MOUNT */

/* The last inode read through an open descriptor. Keep it resident in node
 * while ref_ino matches; every other writer of node clears ref_ino
 * (A2-3649, sharing node saves the 64 B ref_inode BSS copy).
 * A2-3680 writer audit: lookup_child() (C twin and b59asm.s) writes node via
 * mx_lookup/mx_read_inode and is called only by find() after ref_ino=0;
 * find() clears ref_ino before its cache-hit mx_read_inode and before
 * lookup_child/mx_lookup; do_statfs() clears ref_ino before mx_lookup;
 * ref_node() reloads node on file->ino != ref_ino and clears ref_ino on a
 * read failure.  No caller holds node across ref_node(); dir_inode() writes
 * the separate child struct, and do_get_info() restores the temporary high
 * byte of node.size before returning. */
static PD_ZP uint16_t ref_ino;  /* A2-1073: zeroed by drop_lookup before first scan */

/* The directory scan can resume at the next synthetic ProDOS block (A2-888,
 * restored by A2-1977: without it every block rescanned from the start and
 * `ls /bin` paid a quadratic walk). */
static PD_ZP struct {
    uint16_t ino, k;
    uint32_t pos;
} dircur;                       /* A2-1073: dircur.ino zeroed at PD_MOUNT; k/pos guarded */

static NOINLINE void drop_paths(void)
{
    uint8_t i;

    for (i = 0; i < RC_SLOTS; i++)
        resolved[i].ino = 0;
    rc_next = 0;
    lk_ino = 0;
}

NOINLINE void drop_lookup(void)
{
    drop_paths();
    ref_ino = 0;
    dircur.ino = 0;
    mx_lookup_dirty = 0;
}


/* -- the mount table (A2-1391, mount_core.h) -----------------------------
 *
 * pd.fs holds exactly one mounted volume at a time. mnt_use() remounts the
 * requested table entry (flushing the previous one first) and publishes the
 * unit for the SmartPort upcall; every path lookup and every fd operation
 * goes through it, so /mnt and /home route to their own volumes. The boot
 * PD_MOUNT fills slot 0 (the root) from the unit the glue already staged. */

static inline uint8_t unit_at(void)
{
    uint8_t u = 0;
    pd_cin(&u, SP_VFS_UNIT, 1);
    return u;
}

/* A2-1402: the mount helpers are 65C02 assembly in b59asm.s when the
 * target compiler is in use (the third zone-cache slot pays for them);
 * the host builds keep the C twins below. The field offsets the assembly
 * hard-codes are asserted on the target side so the struct cannot drift. */
#ifdef __mos__
extern uint8_t mnt_attach(void);
extern uint8_t mnt_use(uint8_t idx);
extern uint8_t path_enter(char *p);
typedef char b59mnt_assert1[(offsetof(pd_t, cur) == 0) ? 1 : -1];
typedef char b59mnt_assert2[(offsetof(pd_t, mnt) == 1) ? 1 : -1];
typedef char b59mnt_assert3[(offsetof(pd_t, fs) == 6) ? 1 : -1];
typedef char b59mnt_assert4[(offsetof(pd_t, fs.s_ninodes) == 12) ? 1 : -1];
typedef char b59mnt_assert5[(offsetof(pd_t, fs.s_imap_blocks) == 14) ? 1 : -1];
typedef char b59mnt_assert6[(offsetof(pd_t, fs.s_zmap_blocks) == 16) ? 1 : -1];
typedef char b59mnt_assert7[(offsetof(pd_t, fs.s_firstdatazone) == 18) ? 1 : -1];
typedef char b59mnt_assert8[(offsetof(pd_t, fs.s_magic) == 22) ? 1 : -1];
typedef char b59mnt_assert9[(offsetof(pd_t, fs.s_state) == 24) ? 1 : -1];
typedef char b59mnt_assert10[(offsetof(pd_t, fs.s_zones) == 26) ? 1 : -1];
typedef char b59mnt_assert11[(offsetof(pd_t, fs.inode_tab_zone) == 34) ? 1 : -1];
typedef char b59mnt_assert12[(offsetof(pd_t, fs.imap_bits) == 38) ? 1 : -1];
typedef char b59mnt_assert13[(offsetof(pd_t, fs.zmap_bits) == 42) ? 1 : -1];
typedef char b59mnt_assert14[(offsetof(pd_t, fs.cache) == 46) ? 1 : -1];
#endif

/* A2-1391: the mount paths use this lean attach instead of mx_mount_rw.
 * Every mounted unit was already a bootable Minix volume, the transport is
 * fixed, and the bank cannot carry mx_mount_rw's full validation (1,062 B):
 * this re-reads the superblock, keeps the cheap safety checks and rebuilds
 * the bitmap/inode-table geometry. The caller has flushed the old volume
 * and set SP_VFS_UNIT first; the zone cache is empty for the new one.
 * A2-1402: the target build uses the assembly twin in b59asm.s. */
#ifndef __mos__
static NOINLINE uint8_t mnt_attach(void)
{
    const uint8_t *sb;

    pd.fs.cache[0].valid = 0;
    pd.fs.cache[1].valid = 0;
#if MX_CACHE_SLOTS > 2
    pd.fs.cache[2].valid = 0;
#endif
    sb = mx_cache_get(&pd.fs, 1);       /* zone 1: the superblock */
    if (!sb)
        return E_IO;
    pd.fs.s_ninodes       = rd16(sb + 0);
    pd.fs.s_imap_blocks   = rd16(sb + 4);
    pd.fs.s_zmap_blocks   = rd16(sb + 6);
    pd.fs.s_firstdatazone = rd16(sb + 8);
    pd.fs.s_magic         = rd16(sb + 16);
    pd.fs.s_state         = rd16(sb + 18);
    pd.fs.s_zones = (uint32_t)rd16(sb + 20) | ((uint32_t)rd16(sb + 22) << 16);
    if (pd.fs.s_magic != MX_MAGIC)
        return E_IO;
    pd.fs.imap_bits = (uint32_t)pd.fs.s_imap_blocks * (MX_ZONE_SIZE * 8u);
    pd.fs.zmap_bits = (uint32_t)pd.fs.s_zmap_blocks * (MX_ZONE_SIZE * 8u);
    pd.fs.inode_tab_zone = (uint32_t)2 + pd.fs.s_imap_blocks + pd.fs.s_zmap_blocks;
    return 0;
}

static NOINLINE uint8_t mnt_use(uint8_t idx)
{
    uint8_t u;
    int r;

    u = pd.mnt[idx];
    if (pd.cur == idx)
        return 0;
    if (mx_flush(&pd.fs) != MX_OK)
        return E_IO;
    (void)pd_cout(SP_VFS_UNIT, &u, 1);
    r = mnt_attach();
    if (r) {
        pd.cur = 0xFF;
        return r;
    }
    pd.cur = idx;
    drop_lookup();
    return 0;
}

/* Route an absolute path to its mount and make it fs-relative in place. */
static NOINLINE uint8_t path_enter(char *p)
{
    unsigned skip, i;
    int idx = mxm_find(p, &skip);
    uint8_t e;

    if (idx < 0)
        return E_NOTFOUND;
    if (idx && !pd.mnt[idx]) {
        idx = 0;                    /* no volume at the point: the root */
        skip = 0;
    }
    e = mnt_use((uint8_t)idx);
    if (e)
        return e;
    if (skip) {
        for (i = 0; (p[i] = p[i + skip]) != 0; i++)
            ;
        if (!i) {
            p[0] = '/';
            p[1] = 0;
        }
    }
    return 0;
}
#endif /* !__mos__ */


#ifndef __mos__
/* A2-2961 host twin of b59asm.s lookup_child(): resolve the last path
 * component through its parent and resume the parent's directory walk at
 * the cached 1 KiB block.  Every VFS mutation drops lk_ino via drop_paths,
 * and pd_who drops it when the caller pid changes (A2-3552). */
static NOINLINE uint8_t lookup_child(char *path)
{
    char *slash = 0, *p;
    const char *leaf;
    uint8_t nlen = 0;

    for (p = path; *p; p++) {
        if (*p == '/')
            slash = p;
    }
    if (!slash)
        return E_CALL;
    leaf = slash + 1;
    while (leaf[nlen])
        nlen++;
    if (!nlen || nlen > MX_NAME_MAX)
        return E_CALL;
    *slash = 0;
    const char *parent = slash == path ? "/" : path;
    int e = mx_lookup(&pd.fs, parent, &ino, &node);
    *slash = '/';
    if (e != MX_OK)
        return E_CALL;
    if (!mx_is_dir(&node) || mx_perm(&node, 1))
        return E_CALL;
    if (lk_ino != ino) {
        lk_ino = ino;
        lk_blk = 0;
    }
    for (;;) {
        uint32_t base = (uint32_t)lk_blk * MX_ZONE_SIZE, z;
        if (base > node.size || node.size - base < MX_DIRENT_SIZE)
            goto miss;
        uint32_t left = node.size - base;
        unsigned end = left > MX_ZONE_SIZE ? MX_ZONE_SIZE : (unsigned)left;
        const uint8_t *zone;
        unsigned off;

        end &= ~(MX_DIRENT_SIZE - 1u);
        if (mx_zone_at(&pd.fs, &node, lk_blk, &z) != MX_OK)
            goto miss;
        if (!z)
            goto next;
        zone = mx_cache_get(&pd.fs, z);
        if (!zone)
            goto miss;
        mx_irq_gap();
        for (off = 0; off < end; off += MX_DIRENT_SIZE) {
            const uint8_t *ent = zone + off;
            unsigned i;

            if (!(ent[0] | ent[1]))
                continue;
            for (i = 0; i < nlen && ent[2 + i] == (uint8_t)leaf[i]; i++)
                ;
            if (i < nlen)
                continue;
            if (nlen < MX_NAME_MAX && ent[2 + nlen])
                continue;
            ino = rd16(ent);
            if (mx_read_inode(&pd.fs, ino, &node) != MX_OK)
                goto miss;
            return 0;
        }
next:
        if (++lk_blk == 0)
            goto miss;
    }
miss:
    lk_ino = 0;
    return E_CALL;
}
#endif

/* The path at arg[off] into path1, looked up into ino/node. */
static NOINLINE uint8_t find(uint8_t off)
{
    uint8_t e = path_arg(off, path1), n;
    struct resolved_path *entry;

    if (e)
        return e;
    e = path_enter(path1);
    if (e)
        return e;
    for (entry = resolved; entry < resolved + RC_SLOTS; entry++) {
        if (!entry->ino)
            continue;
        for (n = 0; entry->path[n] == path1[n]; n++) {
            if (!path1[n]) {
                ino = entry->ino;
                if (ino == RC_NEG)
                    return E_NOTFOUND;
                if (ino == ref_ino)
                    return 0;
                ref_ino = 0;
                return errmap(mx_read_inode(&pd.fs, ino, &node));
            }
        }
    }
    ref_ino = 0;              /* lookup_child/mx_lookup overwrite node */
    e = lookup_child(path1);
    if (e == E_CALL)
        e = errmap(mx_lookup(&pd.fs, path1, &ino, &node));
    if (e == E_NOTFOUND)
        ino = RC_NEG;
    else if (e)
        return e;
    for (n = 0; n < RC_LEN && path1[n]; n++)
        ;
    if (n < RC_LEN) {
        entry = (struct resolved_path *)((char *)resolved + rc_off[rc_next]);
        mx_copy(entry->path, path1, n + 1);
        entry->ino = ino;
        rc_next = (rc_next + 1) % RC_SLOTS;
    }
    return e;
}

static uint8_t is_root(const char *path) { return path[0] == '/' && !path[1]; }

/* Whether the caller may do `want` to the file in node: 0, or E_ACCESS.
 * want 1 search or run, 2 write (a file with no write bit at all stays
 * write-protected, root too, as under ProDOS), 4 read, 8 own it (root does),
 * 16 read or write (a ProDOS open: it is for both, and each read and write
 * asks again), 0 nothing asked. */
static NOINLINE uint8_t allowed(const mx_inode_t *in, uint8_t want)
{
    if (want == 8)
        return mx_uid && in->uid != mx_uid ? E_ACCESS : 0;
    if (want == 16)
        return mx_perm(in, 4) && mx_perm(in, 2) ? E_ACCESS : 0;
    if (want == 2 && !(in->mode & 0222))
        return E_ACCESS;
    return want && mx_perm(in, want) ? E_ACCESS : 0;
}

/* find(), then what the caller wants of it */
static NOINLINE uint8_t named(uint8_t off, uint8_t want)
{
    uint8_t e = find(off);

    return e ? e : allowed(&node, want);
}

/* -- who is asking (A2-893) ---------------------------------------------- */

/* The glue sends the caller's pid, uid and gid with every request (from the
 * kernel's tables, procspawn2.s). A path remembered for someone else was
 * walked with their search permission: forget it. */
static uint8_t caller;                  /* its pid (RAM: pd_cout copies from it) */

void pd_who(uint8_t pid, uint16_t uid, uint8_t gid)
{
    if (uid != mx_uid || gid != mx_gid)
        drop_paths();
    /* A2-3552: the parent-directory cursor is per process.  A fresh caller
     * must scan from block 0 instead of paying a stale tail scan before the
     * mx_lookup fallback (one-off spawns and cat regressed otherwise). */
    if (pid != caller)
        lk_ino = 0;
    caller = pid;
    mx_uid = uid;
    mx_gid = gid;
}

/* -- ProDOS attributes of an inode --------------------------------------- */

static uint8_t access_of(uint16_t mode)
{
    return mode & 0200 ? 0xE3 : 0x21;
}

static NOINLINE uint8_t type_of(uint16_t mode)
{
    if ((mode & MX_IFMT) == MX_IFDIR)
        return 0x0F;
    return mode & 0111 ? 0x06 : 0x04;
}

static uint32_t blocks_of(uint32_t size)
{
    return size ? (size + 511) >> 9 : 1;
}

static NOINLINE uint8_t storage_of(uint16_t mode, uint32_t size)
{
    if ((mode & MX_IFMT) == MX_IFDIR)
        return 0x0D;
    return size <= 512 ? 1 : size <= 131072ul ? 2 : 3;
}

/* -- directories --------------------------------------------------------- */

static uint8_t is_dot(const mx_dirent_t *d)
{
    return d->name[0] == '.' &&
           (!d->name[1] || (d->name[1] == '.' && !d->name[2]));
}

static NOINLINE uint16_t count_files(const mx_inode_t *dir)
{
    uint32_t pos = 0;
    mx_dirent_t d;
    uint16_t n = 0;

    while (mx_readdir(&pd.fs, dir, &pos, &d) == 1)
        n += !is_dot(&d);
    return n;
}

static NOINLINE uint16_t dir_blocks(uint16_t nfiles)
{
    uint16_t blocks = 1;                /* the header */

    /* A2-2961: a subtraction loop instead of / 9, which pulled 185 B of
     * __udivhi3 into Bank 59 that the directory hint needs.  The nop keeps
     * LLVM's loop-idiom pass from folding it straight back into a divide. */
    while (nfiles >= DIR_PER) {
        nfiles -= DIR_PER;
        blocks++;
        __asm__ volatile("nop");
    }
    return blocks;
}

/* Copy up to 30 characters into the wide entry: the standard 15 at e[1..15]
 * and the continuation at e[40..54] with its length in e[39] (A2-1920).
 * The Minix core hands over at most MX_NAME_MAX characters, so the loops
 * stop at the NUL. */
static void put_name(uint8_t *e, uint8_t stype, const char *name)
{
    uint8_t n = 0;
    uint8_t *p = e + 1;

    while (name[n] && n < NAME15) {
        *p++ = (uint8_t)name[n];
        n++;
    }
    e[0] = (uint8_t)(stype << 4 | n);
    if (name[n]) {
        p = e + EXT_NAME;
        while (name[n]) {
            *p++ = (uint8_t)name[n];
            n++;
        }
        e[EXT_LEN] = n;
    }
}

/* A2-2031: read the inode fields a directory entry needs straight from the
 * cached inode zone: one zone lookup, then only mode/gid/size/mtime. */
/* A2-3649/A2-3697: child metadata is kept in 16 B instead of reusing node
 * (which holds the open directory inode across make_dirblk/dir_inode) or the
 * former 64 B ref_inode copy. A2-3697 appends uid/nlinks for PD_GETDENTS plus
 * records so the existing fields keep their offsets; dir_inode loads only
 * mode/gid/size/mtime for legacy callers (plus=0). */
static struct {
    uint16_t mode, gid;
    uint32_t size, mtime;
    uint16_t uid, nlinks;
} child;

static NOINLINE uint8_t dir_inode(uint16_t ino, uint8_t plus)
{
    uint16_t n;
    const uint8_t *p;

    if (ino < 1 || ino > pd.fs.s_ninodes)
        return E_IO;
    n = (uint16_t)(ino - 1);
    p = mx_cache_get(&pd.fs, pd.fs.inode_tab_zone +
                     (uint32_t)(n / MX_INODES_PER_ZONE));
    if (!p)
        return E_IO;
    p += (uint32_t)(n % MX_INODES_PER_ZONE) * MX_INODE_SIZE;
    child.mode = (uint16_t)(p[0] | (uint16_t)p[1] << 8);
    if (plus) {
        child.nlinks = (uint16_t)(p[2] | (uint16_t)p[3] << 8); /* gh#33 plus */
        child.uid = (uint16_t)(p[4] | (uint16_t)p[5] << 8);    /* gh#33 plus */
    }
    child.gid = (uint16_t)(p[6] | (uint16_t)p[7] << 8);
    child.size = (uint32_t)p[8] | (uint32_t)p[9] << 8 |
                 (uint32_t)p[10] << 16 | (uint32_t)p[11] << 24;
    child.mtime = (uint32_t)p[16] | (uint32_t)p[17] << 8 |
                  (uint32_t)p[18] << 16 | (uint32_t)p[19] << 24;
    return 0;
}

/* Synthesize block k into stage. ref_node has loaded this directory inode.
 * A2-1977: NOINLINE -- with the dircur resume, LTO inlining this into its
 * one caller cost +344 B of Bank 59 text (over the fixed page); out of line
 * the resume costs +99 B. */
static NOINLINE uint8_t make_dirblk(const pd_fd_t *f, uint16_t k)
{
    uint16_t first = k ? (uint16_t)(DIR_PER - 1 + (k - 1) * DIR_PER) : 0;
    uint16_t index = 0;
    uint8_t slot = k ? 0 : 1;
    mx_dirent_t d;
    uint32_t pos = 0;
    uint8_t *e;

    clear(stage, STAGE);
    /* A2-1977: resume the sequential walk where block k-1 ended (A2-888).
     * Any other order (a seek, a reopen, another directory) rescans from
     * the start, which is correct for any block order, just not free. */
    if (k && k == dircur.k && f->ino == dircur.ino) {
        pos = dircur.pos;
        index = first;
    }
    wr16(stage, k);                             /* previous block */
    wr16(stage + 2, k + 1 < dir_blocks(f->nfiles) ? k + 2 : 0);
    if (!k) {
        e = stage + 4;
        put_name(e, f->ino == 1 ? 0x0F : 0x0E, f->ino == 1 ? "ROOT" : "DIR");
        to_prodos(node.mtime, e + 0x18);
        e[0x1E] = access_of(node.mode);
        e[0x1F] = DIR_ENTRY;
        e[0x20] = DIR_PER;
        wr16(e + 0x21, f->nfiles);
    }
    while (slot < DIR_PER && mx_readdir(&pd.fs, &node, &pos, &d) == 1) {
        if (is_dot(&d))
            continue;
        if (index++ < first)
            continue;
        if (dir_inode(d.ino, 0))
            return E_IO;
        e = stage + 4 + slot * DIR_ENTRY;
        put_name(e, storage_of(child.mode, child.size), d.name);
        e[0x1D] = 0x80;             /* case word valid: the name as it is */
        e[0x10] = type_of(child.mode);
        wr16(e + 0x11, d.ino);
        wr16(e + 0x13, (uint16_t)blocks_of(child.size));
        wr24(e + 0x15, child.size);
        to_prodos(child.mtime, e + 0x21);
        e[0x1E] = access_of(child.mode);
        wr16(e + 0x1F, child.gid);
        wr16(e + 0x25, f->ino);
        slot++;
    }
    dircur.ino = f->ino;
    dircur.k = (uint16_t)(k + 1);
    dircur.pos = pos;
    return 0;
}

/* -- open files ---------------------------------------------------------- */

PD_ZP pd_fd_t *file;            /* the file arg[1] names (by_ref sets it;
                                 * b59tb.s pd_zone_src reads it) */

static NOINLINE uint8_t by_ref(void)
{
    uint8_t ref, e;

    ref = (uint8_t)(arg[1] - 1);
    if (ref >= PD_MAXFD || !pd.fd[ref].ino)
        return E_REFNUM;
    file = &pd.fd[ref];
    e = mnt_use(file->mnt);             /* the fd keeps its own mount */
    return e;
}

/* by_ref() and its inode, and whether the caller may do `want` to it (not
 * the loader's own, or a directory's: those were asked at the open) */
static NOINLINE uint8_t ref_node(uint8_t want)
{
    uint8_t e = by_ref();

    if (e)
        return e;
    if (file->ino != ref_ino) {
        if (mx_read_inode(&pd.fs, file->ino, &node) != MX_OK) {
            ref_ino = 0;
            return E_IO;
        }
        ref_ino = file->ino;
    }
    return file->flags & (PD_F_DIR | PD_F_EXEC) ? 0 : allowed(&node, want);
}

static NOINLINE uint32_t eof_of(void)
{
    return file->flags & PD_F_DIR ? (uint32_t)dir_blocks(file->nfiles) << 9
                                  : node.size;
}

/* The program in node is set-user-ID: its owner is who the child will be (K_SUID,
 * which spawn takes for the caller's child). The group stays the caller's: a
 * file's gid is its load address. */
static NOINLINE void note_suid(void)
{
    pd_cout(KB_SUID, &caller, 1);
    pd_cout(KB_SUID + 1, &node.uid, 2);
    pd_cout(KB_SUID + 3, &mx_gid, 1);
}

static uint8_t do_open(void)
{
    pd_fd_t *f;
    uint8_t i, e, want = 1, intent = 0, run = parms == KB_LOADER;

    /* the kernel's own open of a program asks to run it; else it is what the
     * caller opened it for (the kernel keeps that in PRC_ROI): read, append,
     * or either (ProDOS has no write-only: each read and write asks again) */
    if (!run) {
        pd_cin(&intent, KB_ROI, 1);
        want = intent & KB_OFTF_RO ? 4 : intent & KB_OFTF_AP ? 2 : 16;
    }
    e = named(1, want);
    if (e)
        return e;
    for (i = 0; i < PD_MAXFD && pd.fd[i].ino; i++)
        ;
    if (i == PD_MAXFD)
        return E_TOOMANY;
    f = &pd.fd[i];
    f->ino = ino;
    f->mnt = pd.cur;
    f->pos = 0;
    f->flags = run ? PD_F_EXEC : 0;
    dircur.ino = 0;
    if (mx_is_dir(&node)) {
        f->flags = PD_F_DIR;
        f->nfiles = count_files(&node);
    }
    if (run && node.mode & 04000)
        note_suid();
    i++;
    return reply(5, &i, 1);
}

/* READ and WRITE parameter lists: ref, buffer, request, transferred. */
/* set by xfer_args each call; not static: b59tb.s pd_zone_src reads them */
PD_ZP uint16_t xbuf, xreq, xdone;

static NOINLINE uint8_t xfer_args(uint8_t want)
{
    uint8_t e = ref_node(want);

    xbuf = rd16(arg + 2);
    xreq = rd16(arg + 4);
    xdone = 0;
    return e;
}

static NOINLINE uint8_t xfer_done(uint8_t e)
{
    wr16(arg + 6, xdone);
    return reply(6, arg + 6, 2) ? E_PARAM : e;
}

/* A2-2134: pd_zone_src (b59tb.s) reads these */
#if defined(__clang__)
_Static_assert(offsetof(pd_t, fs) == 6 && offsetof(pd_t, fs.cache) == 46 &&
               sizeof(mx_cache_slot_t) == 1032 && offsetof(mx_cache_slot_t, zone) == 0 &&
               offsetof(mx_cache_slot_t, valid) == 4 && offsetof(pd_fd_t, flags) == 8 &&
               PD_F_EXEC == 4, "b59tb.s layouts");
#endif

static uint8_t do_read(void)
{
    uint32_t eof;
    uint8_t e = xfer_args(4);

    if (e)
        return e;
    eof = eof_of();
    while (xdone < xreq && file->pos < eof) {
        uint16_t n = (uint16_t)(xreq - xdone), off = 0;
        const uint8_t *src = stage;

        if ((uint32_t)n > eof - file->pos)
            n = (uint16_t)(eof - file->pos);
        if (file->flags & PD_F_DIR) {
            off = (uint16_t)file->pos & 511;
            if (n > STAGE - off)
                n = (uint16_t)(STAGE - off);
            e = make_dirblk(file, (uint16_t)(file->pos >> 9));
            if (e)
                return e;
        } else {
            /* A2-888: from the cache slot to the caller, a zone at a time,
             * not through stage: one copy fewer for every byte read */
            uint32_t z;
            uint16_t inblk = (uint16_t)file->pos & 1023u;

            if (n > 1024u - inblk)
                n = 1024u - inblk;
            if (mx_zone_at(&pd.fs, &node, file->pos >> 10, &z) != MX_OK)
                return errmap(MX_EIO);
            if (z) {
                /* A2-2134/A2-3816: mx_cache_get, or an uncached full-block
                 * read straight into xbuf + xdone (pdos.h) */
                src = pd_zone_src(z, inblk, n);
                if (!src)
                    return errmap(MX_EIO);
                off = inblk;                    /* src + off, as below */
            } else {
                if (n > STAGE)
                    n = STAGE;
                clear(stage, n);                /* a hole */
            }
        }
        if (pd_cout((uint16_t)(xbuf + xdone), src + off, n))
            return E_PARAM;
        xdone += n;
        file->pos += n;
    }
    return xfer_done(!xdone && xreq ? E_EOF : 0);
}

static uint8_t do_write(void)
{
    uint8_t e = xfer_args(2);

    if (e)
        return e;
    if (file->flags & PD_F_DIR)
        return E_ACCESS;
    while (xdone < xreq) {
        uint16_t n = (uint16_t)(xreq - xdone);
        int32_t put;

        if (n > STAGE)
            n = STAGE;
        if (pd_cin(stage, (uint16_t)(xbuf + xdone), n))
            return E_PARAM;
        put = mx_write(&pd.fs, file->ino, file->pos, stage, n);
        if (put < 0) {
            e = errmap((int)put);
            break;
        }
        file->flags |= PD_F_WRITTEN;
        xdone += (uint16_t)put;
        file->pos += (uint32_t)put;
        if (put < (int32_t)n) {
            e = E_FULL;
            break;
        }
    }
    return xfer_done(e);
}

static NOINLINE uint8_t commit(int r)
{
    return r != MX_OK ? errmap(r) : errmap(mx_flush(&pd.fs));
}

/* A2-3648/A2-3660: path-mutator exit barrier. On __mos__, minix_rw.c
 * aliases rw_pname/rw_oldname over resolved[] and fills them before its
 * error checks, so every path-mutator call must drop resolved[] on the
 * way out too, including every error return; the handler's entry
 * drop_paths() clears stale entries before any lookup or VFS call. */
static NOINLINE uint8_t commit_path(int r)
{
    drop_paths();
    return commit(r);
}

/* CLOSE and FLUSH: ref 0 means every open file. */
static uint8_t do_close(uint8_t flush)
{
    uint8_t i, ref, written = 0, e = by_ref();
    pd_fd_t *f;

    ref = arg[1];
    if (e && (ref || e != E_REFNUM))
        return e;
    for (i = 0, f = pd.fd; i < PD_MAXFD; i++, f++) {
        if (!f->ino || (ref && ref != i + 1))
            continue;
        written |= f->flags & PD_F_WRITTEN;
        f->flags &= (uint8_t)~PD_F_WRITTEN;
        if (!flush)
            f->ino = 0;
    }
    if (!ref)                   /* all of them: a sync, bye, shutdown */
        return errmap(mx_sync(&pd.fs));
    return written ? commit(MX_OK) : 0;
}

/* SET_MARK, GET_MARK, SET_EOF, GET_EOF: ref, 3 bytes. */
static uint8_t do_mark(uint8_t cmd)
{
    uint8_t e = ref_node(cmd == 0xD0 ? 2 : 0);
    uint32_t v;
    int r;

    if (e)
        return e;
    v = rd24(arg + 2);
    if (cmd == 0xCE) {                          /* SET_MARK */
        file->pos = v;
        return 0;
    }
    if (cmd == 0xD0) {                          /* SET_EOF */
        if (file->flags & PD_F_DIR)
            return E_ACCESS;
        r = mx_truncate(&pd.fs, file->ino, v);
        if (r != MX_OK)
            return errmap(r);
        file->flags |= PD_F_WRITTEN;
        if (file->pos > v)
            file->pos = v;
        return 0;
    }
    wr24(arg + 2, cmd == 0xCF ? file->pos : eof_of());
    return reply(2, arg + 2, 3);
}

/* -- names and attributes ------------------------------------------------ */

static uint8_t do_create(void)
{
    uint16_t mode, g = mx_gid, made = 0;
    uint8_t e;
    int r;

    drop_paths();
    e = named(1, 0);
    if (!e)
        return E_DUPLICATE;
    if (e != E_NOTFOUND)
        return e;
    mode = (uint16_t)(arg[3] & 2 ? 0644 : 0444);
    if (rd16(arg + 5) && (!mx_uid || arg[4] == 0x06 || arg[4] == 0xFF))
        mx_gid = rd16(arg + 5);         /* aux is the gid: a program's load address */
    if (arg[7] == 0x0D || arg[4] == 0x0F) {
        r = mx_mkdir(&pd.fs, path1, (uint16_t)(mode | 0111), &made);
    } else {
        if (arg[4] == 0x06 || arg[4] == 0xFF)   /* BIN, SYS */
            mode |= 0111;
        r = mx_create(&pd.fs, path1, mode, &made);
    }
    mx_gid = g;                         /* the new inode took the caller's */
    return commit_path(r);
}

static uint8_t do_destroy(void)
{
    uint8_t e, i;

    drop_paths();
    e = named(1, 0);
    if (e)
        return e;
    /* A2-3692: SYS_XUNLINK tags the count, $81 file only, $82 directory
     * only.  Checked here, on the node about to be removed. */
    if (arg[0] & 0x80) {
        if (arg[0] == 0x81) {
            if (mx_is_dir(&node))
                return E_ISDIR;
        } else if (arg[0] != 0x82) {
            return E_PARAM;
        } else if (!mx_is_dir(&node)) {
            return E_NOTDIR;
        }
    }
    if (ino == 1 || !(node.mode & 0200))
        return E_ACCESS;
    for (i = 0; i < PD_MAXFD; i++)
        if (pd.fd[i].ino == ino && pd.fd[i].mnt == pd.cur)
            return E_ACCESS;            /* ProDOS: file is open */
    return commit_path(mx_is_dir(&node) ? mx_rmdir(&pd.fs, path1)
                                        : mx_unlink(&pd.fs, path1));
}

static uint8_t do_set_info(void)
{
    uint16_t mode;
    uint8_t e;

    drop_paths();
    e = named(1, 8);
    if (e)
        return e;
    mode = node.mode & 07777;
    mode = (uint16_t)(arg[3] & 2 ? mode | 0200 : mode & ~0222);
    if (!mx_is_dir(&node)) {
        if (arg[4] == 0x06)
            mode |= 0111;
        else if (arg[4] == 0x04)
            mode &= (uint16_t)~0111;
    }
    return commit_path(mx_setattr(&pd.fs, path1, MX_SA_MODE | MX_SA_GID, mode, 0,
                                  rd16(arg + 5), 0));
}

/* GET_FILE_INFO: parms +3 .. +17 */
static uint8_t do_get_info(void)
{
    uint8_t e, run = 0;

    /* the kernel's own look at a program it is about to run (the loader's, or
     * the warm-spawn probe that reuses a bank and never opens the file): ask
     * for x, and note a set-user-ID owner, as the open would */
    pd_cin(&run, KB_XGFI, 1);
    e = named(1, run ? 1 : 0);
    if (e)
        return e;
    if (run && node.mode & 04000)
        note_suid();
    /* every one of the 15 result bytes (17 for a 12-parameter call, A2-2800)
     * is written below; arg[0] is still the parameter count until the access
     * byte goes in, last */
    arg[1] = type_of(node.mode);
    wr16(arg + 2, node.gid);
    arg[4] = storage_of(node.mode, node.size);
    wr16(arg + 5, (uint16_t)blocks_of(node.size));
    to_prodos(node.mtime, arg + 7);
    {
        /* +14..+17, the create date and time: the mod date again -- or,
         * A2-2465, for a list of 11 or 12 parameters (the kernel's PRC_GFI
         * passes the caller's 10 or 11, patch 0050; the direct path sees
         * 12), the 3-byte EOF and $FF, an hour no ProDOS time has.  Nothing
         * is lost (create is always mod here), and the SDK's stat() needs
         * no OPEN + GET_EOF + CLOSE.  ProDOS's own 10 are answered byte for
         * byte as before.  A file's size is below 16 MiB, so its top byte
         * is 0 again after. */
        uint8_t *top = (uint8_t *)&node.size + 3;
        const uint8_t *src = arg + 7;

        if (arg[0] > 10) {
            *top = 0xFF;
            src = (const uint8_t *)&node.size;
        }
        mx_copy(arg + 11, src, 4);
        *top = 0;
    }
    if (is_root(path1)) {
        /* the volume: aux = size, blocks = in use, in 512-byte blocks */
        mx_statfs_t s;
        uint16_t total;

        if (mx_statfs(&pd.fs, &s) != MX_OK)
            return E_IO;
        total = s.total_blocks > 0x7FFF ? 0x7FFF : (uint16_t)s.total_blocks;
        arg[4] = 0x0F;
        wr16(arg + 2, (uint16_t)(total * 2));
        wr16(arg + 5, (uint16_t)((total - (uint16_t)s.free_blocks) * 2));
    }
    /* A2-2800: the real Minix mode sits just past the 15-byte ProDOS reply.
     * Stage it unconditionally: a 15-byte reply never copies arg[15..16],
     * so only the length decision needs the count branch. */
    arg[15] = (uint8_t)node.mode;
    arg[16] = (uint8_t)(node.mode >> 8);
    {
        uint8_t n = arg[0] > 11 ? 17 : 15;

        arg[0] = access_of(node.mode);
        return reply(3, arg, n);
    }
}

/* ON_LINE: the one volume, 16 bytes per record. */
static uint8_t do_online(void)
{
    uint8_t unit = arg[1];
    uint16_t n = unit ? 16 : 256;

    clear(stage, n);
    if (unit && (unit >> 4 & 7) != pd.slot) {
        stage[0] = unit & 0xF0;
        stage[1] = E_NODEV;
    } else {
        stage[0] = (uint8_t)(pd.slot << 4 | 4);
        stage[1] = 'R';
        stage[2] = 'O';
        stage[3] = 'O';
        stage[4] = 'T';
    }
    return pd_cout(rd16(arg + 2), stage, n) ? E_PARAM : 0;
}

static uint8_t do_set_prefix(void)
{
    uint8_t e = named(1, 1), n = 0, k;
    const char *mp;

    if (e)
        return e;
    if (!mx_is_dir(&node))
        return E_NOTDIR;
    /* path1 is fs-relative after find(); the stored cwd is virtual again
     * (mount point + the relative part, the root as it stands). */
    mp = mxm_point(pd.cur);
    if (mp[1]) {
        for (k = 0; mp[k]; k++)
            pd.prefix[n++] = mp[k];
    }
    for (k = 0; path1[k]; k++) {
        if (n >= PD_PATH_MAX - 1)
            return E_PATH;
        pd.prefix[n++] = path1[k];
    }
    if (pd.prefix[n - 1] != '/')
        pd.prefix[n++] = '/';
    pd.prefix[n] = 0;
    return 0;
}

static uint8_t do_get_prefix(void)
{
    uint8_t n;

    for (n = 0; pd.prefix[n]; n++)
        stage[n + 1] = (uint8_t)pd.prefix[n];
    stage[0] = n;
    return pd_cout(rd16(arg + 1), stage, (uint16_t)(n + 1)) ? E_PARAM : 0;
}

#ifdef A2_TMPFS
static uint8_t tmpfs_route(uint8_t cmd);
#endif

static NOINLINE uint8_t do_setattr(void)
{
    uint8_t e;

    if (pd_cin(arg, parms, 14))
        return E_PARAM;
    if (arg[0] != 6)
        return E_PCOUNT;
    if (arg[3] == PD_SA_CLOCK) {        /* not a file: the clock, to mtime */
        if (mx_uid)
            return E_ACCESS;
        clk_base = ((uint32_t)rd16(arg + 10) | (uint32_t)rd16(arg + 12) << 16) -
                   secs_up();
        return 0;
    }
    if (arg[3] == PD_SA_SYNC)           /* sync(2): the volume is clean */
        return errmap(mx_sync(&pd.fs));
    drop_paths();
#ifdef A2_TMPFS
    e = tmpfs_route(PD_SETATTR);
    if (e != E_CALL)
        return e;
#endif
    e = named(1, 8);                    /* chmod: its owner */
    if (e)
        return e;
    if (mx_uid && arg[3] & MX_SA_UID)
        return E_ACCESS;                /* chown: root. (A file's gid is also its
                                         * aux type, so its owner may set that.) */
    return commit_path(mx_setattr(&pd.fs, path1, arg[3], rd16(arg + 4),
                                  rd16(arg + 6), rd16(arg + 8),
                                  (uint32_t)rd16(arg + 10) |
                                      (uint32_t)rd16(arg + 12) << 16));
}

/* two paths, as for rename: old from parms +1, new from parms +3 */
static uint8_t two_paths(void)
{
    uint8_t e;

    if (pd_cin(arg, parms, 5))
        return E_PARAM;
    if (arg[0] != 2)
        return E_PCOUNT;
    e = path_arg(1, path1);
    return e ? e : path_enter(path1);
}

static NOINLINE uint8_t do_pair(uint8_t cmd)
{
    uint8_t e, want = pd.cur;

    drop_paths();
    e = two_paths();
    if (e)
        return e;
#ifdef A2_TMPFS
    e = tmpfs_route(cmd);
    if (e != E_CALL)
        return e;
#endif
    e = path_arg(3, path2);
    if (e)
        return e;
    {
        unsigned s2;
        int j = mxm_find(path2, &s2);
        if (j > 0 && !pd.mnt[j]) {
            j = 0;                  /* the point has no volume: the root */
            s2 = 0;
        }
        if (j < 0 || (uint8_t)j != want)
            return E_PARAM;         /* both paths must live on one mount */
        if (s2) {
            unsigned i;
            for (i = 0; (path2[i] = path2[i + s2]) != 0; i++)
                ;
            if (!i) {
                path2[0] = '/';
                path2[1] = 0;
            }
        }
    }
    return commit_path(cmd == PD_LINK ? mx_link(&pd.fs, path1, path2)
                                      : mx_rename(&pd.fs, path1, path2));
}

static uint8_t do_statfs(void)
{
    mx_statfs_t s;
    uint8_t e = two_paths();

    if (!e) {
        ref_ino = 0;             /* mx_lookup overwrites node */
        e = errmap(mx_lookup(&pd.fs, path1, &ino, &node));
    }
    if (e)
        return e;
    if (mx_statfs(&pd.fs, &s) != MX_OK)
        return E_IO;
    /* A2-1391 (A2-1355 parity): reserved = the mounted-root identity,
     * LE [root_slot, root_unit, 'S', 'P'], 0 while unknown. */
    s.reserved = 0;
    if (pd.slot >= 1 && pd.slot <= 7 && pd.mnt[0] >= 1 && pd.mnt[0] <= 8)
        s.reserved = 0x50530000ul | ((uint32_t)pd.mnt[0] << 8) | pd.slot;
    return pd_cout(rd16(arg + 3), &s, PD_STATFS_LEN) ? E_PARAM : 0;
}

/* gh#35 P2 slice 1: PD_STAT (0xDE), explicit little-endian wire fields from
 * pdos.h. stage is free here: the 22-byte reply never overlaps a directory
 * block or a data transfer. The packed layout matches the on-wire offsets
 * exactly (6502 has no alignment padding; packed keeps the host test too). */
struct stat_wire {
    uint16_t ino;
    uint16_t mode;
    uint16_t uid;
    uint16_t gid;
    uint16_t nlink;
    uint32_t size;
    uint16_t blocks;
    uint32_t mtime;
    uint16_t dev;
} __attribute__((packed));
_Static_assert(sizeof(struct stat_wire) == PD_STAT_LEN, "PD_STAT wire size");

static NOINLINE uint8_t stat_reply(uint16_t src_ino, const mx_inode_t *in,
                                   uint16_t out)
{
    struct stat_wire *p = (struct stat_wire *)stage;

    p->ino = src_ino;
    p->mode = in->mode;
    p->uid = in->uid;
    p->gid = in->gid;
    p->nlink = in->nlinks;
    p->size = in->size;
    p->blocks = (uint16_t)blocks_of(in->size);
    p->mtime = in->mtime;
    p->dev = 0;                                 /* Minix is 0 */
    return pd_cout(out, stage, PD_STAT_LEN) ? E_PARAM : 0;
}

static uint8_t do_stat(void)
{
    uint8_t e, kind, want;

    if (pd_cin(arg, parms, 6))
        return E_PARAM;
    kind = arg[0];
    if (kind != PD_STAT_PATH && kind != PD_STAT_REF && kind != PD_STAT_ACCESS)
        return E_PARAM;
    if (kind == PD_STAT_ACCESS && (arg[3] & (uint8_t)~7 || arg[4]))
        return E_PARAM;
#ifdef A2_TMPFS
    e = tmpfs_route(PD_STAT);
    if (e != E_CALL)
        return e;
#endif
    if (kind == PD_STAT_REF) {
        e = ref_node(0);
        if (e)
            return e;
        return stat_reply(file->ino, &node, rd16(arg + 3));
    }
    e = find(1);
    if (e)
        return e;
    if (kind == PD_STAT_ACCESS) {
        want = arg[3];
        if ((want & 2) && !MXM_RW)
            return E_ROFS;
        if ((want & 1) && !mx_is_dir(&node) && !(node.mode & 0111))
            return E_ACCESS;
        return mx_perm(&node, want) ? E_ACCESS : 0;
    }
    return stat_reply(ino, &node, rd16(arg + 3));
}

/* gh#33 PD_GETDENTS (0xDC): native records from the stage buffer; see
 * pdos.h for the wire contract. DT_*: 1 fifo, 2 chr, 4 dir, 6 blk, 8 reg. */
static NOINLINE uint8_t do_getdents(void)
{
    uint8_t e, flags, plus, eof = 0;
    uint16_t buf, len, off = 0, hdr;
    mx_dirent_t d;
    uint32_t save, start;
    uint8_t *r;

    if (pd_cin(arg, parms, 7))
        return E_PARAM;
    if (arg[0] != 6)
        return E_PCOUNT;
#ifdef A2_TMPFS
    e = tmpfs_route(PD_GETDENTS);
    if (e != E_CALL)
        return e;
#endif
    e = ref_node(4);
    if (e)
        return e;
    if (!(file->flags & PD_F_DIR))
        return E_NOTDIR;
    flags = arg[6];
    plus = flags & PD_GD_WITH_STAT;
    hdr = plus ? 21 : 4;
    buf = rd16(arg + 2);
    len = rd16(arg + 4);
    if (len > STAGE)
        len = STAGE;
    start = file->pos;            /* committed only if the whole call succeeds */
    while (off < len) {
        uint8_t nl, i;
        save = file->pos;
        for (;;) {
            int rc = mx_readdir(&pd.fs, &node, &file->pos, &d);

            if (rc < 0)           /* a read error is never end of directory */
                goto io_error;
            if (!rc) {
                eof = 1;
                break;
            }
            if (!is_dot(&d))
                break;
        }
        if (eof)
            break;
        nl = d.name_len;
        if (off + hdr + nl > len) {
            file->pos = save;              /* record never straddles */
            break;
        }
        if (!(flags & PD_GD_NO_TYPE) && dir_inode(d.ino, plus))
            goto io_error;
        r = stage + off;
        wr16(r, d.ino);
        if (plus) {
            uint8_t *p = r + 2;
            if (flags & PD_GD_NO_TYPE)
                clear(p, 18);
            else {
                wr16(p, child.mode);      p += 2;
                wr16(p, child.uid);       p += 2;
                wr16(p, child.gid);       p += 2;
                wr16(p, child.nlinks);    p += 2;
                wr16(p, (uint16_t)child.size);
                wr16(p + 2, (uint16_t)(child.size >> 16));     p += 4;
                wr16(p, (uint16_t)blocks_of(child.size));      p += 2;
                wr16(p, (uint16_t)child.mtime);
                wr16(p + 2, (uint16_t)(child.mtime >> 16));
            }
            r[20] = nl;
        } else {
            uint16_t m;
            r[3] = nl;
            m = flags & PD_GD_NO_TYPE ? 0 : child.mode & MX_IFMT;
            r[2] = m == MX_IFDIR ? 4 : m == 0020000 ? 2
                 : m == 0060000 ? 6 : m == 0010000 ? 1 : m ? 8 : 0;
        }
        r += hdr;
        for (i = 0; i < nl; i++)
            *r++ = (uint8_t)d.name[i];
        off = (uint16_t)(off + hdr + nl);
    }
    if (!off && !eof)
        return E_PARAM;                    /* nothing fit, cursor unmoved */
    e = off && pd_cout(buf, stage, off) ? E_PARAM : reply(7, &off, 2);
    if (!e)
        return 0;
    goto undo;
io_error:
    e = E_IO;
undo:
    file->pos = start;
    return e;
}

/* A2-1385: PD_MOUNT is private to __init; on success it publishes the mount
 * facts for the boot log at parms+6 -- inodes (u16 LE), the VFS and tmpfs
 * banks (arg[4]/arg[5], $FF = no tmpfs) and the clean flag -- so __init can
 * print them with the decimal printer it already has and the VFS bank needs
 * no formatter of its own. */
static NOINLINE void publish_root_line(uint8_t clean)
{
    (void)pd_cout(parms + 6, &pd.fs.s_ninodes, 2);
    (void)pd_cout(parms + 8, &arg[4], 2);
    (void)pd_cout(parms + 10, &clean, 1);
}

static uint8_t do_mount(void)
{
    uint8_t i;

    if (pd_cin(arg, parms, 6))
        return E_PARAM;
    i = mnt_attach();
    if (i)
        return i;
    for (i = 0; i < PD_MAXFD; i++)
        pd.fd[i].ino = 0;
    pd.prefix[0] = '/';
    pd.prefix[1] = 0;
    pd.mounted = 1;
    /* A2-1391: slot 0 is the root; the unit is the one the glue staged. */
    pd.mnt[0] = unit_at();
    pd.mnt[1] = pd.mnt[2] = 0;
    pd.cur = 0;
    i = pd.fs.s_state == MINIX_VALID_FS;
    publish_root_line(i);
    if (rw_mark_dirty(&pd.fs) != MX_OK)         /* clean again only at a sync */
        return E_IO;
    return i ? 0 : E_DIRTY;
}

/* -- the mount commands (A2-1391) ---------------------------------------
 * The kernel forwards SYS_VROOT op 1/2/6 here; the parmlist is the 4-byte
 * VROOT block {op, pointer, unit}. op 1 mounts `unit` at the directory the
 * pointer names, op 2 unmounts that directory (or the unit when the pointer
 * names none), op 6 copies the table back. */

static uint8_t do_mmount(void)
{
    uint8_t e, unit;
    unsigned skip;
    int slot, r;

    if (pd_cin(arg, parms, 4))
        return E_PARAM;
    if (arg[0] != 1)
        return E_PARAM;
    unit = arg[3];
    if (unit < 1 || unit > 8)
        return E_PARAM;
    e = path_arg(1, path1);
    if (e)
        return e;
    slot = mxm_find(path1, &skip);
    if (slot <= 0 || path1[skip])
        return E_PARAM;                 /* "/" or not a fixed point */
    if (pd.mnt[slot] || mxm_unit_slot(pd.mnt, unit) >= 0)
        return E_BUSY;
    if (mx_flush(&pd.fs) != MX_OK)
        return E_IO;
    (void)pd_cout(SP_VFS_UNIT, &unit, 1);
    r = mnt_attach();
    if (r) {
        pd.cur = 0xFF;                  /* the next use remounts the slot */
        return r;
    }
    pd.mnt[slot] = unit;
    pd.cur = (uint8_t)slot;
    if (rw_mark_dirty(&pd.fs) != MX_OK)
        return E_IO;
    drop_lookup();
    return 0;
}

static uint8_t do_umount(void)
{
    uint8_t e, i;
    unsigned skip;
    int slot;

    if (pd_cin(arg, parms, 4))
        return E_PARAM;
    if (arg[0] != 2)
        return E_PARAM;
    e = path_arg(1, path1);
    if (e)
        return e;
    slot = mxm_find(path1, &skip);
    if (slot < 0 || (slot == 0 && path1[1]))
        return E_NOTFOUND;              /* not a fixed point */
    if (!slot)
        return E_BUSY;                  /* root-umount guard */
    if (path1[skip] || !pd.mnt[slot])
        return E_NOTFOUND;
    for (i = 0; i < PD_MAXFD; i++)
        if (pd.fd[i].ino && pd.fd[i].mnt == (uint8_t)slot)
            return E_BUSY;              /* a file is open on the mount */
    e = mnt_use((uint8_t)slot);         /* flush it before it goes */
    if (e)
        return e;
    if (mx_flush(&pd.fs) != MX_OK)
        return E_IO;
    pd.mnt[slot] = 0;
    if (pd.cur == (uint8_t)slot) {
        pd.cur = 0xFF;
        e = mnt_use(0);                 /* back to the root */
        if (e)
            return e;
    }
    drop_lookup();
    return 0;
}

static uint8_t do_mntlst(void)
{
    if (pd_cin(arg, parms, 3))
        return E_PARAM;
    if (arg[0] != 6)
        return E_PARAM;
    return pd_cout(rd16(arg + 1), pd.mnt, MXM_SLOTS) ? E_PARAM : 0;
}

void pd_init(mx_read_blk512_fn rfn, mx_write_blk512_fn wfn)
{
    /* A2-3139: Bank 59 .bss is not loaded or cleared by a2boot.  A dirty
     * clk_base top byte would read as a set clock and stamp directories
     * with garbage mtimes (visible now that / lists the real VFS root). */
    clk_base = 0;
    pd.fs.read_blk512 = rfn;
    pd.fs.write_blk512 = wfn;
    pd.fs.ctx = 0;
    pd.mounted = 0;
    pd.cur = 0xFF;
    pd.mnt[0] = pd.mnt[1] = pd.mnt[2] = 0;
    drop_lookup();
}

/* per call $C0-$D1: the parameter count, so a wrong list is refused as ProDOS
 * refuses it, and how many bytes of the list go in */
static const uint8_t pcounts[0xD2 - 0xC0] = {
    7, 1, 2, 7, 10, 2, 1, 1, 3, 3, 4, 4, 1, 1, 2, 2, 2, 2
};
static const uint8_t plens[0xD2 - 0xC0] = {
    12, 3, 5, 14, 3, 4, 3, 3, 6, 4, 6, 6, 2, 2, 5, 2, 5, 2
};

#ifdef A2_TMPFS
extern uint8_t tmpfs_execute(uint8_t cmd);

/* Named operations pass the VFS prefix to Bank 58. The backend reads
 * the same Main parameter list as Minix and decides mount ownership.
 * A2-1108: the bank lives in main zero page $53; a card with no room for
 * a tmpfs publishes $FF (A2K_TMPFS_NONE, A2-1122 -- never 0, which the
 * bulk copy would confuse with the COPYIN vector index), so every route
 * into Bank 58 is gated on it. */
#define TMPFS_BANK (*(volatile uint8_t *)0x53)
#define TMPFS_NONE 0xFF
static NOINLINE uint8_t tmpfs_route(uint8_t cmd)
{
    if (TMPFS_BANK == TMPFS_NONE)
        return E_CALL;
    if (cmd == PD_STAT)
        return arg[0] == PD_STAT_REF
             ? ((uint8_t)(arg[1] - 0x10) < 8 ? tmpfs_execute(cmd) : E_CALL)
             : tmpfs_execute(cmd);
    if ((cmd >= 0xCA && cmd <= 0xD1) || cmd == PD_GETDENTS)
        return (uint8_t)(arg[1] - 0x10) < 8 ? tmpfs_execute(cmd) : E_CALL;
    if (cmd == 0xC5 || cmd == 0xC7 || cmd == 0xC9)   /* A2-1820: $C6 too */
        return E_CALL;
    if (pd_cout(0x0820, pd.prefix, sizeof pd.prefix))
        return E_PARAM;
    cmd = tmpfs_execute(cmd);
    /* A2-1820: a SET_PREFIX into a tmpfs directory leaves the new, normalised
     * "/.../" prefix at $0820; every other call leaves it as handed over. */
    pd_cin((uint8_t *)pd.prefix, 0x0820, sizeof pd.prefix);
    return cmd;
}
#endif

uint8_t pd_call(uint8_t cmd, uint16_t list)
{
    uint8_t i;

    parms = list;
    /* A call can fail after changing a zone. Invalidate even in that case. */
    if (mx_lookup_dirty || cmd == PD_MOUNT)
        drop_lookup();
    if (cmd == PD_MOUNT)
        return do_mount();
    if (cmd == PD_MMOUNT || cmd == PD_UMOUNT || cmd == PD_MNTLST) {
        if (!pd.mounted)
            return E_IO;
        return cmd == PD_MMOUNT ? do_mmount()
             : cmd == PD_UMOUNT ? do_umount() : do_mntlst();
    }
    if (cmd == PD_GETDENTS || cmd == PD_STAT) { /* native: no clock stamp */
        if (!pd.mounted)
            return cmd == PD_STAT ? N_EIO : E_IO;
        return native_result(cmd, cmd == PD_STAT ? do_stat() : do_getdents());
    }
    if (cmd != 0xCA)                            /* all but READ may stamp */
        clock_now();
    if (cmd == 0x82 || cmd == 0xCC || cmd == 0xCD) {
        gpage();
        if (cmd == 0x82)                        /* GET_TIME */
            return 0;
    }

    if (cmd == PD_SETATTR || cmd == PD_LINK || cmd == PD_STATFS) {
        if (!pd.mounted)
            return E_IO;
        return native_result(cmd, cmd == PD_LINK ? do_pair(cmd)
             : cmd == PD_STATFS ? do_statfs() : do_setattr());
    }
    if (cmd == 0x80 || cmd == 0x81)             /* READ/WRITE_BLOCK */
        return E_NODEV;
    if (cmd < 0xC0 || cmd > 0xD1)
        return E_CALL;
    if (!pd.mounted)
        return E_IO;
    i = (uint8_t)(cmd - 0xC0);
    if (pd_cin(arg, parms, plens[i]))
        return E_PARAM;
    if (arg[0] != pcounts[i] && !(cmd == 0xC1 && (arg[0] & 0x80)) &&
        (cmd != 0xC4 || (arg[0] != 11 && arg[0] != 12)))
        return E_PCOUNT;    /* A2-2465/A2-2800: GET_FILE_INFO may ask for EOF/mode */
#ifdef A2_TMPFS
    if (TMPFS_BANK != TMPFS_NONE && cmd == 0xCC && !arg[1])
        tmpfs_execute(cmd); /* a volume-wide close still closes the Minix side */
    if (cmd != 0xC2) {
        i = tmpfs_route(cmd);
        if (i != E_CALL)
            return i;
    }
#endif
    switch (cmd) {
    case 0xC0: return do_create();
    case 0xC1: return do_destroy();
    case 0xC2: return do_pair(cmd);
    case 0xC3: return do_set_info();
    case 0xC4: return do_get_info();
    case 0xC5: return do_online();
    case 0xC6: return do_set_prefix();
    case 0xC7: return do_get_prefix();
    case 0xC8: return do_open();
    case 0xCA: return do_read();
    case 0xCB: return do_write();
    case 0xCC: return do_close(0);
    case 0xCD: return do_close(1);
    case 0xC9: return E_CALL;                   /* NEWLINE */
    default:   return do_mark(cmd);
    }
}
