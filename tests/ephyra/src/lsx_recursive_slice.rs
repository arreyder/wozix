//! ROCK Slice 185 `lsx_recursive_slice_contract` (A2-1866): pin
//! A2-1857 (`2f2d95d2`) -- the `list_dir(path, depth, base)`
//! recursion invariant: `names[]`/`cells[]` are one shared store
//! sliced by absolute `base` across the recursion chain so a nested
//! listing can never clobber an outer level's pending siblings
//! (A2-1841 cells[] aliasing root cause), with depth-bounded
//! `path_pool[depth+1]` child paths and a shared truncation budget.
use crate::case::{LxrCase, LxrInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const LXR_REV: &str = "2f2d95d2";
pub const LXR_LSX_SHA: &str = "608ae9392e389da1bd72f2506a28aff3862444fd2075f64aaa3a28845c6e6829";
pub const LXR_CORE_SHA: &str = "3d209d5c68a6afd7f0d6f404c001d1ac87506e245a030c8a5091bc43417d0909";
pub const LXR_HOST_TEST_SHA: &str = "500fec096d89aa754b15b2d2e2b9b024e4bc53bd30a2f53de4f0eaadf6ceae38";
pub const LXR_PLAYBOOK_SHA: &str = "090bb6c2c36dccc7123fbba9761f2a33f81c99ae1224ca470a022184ee44af59";
pub const LXR_PY_SHA: &str = "12819808948fccd54563283d3ddf70feef5a8faff362cdecc730bdc8695ae1ca";

const REL_LSX: &str = "apps/maux/lsx.c";
const REL_CORE: &str = "apps/maux/lsx_core.h";
const REL_HOST_TEST: &str = "apps/maux/lsx_host_test.c";
const REL_PLAYBOOK: &str = "docs/architecture/maux-optimization-playbook.md";
const REL_PY: &str = "scripts/test-a21841-lsx.py";

const A_NEXT_BASE: &str = "int next = base, count, shown, truncated = 0, i;";
const A_CELLS_BASE: &str = "struct lx_cell *cl = cells + base;";
const A_DEPTH_GUARD: &str = "if (opts.recursive && lsx_depth_ok(depth + 1)) {";
const A_DEPTH_OK: &str = "return depth >= 0 && depth < LSX_MAX_DEPTH;";
const A_MAX_DEPTH: &str = "#define LSX_MAX_DEPTH   4";
const A_HEADER: &str = "if (opts.recursive && depth > 0) {";
const A_CHILD_BASE: &str = "list_dir(child, depth + 1, next);";
const A_SORT_SLICE: &str = "lsx_sort_cells(cl, count);";
const A_PATH_POOL: &str = "static char path_pool[LSX_MAX_DEPTH + 1][LSX_PATH_LEN];";

fn lxr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_LSX, sha: LXR_LSX_SHA },
        PinFile { rel: REL_CORE, sha: LXR_CORE_SHA },
        PinFile { rel: REL_HOST_TEST, sha: LXR_HOST_TEST_SHA },
        PinFile { rel: REL_PLAYBOOK, sha: LXR_PLAYBOOK_SHA },
        PinFile { rel: REL_PY, sha: LXR_PY_SHA },
    ]
}
fn lxr_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_LXR_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1841")); }
    cands.push(root);
    cands
}
pub fn lxr_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&lxr_candidates(), LXR_REV, &lxr_files())
}

#[derive(Clone)]
pub struct LxrFlags {
    pub next_base_ok: bool, pub cells_base_ok: bool, pub depth_guard_ok: bool,
    pub depth_ok_fn_ok: bool, pub max_depth: u32, pub header_ok: bool,
    pub child_base_ok: bool, pub sort_slice_ok: bool, pub path_pool_ok: bool,
    pub trunc_absolute_ok: bool, pub base_param_ok: bool,
}
impl LxrFlags {
    pub fn clean() -> Self {
        Self { next_base_ok: true, cells_base_ok: true, depth_guard_ok: true,
            depth_ok_fn_ok: true, max_depth: 4, header_ok: true,
            child_base_ok: true, sort_slice_ok: true, path_pool_ok: true,
            trunc_absolute_ok: true, base_param_ok: true }
    }
}
fn depth_ok(f: &LxrFlags, depth: i32) -> bool {
    if f.depth_ok_fn_ok { depth >= 0 && (depth as u32) < f.max_depth } else { depth >= 0 }
}
fn k0_model(f: &LxrFlags, p0: u32) -> String {
    // root count=3 at base0 -> child base 3; nested count2 -> base5.
    let (base, count) = match p0 { 0 => (0, 3), 1 => (3, 2), _ => (5, 4) };
    let next = if f.next_base_ok { base + count } else { count };
    format!("k0 case={p0} next_ck={} base_param={} child_ck={} base={base} count={count} child_base={next}", f.next_base_ok, f.base_param_ok, f.child_base_ok)
}
fn k1_model(f: &LxrFlags, p0: u32) -> String {
    // Outer pending siblings at slots [0..3] survive the child write
    // at [3..5] iff the child slice starts at base+count.
    let clobbered = p0 == 0 && !f.cells_base_ok;
    format!("k1 case={p0} cells_ck={} child_slice_start={} outer_intact={}",
            f.cells_base_ok, if f.cells_base_ok { 3 } else { 0 }, !clobbered)
}
fn k2_model(f: &LxrFlags, p0: u32) -> String {
    let depth = match p0 { 0 => 0, 1 => 3, 2 => 4, _ => -1 };
    format!("k2 case={p0} depth={depth} ok_fn={} depth_ok={} guard_ck={}",
            f.depth_ok_fn_ok, depth_ok(f, depth), f.depth_guard_ok)
}
fn k3_model(f: &LxrFlags, p0: u32) -> String {
    // Shared truncation budget: absolute next across chain <= 256.
    let (used, adding) = match p0 { 0 => (250u32, 3u32), 1 => (250, 10), _ => (0, 5) };
    let truncated = used + adding > 256;
    format!("k3 case={p0} used={used} adding={adding} truncated={truncated} depth_ck={} trunc_abs={}", f.depth_ok_fn_ok, f.trunc_absolute_ok)
}
fn k4_model(f: &LxrFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k4 case=0 recursive_depth2 header=true depth_ck={}", f.header_ok),
        1 => format!("k4 case=1 recursive_depth0 header=false multi_ops_header=true"),
        _ => format!("k4 case=2 plain_depth0 header=false"),
    }
}
fn k5_model(f: &LxrFlags, p0: u32) -> String {
    let (base, count) = (1u32, 3u32);
    format!("k5 case={p0} sort_ck={} slices_range=[{}..{}] sorted_globally=false",
            f.sort_slice_ok, if f.sort_slice_ok { base } else { 0 },
            if f.sort_slice_ok { base + count } else { 256 })
}
fn k6_model(f: &LxrFlags, p0: u32) -> String {
    let depth = match p0 { 0 => 0u32, 1 => 3, _ => 4 };
    format!("k6 case={p0} pool_ck={} depth={depth} child_slot={} max_depth={}",
            f.path_pool_ok, depth + 1, f.max_depth)
}
fn expected_line(i: &LxrInput) -> String { model_line(&LxrFlags::clean(), i) }
fn model_line(f: &LxrFlags, i: &LxrInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum LxrMut {
    Clean, NextBase, CellsBase, DepthGuard, DepthOkBound, MaxDepth, HeaderDepth,
    ChildBaseNext, SortSlice, PathPoolSlot, ChildDepth, TruncPerLevel, BaseParam,
}
pub const LXR_MUTATIONS: [LxrMut; 12] = [
    LxrMut::NextBase, LxrMut::CellsBase, LxrMut::DepthGuard, LxrMut::DepthOkBound,
    LxrMut::MaxDepth, LxrMut::HeaderDepth, LxrMut::ChildBaseNext, LxrMut::SortSlice,
    LxrMut::PathPoolSlot, LxrMut::ChildDepth, LxrMut::TruncPerLevel, LxrMut::BaseParam,
];
impl LxrMut {
    pub fn tag(&self) -> &'static str {
        match self {
            LxrMut::Clean => "clean", LxrMut::NextBase => "next-starts-at-base",
            LxrMut::CellsBase => "cells-slice-base", LxrMut::DepthGuard => "recursion-depth-guard",
            LxrMut::DepthOkBound => "depth-ok-bound", LxrMut::MaxDepth => "max-depth-4",
            LxrMut::HeaderDepth => "recursive-header-depth", LxrMut::ChildBaseNext => "child-base-next",
            LxrMut::SortSlice => "sort-cells-slice", LxrMut::PathPoolSlot => "path-pool-depth-plus-1",
            LxrMut::ChildDepth => "child-depth-plus-1", LxrMut::TruncPerLevel => "truncation-per-level-reset",
            LxrMut::BaseParam => "list-dir-base-param",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            LxrMut::Clean => "clean",
            LxrMut::NextBase | LxrMut::ChildBaseNext | LxrMut::BaseParam => "base-slicing",
            LxrMut::CellsBase | LxrMut::SortSlice => "aliasing-invariant",
            LxrMut::DepthGuard | LxrMut::DepthOkBound | LxrMut::MaxDepth | LxrMut::ChildDepth => "depth-bounds",
            LxrMut::HeaderDepth | LxrMut::PathPoolSlot | LxrMut::TruncPerLevel => "output-budget",
        }
    }
    fn index(&self) -> usize {
        match self {
            LxrMut::Clean => 0, LxrMut::NextBase => 1, LxrMut::CellsBase => 2, LxrMut::DepthGuard => 3,
            LxrMut::DepthOkBound => 4, LxrMut::MaxDepth => 5, LxrMut::HeaderDepth => 6,
            LxrMut::ChildBaseNext => 7, LxrMut::SortSlice => 8, LxrMut::PathPoolSlot => 9,
            LxrMut::ChildDepth => 10, LxrMut::TruncPerLevel => 11, LxrMut::BaseParam => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: LxrMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (LxrMut::Clean, _) => Ok(src.to_string()),
        (LxrMut::NextBase, REL_LSX) => one(src, A_NEXT_BASE, "int next = 0, count, shown, truncated = 0, i;"),
        (LxrMut::CellsBase, REL_LSX) => one(src, A_CELLS_BASE, "struct lx_cell *cl = cells;"),
        (LxrMut::DepthGuard, REL_LSX) => one(src, A_DEPTH_GUARD, "if (opts.recursive) {"),
        (LxrMut::DepthOkBound, REL_CORE) => one(src, A_DEPTH_OK, "return depth >= 0;"),
        (LxrMut::MaxDepth, REL_CORE) => one(src, A_MAX_DEPTH, "#define LSX_MAX_DEPTH   8"),
        (LxrMut::HeaderDepth, REL_LSX) => one(src, A_HEADER, "if (opts.recursive && depth >= 0) {"),
        (LxrMut::ChildBaseNext, REL_LSX) => one(src, A_CHILD_BASE, "list_dir(child, depth + 1, base);"),
        (LxrMut::SortSlice, REL_LSX) => one(src, A_SORT_SLICE, "lsx_sort_cells(cells, 256);"),
        (LxrMut::PathPoolSlot, REL_LSX) => Ok(src.replace("char *child = path_pool[depth + 1];", "char *child = path_pool[0];")),
        (LxrMut::ChildDepth, REL_LSX) => one(src, A_CHILD_BASE, "list_dir(child, depth, next);"),
        (LxrMut::TruncPerLevel, REL_LSX) => one(src, "if (!lsx_add_name(names, &next, name))", "if (!lsx_add_name(names, &count, name))"),
        (LxrMut::BaseParam, REL_LSX) => Ok(src.replace("static void list_dir(const char *path, int depth, int base)", "static void list_dir(const char *path, int depth, int basex)")),
        _ => Ok(src.to_string()),
    }
}
struct LxrBuild { f: LxrFlags }
fn parse_dec(s: &str, pre: &str) -> u32 {
    match s.find(pre) {
        None => 0,
        Some(p) => s[p + pre.len()..].split_whitespace().next().unwrap_or("0").trim_end_matches(|c: char| c == 'u' || c == ';' || c == ']').parse().unwrap_or(0),
    }
}
fn build_at(tree: &Path, mode: LxrMut) -> Result<LxrBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let lsx = src(REL_LSX)?; let core = src(REL_CORE)?;
    let f = LxrFlags {
        next_base_ok: lsx.contains(A_NEXT_BASE),
        cells_base_ok: lsx.contains(A_CELLS_BASE),
        depth_guard_ok: lsx.contains(A_DEPTH_GUARD),
        depth_ok_fn_ok: core.contains(A_DEPTH_OK),
        max_depth: parse_dec(&core, "#define LSX_MAX_DEPTH   "),
        header_ok: lsx.contains(A_HEADER),
        child_base_ok: lsx.contains(A_CHILD_BASE),
        sort_slice_ok: lsx.contains(A_SORT_SLICE),
        path_pool_ok: lsx.contains(A_PATH_POOL) && lsx.contains("char *child = path_pool[depth + 1];"),
        trunc_absolute_ok: lsx.contains("if (!lsx_add_name(names, &next, name))"),
        base_param_ok: lsx.contains("int depth, int base)"),
    };
    Ok(LxrBuild { f })
}
fn build(mode: LxrMut) -> Result<LxrBuild, String> { build_at(&lxr_tree()?, mode) }
fn build_for(mode: LxrMut) -> Result<&'static LxrBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<LxrBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=LXR_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match lxr_tree() { Ok(t) => lxr_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn lxr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("lsx.c sha", crate::sha256::sha256_hex(&rd(REL_LSX)) == LXR_LSX_SHA),
        ("lsx_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == LXR_CORE_SHA),
        ("lsx_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST_TEST)) == LXR_HOST_TEST_SHA),
        ("playbook sha", crate::sha256::sha256_hex(&rd(REL_PLAYBOOK)) == LXR_PLAYBOOK_SHA),
        ("test-a21841-lsx.py sha", crate::sha256::sha256_hex(&rd(REL_PY)) == LXR_PY_SHA),
    ];
    match build_at(tree, LxrMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct LxrRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_lxr(case: &LxrCase, mode: LxrMut) -> Result<LxrRun, String> {
    if !pins_ok() { return Err("lsx_recursive_slice_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("lsx_recursive_slice_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("lxr:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(LxrRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_lxr_clean(case: &LxrCase, _m: bool) -> Result<LxrRun, String> { run_lxr(case, LxrMut::Clean) }
pub fn lxr_witness_case() -> LxrCase { LxrCase { inputs: crate::case::lxr_witness_inputs() } }
pub fn lxr_clean_shape() -> Result<String, String> {
    let b = build(LxrMut::Clean)?; let f = &b.f;
    Ok(format!("slice[next_base={} cells_base={} child_base={} sort_slice={}] depth[guard={} ok_fn={} max={}] misc[header={} path_pool={}]",
        f.next_base_ok, f.cells_base_ok, f.child_base_ok, f.sort_slice_ok,
        f.depth_guard_ok, f.depth_ok_fn_ok, f.max_depth, f.header_ok, f.path_pool_ok))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct LxrMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn lxr_audit_line(a: &LxrMutantAudit) -> String {
    format!("lxr: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn lxr_mutation_audit() -> Vec<LxrMutantAudit> {
    static A: OnceLock<Vec<LxrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = lxr_witness_case();
        LXR_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_lxr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            LxrMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[LxrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = lxr_witness_case();
        assert!(case.in_support());
        let r = run_lxr(&case, LxrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = lxr_mutation_audit();
        assert_eq!(audit.len(), LXR_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", lxr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

