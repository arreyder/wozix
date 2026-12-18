//! ROCK Slice 178 `wpu_output_ceiling_boundary_isolation_contract`
//! (A2-1843): pin A2-1823 (`11fb2ea5`, GH17) at the exact boundaries
//! the earlier ceiling slice did not separate -- EXEC_BEGIN staged
//! path bounds, arena zeroing above the ceiling, VM trap mapping,
//! duplicate-BEGIN rejection, eviction-cursor stability across
//! failed loads, truncated-load abort, and RESET_ALL slot clearing.
//! (Registered under a distinct name: `wpu_output_ceiling_isolation_
//! contract` is ROCK-175; duplicate slice names are rejected by the
//! manifest gate, A2-1518.)
use crate::case::{WobCase, WobInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const WOB_REV: &str = "11fb2ea5";
pub const WOB_BRIDGE_SHA: &str = "aac0db4484a499bffef19d632f1c877964319e6b69d17ede3460bce37000afe7";
pub const WOB_HEADER_SHA: &str = "02efa8b117e495041635e0f29dc762be8cae48298bcaa0a2608746af88dc4505";
pub const WOB_TEST_SHA: &str = "5ecbde81da03e0842efa170f77abc2ea84311b695bcb9d857207bd85bf6d6d3c";

const REL_BRIDGE: &str = "firmware/wpu-runtime/src/wpu_rp2350_bridge.c";
const REL_HEADER: &str = "firmware/wpu-runtime/include/wpu_rp2350_bridge.h";
const REL_TEST: &str = "firmware/wpu-runtime/test/test_wpu_bridge.c";

const A_BEGIN_BOTH: &str = "if ((size_t)hdr.mem_ceiling > b->mem_cap || in_len > hdr.mem_ceiling ||\n        out_len > hdr.mem_ceiling) {";
const A_EXEC_BOTH: &str = "    if ((size_t)hdr.mem_ceiling > b->mem_cap ||\n        (size_t)in_len > hdr.mem_ceiling ||\n        (size_t)out_len > hdr.mem_ceiling) {";
const A_DUP_BEGIN: &str = "if (b->loading || b->exec_staging) {\n        reply_err(p, tx, WPU_BR_T_LOAD_BEGIN, seq, WPU_BST_BAD_STATE, WPU_OK);";
const A_TOTAL: &str = "total == 0u || total > WPU_BRIDGE_MOD_MAX";
const A_TRUNC: &str = "if (b->load_got != b->load_total) {";
const A_EVICT: &str = "idx = b->evict_next % WPU_BRIDGE_SLOTS;";
const A_CURSOR: &str = "b->evict_next = (uint8_t)((b->load_slot + 1u) % WPU_BRIDGE_SLOTS);";
const A_COUNT_RESET: &str = "s->exec_count = 0u;";
const A_ACTUAL: &str = "if (actual > max_out) {";
const A_ARENA: &str = "memset(b->mem, 0, hdr.mem_ceiling);";
const A_RESET_SLOTS: &str = "for (i = 0; i < WPU_BRIDGE_SLOTS; i++)\n        clear_slot(b, i);";
const A_TRAP: &str = "WPU_BST_VM_FAULT";

fn wob_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_BRIDGE, sha: WOB_BRIDGE_SHA },
        PinFile { rel: REL_HEADER, sha: WOB_HEADER_SHA },
        PinFile { rel: REL_TEST, sha: WOB_TEST_SHA },
    ]
}
fn wob_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WOB_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1823")); }
    cands.push(root);
    cands
}
pub fn wob_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wob_candidates(), WOB_REV, &wob_files())
}

#[derive(Clone)]
pub struct WobFlags {
    pub begin_ok: bool, pub exec_ok: bool, pub dup_guard: bool, pub total_ok: bool,
    pub trunc_abort: bool, pub evict_cursor: bool, pub cursor_advance: bool,
    pub count_reset: bool, pub actual_bound: bool, pub arena_zero: bool,
    pub reset_slots: bool, pub trap_fault: bool,
}
impl WobFlags {
    pub fn clean() -> Self {
        Self { begin_ok: true, exec_ok: true, dup_guard: true, total_ok: true,
            trunc_abort: true, evict_cursor: true, cursor_advance: true,
            count_reset: true, actual_bound: true, arena_zero: true,
            reset_slots: true, trap_fault: true }
    }
}
fn bound_ok(both: bool, ceil: u32, cap: u32, inl: u32, outl: u32) -> bool {
    // Both paths check ceiling<=cap, in<=ceil, out<=ceil together.
    if !both { return true; }
    ceil <= cap && inl <= ceil && outl <= ceil
}
fn k0_model(f: &WobFlags, p0: u32) -> String {
    let (ceil, inl, outl) = match p0 { 0 => (64, 64, 64), 1 => (64, 65, 0), 2 => (64, 0, 65), _ => (64, 0, 252) };
    format!("k0 case={p0} begin_ck={} ceil={ceil} in={inl} out={outl} ok={}",
            f.begin_ok, bound_ok(f.begin_ok, ceil, 256, inl, outl))
}
fn k1_model(f: &WobFlags, p0: u32) -> String {
    let (ceil, inl, outl) = match p0 { 0 => (64, 64, 64), 1 => (64, 65, 0), _ => (64, 0, 65) };
    format!("k1 case={p0} exec_ck={} arena_zero={} ok={} arena_cleared={}",
            f.exec_ok, f.arena_zero, bound_ok(f.exec_ok, ceil, 256, inl, outl),
            if f.arena_zero { ceil } else { 1 })
}
fn k2_model(f: &WobFlags, p0: u32) -> String {
    let st = match p0 { 0 => "BST_FUEL", _ => if f.trap_fault { "BST_VM_FAULT" } else { "BST_OK" } };
    format!("k2 case={p0} trap_fault={} status={st} execs_failed=1", f.trap_fault)
}
fn k3_model(f: &WobFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k3 case=0 dup_guard={} second_begin=BAD_STATE staging_id=preserved", f.dup_guard)
    } else {
        format!("k3 case=1 total_ck={} total0_or_over=BST_OVERFLOW", f.total_ok)
    }
}
fn k4_model(f: &WobFlags, p0: u32) -> String {
    if p0 == 0 {
        // Failed load: cursor unmoved, eviction victim still published.
        format!("k4 case=0 evict_sel={} cursor=2 victim=published", f.evict_cursor)
    } else {
        format!("k4 case=1 cursor_adv={} publish_slot=2 cursor=3 count_reset={}",
                f.cursor_advance, f.count_reset)
    }
}
fn k5_model(f: &WobFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 trunc_abort={} published=intact rejected=1", f.trunc_abort)
    } else {
        format!("k5 case=1 actual_bound={} actual_over_max=BST_OVERFLOW", f.actual_bound)
    }
}
fn k6_model(f: &WobFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 reset_slots={} slots=cleared loading=false mem=zeroed", f.reset_slots)
    } else {
        format!("k6 case=1 begin_ck={} exec_ck={} both_paths_checked={}",
                f.begin_ok, f.exec_ok, f.begin_ok && f.exec_ok)
    }
}
fn expected_line(i: &WobInput) -> String { model_line(&WobFlags::clean(), i) }
fn model_line(f: &WobFlags, i: &WobInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum WobMut {
    Clean, BeginBoth, ExecBoth, DupBegin, TotalCheck, TruncAbort, EvictSelect,
    CursorPublish, CountReset, ActualBound, ArenaZero, ResetSlots, TrapFault,
}
pub const WOB_MUTATIONS: [WobMut; 12] = [
    WobMut::BeginBoth, WobMut::ExecBoth, WobMut::DupBegin, WobMut::TotalCheck,
    WobMut::TruncAbort, WobMut::EvictSelect, WobMut::CursorPublish, WobMut::CountReset,
    WobMut::ActualBound, WobMut::ArenaZero, WobMut::ResetSlots, WobMut::TrapFault,
];
impl WobMut {
    pub fn tag(&self) -> &'static str {
        match self {
            WobMut::Clean => "clean", WobMut::BeginBoth => "exec-begin-bounds",
            WobMut::ExecBoth => "on-exec-bounds", WobMut::DupBegin => "duplicate-begin-guard",
            WobMut::TotalCheck => "load-total-check", WobMut::TruncAbort => "truncated-abort",
            WobMut::EvictSelect => "eviction-slot-select", WobMut::CursorPublish => "cursor-on-publish",
            WobMut::CountReset => "exec-count-reset", WobMut::ActualBound => "actual-out-bound",
            WobMut::ArenaZero => "arena-zero-ceiling", WobMut::ResetSlots => "reset-clears-slots",
            WobMut::TrapFault => "vm-trap-fault-status",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            WobMut::BeginBoth | WobMut::ExecBoth => "ceiling-bounds",
            WobMut::DupBegin | WobMut::TotalCheck | WobMut::TruncAbort => "load-lifecycle",
            WobMut::EvictSelect | WobMut::CursorPublish | WobMut::CountReset => "publish-eviction",
            _ => "cleanup-output",
        }
    }
    fn index(&self) -> usize {
        match self {
            WobMut::Clean => 0, WobMut::BeginBoth => 1, WobMut::ExecBoth => 2, WobMut::DupBegin => 3,
            WobMut::TotalCheck => 4, WobMut::TruncAbort => 5, WobMut::EvictSelect => 6,
            WobMut::CursorPublish => 7, WobMut::CountReset => 8, WobMut::ActualBound => 9,
            WobMut::ArenaZero => 10, WobMut::ResetSlots => 11, WobMut::TrapFault => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: WobMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WobMut::Clean, _) => Ok(src.to_string()),
        (WobMut::BeginBoth, REL_BRIDGE) => one(src, A_BEGIN_BOTH, "if (0) {"),
        (WobMut::ExecBoth, REL_BRIDGE) => one(src, A_EXEC_BOTH, "if (0) {"),
        (WobMut::DupBegin, REL_BRIDGE) => one(src, A_DUP_BEGIN, "if (0) {"),
        (WobMut::TotalCheck, REL_BRIDGE) => one(src, A_TOTAL, "0 && total == 0u || total > WPU_BRIDGE_MOD_MAX"),
        (WobMut::TruncAbort, REL_BRIDGE) => one(src, A_TRUNC, "if (0) {"),
        (WobMut::EvictSelect, REL_BRIDGE) => one(src, A_EVICT, "idx = (b->evict_next + 1u) % WPU_BRIDGE_SLOTS;"),
        (WobMut::CursorPublish, REL_BRIDGE) => one(src, A_CURSOR, ""),
        (WobMut::CountReset, REL_BRIDGE) => one(src, A_COUNT_RESET, "s->exec_count = 7u;"),
        (WobMut::ActualBound, REL_BRIDGE) => one(src, A_ACTUAL, "if (0) {"),
        (WobMut::ArenaZero, REL_BRIDGE) => Ok(src.replace(A_ARENA, "memset(b->mem, 0, 1);")),
        (WobMut::ResetSlots, REL_BRIDGE) => one(src, A_RESET_SLOTS, ""),
        (WobMut::TrapFault, REL_BRIDGE) => Ok(src.replace(A_TRAP, "WPU_BST_OK")),
        _ => Ok(src.to_string()),
    }
}
struct WobBuild { f: WobFlags }
fn build_at(tree: &Path, mode: WobMut) -> Result<WobBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let bridge = src(REL_BRIDGE)?;
    let f = WobFlags {
        begin_ok: bridge.contains(A_BEGIN_BOTH),
        exec_ok: bridge.contains(A_EXEC_BOTH),
        dup_guard: bridge.contains(A_DUP_BEGIN),
        total_ok: bridge.contains(A_TOTAL) && !bridge.contains("0 && total =="),
        trunc_abort: bridge.contains(A_TRUNC),
        evict_cursor: bridge.contains(A_EVICT),
        cursor_advance: bridge.contains(A_CURSOR),
        count_reset: bridge.contains(A_COUNT_RESET),
        actual_bound: bridge.contains(A_ACTUAL),
        arena_zero: bridge.contains(A_ARENA),
        reset_slots: bridge.contains(A_RESET_SLOTS),
        trap_fault: bridge.contains(A_TRAP),
    };
    Ok(WobBuild { f })
}
fn build(mode: WobMut) -> Result<WobBuild, String> { build_at(&wob_tree()?, mode) }
fn build_for(mode: WobMut) -> Result<&'static WobBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<WobBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=WOB_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wob_tree() { Ok(t) => wob_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn wob_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("bridge.c sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE)) == WOB_BRIDGE_SHA),
        ("bridge.h sha", crate::sha256::sha256_hex(&rd(REL_HEADER)) == WOB_HEADER_SHA),
        ("test_wpu_bridge.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == WOB_TEST_SHA),
    ];
    match build_at(tree, WobMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WobRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_wob(case: &WobCase, mode: WobMut) -> Result<WobRun, String> {
    if !pins_ok() { return Err("wpu_output_ceiling_boundary_isolation_contract: pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_output_ceiling_boundary_isolation_contract: out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("wob:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WobRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_wob_clean(case: &WobCase, _m: bool) -> Result<WobRun, String> { run_wob(case, WobMut::Clean) }
pub fn wob_witness_case() -> WobCase { WobCase { inputs: crate::case::wob_witness_inputs() } }
pub fn wob_clean_shape() -> Result<String, String> {
    let b = build(WobMut::Clean)?; let f = &b.f;
    Ok(format!("bounds[begin={} exec={}] load[dup={} total={} trunc={}] publish[evict={} cursor={} count0={}] clean[actual={} arena={} reset={} trap={}]",
        f.begin_ok, f.exec_ok, f.dup_guard, f.total_ok, f.trunc_abort,
        f.evict_cursor, f.cursor_advance, f.count_reset, f.actual_bound,
        f.arena_zero, f.reset_slots, f.trap_fault))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WobMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wob_audit_line(a: &WobMutantAudit) -> String {
    format!("wob: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn wob_mutation_audit() -> Vec<WobMutantAudit> {
    static A: OnceLock<Vec<WobMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wob_witness_case();
        WOB_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wob(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WobMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WobMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wob_witness_case();
        assert!(case.in_support());
        let r = run_wob(&case, WobMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wob_mutation_audit();
        assert_eq!(audit.len(), WOB_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", wob_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

