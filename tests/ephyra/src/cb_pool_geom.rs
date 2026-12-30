//! ROCK Slice 35 `cb_pool_geom` (A2-1265): pins the A2-1254 (`9e7f1c0`)
//! RamWorks data-pool geometry and the `cbank` live-pool / zero-pool
//! contract, differential against an independent Rust reference model.
//!
//! Pinned production invariants (read from `9e7f1c0`):
//!
//! * Geometry (`sdk/maux/include/bankmem.h`, kernel `SYS_POOL` patch
//!   0004): the pool is the probed RamWorks banks beyond the kernel's
//!   process free list -- `pool(b) = max(0, b - 48)` for `b` probed
//!   total banks. No pool on cards under 49 banks (`b <= 48` -> 0);
//!   16 banks (760 KiB) on a 64-bank 4 MiB RamWorks; 80 on the
//!   128-bank MAME model; 14 banks (665 KiB) on the A2-1254 direct
//!   live model, whose kernel probe reports 62 total banks. Each pool
//!   bank holds 190 pages (`$0200-$BFFF`, `BM_BANK_BYTES = 48640`);
//!   the printed KiB is `pool * 48640 / 1024` (integer floor).
//! * `cbank` bare (A2-1254): no argument adapts to the live pool --
//!   `want = st.banks` and only `free == want && mine == 0 &&
//!   pages_per_bank == 190` is required. The pre-fix build assumed 0
//!   and failed 3 checks on the live pool (see `BareAssumesZero`).
//! * `cbank N`: additionally requires the pool to be exactly `N`
//!   (`banks == want && free == want && mine == 0 && pages == 190`);
//!   a wrong `N` records `FAIL stat values` and `CBANK FAILED`.
//!   `want` is `(unsigned char)atoi(argv[1])`, so the parse wraps
//!   modulo 256 (`256` -> 0, `270` -> 14, `-1` -> 255, junk -> 0).
//! * Zero pool (`want == 0`): the run takes the graceful branch --
//!   `bm_alloc(1)` must fail `ENOMEM` -- and still prints
//!   `CBANK OK n checks` with exit 0.
//! * `cbank child`: allocates 2 banks and exits still holding them;
//!   the allocation result is ignored, so it exits 0 even with no pool.
//!
//! A source pin reads the real `cbank.c` / `bankmem.h` from the
//! A2-1254 revision tree (`$A2_CB_TREE`, the sibling `a2-1263`
//! worktree, then this repo once A2-1254 is merged) so the
//! transcription cannot drift. Checks: `geom`, `kib`, `pages`,
//! `atoi`, `bare_adapt`, `explicit_exact`, `zero_pool`, `child_hold`
//! and `replay`. Named mutations: `Reserve47` / `Reserve50` (the
//! reserve off by one either way; `Reserve50` is the `64 -> 14`
//! misreading), `BareAssumesZero` (the pre-A2-1254 bug), `Pages189`,
//! `BankBytes64K`, `NoU8Trunc`, `ExplicitZeroSkipsStat` and
//! `ChildNeedsPool`.

use crate::case::{CB_ARG_POOL, CbCase};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

/// Banks the kernel keeps for its process free list before any bank
/// reaches the data pool (`pool(b) = max(0, b - POOL_RESERVE)`).
pub const CB_POOL_RESERVE: u32 = 48;
/// Usable pages per pool bank: `$0200-$BFFF`.
pub const CB_PAGES_PER_BANK: u32 = 190;
/// `BM_BANK_BYTES`: 190 pages x 256 B.
pub const CB_BANK_BYTES: u32 = 48640;

/// The A2-1254 marker files the slice refuses to test without (a stale
/// tree would silently pin the pre-A2-1254 bare-`cbank` behaviour).
const CB_MARKERS: [(&str, &str); 3] = [
    ("apps/maux/cbank.c", "the live pool is the authority"),
    ("apps/maux/cbank.c", "pages_per_bank == 190"),
    ("sdk/maux/include/bankmem.h", "48640"),
];

/// Resolve the A2-1254 revision tree (`$A2_CB_TREE`, the sibling
/// `a2-1263` worktree, then this repo once A2-1254 is merged). Errors
/// when no candidate carries the A2-1254 markers.
pub fn cb_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_CB_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if cb_markers_ok(&p) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no A2-1254 revision tree ({}); set A2_CB_TREE",
        tried.join(", ")
    ))
}

fn cb_markers_ok(p: &Path) -> bool {
    CB_MARKERS.iter().all(|(f, needle)| {
        std::fs::read_to_string(p.join(f))
            .map(|t| t.contains(needle))
            .unwrap_or(false)
    })
}

/// The A2-1254 markers are really in the pinned tree.
pub fn cb_source_pin(tree: &Path) -> bool {
    cb_markers_ok(tree)
}

fn source_pin() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| cb_tree().map(|t| cb_source_pin(&t)).unwrap_or(false))
}

/// The argv pool (bare is the empty string's absence of an argument;
/// entry 0 is bare, the last entry is the `child` helper).
pub fn arg_pool() -> &'static [&'static str] {
    &CB_ARG_POOL
}

/// C `atoi` over the pool strings: leading whitespace, optional sign,
/// decimal digits, trailing junk ignored, no digits -> 0.
pub fn ref_atoi(s: &str) -> i64 {
    let b = s.as_bytes();
    let mut i = 0usize;
    while i < b.len() && matches!(b[i], b' ' | b'\t' | b'\n' | 0x0B | 0x0C | b'\r') {
        i += 1;
    }
    let mut neg = false;
    if i < b.len() && (b[i] == b'-' || b[i] == b'+') {
        neg = b[i] == b'-';
        i += 1;
    }
    let mut v: i64 = 0;
    let mut any = false;
    while i < b.len() && b[i].is_ascii_digit() {
        any = true;
        v = v.saturating_mul(10).saturating_add((b[i] - b'0') as i64);
        i += 1;
    }
    if !any {
        0
    } else if neg {
        -v
    } else {
        v
    }
}

/// Independent reference geometry: no pool at or below the 48-bank
/// reserve, one pool bank per probed bank beyond it.
pub fn ref_pool(banks: u32) -> u32 {
    if banks <= CB_POOL_RESERVE {
        0
    } else {
        banks - CB_POOL_RESERVE
    }
}

/// Independent reference KiB: `pool * 190 pages * 256 B / 1024`, floored.
/// 190*256/1024 = 190/4 exactly as a rational, so this is the same
/// integer division the guest prints, computed the other way round.
pub fn ref_kib(pool: u32) -> u32 {
    pool * CB_PAGES_PER_BANK / 4
}

/// What the guest's `(unsigned char)atoi(...)` yields.
pub fn ref_want_u8(s: &str) -> u32 {
    (ref_atoi(s) as u8) as u32
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CbMut {
    Clean,
    Reserve47,
    Reserve50,
    BareAssumesZero,
    Pages189,
    BankBytes64K,
    NoU8Trunc,
    ExplicitZeroSkipsStat,
    ChildNeedsPool,
}

/// One probe's guest-side outcome, transcribed from `cbank.c`.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CbOut {
    pub pool: u32,
    pub kib: u32,
    pub pages: u32,
    /// Effective `want` (live pool for bare, parsed `N` for explicit);
    /// `None` for the `child` helper.
    pub want: Option<u32>,
    pub stat_values_pass: bool,
    pub verdict_ok: bool,
    /// Banks the `child` helper exits still holding (0 otherwise).
    pub held: u32,
    pub exit_code: i32,
}

fn dut_pool(banks: u32, m: CbMut) -> u32 {
    let reserve = match m {
        CbMut::Reserve47 => 47,
        CbMut::Reserve50 => 50,
        _ => CB_POOL_RESERVE,
    };
    banks.saturating_sub(reserve)
}

fn run_one(banks: u32, arg: &str, m: CbMut) -> CbOut {
    let pool = dut_pool(banks, m);
    let pages = if m == CbMut::Pages189 { 189 } else { CB_PAGES_PER_BANK };
    let bank_bytes = if m == CbMut::BankBytes64K { 65536 } else { CB_BANK_BYTES };
    let kib = pool * bank_bytes / 1024;
    // A fresh stat before any allocation: every pool bank is free.
    let (free, mine) = (pool, 0u32);
    if arg == "child" {
        // `bm_alloc(2 * BM_BANK_BYTES); return 0;` -- result ignored.
        let held = if pool >= 2 { 2 } else { 0 };
        let exit_code = if m == CbMut::ChildNeedsPool && pool < 2 { 1 } else { 0 };
        return CbOut { pool, kib, pages, want: None, stat_values_pass: true, verdict_ok: exit_code == 0, held, exit_code };
    }
    let bare = arg.is_empty();
    let want = if bare {
        // A2-1254: the live pool is the authority. The mutation is
        // the pre-fix build, which kept `want = 0` from the parse.
        if m == CbMut::BareAssumesZero { 0 } else { pool }
    } else if m == CbMut::NoU8Trunc {
        ref_atoi(arg).max(0) as u32
    } else {
        ref_want_u8(arg)
    };
    let stat_values_pass = if bare {
        free == want && mine == 0 && pages == CB_PAGES_PER_BANK
    } else if m == CbMut::ExplicitZeroSkipsStat && want == 0 {
        true
    } else {
        pool == want && free == want && mine == 0 && pages == CB_PAGES_PER_BANK
    };
    CbOut {
        pool,
        kib,
        pages,
        want: Some(want),
        stat_values_pass,
        verdict_ok: stat_values_pass,
        held: 0,
        exit_code: if stat_values_pass { 0 } else { 1 },
    }
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct CbChecks {
    pub geom: bool,
    pub kib: bool,
    pub pages: bool,
    pub atoi: bool,
    pub bare_adapt: bool,
    pub explicit_exact: bool,
    pub zero_pool: bool,
    pub child_hold: bool,
    pub source_pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CbResult {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub checks: CbChecks,
    pub records: Vec<CbOut>,
    pub replay_identical: bool,
}

pub fn run_cb(case: &CbCase, m: CbMut) -> Result<CbResult, String> {
    if !case.in_support() {
        return Err("cb_pool_geom case out of support".into());
    }
    let run = |m: CbMut| -> Vec<CbOut> {
        case.inputs
            .iter()
            .map(|i| run_one(i.banks as u32, arg_pool()[i.arg as usize], m))
            .collect()
    };
    let dut = run(m);
    let replay_identical = dut == run(m);
    let mut checks = CbChecks { source_pin: source_pin(), replay: replay_identical, ..Default::default() };
    checks.geom = true;
    checks.kib = true;
    checks.pages = true;
    checks.atoi = true;
    checks.bare_adapt = true;
    checks.explicit_exact = true;
    checks.zero_pool = true;
    checks.child_hold = true;
    for (i, out) in dut.iter().enumerate() {
        let inp = &case.inputs[i];
        let banks = inp.banks as u32;
        let arg = arg_pool()[inp.arg as usize];
        let pool = ref_pool(banks);
        checks.geom &= out.pool == pool;
        checks.kib &= out.kib == ref_kib(pool);
        checks.pages &= out.pages == CB_PAGES_PER_BANK;
        if arg == "child" {
            let held = if pool >= 2 { 2 } else { 0 };
            checks.child_hold &= out.held == held && out.exit_code == 0 && out.want.is_none();
            continue;
        }
        if arg.is_empty() {
            // Bare: the live pool is the authority; a zero live pool
            // takes the ENOMEM branch and still passes.
            checks.bare_adapt &= out.want == Some(pool) && out.stat_values_pass && out.verdict_ok;
            checks.zero_pool &= pool != 0 || out.verdict_ok;
        } else {
            let want = ref_want_u8(arg);
            checks.atoi &= out.want == Some(want);
            let exact = pool == want;
            checks.explicit_exact &= out.stat_values_pass == exact && out.verdict_ok == exact;
            // Zero-pool grace: explicit 0 passes only on a real zero pool.
            checks.zero_pool &= want != 0 || out.verdict_ok == (pool == 0);
        }
    }
    if !checks.source_pin {
        // Without the pinned A2-1254 tree the transcription is
        // unanchored; fail closed rather than pass vacuously. The
        // campaign/test trees carry the markers (a2-1263 sibling).
        checks.geom = false;
    }
    let order: [(&'static str, bool); 9] = [
        ("geom", checks.geom),
        ("kib", checks.kib),
        ("pages", checks.pages),
        ("atoi", checks.atoi),
        ("bare_adapt", checks.bare_adapt),
        ("explicit_exact", checks.explicit_exact),
        ("zero_pool", checks.zero_pool),
        ("child_hold", checks.child_hold),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("cbpool:{n}"));
    Ok(CbResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        records: dut,
        replay_identical,
    })
}

pub fn run_cb_clean(case: &CbCase, mutate: bool) -> Result<CbResult, String> {
    run_cb(case, if mutate { CbMut::BareAssumesZero } else { CbMut::Clean })
}
