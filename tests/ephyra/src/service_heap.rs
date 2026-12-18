//! ROCK Slice 166 `service_heap_guard_and_reclaim_contract` (A2-1776): pin
//! A2-1769 (`34772528`, whose tree carries `4e60b8f2`'s fix) -- the
//! `service` fd-I/O conversion that restores its `$BE00` heap, plus the
//! `check-tool-stack.py` stdio low-heap guard.
//!
//! Per-key observables: `fd_slurp`'s bounded read loop, the "full: is
//! there more?" probe that reports the caller's too-large sentinel, the
//! NUL only when not full, `fd_spill`'s truncating open and partial-write
//! retry loop, the absence of stdio `FILE` reads in `service.c`, the
//! link-script `__heap_default_limit` wrap arithmetic (`$BF00 - $800 -
//! $BC8C -> $FA74`), the A2-1769 rule that a stdio-linking tool with an
//! unwrapped limit below `MIN_STDIO_HEAP` (1024) fails, the `llvm-nm`
//! defined-symbol scan, and playbook row 59's measured provenance.
//! Mutants anchor on pinned lines; each dies by a model-line mismatch.
use crate::case::{ShgCase, ShgInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const SHG_REV: &str = "ae85af9e";
pub const SHG_SERVICE_SHA: &str = "4cbc8b314525ba393150b3ecda9b566995402d06a59de2728fd1b67bd213f6bf";
pub const SHG_CHECK_SHA: &str = "dd0888b84c18f46995c17f6670d0c62724e3bf1ece9d8502576e8d6f2d698c59";
pub const SHG_TEST_SHA: &str = "d74bc0dc67dd704215cf32800db69d44b820f4dbd154c65bb86e39abf4bf3d57";
pub const SHG_MAME_SHA: &str = "b0d6a0e09778e66fff083fbc560ee92e7c92e11b51a93a3f57bf32a0cdaa2193";
pub const SHG_MSH_SHA: &str = "ba579c00c7fe06187a629809ba045c833266502765ca0c7378d2357b6f7a2894";
pub const SHG_PB_SHA: &str = "13096c5d7d7cdade876603fdfe32d4d6516d42f44730b086585d4fa0842b3d6e";

const REL_SERVICE: &str = "apps/maux/service.c";
const REL_CHECK: &str = "scripts/check-tool-stack.py";
const REL_TEST: &str = "scripts/test-maux-service.sh";
const REL_MAME: &str = "scripts/test-a21769-smoke-mame.sh";
const REL_MSH: &str = "scripts/a21769-service.msh";
const REL_PB: &str = "docs/architecture/maux-optimization-playbook.md";

const A_SLURP_OPEN: &str = "    int fd = open(path, O_RDONLY);";
const A_SLURP_BOUND: &str = "    while (n + 1 < cap) {";
const A_SLURP_EXTRA: &str = "        if (read(fd, &extra, 1) > 0)\n            n = cap;                    /* caller: too large */";
const A_SLURP_NUL: &str = "    if (n < cap)\n        buf[n] = '\\0';";
const A_SPILL_OPEN: &str = "    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);";
const A_SPILL_LOOP: &str = "    while (n) {\n        int w = write(fd, text, (unsigned)n);";
const A_STDIO_SYMS: &str = "STDIO_ALLOC_SYMS = ('fopen', 'fdopen', 'freopen', 'popen', 'tmpfile')";
const A_NM_TYPES: &str = "        if len(p) == 3 and p[1] in 'TtWwDdBb' and p[2] in STDIO_ALLOC_SYMS:";
const A_MIN_HEAP: &str = "MIN_STDIO_HEAP = 1024";
const A_RESERVE: &str = "STACK_RESERVE = 0x800";
const A_LIMIT_EXPR: &str = "    raw = stack - STACK_RESERVE - heap_start";
const A_STDIO_CHECK: &str = "        if links_stdio and limit < MIN_STDIO_HEAP:";
const A_PB_SERVICE: &str = "`service.bin` 39,607 → 35,411 B";
const A_TEST_NAME: &str = "[[ \"$a\" == \"$b\" ]] || { echo \"test-maux-service: $path byte mismatch\" >&2; exit 1; }";
const A_SMOKE_TAG: &str = "check $? \"service boot output has no 'cannot read /etc/rc.conf' [BE=$(rc_of BE)]\"";

fn shg_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SERVICE, sha: SHG_SERVICE_SHA },
        PinFile { rel: REL_CHECK, sha: SHG_CHECK_SHA },
        PinFile { rel: REL_TEST, sha: SHG_TEST_SHA },
        PinFile { rel: REL_MAME, sha: SHG_MAME_SHA },
        PinFile { rel: REL_MSH, sha: SHG_MSH_SHA },
        PinFile { rel: REL_PB, sha: SHG_PB_SHA },
    ]
}
fn shg_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_SHG_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1769"));
        cands.push(parent.join("a2-1770"));
    }
    cands.push(root);
    cands
}
pub fn shg_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&shg_candidates(), SHG_REV, &shg_files())
}

#[derive(Clone, Copy)]
pub struct ShgFlags {
    pub slurp_rdonly: bool,
    pub slurp_bound: bool,
    pub slurp_extra: bool,
    pub slurp_nul: bool,
    pub spill_flags: bool,
    pub spill_loop: bool,
    pub no_stdio_read: bool,
    pub stdio_syms: bool,
    pub nm_types: bool,
    pub min_stdio_heap: u32,
    pub reserve: u32,
    pub limit_expr: bool,
    pub stdio_polarity: bool,
    pub pb_row59: bool,
    pub test_named: bool,
    pub smoke_named: bool,
}
impl ShgFlags {
    pub fn clean() -> Self {
        Self {
            slurp_rdonly: true, slurp_bound: true, slurp_extra: true, slurp_nul: true,
            spill_flags: true, spill_loop: true, no_stdio_read: true,
            stdio_syms: true, nm_types: true, min_stdio_heap: 1024,
            reserve: 0x800, limit_expr: true, stdio_polarity: true,
            pb_row59: true, test_named: true, smoke_named: true,
        }
    }
}

/// `fd_slurp` over a content of `len` bytes and a `cap` buffer.
fn slurp(f: &ShgFlags, cap: usize, len: usize, more: bool) -> String {
    let bound = if f.slurp_bound { cap.saturating_sub(1) } else { cap };
    let mut n = 0usize;
    while n < bound && n < len { n += 1; }
    if n + 1 >= cap && f.slurp_extra && more { n = cap; }
    let full = n >= cap;
    let nul = if f.slurp_nul { n < cap } else { true };
    format!("slurp cap={cap} len={len} more={} n={n} too_large={} nul={}",
            more as u8, full as u8, nul as u8)
}

/// `fd_spill`: the open flags and whether the write retries partials.
fn spill(f: &ShgFlags, len: usize) -> String {
    let flags = if f.spill_flags { "O_WRONLY|O_CREAT|O_TRUNC" } else { "O_WRONLY" };
    let retry = if f.spill_loop { "partial" } else { "single" };
    format!("spill len={len} flags={flags} loop={retry}")
}

/// The link script's 16-bit `__heap_default_limit` (a size).
fn heap_limit(f: &ShgFlags, heap_start: u32, stack: u32) -> (u32, bool) {
    let raw = if f.limit_expr {
        stack as i64 - f.reserve as i64 - heap_start as i64
    } else {
        stack as i64 - heap_start as i64
    };
    ((raw & 0xFFFF) as u32, raw < 0)
}

/// A2-1769 verdict: `ok`, `fail` (stdio with a small unwrapped limit),
/// or `note` (a wrap on a tool that never allocates).
fn stdio_verdict(f: &ShgFlags, links_stdio: bool, heap_start: u32, stack: u32) -> &'static str {
    let (limit, wrapped) = heap_limit(f, heap_start, stack);
    let detected = links_stdio && f.stdio_syms && f.nm_types;
    if !wrapped {
        let bad = if f.stdio_polarity { limit < f.min_stdio_heap } else { limit > f.min_stdio_heap };
        if detected && bad { return "fail"; }
        return "ok";
    }
    "note"
}

fn expected_line(i: &ShgInput) -> String { model_line(&ShgFlags::clean(), i) }

fn model_line(f: &ShgFlags, i: &ShgInput) -> String {
    match i.kind {
        0 => {
            let (cap, len, more) = [(8usize, 8usize, false), (8, 4, false), (8, 8, true), (16, 15, true)][i.p0 as usize];
            format!("k0 {}", slurp(f, cap, len, more))
        }
        1 => format!("k1 {} rdonly={}", spill(f, [0usize, 12, 4096][i.p0 as usize]), f.slurp_rdonly),
        2 => {
            let (start, stack) = [(0xA676u32, 0xBF00u32), (0xBC8C, 0xBF00), (0xB7C8, 0xBF00)][i.p0 as usize];
            let (limit, wrapped) = heap_limit(f, start, stack);
            let margin = if wrapped { 0i64 } else { limit as i64 };
            format!("k2 start=${start:04X} limit=${limit:04X} wrapped={} margin={margin}",
                    wrapped as u8)
        }
        3 => {
            let (links, start, stack) = match i.p0 {
                0 => (true, 0xA676u32, 0xBF00u32),
                1 => (true, 0xBC8C, 0xBF00),
                2 => (false, 0xBC8C, 0xBF00),
                3 => (true, 0xB7C8, 0xBF00),
                4 => (true, 0xB600, 0xBF00),   // unwrapped 256 B: the A2-1769 fail
                _ => (true, 0xB3E0, 0xBF00),   // unwrapped 800 B: between 512 and 1024
            };
            format!("k3 links={} verdict={}", links as u8, stdio_verdict(f, links, start, stack))
        }
        4 => format!("k4 service_bin={} heap_start=$A676 limit=$108A margin=4234",
                     if f.pb_row59 { 35411 } else { 39607 }),
        _ => format!("k5 stdio_read={} test={} smoke={}",
                     if f.no_stdio_read { 0 } else { 1 },
                     if f.test_named { "named" } else { "unnamed" },
                     if f.smoke_named { "named" } else { "unnamed" }),
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum ShgMut {
    Clean, SlurpRdonly, SlurpBound, SlurpExtra, SlurpNul, SpillFlags, SpillLoop,
    StdioSyms, NmTypes, MinHeap, Reserve, LimitExpr, StdioPolarity, PbRow59, TestName, SmokeTag,
}
pub const SHG_MUTATIONS: [ShgMut; 15] = [
    ShgMut::SlurpRdonly, ShgMut::SlurpBound, ShgMut::SlurpExtra, ShgMut::SlurpNul,
    ShgMut::SpillFlags, ShgMut::SpillLoop, ShgMut::StdioSyms, ShgMut::NmTypes,
    ShgMut::MinHeap, ShgMut::Reserve, ShgMut::LimitExpr, ShgMut::StdioPolarity,
    ShgMut::PbRow59, ShgMut::TestName, ShgMut::SmokeTag,
];
impl ShgMut {
    pub fn tag(&self) -> &'static str {
        match self {
            ShgMut::Clean => "clean", ShgMut::SlurpRdonly => "slurp-rdonly",
            ShgMut::SlurpBound => "slurp-bound", ShgMut::SlurpExtra => "slurp-extra",
            ShgMut::SlurpNul => "slurp-nul", ShgMut::SpillFlags => "spill-flags",
            ShgMut::SpillLoop => "spill-loop", ShgMut::StdioSyms => "stdio-syms",
            ShgMut::NmTypes => "nm-types", ShgMut::MinHeap => "min-heap",
            ShgMut::Reserve => "reserve", ShgMut::LimitExpr => "limit-expr",
            ShgMut::StdioPolarity => "stdio-polarity", ShgMut::PbRow59 => "pb-row59",
            ShgMut::TestName => "test-name", ShgMut::SmokeTag => "smoke-tag",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            ShgMut::SlurpRdonly | ShgMut::SlurpBound | ShgMut::SlurpExtra | ShgMut::SlurpNul => "fd-slurp",
            ShgMut::SpillFlags | ShgMut::SpillLoop => "fd-spill",
            ShgMut::StdioSyms | ShgMut::NmTypes | ShgMut::MinHeap | ShgMut::Reserve
                | ShgMut::LimitExpr | ShgMut::StdioPolarity => "stdio-guard",
            _ => "provenance",
        }
    }
    fn index(&self) -> usize {
        match self {
            ShgMut::Clean => 0, ShgMut::SlurpRdonly => 1, ShgMut::SlurpBound => 2,
            ShgMut::SlurpExtra => 3, ShgMut::SlurpNul => 4, ShgMut::SpillFlags => 5,
            ShgMut::SpillLoop => 6, ShgMut::StdioSyms => 7, ShgMut::NmTypes => 8,
            ShgMut::MinHeap => 9, ShgMut::Reserve => 10, ShgMut::LimitExpr => 11,
            ShgMut::StdioPolarity => 12, ShgMut::PbRow59 => 13, ShgMut::TestName => 14,
            ShgMut::SmokeTag => 15,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: ShgMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (ShgMut::Clean, _) => Ok(src.to_string()),
        (ShgMut::SlurpRdonly, REL_SERVICE) => one(src, A_SLURP_OPEN, "    int fd = open(path, O_WRONLY);"),
        (ShgMut::SlurpBound, REL_SERVICE) => one(src, A_SLURP_BOUND, "    while (n < cap) {"),
        (ShgMut::SlurpExtra, REL_SERVICE) => one(src, A_SLURP_EXTRA,
            "        if (read(fd, &extra, 1) > 0)\n            n = cap - 1;                /* caller: too large */"),
        (ShgMut::SlurpNul, REL_SERVICE) => one(src, A_SLURP_NUL, "    buf[n] = '\\0';"),
        (ShgMut::SpillFlags, REL_SERVICE) => one(src, A_SPILL_OPEN,
            "    int fd = open(path, O_WRONLY, 0644);"),
        (ShgMut::SpillLoop, REL_SERVICE) => one(src, A_SPILL_LOOP,
            "    while (n) {\n        int w = (int)n; write(fd, text, (unsigned)n);"),
        (ShgMut::StdioSyms, REL_CHECK) => one(src, A_STDIO_SYMS,
            "STDIO_ALLOC_SYMS = ('fdopen', 'freopen', 'popen', 'tmpfile')"),
        (ShgMut::NmTypes, REL_CHECK) => one(src, A_NM_TYPES,
            "        if len(p) == 3 and p[1] in 'Tt' and p[2] in STDIO_ALLOC_SYMS:"),
        (ShgMut::MinHeap, REL_CHECK) => one(src, A_MIN_HEAP, "MIN_STDIO_HEAP = 512"),
        (ShgMut::Reserve, REL_CHECK) => one(src, A_RESERVE, "STACK_RESERVE = 0x400"),
        (ShgMut::LimitExpr, REL_CHECK) => one(src, A_LIMIT_EXPR, "    raw = stack - heap_start"),
        (ShgMut::StdioPolarity, REL_CHECK) => one(src, A_STDIO_CHECK,
            "        if links_stdio and limit > MIN_STDIO_HEAP:"),
        (ShgMut::PbRow59, REL_PB) => one(src, A_PB_SERVICE, "`service.bin` 39,607 → 35,410 B"),
        (ShgMut::TestName, REL_TEST) => one(src, A_TEST_NAME,
            "[[ \"$a\" == \"$b\" ]] || { echo \"test-maux-service: $path mismatch\" >&2; exit 1; }"),
        (ShgMut::SmokeTag, REL_MAME) => one(src, A_SMOKE_TAG,
            "check $? \"service boot output clean [BE=$(rc_of BE)]\""),
        _ => Ok(src.to_string()),
    }
}

struct ShgBuild { f: ShgFlags }
fn build_at(tree: &Path, mode: ShgMut) -> Result<ShgBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let service = src(REL_SERVICE)?;
    let check = src(REL_CHECK)?;
    let test = src(REL_TEST)?;
    let pb = src(REL_PB)?;
    let mame = src(REL_MAME)?;
    let _msh = src(REL_MSH)?;
    let f = ShgFlags {
        slurp_rdonly: service.contains(A_SLURP_OPEN),
        slurp_bound: service.contains(A_SLURP_BOUND),
        slurp_extra: service.contains(A_SLURP_EXTRA),
        slurp_nul: service.contains(A_SLURP_NUL),
        spill_flags: service.contains(A_SPILL_OPEN),
        spill_loop: service.contains(A_SPILL_LOOP),
        no_stdio_read: !service.contains("FILE *") && !service.contains("fread("),
        stdio_syms: check.contains(A_STDIO_SYMS),
        nm_types: check.contains(A_NM_TYPES),
        min_stdio_heap: if check.contains(A_MIN_HEAP) { 1024 } else { 512 },
        reserve: if check.contains(A_RESERVE) { 0x800 } else { 0x400 },
        limit_expr: check.contains(A_LIMIT_EXPR),
        stdio_polarity: check.contains(A_STDIO_CHECK),
        pb_row59: pb.contains(A_PB_SERVICE),
        test_named: test.contains(A_TEST_NAME),
        smoke_named: mame.contains(A_SMOKE_TAG),
    };
    Ok(ShgBuild { f })
}
fn build(mode: ShgMut) -> Result<ShgBuild, String> { build_at(&shg_tree()?, mode) }
fn build_for_shg(mode: ShgMut) -> Result<&'static ShgBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<ShgBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=SHG_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match shg_tree() { Ok(t) => shg_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn shg_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("service.c sha", crate::sha256::sha256_hex(&rd(REL_SERVICE)) == SHG_SERVICE_SHA),
        ("check-tool-stack.py sha", crate::sha256::sha256_hex(&rd(REL_CHECK)) == SHG_CHECK_SHA),
        ("test-maux-service.sh sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == SHG_TEST_SHA),
        ("test-a21769-smoke-mame.sh sha", crate::sha256::sha256_hex(&rd(REL_MAME)) == SHG_MAME_SHA),
        ("a21769-service.msh sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == SHG_MSH_SHA),
        ("playbook sha", crate::sha256::sha256_hex(&rd(REL_PB)) == SHG_PB_SHA),
    ];
    match build_at(tree, ShgMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ShgRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_shg(case: &ShgCase, mode: ShgMut) -> Result<ShgRun, String> {
    if !pins_ok() { return Err("service_heap_guard_and_reclaim_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("service_heap_guard_and_reclaim_contract: case out of support".into()); }
    let build = build_for_shg(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("shg:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(ShgRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_shg_clean(case: &ShgCase, _mutate: bool) -> Result<ShgRun, String> { run_shg(case, ShgMut::Clean) }
pub fn shg_witness_case() -> ShgCase { ShgCase { inputs: crate::case::shg_witness_inputs() } }

/// Branch-polarity truth table (A2-1747): the clean shape as one line.
pub fn shg_clean_shape() -> Result<String, String> {
    let b = build(ShgMut::Clean)?;
    let f = b.f;
    Ok(format!(
        "rdonly={} bound={} extra={} nul={} spillflags={} spillloop={} nostdio={} syms={} nm={} minheap={} reserve={:#x} expr={} polarity={} pb={} test={} smoke={}",
        f.slurp_rdonly, f.slurp_bound, f.slurp_extra, f.slurp_nul, f.spill_flags, f.spill_loop,
        f.no_stdio_read, f.stdio_syms, f.nm_types, f.min_stdio_heap, f.reserve, f.limit_expr,
        f.stdio_polarity, f.pb_row59, f.test_named, f.smoke_named
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ShgMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn shg_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn shg_audit_line(a: &ShgMutantAudit) -> String {
    format!("shg: mutation {} killed={} sig={}", a.mutant, a.killed, shg_sig_kind(&a.killed_by))
}
pub fn shg_mutation_audit() -> Vec<ShgMutantAudit> {
    static A: OnceLock<Vec<ShgMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = shg_witness_case();
        SHG_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_shg(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            ShgMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[ShgMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = shg_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_shg(&case, ShgMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = shg_mutation_audit();
        assert_eq!(audit.len(), SHG_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", shg_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("shg:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
