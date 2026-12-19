//! ROCK-67 `spflash_direct_root` (A2-1344): pin the A2-1337
//! (`6a455f55`, `P0-SPFLASH-DIRECT-ROOT`) direct-Minix root-resolution
//! and fail-closed root-guard logic in `apps/maux/spflash_core.h`
//! (host-compiled unchanged) plus the exact `spflash --status`
//! reporting branch extracted verbatim from the pinned
//! `apps/maux/spflash.c` — both read-only at a2-1337, SHA-256 pinned.
//!
//! Pinned contracts:
//! 1. `spflash_dev_decode`/`spflash_devset`: SYS_DEVLIST bytes are
//!    maux `/dev/sNdM` device numbers (slot bits 4-6, bit 7 the
//!    drive); $00/$80 name no device, the first block slot seen wins,
//!    units collapse unique + ascending, and a list with no block
//!    device keeps the caller's fallback slot (hosted ProDOS).
//! 2. `spflash_resolve_root` fail-closed precedence: a non-synthetic
//!    ProDOS prefix missed in MLI_ONLINE names returns root unknown
//!    (never falls through); exactly one online unit is the root;
//!    otherwise the unique unit whose on-disk Minix v2 signature
//!    equals `maux_vstatfs("/")` wins, and 0 or >1 matches stay
//!    unknown. Anything unresolved is root unit -1.
//! 3. `spflash_guard_write`: target == resolved root is refused
//!    (`SP_GUARD_ROOT`) regardless of slot/unit numbering, unknown
//!    root is refused (`SP_GUARD_ROOT_UNKNOWN`), out-of-range targets
//!    are refused (`SP_GUARD_RANGE`); no silent allow path exists.
//! 4. `spflash --status`: prints `root unit <U> (slot <S>)`, returns
//!    rc 0 iff U > 0, and writes the "undeterminable" refusal to
//!    stderr when U < 0.

use crate::case::SdrCase;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// `apps/maux/spflash_core.h` at a2-1337 `6a455f55`.
const SDR_H_SHA: &str = "8e32350c061cd985c8d68f1e0626ea0ab2604e809ca91c0694c789b8e2b58946";
/// `apps/maux/spflash.c` at a2-1337 `6a455f55`.
const SDR_C_SHA: &str = "dc10753e39301548f74e74e0caf156fe39efc4903c207bdca31987ff053c7f24";

/// Resolve the pinned read-only a2-1337 tree (`$A2_SDR_TREE`, sibling
/// `a2-1337`, then the worktree root) by the A2-1337 markers.
pub fn sdr_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_SDR_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1337"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        let h = std::fs::read_to_string(p.join("apps/maux/spflash_core.h")).unwrap_or_default();
        let c = std::fs::read_to_string(p.join("apps/maux/spflash.c")).unwrap_or_default();
        if h.contains("static inline struct spflash_root spflash_resolve_root(")
            && h.contains("static inline unsigned spflash_devset(")
            && c.contains("return root.unit > 0 ? 0 : 1;")
        {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned A2-1337 spflash tree ({}); set A2_SDR_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned a2-1337 bytes.
pub fn sdr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let hb = std::fs::read(tree.join("apps/maux/spflash_core.h")).unwrap_or_default();
    let cb = std::fs::read(tree.join("apps/maux/spflash.c")).unwrap_or_default();
    let h = String::from_utf8_lossy(&hb).into_owned();
    let c = String::from_utf8_lossy(&cb).into_owned();
    vec![
        ("hdr_sha", crate::sha256::sha256_hex(&hb) == SDR_H_SHA),
        ("c_sha", crate::sha256::sha256_hex(&cb) == SDR_C_SHA),
        ("devdecode", h.contains("static inline int spflash_dev_decode(")),
        ("devset", h.contains("static inline unsigned spflash_devset(")),
        ("decode_slot_bits", h.contains("(b >> 4) & 7u")),
        ("resolve", h.contains("static inline struct spflash_root spflash_resolve_root(")),
        ("rule_name", h.contains("#define SP_ROOT_NAME   1")),
        ("rule_single", h.contains("#define SP_ROOT_SINGLE 2")),
        ("rule_geom", h.contains("#define SP_ROOT_GEOM   3")),
        ("geom_unique", h.contains("if (hits == 1) {")),
        ("fail_closed", h.contains("r.unit = -1;")),
        ("guard_root", h.contains("if (target_unit == root_unit)")),
        ("guard_unknown", h.contains("return SP_GUARD_ROOT_UNKNOWN;")),
        ("status_line", c.contains("spflash: root unit %d (slot %u); writable units 1..8 except root")),
        ("status_rc", c.contains("return root.unit > 0 ? 0 : 1;")),
        ("status_err", c.contains("spflash: root unit undeterminable: all writes refused")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| sdr_tree().map(|t| sdr_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// Extract the `if (status_only) { ... }` branch from the pinned
/// `spflash.c` **verbatim** (brace-balanced). It references `root.unit`
/// and `root.slot`, so the generated wrapper declares a `struct
/// spflash_root root` parameter of the same name.
fn extract_status_branch(src: &str) -> Result<String, String> {
    let needle = "if (status_only) {";
    let hits = src.matches(needle).count();
    if hits != 1 {
        return Err(format!("status branch not unique ({hits} hits)"));
    }
    let start = src.find(needle).ok_or("status branch missing")?;
    let mut depth = 0i32;
    for (i, b) in src.as_bytes()[start..].iter().enumerate() {
        match *b {
            b'{' => depth += 1,
            b'}' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(src[start..start + i + 1].to_string());
                }
            }
            _ => {}
        }
    }
    Err("unbalanced status branch".to_string())
}

/// One mutation of the pinned sources (temp copies only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SdrMut {
    Clean,
    DevSlotShift,
    DevSlotZero,
    DevsetFirstSlot,
    DevsetSlotFilter,
    DevsetDedup,
    DevsetSort,
    DevsetCap,
    RootNameFallthrough,
    RootSingleN,
    RootGeomUnique,
    SigEqualFreeb,
    SigEqualState,
    RootSigIndex,
    RootFallback,
    GuardRoot,
    StatusRc,
    StatusLine,
    StatusErr,
}

pub const SDR_MUTATIONS: [SdrMut; 18] = [
    SdrMut::DevSlotShift,
    SdrMut::DevSlotZero,
    SdrMut::DevsetFirstSlot,
    SdrMut::DevsetSlotFilter,
    SdrMut::DevsetDedup,
    SdrMut::DevsetSort,
    SdrMut::DevsetCap,
    SdrMut::RootNameFallthrough,
    SdrMut::RootSingleN,
    SdrMut::RootGeomUnique,
    SdrMut::SigEqualFreeb,
    SdrMut::SigEqualState,
    SdrMut::RootSigIndex,
    SdrMut::RootFallback,
    SdrMut::GuardRoot,
    SdrMut::StatusRc,
    SdrMut::StatusLine,
    SdrMut::StatusErr,
];

impl SdrMut {
    fn tag(self) -> &'static str {
        match self {
            SdrMut::Clean => "clean",
            SdrMut::DevSlotShift => "dev-slot-shift",
            SdrMut::DevSlotZero => "dev-slot-zero",
            SdrMut::DevsetFirstSlot => "devset-first-slot",
            SdrMut::DevsetSlotFilter => "devset-slot-filter",
            SdrMut::DevsetDedup => "devset-dedup",
            SdrMut::DevsetSort => "devset-sort",
            SdrMut::DevsetCap => "devset-cap",
            SdrMut::RootNameFallthrough => "root-name-fallthrough",
            SdrMut::RootSingleN => "root-single-n",
            SdrMut::RootGeomUnique => "root-geom-unique",
            SdrMut::SigEqualFreeb => "sig-equal-freeb",
            SdrMut::SigEqualState => "sig-equal-state",
            SdrMut::RootSigIndex => "root-sig-index",
            SdrMut::RootFallback => "root-fallback",
            SdrMut::GuardRoot => "guard-root",
            SdrMut::StatusRc => "status-rc",
            SdrMut::StatusLine => "status-line",
            SdrMut::StatusErr => "status-err",
        }
    }
    fn index(self) -> usize {
        match self {
            SdrMut::Clean => 0,
            SdrMut::DevSlotShift => 1,
            SdrMut::DevSlotZero => 2,
            SdrMut::DevsetFirstSlot => 3,
            SdrMut::DevsetSlotFilter => 4,
            SdrMut::DevsetDedup => 5,
            SdrMut::DevsetSort => 6,
            SdrMut::DevsetCap => 7,
            SdrMut::RootNameFallthrough => 8,
            SdrMut::RootSingleN => 9,
            SdrMut::RootGeomUnique => 10,
            SdrMut::SigEqualFreeb => 11,
            SdrMut::SigEqualState => 12,
            SdrMut::RootSigIndex => 13,
            SdrMut::RootFallback => 14,
            SdrMut::GuardRoot => 15,
            SdrMut::StatusRc => 16,
            SdrMut::StatusLine => 17,
            SdrMut::StatusErr => 18,
        }
    }
}

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

const DRIVER_C: &str = r##"
/* a2-ephyra spflash_direct_root driver (A2-1344): host-compiles the pinned
 * a2-1337 spflash_core.h plus the --status branch extracted verbatim from
 * the pinned spflash.c, then executes numeric ops from stdin:
 *   E <byte>                          -> R <ret> <slot> <unit>
 *   L <devhex|-> <fallback>           -> R <n> <slot> [u...]
 *   Y <volhex> <n1hex> <n2hex> <mvalid> <total> <freeb> <totali> <freei> <bs> <fdz> <state> <devhex> <fallback> <combo>
 *                                     -> R <unit> <slot> <via>
 *   Q <target> <same 14 fields as Y>  -> <status line> R <rc> <guard>
 *   G <target> <root>                 -> R <verdict>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spflash_core.h"

static unsigned unhex(const char *s, unsigned char *out, unsigned cap)
{
    unsigned n = 0;
    if (!strcmp(s, "-")) {
        out[0] = 0;
        return 0;
    }
    while (s[0] && s[1] && n < cap - 1) {
        unsigned v = 0;
        int k;
        for (k = 0; k < 2; ++k) {
            char c = s[k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        }
        out[n++] = (unsigned char)v;
        s += 2;
    }
    out[n] = 0;
    return n;
}

static void rd_str(const char *hex, char *out, unsigned cap)
{
    unsigned n = unhex(hex, (unsigned char *)out, cap);
    (void)n;
}

struct sdr_env {
    struct spflash_devset ds;
    struct spflash_sig mounted;
    struct spflash_sig sigs[SP_MAX_UNITS];
    char vol[64], n1[64], n2[64];
    unsigned combo;
};

static void env_parse(const char *line, int with_target, int *target, struct sdr_env *e)
{
    char vol[64] = {0}, n1[64] = {0}, n2[64] = {0}, devhex[64] = {0};
    unsigned mvalid = 0, fb = 0, combo = 0, bs = 0, fdz = 0, state = 0;
    unsigned long total = 0, freeb = 0, totali = 0, freei = 0;
    int n;
    if (with_target) {
        n = sscanf(line, "%*s %d %63s %63s %63s %u %lu %lu %lu %lu %u %u %u %63s %u %u",
                   target, vol, n1, n2, &mvalid, &total, &freeb, &totali, &freei,
                   &bs, &fdz, &state, devhex, &fb, &combo);
    } else {
        n = sscanf(line, "%*s %63s %63s %63s %u %lu %lu %lu %lu %u %u %u %63s %u %u",
                   vol, n1, n2, &mvalid, &total, &freeb, &totali, &freei,
                   &bs, &fdz, &state, devhex, &fb, &combo);
    }
    (void)n;
    rd_str(vol, e->vol, sizeof e->vol);
    rd_str(n1, e->n1, sizeof e->n1);
    rd_str(n2, e->n2, sizeof e->n2);
    memset(&e->mounted, 0, sizeof e->mounted);
    e->mounted.valid = mvalid ? 1 : 0;
    e->mounted.total_blocks = total;
    e->mounted.free_blocks = freeb;
    e->mounted.total_inodes = totali;
    e->mounted.free_inodes = freei;
    e->mounted.block_size = bs;
    e->mounted.first_data_zone = fdz;
    e->mounted.state = state;
    {
        unsigned char dev[16];
        unsigned ndev = unhex(devhex, dev, sizeof dev);
        spflash_devset(dev, ndev, fb, &e->ds);
    }
    e->combo = combo;
    {
        unsigned i;
        for (i = 0; i < SP_MAX_UNITS; i++) {
            if (i < 2) {
                unsigned st = (i == 0) ? (combo % 4) : ((combo / 4) % 4);
                e->sigs[i] = e->mounted;
                switch (st) {
                case 1: e->sigs[i].free_blocks += 1; break;
                case 2: e->sigs[i].state += 2; break;
                case 3: memset(&e->sigs[i], 0, sizeof e->sigs[i]); break;
                default: break;
                }
            } else {
                memset(&e->sigs[i], 0, sizeof e->sigs[i]);
            }
        }
    }
}

static int sdr_status(struct spflash_root root)
{
    int status_only = 1;
    (void)status_only;
    /* ---- verbatim from spflash.c main() at a2-1337 ---- */
__SDR_STATUS__
    /* ---- end verbatim ---- */
    return -99;
}

int main(void)
{
    static char line[4096];
    while (fgets(line, sizeof line, stdin)) {
        char op[4] = {0};
        if (sscanf(line, "%3s", op) != 1)
            continue;
        if (!strcmp(op, "E")) {
            unsigned byte = 0, slot = 0, unit = 0;
            int r;
            sscanf(line, "%*s %u", &byte);
            r = spflash_dev_decode(byte, &slot, &unit);
            printf("R %d %u %u\n", r, slot, unit);
        } else if (!strcmp(op, "L")) {
            char devhex[64] = {0};
            unsigned fb = 0;
            unsigned char dev[16];
            unsigned n, i;
            struct spflash_devset ds;
            sscanf(line, "%*s %63s %u", devhex, &fb);
            n = unhex(devhex, dev, sizeof dev);
            spflash_devset(dev, n, fb, &ds);
            printf("R %u %u", ds.n, ds.slot);
            for (i = 0; i < ds.n; i++)
                printf(" %u", ds.unit[i]);
            printf("\n");
        } else if (!strcmp(op, "Y") || !strcmp(op, "Q")) {
            struct sdr_env e;
            struct spflash_root r;
            int target = 0;
            env_parse(line, op[0] == 'Q', &target, &e);
            r = spflash_resolve_root(e.vol, e.n1, e.n2, &e.ds, &e.mounted, e.sigs);
            if (op[0] == 'Y') {
                printf("R %d %u %d\n", r.unit, r.slot, r.via);
            } else {
                int rc = sdr_status(r);
                printf("R %d %d\n", rc, spflash_guard_write(target, r.unit));
            }
        } else if (!strcmp(op, "G")) {
            int t = 0, root = 0;
            sscanf(line, "%*s %d %d", &t, &root);
            printf("R %d\n", spflash_guard_write(t, root));
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: SdrMut) -> Result<PathBuf, String> {
    let tree = sdr_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-sdr-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let hpath = tree.join("apps/maux/spflash_core.h");
    let cpath = tree.join("apps/maux/spflash.c");
    let mut h = std::fs::read_to_string(&hpath).map_err(|e| format!("read {}: {e}", hpath.display()))?;
    let csrc = std::fs::read_to_string(&cpath).map_err(|e| format!("read {}: {e}", cpath.display()))?;
    let mut st = extract_status_branch(&csrc)?;
    match mode {
        SdrMut::Clean => {}
        SdrMut::DevSlotShift => {
            h = patch(&h, "(b >> 4) & 7u", "(b >> 5) & 7u /* A2-1344 mutation */", "DevSlotShift")?;
        }
        SdrMut::DevSlotZero => {
            h = patch(&h, "if (!s)\n        return 0;", "if (s == 99u)\n        return 0; /* A2-1344 mutation */", "DevSlotZero")?;
        }
        SdrMut::DevsetFirstSlot => {
            h = patch(
                &h,
                "if (!seen) {\n            out->slot = s;\n            seen = 1;\n        }",
                "if (!seen) {\n            seen = 1;\n        }\n        out->slot = s; /* A2-1344 mutation */",
                "DevsetFirstSlot",
            )?;
        }
        SdrMut::DevsetSlotFilter => {
            h = patch(&h, "if (s != out->slot)\n            continue;", "/* A2-1344 mutation: slot filter removed */", "DevsetSlotFilter")?;
        }
        SdrMut::DevsetDedup => {
            h = patch(&h, "if (j == n && n < SP_MAX_UNITS)", "if (n < SP_MAX_UNITS) /* A2-1344 mutation */", "DevsetDedup")?;
        }
        SdrMut::DevsetSort => {
            h = patch(&h, "while (j > 0 && out->unit[j - 1] > v)", "while (j > 0 && out->unit[j - 1] < v) /* A2-1344 mutation */", "DevsetSort")?;
        }
        SdrMut::DevsetCap => {
            h = patch(&h, "n < SP_MAX_UNITS", "n < 1 /* A2-1344 mutation */", "DevsetCap")?;
        }
        SdrMut::RootNameFallthrough => {
            h = patch(
                &h,
                "        return r;\n    }\n    /* 2. The slot's only online unit is the mounted root. */",
                "        /* A2-1344 mutation: name miss falls through */\n    }\n    /* 2. The slot's only online unit is the mounted root. */",
                "RootNameFallthrough",
            )?;
        }
        SdrMut::RootSingleN => {
            h = patch(&h, "if (devset->n == 1) {", "if (devset->n >= 1) { /* A2-1344 mutation */", "RootSingleN")?;
        }
        SdrMut::RootGeomUnique => {
            h = patch(&h, "if (hits == 1) {", "if (hits >= 1) { /* A2-1344 mutation */", "RootGeomUnique")?;
        }
        SdrMut::SigEqualFreeb => {
            h = patch(&h, "a->free_blocks == b->free_blocks &&", "1 && /* A2-1344 mutation */", "SigEqualFreeb")?;
        }
        SdrMut::SigEqualState => {
            h = patch(&h, "a->state == b->state;", "1; /* A2-1344 mutation */", "SigEqualState")?;
        }
        SdrMut::RootSigIndex => {
            h = patch(
                &h,
                "if (sig[i].valid && spflash_sig_equal(&sig[i], mounted)) {",
                "if (sig[0].valid && spflash_sig_equal(&sig[0], mounted)) { /* A2-1344 mutation */",
                "RootSigIndex",
            )?;
        }
        SdrMut::RootFallback => {
            h = patch(
                &h,
                "    }\n    return r;\n}\n\nstatic inline void spflash_session_init",
                "    }\n    /* A2-1344 mutation: silent first-unit fallback */\n    r.unit = devset->n ? (int)devset->unit[0] : r.unit;\n    return r;\n}\n\nstatic inline void spflash_session_init",
                "RootFallback",
            )?;
        }
        SdrMut::GuardRoot => {
            h = patch(&h, "if (target_unit == root_unit)", "if (target_unit == root_unit + 100) /* A2-1344 mutation */", "GuardRoot")?;
        }
        SdrMut::StatusRc => {
            st = patch(&st, "return root.unit > 0 ? 0 : 1;", "return 0; /* A2-1344 mutation */", "StatusRc")?;
        }
        SdrMut::StatusLine => {
            st = patch(
                &st,
                "spflash: root unit %d (slot %u); writable units 1..8 except root",
                "spflash: ROOT unit %d (slot %u); writable units 1..8 except root /* A2-1344 mutation */",
                "StatusLine",
            )?;
        }
        SdrMut::StatusErr => {
            st = patch(
                &st,
                "spflash: root unit undeterminable: all writes refused",
                "spflash: root unit unknowable; all writes refused /* A2-1344 mutation */",
                "StatusErr",
            )?;
        }
    }
    std::fs::write(dir.join("spflash_core.h"), &h).map_err(|e| e.to_string())?;
    let driver = DRIVER_C.replace("__SDR_STATUS__", &st);
    std::fs::write(dir.join("driver.c"), driver).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("sdr_driver");
    let st_out = Command::new(&gcc)
        .args([
            "-std=c99",
            "-O1",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wno-unused-parameter",
            "-Wno-unused-function",
            "-no-pie",
        ])
        .arg("-I")
        .arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st_out.status.success() {
        return Err(format!(
            "gcc spflash_direct_root ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st_out.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: SdrMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 19] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- tables + independent Rust reference models (from the A2-1337 spec) ----

pub const SDR_VOL: [&str; 8] = ["", "MAUX", "maux", "MAU", "MAUX2", "MINIX", "OTHER", "X"];

pub const SDR_NAMES: [(&str, &str); 8] = [
    ("", ""),
    ("MAUX", "MINIX"),
    ("MAUX", ""),
    ("", "MAUX"),
    ("OTHER", "MINIX"),
    ("MINIX", "OTHER"),
    ("maux", "minix"),
    ("Y", "X"),
];

pub const SDR_DEV: [&[u8]; 8] = [
    &[0x70],
    &[0x70, 0xF0],
    &[0xF0, 0x70],
    &[0x70, 0x70],
    &[0x50],
    &[0x50, 0xF0],
    &[0x00, 0x80],
    &[0x00, 0x70, 0xF0, 0x00],
];

pub const SDR_FB: [u32; 3] = [5, 3, 7];

/// (vol idx, names idx, dev idx, mounted idx, sig combo).
pub const SDR_SCEN: [(u8, u8, u8, u8, u8); 20] = [
    (0, 0, 1, 0, 0),  // ambiguous both-match -> fail closed
    (0, 0, 1, 0, 4),  // unit1 matches, unit2 free-diff -> unit1 GEOM
    (0, 0, 1, 0, 1),  // unit1 free-diff, unit2 matches -> unit2 GEOM
    (0, 0, 1, 0, 2),  // unit1 state-diff, unit2 matches -> unit2 GEOM
    (0, 0, 0, 0, 0),  // single unit -> SINGLE
    (1, 1, 1, 0, 0),  // ProDOS name match unit1 -> NAME
    (1, 4, 0, 0, 0),  // name miss, single unit -> fail closed (no fallthrough)
    (0, 0, 1, 2, 0),  // unknown live mount -> fail closed
    (0, 0, 1, 0, 6),  // state/free-diff mix -> no unique match
    (0, 7, 5, 0, 0),  // slot 5 first, unit2 filtered -> GEOM unit1 slot5
    (0, 0, 5, 0, 0),  // slot 5 first -> GEOM unit1 slot5
    (1, 3, 4, 0, 0),  // name matches unit2 -> NAME unit2
    (0, 2, 2, 0, 0),  // F0/70 sort, both match -> fail closed
    (2, 2, 2, 0, 4),  // case-insensitive name -> NAME unit1
    (0, 0, 6, 0, 0),  // no block device -> fallback slot, fail closed
    (6, 6, 1, 1, 0),  // name miss with alternate mounted -> fail closed
    (0, 0, 3, 0, 0),  // duplicate devlist bytes -> SINGLE unit1
    (0, 0, 1, 3, 4),  // state-5 mount equals unit1 copy -> unit1 GEOM
    (1, 2, 1, 0, 0),  // exact case name match unit1 -> NAME
    (0, 0, 1, 1, 0),  // alternate mount, both copies -> fail closed
];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SdrSig {
    pub valid: bool,
    pub total_blocks: u64,
    pub free_blocks: u64,
    pub total_inodes: u64,
    pub free_inodes: u64,
    pub block_size: u32,
    pub first_data_zone: u32,
    pub state: u32,
}

pub fn mounted_cfg(idx: u8) -> Option<SdrSig> {
    let full = SdrSig {
        valid: true,
        total_blocks: 16384,
        free_blocks: 100,
        total_inodes: 1024,
        free_inodes: 900,
        block_size: 1024,
        first_data_zone: 26,
        state: 1,
    };
    match idx % 6 {
        0 => Some(full),
        1 => Some(SdrSig { total_blocks: 8192, free_blocks: 7, total_inodes: 512, free_inodes: 400, first_data_zone: 10, ..full }),
        2 => None,
        3 => Some(SdrSig { state: 5, ..full }),
        4 => Some(SdrSig { free_blocks: 0, free_inodes: 0, ..full }),
        _ => Some(SdrSig { total_blocks: 16, free_blocks: 1, total_inodes: 16, free_inodes: 8, first_data_zone: 4, ..full }),
    }
}

fn sig_state(m: &Option<SdrSig>, st: u8) -> Option<SdrSig> {
    match st % 4 {
        0 => *m,
        1 => m.map(|mut s| {
            s.free_blocks += 1;
            s
        }),
        2 => m.map(|mut s| {
            s.state += 2;
            s
        }),
        _ => None,
    }
}

pub fn sigs_from(combo: u8, mounted: &Option<SdrSig>, n: usize) -> Vec<Option<SdrSig>> {
    (0..n)
        .map(|i| match i {
            0 => sig_state(mounted, combo % 4),
            1 => sig_state(mounted, (combo / 4) % 4),
            _ => None,
        })
        .collect()
}

pub fn sig_equal(a: &SdrSig, b: &SdrSig) -> bool {
    a.valid
        && b.valid
        && a.total_blocks == b.total_blocks
        && a.free_blocks == b.free_blocks
        && a.total_inodes == b.total_inodes
        && a.free_inodes == b.free_inodes
        && a.block_size == b.block_size
        && a.first_data_zone == b.first_data_zone
        && a.state == b.state
}

/// (ret, slot, unit) of `spflash_dev_decode`.
pub fn decode_model(byte: u8) -> (u32, u32, u8) {
    let b = byte as u32;
    let s = (b >> 4) & 7;
    if s == 0 {
        return (0, 0, 0);
    }
    (1, s, if b & 0x80 != 0 { 2 } else { 1 })
}

/// (slot, units ascending) of `spflash_devset`.
pub fn devset_model(devs: &[u8], fallback: u32) -> (u32, Vec<u8>) {
    let mut slot = fallback;
    let mut seen = false;
    let mut units: Vec<u8> = Vec::new();
    for &d in devs {
        let (ret, s, u) = decode_model(d);
        if ret == 0 {
            continue;
        }
        if !seen {
            slot = s;
            seen = true;
        }
        if s != slot {
            continue;
        }
        if !units.contains(&u) && units.len() < 8 {
            units.push(u);
        }
    }
    units.sort_unstable();
    (slot, units)
}

pub fn match_vol_model(vol: &str, n1: &str, n2: &str) -> i32 {
    if vol.is_empty() {
        return -1;
    }
    for (i, name) in [n1, n2].iter().enumerate() {
        if name.is_empty() {
            continue;
        }
        if vol.eq_ignore_ascii_case(name) {
            return i as i32 + 1;
        }
    }
    -1
}

/// (unit, slot, via) of `spflash_resolve_root`.
pub fn resolve_model(
    vol: &str,
    n1: &str,
    n2: &str,
    slot: u32,
    units: &[u8],
    mounted: &Option<SdrSig>,
    sigs: &[Option<SdrSig>],
) -> (i32, u32, u32) {
    let mut unit: i32 = -1;
    let mut via: u32 = 0;
    if !vol.is_empty() {
        let m = match_vol_model(vol, n1, n2);
        if m > 0 {
            unit = m;
            via = 1;
        }
        return (unit, slot, via);
    }
    if units.len() == 1 {
        return (units[0] as i32, slot, 2);
    }
    if let Some(m) = mounted {
        let mut hits = 0u32;
        let mut hit: i32 = -1;
        for (i, &u) in units.iter().enumerate() {
            if let Some(s) = sigs.get(i).and_then(|x| *x) {
                if sig_equal(&s, m) {
                    hit = u as i32;
                    hits += 1;
                }
            }
        }
        if hits == 1 {
            unit = hit;
            via = 3;
        }
    }
    (unit, slot, via)
}

/// 0 ok, 1 range, 2 root, 3 root-unknown.
pub fn guard_model(target: i32, root: i32) -> u32 {
    if !(1..=8).contains(&target) {
        1
    } else if !(1..=8).contains(&root) {
        3
    } else if target == root {
        2
    } else {
        0
    }
}

/// `--status` return code: 0 iff the resolved root unit is positive.
pub fn status_rc_model(unit: i32) -> u32 {
    if unit > 0 {
        0
    } else {
        1
    }
}

fn hexs(bytes: &[u8]) -> String {
    if bytes.is_empty() {
        "-".to_string()
    } else {
        bytes.iter().map(|b| format!("{b:02x}")).collect()
    }
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn mounted_line(m: &Option<SdrSig>) -> String {
    match m {
        Some(s) => format!(
            "{} {} {} {} {} {} {} {}",
            s.valid as u32,
            s.total_blocks,
            s.free_blocks,
            s.total_inodes,
            s.free_inodes,
            s.block_size,
            s.first_data_zone,
            s.state
        ),
        None => "0 0 0 0 0 0 0 0".to_string(),
    }
}

fn signature_for(kind: u8) -> &'static str {
    match kind {
        0 => "sdr:decode",
        1 => "sdr:devset",
        2 => "sdr:resolve",
        3 => "sdr:status",
        _ => "sdr:guard",
    }
}

/// Coverage/class labels for the campaign aggregator.
pub fn sdr_classes(case: &SdrCase) -> Vec<&'static str> {
    let mut v: Vec<&'static str> = Vec::new();
    for inp in &case.inputs {
        v.push(match inp.kind {
            0 => "decode",
            1 => "devset",
            2 => "resolve",
            3 => "status",
            _ => "guard",
        });
        match inp.kind {
            1 => {
                if inp.a == 3 {
                    v.push("devset_dup");
                }
                if inp.a == 5 {
                    v.push("devset_mixed_slot");
                }
            }
            2 => {
                let vol = SDR_VOL[(inp.a % 8) as usize];
                let (n1, n2) = SDR_NAMES[(inp.b % 8) as usize];
                let dev = SDR_DEV[(inp.c % 8) as usize];
                let m = mounted_cfg(inp.d / 16);
                let (slot, units) = devset_model(dev, 5);
                let sigs = sigs_from(inp.d % 16, &m, units.len());
                let (unit, _s, _v) = resolve_model(vol, n1, n2, slot, &units, &m, &sigs);
                v.push(if unit < 0 { "fail_closed" } else { "resolved" });
            }
            3 => {
                let (vi, nmi, di, mi, combo) =
                    SDR_SCEN[inp.a as usize % SDR_SCEN.len()];
                let vol = SDR_VOL[vi as usize];
                let (n1, n2) = SDR_NAMES[nmi as usize];
                let dev = SDR_DEV[di as usize];
                let m = mounted_cfg(mi);
                let (slot, units) = devset_model(dev, 5);
                let sigs = sigs_from(combo, &m, units.len());
                let (unit, _s, _v) = resolve_model(vol, n1, n2, slot, &units, &m, &sigs);
                let target = inp.b as i32 - 1;
                v.push(if unit < 0 { "fail_closed" } else { "resolved" });
                if target == unit {
                    v.push("guard_root");
                }
            }
            _ => {}
        }
    }
    v.sort_unstable();
    v.dedup();
    v
}

/// Public run result for the campaign harness.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct SdrRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &SdrCase, mode: SdrMut) -> Result<SdrRun, String> {
    if !pins_ok() {
        return Ok(SdrRun { passed: false, failure_signature: Some("sdr:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected_out: Vec<String> = Vec::new();
    let mut expected_err = String::new();
    let mut groups: Vec<u8> = Vec::new();
    for inp in &case.inputs {
        groups.push(inp.kind);
        match inp.kind {
            0 => {
                let (ret, slot, unit) = decode_model(inp.a);
                input.push_str(&format!("E {}\n", inp.a));
                expected_out.push(format!("R {ret} {slot} {unit}"));
            }
            1 => {
                let dev = SDR_DEV[(inp.a % 8) as usize];
                let fb = SDR_FB[(inp.b % 3) as usize];
                let (slot, units) = devset_model(dev, fb);
                input.push_str(&format!("L {} {fb}\n", hexs(dev)));
                let mut line = format!("R {} {}", units.len(), slot);
                for u in &units {
                    line.push_str(&format!(" {u}"));
                }
                expected_out.push(line);
            }
            2 => {
                let vol = SDR_VOL[(inp.a % 8) as usize];
                let (n1, n2) = SDR_NAMES[(inp.b % 8) as usize];
                let dev = SDR_DEV[(inp.c % 8) as usize];
                let m = mounted_cfg(inp.d / 16);
                let combo = inp.d % 16;
                let (slot, units) = devset_model(dev, 5);
                let sigs = sigs_from(combo, &m, units.len());
                let (unit, rslot, via) = resolve_model(vol, n1, n2, slot, &units, &m, &sigs);
                input.push_str(&format!(
                    "Y {} {} {} {} {} 5 {combo}\n",
                    hexs(vol.as_bytes()),
                    hexs(n1.as_bytes()),
                    hexs(n2.as_bytes()),
                    mounted_line(&m),
                    hexs(dev)
                ));
                expected_out.push(format!("R {unit} {rslot} {via}"));
            }
            3 => {
                let (vi, nmi, di, mi, combo) = SDR_SCEN[inp.a as usize % SDR_SCEN.len()];
                let vol = SDR_VOL[vi as usize];
                let (n1, n2) = SDR_NAMES[nmi as usize];
                let dev = SDR_DEV[di as usize];
                let m = mounted_cfg(mi);
                let target = inp.b as i32 - 1;
                let (slot, units) = devset_model(dev, 5);
                let sigs = sigs_from(combo, &m, units.len());
                let (unit, rslot, _via) = resolve_model(vol, n1, n2, slot, &units, &m, &sigs);
                let rc = status_rc_model(unit);
                let g = guard_model(target, unit);
                input.push_str(&format!(
                    "Q {target} {} {} {} {} {} 5 {combo}\n",
                    hexs(vol.as_bytes()),
                    hexs(n1.as_bytes()),
                    hexs(n2.as_bytes()),
                    mounted_line(&m),
                    hexs(dev)
                ));
                expected_out.push(format!(
                    "spflash: root unit {unit} (slot {rslot}); writable units 1..8 except root"
                ));
                expected_out.push(format!("R {rc} {g}"));
                if unit < 0 {
                    expected_err.push_str("spflash: root unit undeterminable: all writes refused\n");
                }
            }
            _ => {
                let t = inp.a as i32 - 1;
                let r = inp.b as i32 - 1;
                input.push_str(&format!("G {t} {r}\n"));
                expected_out.push(format!("R {}", guard_model(t, r)));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-sdr-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(SdrRun { passed: false, failure_signature: Some("sdr:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected_out.len().max(actual.len()) {
        let e = expected_out.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_SDR_DEBUG").is_some() {
                eprintln!("SDR MISMATCH line {i}: expected {e:?} actual {a:?}");
            }
            let g = groups.get(i).copied().unwrap_or(4);
            failure = Some(signature_for(g).to_string());
            break;
        }
    }
    if failure.is_none() && stderr != expected_err {
        failure = Some("sdr:status".to_string());
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    Ok(SdrRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_sdr(case: &SdrCase, mode: SdrMut) -> Result<SdrRun, String> {
    run_case(case, mode)
}

pub fn run_sdr_clean(case: &SdrCase, _mutate: bool) -> Result<SdrRun, String> {
    run_case(case, SdrMut::Clean)
}

pub fn sdr_witness_case() -> SdrCase {
    SdrCase { inputs: crate::case::sdr_witness_inputs() }
}

/// Per-mutant audit row (A2-1518 retrofit, matching the `hn:`/`ahp:`
/// structured audit shape): one row per mutant with its kill reason.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct SdrMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn sdr_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("run-error:") {
        "run-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `<prefix>: mutation <tag> killed=<bool> sig=<kind>`.
pub fn sdr_audit_line(a: &SdrMutantAudit) -> String {
    format!("sdr: mutation {} killed={} sig={}", a.mutant, a.killed, sdr_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn sdr_mutation_audit() -> Vec<SdrMutantAudit> {
    static A: OnceLock<Vec<SdrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = sdr_witness_case();
        let mut v = Vec::new();
        for m in SDR_MUTATIONS {
            let tag = m.tag();
            let (killed, by) = match run_sdr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("run-error:{e}")),
            };
            v.push(SdrMutantAudit {
                mutant: tag.to_string(),
                family: tag.split('-').next().unwrap_or("").to_string(),
                killed,
                killed_by: by,
            });
        }
        v
    }).clone()
}

/// Audit JSON must not use the reserved `a2-ephyra-` /tmp prefix.
pub fn write_audit_json(audit: &[SdrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

pub const SDR_MAX: usize = crate::case::SDR_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = sdr_witness_case();
        assert!(case.in_support());
        let r = run_sdr(&case, SdrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn all_mutations_kill_on_witness() {
        let case = sdr_witness_case();
        for m in SDR_MUTATIONS {
            let r = run_sdr(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
        }
    }
}
