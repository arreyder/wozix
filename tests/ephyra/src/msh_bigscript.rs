//! ROCK Slice 163 `msh_bigscript_4k_buffer_contract` (A2-1761): pin
//! A2-1749 (`5c1c0ec6`, msh >2 KiB script fix). Per-key
//! observables: the one-shot `SCR_MAX 4096` pre-allocation in
//! `slurp_fd(fd, 1)` (one allocation vs streaming doubling growth
//! 161+322+...), heap-out inside the read loop reported through
//! the caller's `oom_ctx` as `<file>: script too large` + `_exit(1)`
//! at both call sites (`.` builtin and argv script), the xmalloc
//! guard polarity, the 128-byte read chunk count, fd>=3
//! normalization (mask `& 0x7F`, CR->LF), and the zero-page
//! promotions from the same commit. Mutants anchor on pinned
//! lines; each dies by a model-line mismatch whose fallback
//! emits the mutant's literal bytes.
use crate::case::{Bs4Case, Bs4Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const BS4_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const BS4_MSH_SHA: &str = "e92d2f5089a9990a04f17f96d2e3b1dfd05304818be79dbd7e0f9716b0274134";
pub const BS4_TEST_SHA: &str = "1d46fbbe0bbdddd68756cde2142be4d87387c36678d1a69274c5e4ef84adca85";
pub const BS4_MAME_SHA: &str = "b4c23f91a146a8bbdd20b0561bb479e3090a19e9a75e844542ccfd99a851e790";
pub const BS4_BIG_SHA: &str = "516dba674dbcec409092d293dc6ce6309b0aa6dc647154f1594e42c24da1f2e5";
pub const BS4_CHECK_SHA: &str = "1b89dc1023ce8fd92e87ab500bec74af3872922a0a3cbf973ecd4a1550f51143";

const REL_MSH: &str = "apps/maux/msh.c";
const REL_TEST: &str = "scripts/test-msh-bigscript.py";
const REL_MAME: &str = "scripts/test-a21749-mame.sh";
const REL_BIG: &str = "scripts/a21749-big.msh";
const REL_CHECK: &str = "scripts/a21749-check.msh";

fn bs4_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MSH, sha: BS4_MSH_SHA }, PinFile { rel: REL_TEST, sha: BS4_TEST_SHA },
        PinFile { rel: REL_MAME, sha: BS4_MAME_SHA }, PinFile { rel: REL_BIG, sha: BS4_BIG_SHA },
        PinFile { rel: REL_CHECK, sha: BS4_CHECK_SHA },
    ]
}
fn bs4_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_BS4_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1749")); }
    cands.push(root);
    cands
}
pub fn bs4_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&bs4_candidates(), BS4_REV, &bs4_files()) }

#[derive(Clone, Copy)]
pub struct Bs4Flags {
    pub scr_max: bool, pub oom_set_dot: bool, pub oom_set_argv: bool,
    pub err_text: bool, pub xmalloc_guard: bool, pub script_flag: bool,
    pub read_chunk: bool, pub fd_norm: bool,
    pub zp_vars: bool, pub zp_funcs: bool, pub zp_exit: bool, pub zp_lastbg: bool,
    pub test_names: bool,
}
impl Bs4Flags {
    pub fn clean() -> Self { Self {
        scr_max: true, oom_set_dot: true, oom_set_argv: true,
        err_text: true, xmalloc_guard: true, script_flag: true,
        read_chunk: true, fd_norm: true,
        zp_vars: true, zp_funcs: true, zp_exit: true, zp_lastbg: true,
        test_names: true,
    } }
}

fn expected_line(i: &Bs4Input) -> String { model_line(&Bs4Flags::clean(), i) }

// Heap model for slurp_fd: script=1 pre-allocates SCR_MAX once
// (bump allocator: total bytes handed out is what matters on the
// capped guest heap); script=0 streams with doubling growth
// 161, 322, 644, ... (SB init), costing the sum of every buffer.
fn slurp_cost(f: &Bs4Flags, len: u32, heap: u32, via_dot: bool) -> String {
    let scr_max = if f.scr_max { 4096 } else { 2048 };
    let script1 = if via_dot { f.oom_set_dot } else { f.oom_set_argv };
    let prealloc = script1 && (via_dot || f.script_flag);
    let (allocs, total): (u32, u32) = if prealloc {
        // one SCR_MAX alloc; growth doublings only past SCR_MAX to fit len
        let mut n = 1u32; let mut tot = scr_max; let mut cap = scr_max;
        while cap < len { cap *= 2; tot += cap; n += 1; }
        (n, tot)
    } else {
        let mut n = 0u32; let mut tot = 0u32; let mut cap = 161u32;
        loop { n += 1; tot += cap; if cap >= len { break; } cap *= 2; }
        (n, tot)
    };
    if total <= heap {
        format!("ok allocs={allocs} total={total}")
    } else if script1 && f.xmalloc_guard {
        let txt = if f.err_text { ": script too large" } else { ": too large" };
        format!("toolarge file={}{txt} allocs={allocs}", if via_dot { "dot.msh" } else { "big.msh" })
    } else {
        format!("oom allocs={allocs} total={total}")
    }
}
fn model_line(f: &Bs4Flags, i: &Bs4Input) -> String {
    match i.kind {
        0 => {
            let len = [100u32, 2048, 3584, 4096, 8192][i.p0 as usize];
            let heap = [4096u32, 8192, 65536][i.p1 as usize];
            let s = slurp_cost(f, len, heap, i.p2 == 1);
            format!("k0 len={len} heap={heap} dot={} {s}", i.p2)
        }
        1 => {
            // diagnostic polarity: ctx set + guard -> named; else bare.
            let ctx = i.p0 == 1;
            let named = ctx && f.xmalloc_guard && (if i.p1 == 1 { f.oom_set_dot } else { f.oom_set_argv });
            let txt = if named {
                if f.err_text { "file: script too large" } else { "file: too large" }
            } else { "msh: oom" };
            format!("k1 ctx={} dot={} out=[{txt}]", i.p0, i.p1)
        }
        2 => {
            let len = [100u32, 128, 2553, 8192][i.p0 as usize];
            let chunk = if f.read_chunk { 128 } else { 64 };
            format!("k2 len={len} reads={}", (len + chunk - 1) / chunk)
        }
        3 => {
            // fd >= 3 normalization: mask & 0x7F then CR(0x0D) -> LF.
            let fd = [0u32, 2, 3, 4][i.p0 as usize];
            let b = [0x0Du32, 0xFF][i.p1 as usize];
            let norm = if f.fd_norm { fd >= 3 } else { fd > 3 };
            let out = if norm {
                let c = b & 0x7F;
                if c == 0x0D { 0x0A } else { c }
            } else { b };
            format!("k3 fd={fd} byte={b:#04x} out={out:#04x}")
        }
        4 => {
            let (var, saving, on) = match i.p0 {
                0 => ("vars", 4u32, f.zp_vars),
                1 => ("funcs", 4, f.zp_funcs),
                2 => ("exit_code", 2, f.zp_exit),
                _ => ("last_bg", 2, f.zp_lastbg),
            };
            let size = 46591 + if on { 0 } else { saving };
            format!("k4 var={var} size={size} over={}", if size > 46592 { 1 } else { 0 })
        }
        _ => {
            let tok = if f.test_names { "big8k-names" } else { "big8k-missing" };
            format!("k5 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Bs4Mut {
    Clean, ScrMax, OomSetDot, OomSetArgv, ErrText, XmallocGuard, ScriptFlag,
    ReadChunk, FdNorm, ZpVars, ZpFuncs, ZpExit, ZpLastBg, TestNames,
}
pub const BS4_MUTATIONS: [Bs4Mut; 13] = [
    Bs4Mut::ScrMax, Bs4Mut::OomSetDot, Bs4Mut::OomSetArgv, Bs4Mut::ErrText,
    Bs4Mut::XmallocGuard, Bs4Mut::ScriptFlag, Bs4Mut::ReadChunk, Bs4Mut::FdNorm,
    Bs4Mut::ZpVars, Bs4Mut::ZpFuncs, Bs4Mut::ZpExit, Bs4Mut::ZpLastBg, Bs4Mut::TestNames,
];
impl Bs4Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            Bs4Mut::Clean => "clean", Bs4Mut::ScrMax => "scr-max", Bs4Mut::OomSetDot => "oom-set-dot",
            Bs4Mut::OomSetArgv => "oom-set-argv", Bs4Mut::ErrText => "err-text", Bs4Mut::XmallocGuard => "xmalloc-guard",
            Bs4Mut::ScriptFlag => "script-flag", Bs4Mut::ReadChunk => "read-chunk", Bs4Mut::FdNorm => "fd-norm",
            Bs4Mut::ZpVars => "zp-vars", Bs4Mut::ZpFuncs => "zp-funcs", Bs4Mut::ZpExit => "zp-exit",
            Bs4Mut::ZpLastBg => "zp-lastbg", Bs4Mut::TestNames => "test-names",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            Bs4Mut::ScrMax | Bs4Mut::ScriptFlag => "slurp-alloc",
            Bs4Mut::OomSetDot | Bs4Mut::OomSetArgv | Bs4Mut::ErrText | Bs4Mut::XmallocGuard => "oom-diagnostic",
            Bs4Mut::ReadChunk | Bs4Mut::FdNorm => "read-loop",
            Bs4Mut::ZpVars | Bs4Mut::ZpFuncs | Bs4Mut::ZpExit | Bs4Mut::ZpLastBg => "zp-budget",
            _ => "test-scripts",
        }
    }
    fn index(&self) -> usize {
        match self {
            Bs4Mut::Clean => 0, Bs4Mut::ScrMax => 1, Bs4Mut::OomSetDot => 2, Bs4Mut::OomSetArgv => 3,
            Bs4Mut::ErrText => 4, Bs4Mut::XmallocGuard => 5, Bs4Mut::ScriptFlag => 6,
            Bs4Mut::ReadChunk => 7, Bs4Mut::FdNorm => 8, Bs4Mut::ZpVars => 9, Bs4Mut::ZpFuncs => 10,
            Bs4Mut::ZpExit => 11, Bs4Mut::ZpLastBg => 12, Bs4Mut::TestNames => 13,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: Bs4Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (Bs4Mut::Clean, _) => Ok(src.to_string()),
        (Bs4Mut::ScrMax, REL_MSH) => one(src, "#define SCR_MAX 4096", "#define SCR_MAX 2048"),
        (Bs4Mut::OomSetDot, REL_MSH) => one(src, "oom_ctx = av[1]; src = slurp_fd(fd, 1); oom_ctx = 0; close(fd);", "oom_ctx = 0; src = slurp_fd(fd, 1); oom_ctx = 0; close(fd);"),
        (Bs4Mut::OomSetArgv, REL_MSH) => one(src, "oom_ctx = argv[i]; src = slurp_fd(fd, 1); oom_ctx = 0; close(fd);", "oom_ctx = 0; src = slurp_fd(fd, 1); oom_ctx = 0; close(fd);"),
        (Bs4Mut::ErrText, REL_MSH) => one(src, "if (oom_ctx) err2(oom_ctx, \": script too large\");", "if (oom_ctx) err2(oom_ctx, \": too large\");"),
        (Bs4Mut::XmallocGuard, REL_MSH) => one(src, "if (oom_ctx) err2(oom_ctx, \": script too large\");", "if (!oom_ctx) err2(oom_ctx, \": script too large\");"),
        (Bs4Mut::ScriptFlag, REL_MSH) => one(src, "src = slurp_fd(fd, 1); oom_ctx = 0; close(fd);\n    }\n    if (src) {", "src = slurp_fd(fd, 0); oom_ctx = 0; close(fd);\n    }\n    if (src) {"),
        (Bs4Mut::ReadChunk, REL_MSH) => one(src, "while ((n = read(fd, fbuf, 128)) > 0) {", "while ((n = read(fd, fbuf, 64)) > 0) {"),
        (Bs4Mut::FdNorm, REL_MSH) => one(src, "if (fd >= 3) {", "if (fd > 3) {"),
        (Bs4Mut::ZpVars, REL_MSH) => one(src, "static MSH_ZP Var *vars;", "static Var *vars;"),
        (Bs4Mut::ZpFuncs, REL_MSH) => one(src, "static MSH_ZP Fn  *funcs;", "static Fn  *funcs;"),
        (Bs4Mut::ZpExit, REL_MSH) => one(src, "static MSH_ZP int exit_code, ret_code;", "static int exit_code, ret_code;"),
        (Bs4Mut::ZpLastBg, REL_MSH) => one(src, "static MSH_ZP pid_t last_bg;", "static pid_t last_bg;"),
        (Bs4Mut::TestNames, REL_TEST) => one(src, "check(\"8 KiB script: names the file\",", "check(\"8 KiB script: unnamed\","),
        _ => Ok(src.to_string()),
    }
}

struct Bs4Build { f: Bs4Flags }
fn build_at(tree: &Path, mode: Bs4Mut) -> Result<Bs4Build, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let msh = src(REL_MSH)?; let test = src(REL_TEST)?;
    let _mame = src(REL_MAME)?; let _big = src(REL_BIG)?; let _check = src(REL_CHECK)?;
    let f = Bs4Flags {
        scr_max: msh.contains("#define SCR_MAX 4096"),
        oom_set_dot: msh.contains("oom_ctx = av[1]; src = slurp_fd(fd, 1); oom_ctx = 0; close(fd);"),
        oom_set_argv: msh.contains("oom_ctx = argv[i]; src = slurp_fd(fd, 1); oom_ctx = 0; close(fd);"),
        err_text: msh.contains("\": script too large\""),
        xmalloc_guard: msh.contains("if (oom_ctx) err2(oom_ctx, \": script too large\");"),
        script_flag: msh.contains("src = slurp_fd(fd, 1); oom_ctx = 0; close(fd);\n    }\n    if (src) {"),
        read_chunk: msh.contains("while ((n = read(fd, fbuf, 128)) > 0) {"),
        fd_norm: msh.contains("if (fd >= 3) {"),
        zp_vars: msh.contains("static MSH_ZP Var *vars;"),
        zp_funcs: msh.contains("static MSH_ZP Fn  *funcs;"),
        zp_exit: msh.contains("static MSH_ZP int exit_code, ret_code;"),
        zp_lastbg: msh.contains("static MSH_ZP pid_t last_bg;"),
        test_names: test.contains("check(\"8 KiB script: names the file\","),
    };
    Ok(Bs4Build { f })
}
fn build(mode: Bs4Mut) -> Result<Bs4Build, String> { build_at(&bs4_tree()?, mode) }
fn build_for_bs4(mode: Bs4Mut) -> Result<&'static Bs4Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<Bs4Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=BS4_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match bs4_tree() { Ok(t) => bs4_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn bs4_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("msh.c sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == BS4_MSH_SHA),
        ("test-msh-bigscript.py sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == BS4_TEST_SHA),
        ("test-a21749-mame.sh sha", crate::sha256::sha256_hex(&rd(REL_MAME)) == BS4_MAME_SHA),
        ("a21749-big.msh sha", crate::sha256::sha256_hex(&rd(REL_BIG)) == BS4_BIG_SHA),
        ("a21749-check.msh sha", crate::sha256::sha256_hex(&rd(REL_CHECK)) == BS4_CHECK_SHA),
    ];
    match build_at(tree, Bs4Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Bs4Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_bs4(case: &Bs4Case, mode: Bs4Mut) -> Result<Bs4Run, String> {
    if !pins_ok() { return Err("msh_bigscript_4k_buffer_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("msh_bigscript_4k_buffer_contract: case out of support".into()); }
    let build = build_for_bs4(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("bs4:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(Bs4Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_bs4_clean(case: &Bs4Case, _mutate: bool) -> Result<Bs4Run, String> { run_bs4(case, Bs4Mut::Clean) }
pub fn bs4_witness_case() -> Bs4Case { Bs4Case { inputs: crate::case::bs4_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Bs4MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn bs4_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn bs4_audit_line(a: &Bs4MutantAudit) -> String { format!("bs4: mutation {} killed={} sig={}", a.mutant, a.killed, bs4_sig_kind(&a.killed_by)) }
pub fn bs4_mutation_audit() -> Vec<Bs4MutantAudit> {
    static A: OnceLock<Vec<Bs4MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = bs4_witness_case();
        BS4_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_bs4(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            Bs4MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[Bs4MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = bs4_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_bs4(&case, Bs4Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = bs4_mutation_audit();
        assert_eq!(audit.len(), BS4_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", bs4_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("bs4:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
