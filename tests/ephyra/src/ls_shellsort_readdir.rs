//! ROCK Slice 78 `ls_shellsort_readdir` (A2-1420, ROCK-78): pin the
//! A2-1388 (`3bd21d6d`) Bank-59 names-only readdir fast path and the
//! `ls` Shellsort (`0033`) HOST-side via `resolve_pinned_tree`:
//!   - `mx_readdir_names` (`os/maux/vfs/minix_ro.c`) extracted
//!     brace-verbatim from the pinned copy: one zone-at-a-time pass,
//!     sparse holes skipped, `ino==0` slots skipped, names copied to
//!     the first NUL within 30 bytes, trailing partial slots bounded
//!     by the directory size, early stop via the callback;
//!   - the Shellsort transcribed from the `0033` patch asm (gap
//!     `n/2` halving, unsigned `SORTLIM=i-gap` bound -- never `bmi`,
//!     no 128-cap), whose ENTCMP tie case (A=0) is made total by
//!     original-index ascending so it reproduces the stable
//!     insertion-sort order exactly, including under `-r`;
//!   - parity oracle: the Shellsort output order must equal a stable
//!     sort by the same comparator (plain / `-r` / `-t` / `-t -r`,
//!     0..200 entries, duplicate names and timestamps), and the
//!     compare/shift counters pin the algorithm shape itself.
//!
//! `ENTCMP`'s body lives in the sbase `lssort.s`, not this repo; its
//! contract ($FF before / $01 after / $00 tie, plain name compare,
//! `-t` chronology with newest-first and folded-name tiebreak, `-r`
//! reversing only non-ties) is taken from the pinned patch comments
//! and mirrored in both driver and model. Mutations are
//! needle-derived across the pinned files plus the transcription.

use crate::case::{LsCase, LsInput, LS_BLOCKS, LS_NS, LS_SEEDS, LS_STOPS, LS_TIMEMODS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

pub const LS_RO_C_SHA: &str = "9da82a441d26a099e667e6a8eb24d5e8fde04961eb85e7fe7bf824d87e6d1cb6";
pub const LS_RO_H_SHA: &str = "dd352f4028f726064624f183a3397297e0bb7431bd3260389719344ee31ea454";
pub const LS_HOST_TEST_SHA: &str = "b6499b5b4ae49831a0fa003ea63fb02acff631be3adb6ecc6fa90909373190ec";
pub const LS_PATCH_SHA: &str = "858b2d5e7e68e49c91501d0aa6d5ccf07d61cfe0b7da0706bb6d50a16e13bfe4";

const REL_RO_C: &str = "os/maux/vfs/minix_ro.c";
const REL_RO_H: &str = "os/maux/vfs/minix_ro.h";
const REL_HOST_TEST: &str = "os/maux/vfs/minix_ro_host_test.c";
const REL_PATCH: &str = "third_party/patches/maux/0033-A2-1388-ls-shellsort.patch";
const LS_REV: &str = "3bd21d6d714b65434ee5acedfb119185278ae684";

/// Resolve the pinned A2-1388 tree via the shared helper (works
/// whether `worktrees/a2-1388` is present or pruned).
pub fn ls_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_LS_SHELLSORT_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1388"));
    }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(
        &cands,
        LS_REV,
        &[
            crate::pin_tree::PinFile { rel: REL_RO_C, sha: LS_RO_C_SHA },
            crate::pin_tree::PinFile { rel: REL_RO_H, sha: LS_RO_H_SHA },
            crate::pin_tree::PinFile { rel: REL_HOST_TEST, sha: LS_HOST_TEST_SHA },
            crate::pin_tree::PinFile { rel: REL_PATCH, sha: LS_PATCH_SHA },
        ],
    )
}

/// Fail-closed source pins against the pinned A2-1388 bytes.
pub fn ls_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let c = String::from_utf8_lossy(&rd(REL_RO_C)).into_owned();
    let h = String::from_utf8_lossy(&rd(REL_RO_H)).into_owned();
    let p = String::from_utf8_lossy(&rd(REL_PATCH)).into_owned();
    vec![
        ("minix_ro.c sha", crate::sha256::sha256_hex(&rd(REL_RO_C)) == LS_RO_C_SHA),
        ("minix_ro.h sha", crate::sha256::sha256_hex(&rd(REL_RO_H)) == LS_RO_H_SHA),
        ("host test sha", crate::sha256::sha256_hex(&rd(REL_HOST_TEST)) == LS_HOST_TEST_SHA),
        ("0033 patch sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == LS_PATCH_SHA),
        ("readdir_names sig", c.contains("int mx_readdir_names(mx_fs_t *fs, const mx_inode_t *dir, mx_dirent_fn cb, void *ctx)")),
        ("readdir sparse skip", c.contains("if (z == 0)") && c.contains("sparse hole: no entries")),
        ("readdir ino skip", c.contains("if (ino == 0)")),
        ("readdir early stop", c.contains("if (cb(ctx, &ent) != 0)")),
        ("header names fn", h.contains("int mx_readdir_names(mx_fs_t *fs, const mx_inode_t *dir, mx_dirent_fn cb, void *ctx);")),
        ("shellsort gap init", p.contains("lda   ENTRYCOUNT") && p.contains("sta   SORTGAP")),
        ("shellsort unsigned lim", p.contains("sta   SORTLIM") && p.contains("cmp   SORTJ")),
        ("shellsort tie break", p.contains("cmp   SORTKEY") && p.contains("bcc   :place")),
        ("shellsort gap halve", p.contains(":nextgap") && p.contains("lsr   a")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match ls_tree() {
        Ok(t) => ls_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

const SHELLSORT_INC: &str = r##"/* Shellsort transcription of 0033 asm SORTENTRIES (u8 registers):
 * gap = n/2 halved per pass; inner bound SORTLIM = i-gap compared
 * unsigned (lim < j places); ENTCMP tie (0) broken by original
 * record index ascending. ENTCMP contract per patch comments:
 * $FF/(-1) key before, $01/(+1) key after, 0 tie; -r reverses
 * non-ties only. */
typedef struct { char name[32]; uint32_t mtime; } lsent_t;
static int ls_name_cmp(const char *a, const char *b) {
    unsigned i = 0;
    while (a[i] && b[i]) {
        if (a[i] != b[i]) return (unsigned char)a[i] < (unsigned char)b[i] ? -1 : 1;
        i++;
    }
    if (a[i] == b[i]) return 0;
    return a[i] ? 1 : -1;
}
static int ls_fold_cmp(const char *a, const char *b) {
    unsigned i = 0;
    for (;;) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return ca < cb ? -1 : 1;
        if (!ca) return 0;
        i++;
    }
}
static int ls_entcmp(const lsent_t *key, const lsent_t *other, int tmode, int rev) {
    int c;
    if (tmode) {
        if (key->mtime != other->mtime)
            c = key->mtime > other->mtime ? -1 : 1;
        else
            c = ls_fold_cmp(key->name, other->name);
    } else {
        c = ls_name_cmp(key->name, other->name);
    }
    if (rev && c != 0) c = -c;
    return c;
}
static unsigned long ls_cmps, ls_shifts;
static void ls_shellsort(unsigned char *idx, unsigned n, const lsent_t *ents, int tmode, int rev) {
    unsigned char gap, i, j, lim, key;
    for (unsigned k = 0; k < n; k++) idx[k] = (unsigned char)k;
    if (n < 2) return;
    gap = (unsigned char)(n / 2);
    while (gap > 0) {
        for (i = gap; i < n; i++) {
            key = idx[i];
            lim = (unsigned char)(i - gap);
            j = lim;
            for (;;) {
                int c;
                if (lim < j) break;
                ls_cmps++;
                c = ls_entcmp(&ents[key], &ents[idx[j]], tmode, rev);
                if (c > 0) break;
                if (c == 0 && idx[j] < key) break;
                idx[(unsigned char)(j + gap)] = idx[j];
                ls_shifts++;
                j = (unsigned char)(j - gap);
            }
            idx[(unsigned char)(j + gap)] = key;
        }
        gap = (unsigned char)(gap >> 1);
    }
}
"##;

const DRIVER_C: &str = r##"/* Host driver: extracted mx_readdir_names + transcribed Shellsort. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "shellsort.inc"

#define MX_ZONE_SIZE 1024u
#define MX_DIRENT_SIZE 32u
#define MX_NAME_MAX 30u
#define MX_OK 0
#define MX_EIO (-5)
#define MX_ENOTDIR (-20)
#define MX_EINVAL (-22)

typedef struct {
    uint16_t mode; uint16_t nlinks; uint16_t uid; uint16_t gid;
    uint32_t size; uint32_t atime; uint32_t mtime; uint32_t ctime;
    uint32_t zone[10];
} mx_inode_t;
typedef struct {
    uint16_t ino;
    uint8_t name_len;
    char name[MX_NAME_MAX + 1];
} mx_dirent_t;
typedef struct { int dummy; } mx_fs_t;
typedef int (*mx_dirent_fn)(void *ctx, const mx_dirent_t *ent);

static int mx_is_dir(const mx_inode_t *d) { return (d->mode & 0040000u) != 0; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static unsigned char zonebufs[3][MX_ZONE_SIZE];
static uint32_t zone_nos[3];
static int mx_zone_at(mx_fs_t *fs, const mx_inode_t *dir, uint32_t b, uint32_t *z) {
    (void)fs; (void)dir;
    *z = zone_nos[b];
    return MX_OK;
}
static const uint8_t *mx_cache_get(mx_fs_t *fs, uint32_t z) {
    (void)fs;
    for (unsigned i = 0; i < 3; i++)
        if (zone_nos[i] == z) return zonebufs[i];
    return zonebufs[0];
}
#include "readdir_names.inc"

static uint32_t rng_s;
static unsigned rng_next(void) {
    rng_s = rng_s * 1103515245u + 12345u;
    return (rng_s >> 16) & 0x7fffu;
}
static uint32_t fnv(const unsigned char *p, unsigned n) {
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < n; i++) { h ^= p[i]; h *= 0x01000193u; }
    return h;
}

static const unsigned TAB_N[] = {0,1,2,17,64,200};
static const unsigned TAB_SEED[] = {1,7,42,99};
static const unsigned TAB_TMOD[] = {1,3,1000};
static const char *POOL[] = {"alpha","beta","gamma","delta","epsilon","zeta","eta","theta",
    "Alpha","BETA","a","z","file01","file02","file10","x.y","_under","0zero"};
static const char *POOLB[] = {"", "a", "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzz", "mid-name"};

static void line_s(unsigned p0,unsigned p1,unsigned p2,unsigned p3,unsigned p4) {
    static lsent_t ents[200];
    static unsigned char idx[200];
    unsigned n = TAB_N[p0];
    rng_s = TAB_SEED[p1] * 2654435761u + 97u;
    for (unsigned i = 0; i < n; i++) {
        const char *nm = p2 ? POOLB[i % 4] : POOL[rng_next() % 18];
        unsigned len = (unsigned)strlen(nm);
        if (len > 30) len = 30;
        memset(ents[i].name, 0, sizeof ents[i].name);
        memcpy(ents[i].name, nm, len);
        ents[i].mtime = rng_next() % TAB_TMOD[p3];
    }
    ls_cmps = 0; ls_shifts = 0;
    ls_shellsort(idx, n, ents, p4 >= 2, p4 == 1 || p4 == 3);
    printf("R S %u %u %u %u %u %u\n", n, ls_cmps, ls_shifts,
        n > 0 ? idx[0] : 0, n > 0 ? idx[n - 1] : 0,
        fnv(idx, n));
}

struct collect { unsigned count; uint32_t h; int first, last; unsigned stop; };
static int collect_cb(void *v, const mx_dirent_t *ent) {
    struct collect *c = v;
    if (c->count == 0) c->first = ent->name_len;
    c->last = ent->name_len;
    c->count++;
    for (unsigned k = 0; k < (unsigned)ent->name_len; k++) {
        c->h ^= (unsigned char)ent->name[k];
        c->h *= 0x01000193u;
    }
    c->h ^= (unsigned char)'\n';
    c->h *= 0x01000193u;
    return c->stop && c->count >= c->stop;
}

static const unsigned TAB_BLOCKS[] = {0,1,2,3};
static const unsigned TAB_STOP[] = {0,1,3};
static const unsigned BOUND[] = {0,1,29,30};

static void line_r(unsigned p0,unsigned p1,unsigned p2,unsigned p3,unsigned p4,unsigned p5) {
    unsigned nblocks = TAB_BLOCKS[p1];
    rng_s = TAB_SEED[p0] * 40503u + 13u;
    for (unsigned b = 0; b < 3; b++) {
        zone_nos[b] = (p2 == 2 || (p2 == 1 && b == 1)) ? 0 : 100 + b;
        memset(zonebufs[b], 0xEE, sizeof zonebufs[b]);
    }
    for (unsigned s = 0; s < nblocks * 32; s++) {
        unsigned char *slot = zonebufs[s / 32] + (s % 32) * 32;
        if (rng_next() % 4 == 0) {
            slot[0] = 0; slot[1] = 0;
            continue;
        }
        unsigned ino = rng_next() % 50 + 1;
        slot[0] = (unsigned char)ino;
        slot[1] = (unsigned char)(ino >> 8);
        unsigned len = p3 ? BOUND[s % 4] : rng_next() % 10;
        for (unsigned k = 0; k < len; k++) slot[2 + k] = (unsigned char)('a' + rng_next() % 26);
        if (len < 30) slot[2 + len] = 0;
    }
    mx_inode_t dir;
    memset(&dir, 0, sizeof dir);
    dir.mode = 0040000u;
    unsigned full = nblocks * 1024;
    dir.size = p5 == 2 ? 0 : (p5 == 1 && full > 16 ? full - 16 : full);
    struct collect c;
    memset(&c, 0, sizeof c);
    c.h = 0x811c9dc5u;
    c.first = -1; c.last = -1;
    c.stop = TAB_STOP[p4];
    mx_fs_t fs;
    int rc = mx_readdir_names(&fs, &dir, collect_cb, &c);
    printf("R D %d %u %u %d %d\n", rc, c.count, c.h, c.first, c.last);
}

int main(void) {
    char ln[256];
    while (fgets(ln, sizeof ln, stdin)) {
        unsigned a,b,c,d,e,f;
        if (sscanf(ln, "S %u %u %u %u %u", &a,&b,&c,&d,&e) == 5) line_s(a,b,c,d,e);
        else if (sscanf(ln, "D %u %u %u %u %u %u", &a,&b,&c,&d,&e,&f) == 6) line_r(a,b,c,d,e,f);
    }
    return 0;
}
"##;

// ---- mutations (needle-derived across pinned files + transcription) ----

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LsMut {
    Clean,
    SparseInvert,
    InoSkipInvert,
    NameBound,
    EarlyStopInvert,
    ZoneSlotBound,
    GapInit,
    GapHalve,
    TieBreakInvert,
    LimCmp,
    ReverseApply,
}

pub const LS_MUTATIONS: [LsMut; 10] = [
    LsMut::SparseInvert,
    LsMut::InoSkipInvert,
    LsMut::NameBound,
    LsMut::EarlyStopInvert,
    LsMut::ZoneSlotBound,
    LsMut::GapInit,
    LsMut::GapHalve,
    LsMut::TieBreakInvert,
    LsMut::LimCmp,
    LsMut::ReverseApply,
];

impl LsMut {
    fn tag(self) -> &'static str {
        match self {
            LsMut::Clean => "clean",
            LsMut::SparseInvert => "sparse-invert",
            LsMut::InoSkipInvert => "ino-skip-invert",
            LsMut::NameBound => "name-bound",
            LsMut::EarlyStopInvert => "early-stop-invert",
            LsMut::ZoneSlotBound => "zone-slot-bound",
            LsMut::GapInit => "gap-init",
            LsMut::GapHalve => "gap-halve",
            LsMut::TieBreakInvert => "tie-break-invert",
            LsMut::LimCmp => "lim-cmp",
            LsMut::ReverseApply => "reverse-apply",
        }
    }
    fn index(self) -> usize {
        match self {
            LsMut::Clean => 0,
            LsMut::SparseInvert => 1,
            LsMut::InoSkipInvert => 2,
            LsMut::NameBound => 3,
            LsMut::EarlyStopInvert => 4,
            LsMut::ZoneSlotBound => 5,
            LsMut::GapInit => 6,
            LsMut::GapHalve => 7,
            LsMut::TieBreakInvert => 8,
            LsMut::LimCmp => 9,
            LsMut::ReverseApply => 10,
        }
    }
    fn needle(self) -> (&'static str, &'static str) {
        match self {
            LsMut::SparseInvert => (
                "if (z == 0)\n            continue; /* sparse hole: no entries */",
                "if (z != 0) /* A2-1420 mutation */\n            continue; /* sparse hole: no entries */",
            ),
            LsMut::InoSkipInvert => (
                "                if (ino == 0)\n                    continue;",
                "                if (ino != 0) /* A2-1420 mutation */\n                    continue;",
            ),
            LsMut::NameBound => (
                "                for (i = 0; i < MX_NAME_MAX; ++i) {\n                    if (raw[2 + i] == 0)",
                "                for (i = 0; i < MX_NAME_MAX - 1; ++i) { /* A2-1420 mutation */\n                    if (raw[2 + i] == 0)",
            ),
            LsMut::EarlyStopInvert => (
                "if (cb(ctx, &ent) != 0)",
                "if (cb(ctx, &ent) == 0) /* A2-1420 mutation */",
            ),
            LsMut::ZoneSlotBound => (
                "off + MX_DIRENT_SIZE <= inzone",
                "off + MX_DIRENT_SIZE < inzone /* A2-1420 mutation */",
            ),
            LsMut::GapInit => (
                "gap = (unsigned char)(n / 2);",
                "gap = (unsigned char)(n / 3); /* A2-1420 mutation */",
            ),
            LsMut::GapHalve => (
                "gap = (unsigned char)(gap >> 1);",
                "gap = (unsigned char)(gap - 1); /* A2-1420 mutation */",
            ),
            LsMut::TieBreakInvert => (
                "if (c == 0 && idx[j] < key) break;",
                "if (c == 0 && idx[j] > key) break; /* A2-1420 mutation */",
            ),
            LsMut::LimCmp => (
                "if (lim < j) break;",
                "if (lim <= j) break; /* A2-1420 mutation */",
            ),
            LsMut::ReverseApply => (
                "if (rev && c != 0) c = -c;",
                "if (rev && c == 0) c = -c; /* A2-1420 mutation */",
            ),
            LsMut::Clean => ("", ""),
        }
    }
}

const MUT_SLOTS: usize = 11;

const CANDIDATES: [(&str, &str, bool); 5] = [
    ("minix_ro.c", REL_RO_C, true),
    ("minix_ro.h", REL_RO_H, false),
    ("host_test.c", REL_HOST_TEST, false),
    ("0033.patch", REL_PATCH, false),
    ("shellsort.inc", "", true),
];

fn extract_fn(src: &str, sig: &str) -> Result<String, String> {
    let start = src.find(sig).ok_or_else(|| format!("signature {sig:?} not found"))?;
    let brace = src[start..].find('{').ok_or("no opening brace")? + start;
    let mut depth = 0i32;
    for (i, ch) in src[brace..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(src[start..brace + i + 1].to_string());
                }
            }
            _ => {}
        }
    }
    Err("unterminated function".into())
}

fn build_exe(mode: LsMut) -> Result<PathBuf, String> {
    let tree = ls_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-ls-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut files: Vec<(String, String)> = Vec::new();
    for (name, rel, _used) in CANDIDATES {
        let content = if name == "shellsort.inc" {
            SHELLSORT_INC.to_string()
        } else {
            String::from_utf8_lossy(
                &std::fs::read(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))?,
            )
            .into_owned()
        };
        files.push((name.to_string(), content));
    }
    if mode != LsMut::Clean {
        let (needle, repl) = mode.needle();
        let mut hits: Vec<usize> = Vec::new();
        let mut total = 0usize;
        for (idx, (_, content)) in files.iter().enumerate() {
            let n = content.matches(needle).count();
            total += n;
            if n > 0 {
                hits.push(idx);
            }
        }
        if total != 1 || hits.len() != 1 {
            return Err(format!(
                "{} needle not unique across candidates ({} hits in {:?})",
                mode.tag(),
                total,
                hits.iter().map(|&i| files[i].0.as_str()).collect::<Vec<_>>()
            ));
        }
        let idx = hits[0];
        files[idx].1 = files[idx].1.replace(needle, repl);
    }
    let get = |name: &str| -> String {
        files.iter().find(|(n, _)| n == name).unwrap().1.clone()
    };
    let readdir_fn = extract_fn(
        &get("minix_ro.c"),
        "int mx_readdir_names(mx_fs_t *fs, const mx_inode_t *dir, mx_dirent_fn cb, void *ctx)",
    )?;
    std::fs::write(dir.join("readdir_names.inc"), readdir_fn).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("shellsort.inc"), get("shellsort.inc")).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("ls_driver");
    let inc = format!("-I{}", dir.display());
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-unused-variable", "-no-pie"])
        .arg(&inc)
        .arg(dir.join("driver.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc ls_shellsort_readdir ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: LsMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; MUT_SLOTS] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust models ----------------------------------------------

struct Rng(u32);

impl Rng {
    fn next(&mut self) -> u32 {
        self.0 = self.0.wrapping_mul(1103515245).wrapping_add(12345);
        (self.0 >> 16) & 0x7fff
    }
}

fn fnv32(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

const POOL: [&str; 18] = [
    "alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta", "theta", "Alpha", "BETA",
    "a", "z", "file01", "file02", "file10", "x.y", "_under", "0zero",
];
const POOLB: [&str; 4] = ["", "a", "zzzzzzzzzzzzzzzzzzzzzzzzzzzzzz", "mid-name"];

#[derive(Clone)]
struct Ent {
    name: Vec<u8>,
    mtime: u32,
}

fn name_cmp(a: &[u8], b: &[u8]) -> i32 {
    let n = a.len().min(b.len());
    for i in 0..n {
        if a[i] != b[i] {
            return if a[i] < b[i] { -1 } else { 1 };
        }
    }
    match a.len().cmp(&b.len()) {
        std::cmp::Ordering::Less => -1,
        std::cmp::Ordering::Equal => 0,
        std::cmp::Ordering::Greater => 1,
    }
}

fn fold_cmp(a: &[u8], b: &[u8]) -> i32 {
    let fold = |x: u8| -> u8 {
        if x.is_ascii_uppercase() {
            x - b'A' + b'a'
        } else {
            x
        }
    };
    let n = a.len().max(b.len());
    for i in 0..n {
        let ca = if i < a.len() { fold(a[i]) } else { 0 };
        let cb = if i < b.len() { fold(b[i]) } else { 0 };
        if ca != cb {
            return if ca < cb { -1 } else { 1 };
        }
        if ca == 0 {
            return 0;
        }
    }
    0
}

fn entcmp(key: &Ent, other: &Ent, tmode: bool, rev: bool) -> i32 {
    let mut c = 0i32;
    if tmode {
        if key.mtime != other.mtime {
            c = if key.mtime > other.mtime { -1 } else { 1 };
        } else {
            c = fold_cmp(&key.name, &other.name);
        }
    } else {
        c = name_cmp(&key.name, &other.name);
    }
    if rev && c != 0 {
        c = -c;
    }
    c
}

fn gen_entries(i: &LsInput) -> Vec<Ent> {
    let n = LS_NS[i.p0 as usize] as usize;
    let mut rng = Rng(LS_SEEDS[i.p1 as usize].wrapping_mul(2654435761).wrapping_add(97));
    let mut ents = Vec::new();
    for k in 0..n {
        let name: Vec<u8> = if i.p2 == 1 {
            POOLB[k % 4].as_bytes().to_vec()
        } else {
            POOL[(rng.next() % 18) as usize].as_bytes().to_vec()
        };
        let mtime = rng.next() % LS_TIMEMODS[i.p3 as usize];
        ents.push(Ent { name, mtime });
    }
    ents
}

fn shellsort_sim(ents: &[Ent], tmode: bool, rev: bool) -> (Vec<u8>, u64, u64) {
    let n = ents.len();
    let mut idx: Vec<u8> = (0..n).map(|k| k as u8).collect();
    let (mut cmps, mut shifts) = (0u64, 0u64);
    if n < 2 {
        return (idx, cmps, shifts);
    }
    let mut gap: u8 = (n / 2) as u8;
    while gap > 0 {
        let mut ii = gap;
        while (ii as usize) < n {
            let key = idx[ii as usize];
            let lim: u8 = ii.wrapping_sub(gap);
            let mut j: u8 = lim;
            loop {
                if lim < j {
                    break;
                }
                cmps += 1;
                let c = entcmp(&ents[key as usize], &ents[idx[j as usize] as usize], tmode, rev);
                if c > 0 {
                    break;
                }
                if c == 0 && idx[j as usize] < key {
                    break;
                }
                idx[(j.wrapping_add(gap)) as usize] = idx[j as usize];
                shifts += 1;
                j = j.wrapping_sub(gap);
            }
            idx[(j.wrapping_add(gap)) as usize] = key;
            ii = ii.wrapping_add(1);
        }
        gap >>= 1;
    }
    (idx, cmps, shifts)
}

fn m_s(i: &LsInput) -> String {
    let ents = gen_entries(i);
    let tmode = i.p4 >= 2;
    let rev = i.p4 == 1 || i.p4 == 3;
    let (idx, cmps, shifts) = shellsort_sim(&ents, tmode, rev);
    let n = ents.len();
    format!(
        "R S {} {} {} {} {} {}",
        n,
        cmps,
        shifts,
        if n > 0 { idx[0] } else { 0 },
        if n > 0 { idx[n - 1] } else { 0 },
        fnv32(&idx)
    )
}

fn m_r(i: &LsInput) -> String {
    let nblocks = LS_BLOCKS[i.p1 as usize] as usize;
    let mut rng = Rng(LS_SEEDS[i.p0 as usize].wrapping_mul(40503).wrapping_add(13));
    // Generate slots exactly as the driver does (draw order matters).
    #[derive(Clone)]
    struct Slot {
        present: bool,
        name: Vec<u8>,
    }
    let mut slots: Vec<Slot> = Vec::new();
    let bound = [0usize, 1, 29, 30];
    for s in 0..nblocks * 32 {
        if rng.next() % 4 == 0 {
            slots.push(Slot { present: false, name: Vec::new() });
            continue;
        }
        let _ino = rng.next() % 50 + 1;
        let len = if i.p3 == 1 {
            bound[s % 4]
        } else {
            (rng.next() % 10) as usize
        };
        let mut name = Vec::new();
        for _ in 0..len {
            name.push(b'a' + (rng.next() % 26) as u8);
        }
        slots.push(Slot { present: true, name });
    }
    let full = (nblocks * 1024) as u32;
    let dir_size = if i.p5 == 2 {
        0
    } else if i.p5 == 1 && full > 16 {
        full - 16
    } else {
        full
    };
    let stop = LS_STOPS[i.p4 as usize] as usize;
    let mut count = 0u32;
    let mut h: u32 = 0x811c9dc5;
    let mut first: i32 = -1;
    let mut last: i32 = -1;
    let mut rc: i32 = count as i32;
    // mx_readdir_names derives its block count from dir->size, not from
    // the provisioned zone array, so a zero-size directory scans nothing.
    let eff_blocks = ((dir_size + 1023) / 1024) as usize;
    'outer: for b in 0..eff_blocks {
        let zone_sparse = i.p2 == 2 || (i.p2 == 1 && b == 1);
        if zone_sparse {
            continue;
        }
        let base = (b * 1024) as u32;
        let mut inzone = dir_size - base;
        if inzone > 1024 {
            inzone = 1024;
        }
        let mut off = 0u32;
        while off + 32 <= inzone {
            let slot = &slots[b * 32 + (off / 32) as usize];
            if slot.present {
                if count == 0 {
                    first = slot.name.len() as i32;
                }
                last = slot.name.len() as i32;
                count += 1;
                for &ch in &slot.name {
                    h ^= ch as u32;
                    h = h.wrapping_mul(0x01000193);
                }
                h ^= b'\n' as u32;
                h = h.wrapping_mul(0x01000193);
                rc = count as i32;
                if stop > 0 && (count as usize) >= stop {
                    break 'outer;
                }
            }
            off += 32;
        }
    }
    if nblocks == 0 || dir_size == 0 {
        rc = 0;
    }
    format!("R D {} {} {} {} {}", rc, count, h, first, last)
}

fn ls_expected(inp: &LsInput) -> String {
    match inp.kind {
        0 => m_s(inp),
        _ => m_r(inp),
    }
}

fn ls_input_line(inp: &LsInput) -> String {
    match inp.kind {
        0 => format!("S {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4),
        _ => format!("D {} {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5),
    }
}

fn signature_for(inp: &LsInput) -> &'static str {
    match inp.kind {
        0 => "ls:shellsort",
        _ => "ls:readdir",
    }
}

// ---- per-case run ----

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct LsRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &LsCase, mode: LsMut) -> Result<LsRun, String> {
    if !pins_ok() {
        return Ok(LsRun {
            passed: false,
            failure_signature: Some("ls:pin".into()),
            transcript_sha: String::new(),
        });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        input.push_str(&ls_input_line(inp));
        input.push('\n');
        expected.push(ls_expected(inp));
    }
    static CTR: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-ls-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(LsRun {
            passed: false,
            failure_signature: Some("ls:driver_crash".into()),
            transcript_sha: String::new(),
        });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_LS_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("LS MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp).to_string());
            break;
        }
    }
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("ls:frame".into());
    }
    Ok(LsRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:08x}", fnv32(stdout.as_bytes())),
    })
}

pub fn run_ls(case: &LsCase, mode: LsMut) -> Result<LsRun, String> {
    run_case(case, mode)
}

pub fn run_ls_clean(case: &LsCase, _mutate: bool) -> Result<LsRun, String> {
    run_case(case, LsMut::Clean)
}

/// One tripwire per mutation family in `LS_MUTATIONS`.
pub fn ls_witness_case() -> LsCase {
    LsCase {
        inputs: crate::case::ls_witness_inputs(),
    }
}

pub const LS_MAX: usize = crate::case::LS_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = ls_witness_case();
        assert!(case.in_support());
        let r = run_ls(&case, LsMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = ls_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in LS_MUTATIONS {
            let r = run_ls(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 2, "distinct signatures: {sigs:?}");
    }

    #[test]
    fn shellsort_matches_stable_sort_parity() {
        // The oracle property itself (no driver): transcribed Shellsort
        // order equals a stable sort by the same comparator.
        for inp in crate::case::ls_witness_inputs() {
            if inp.kind != 0 {
                continue;
            }
            let ents = gen_entries(&inp);
            let tmode = inp.p4 >= 2;
            let rev = inp.p4 == 1 || inp.p4 == 3;
            let (idx, _, _) = shellsort_sim(&ents, tmode, rev);
            let mut expect: Vec<u8> = (0..ents.len()).map(|k| k as u8).collect();
            expect.sort_by(|&a, &b| {
                let c = entcmp(&ents[a as usize], &ents[b as usize], tmode, rev);
                c.cmp(&0).then(a.cmp(&b))
            });
            assert_eq!(idx, expect, "parity failed for {inp:?}");
        }
    }
}
