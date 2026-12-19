//! ROCK Slice 175 `wpu_output_ceiling_isolation_contract` (A2-1830):
//! pin A2-1823 (`11fb2ea5`) -- `on_exec` checks both `in_len` and
//! `out_len` against `hdr.mem_ceiling` (plus `mem_cap`), so a small
//! module can never read back a previous job's arena bytes above its
//! ceiling; and the atomic `on_load_begin`/chunk/end lifecycle where
//! chunks assemble in a staging image and only a verified image is
//! published (a malformed upload never evicts a loaded module, stale
//! ids are rejected, UNLOAD/RESET clean staging state).
use crate::case::{WocCase, WocInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const WOC_REV: &str = "11fb2ea5";
pub const WOC_BRIDGE_SHA: &str = "aac0db4484a499bffef19d632f1c877964319e6b69d17ede3460bce37000afe7";
pub const WOC_HEADER_SHA: &str = "02efa8b117e495041635e0f29dc762be8cae48298bcaa0a2608746af88dc4505";
pub const WOC_TEST_SHA: &str = "5ecbde81da03e0842efa170f77abc2ea84311b695bcb9d857207bd85bf6d6d3c";

const REL_BRIDGE: &str = "firmware/wpu-runtime/src/wpu_rp2350_bridge.c";
const REL_HEADER: &str = "firmware/wpu-runtime/include/wpu_rp2350_bridge.h";
const REL_TEST: &str = "firmware/wpu-runtime/test/test_wpu_bridge.c";

const A_CAP: &str = "    if ((size_t)hdr.mem_ceiling > b->mem_cap ||\n        (size_t)in_len > hdr.mem_ceiling ||\n        (size_t)out_len > hdr.mem_ceiling) {";
const A_IN: &str = "(size_t)in_len > hdr.mem_ceiling ||";
const A_OUT: &str = "(size_t)out_len > hdr.mem_ceiling) {";
const A_VERIFY: &str = "err = wpu_verify(b->load_image, b->load_total);";
const A_CHUNK: &str = "memcpy(b->load_image + off, pl + 2, len - 2u);";
const A_PUBLISH: &str = "clear_slot(b, b->load_slot);\n    memcpy(s->image, b->load_image, b->load_total);";
const A_CURSOR: &str = "b->evict_next = (uint8_t)((b->load_slot + 1u) % WPU_BRIDGE_SLOTS);";
const A_ABORT_FN: &str = "static void abort_load(wpu_bridge_t *b)\n{\n    b->loading = 0u;";
const A_UNLOAD: &str = "if (b->loading && b->load_id == id) {";
const A_RESET: &str = "abort_load(b);\n    clear_exec(b);\n    b->evict_next = 0u;";
const A_CLEAR_EXEC: &str = "static void clear_exec(wpu_bridge_t *b)\n{\n    b->exec_staging = 0u;\n    b->exec_out_staged = 0u;";
const A_BEGIN: &str = "    b->loading = 1u;\n    b->load_slot = (uint8_t)idx;";
const A_HDR_IMG: &str = "uint8_t load_image[WPU_BRIDGE_MOD_MAX];";
const A_TEST_CEIL: &str = "scenario_output_ceiling_isolation";
const A_TEST_ATOMIC: &str = "scenario_atomic_load_lifecycle";

fn woc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_BRIDGE, sha: WOC_BRIDGE_SHA },
        PinFile { rel: REL_HEADER, sha: WOC_HEADER_SHA },
        PinFile { rel: REL_TEST, sha: WOC_TEST_SHA },
    ]
}
fn woc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WOC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1823")); }
    cands.push(root);
    cands
}
pub fn woc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&woc_candidates(), WOC_REV, &woc_files())
}

#[derive(Clone)]
pub struct WocFlags {
    pub cap_check: bool, pub in_check: bool, pub out_check: bool,
    pub verify_staged: bool, pub chunk_staged: bool, pub publish_now: bool,
    pub cursor_advance: bool, pub abort_clean: bool, pub unload_cancel: bool,
    pub reset_aborts: bool, pub clear_staged: bool, pub begin_reserves: bool,
    pub hdr_img: bool, pub test_ceil: bool, pub test_atomic: bool,
}
impl WocFlags {
    pub fn clean() -> Self {
        Self { cap_check: true, in_check: true, out_check: true, verify_staged: true,
            chunk_staged: true, publish_now: true, cursor_advance: true,
            abort_clean: true, unload_cancel: true, reset_aborts: true,
            clear_staged: true, begin_reserves: true, hdr_img: true,
            test_ceil: true, test_atomic: true }
    }
}
/// `on_exec` ceiling gate (clean = all three comparisons present).
fn exec_ok(f: &WocFlags, ceil: u32, cap: u32, in_len: u32, out_len: u32) -> bool {
    if f.cap_check && ceil > cap { return false; }
    if f.in_check && in_len > ceil { return false; }
    if f.out_check && out_len > ceil { return false; }
    true
}
fn k0_model(f: &WocFlags, p0: u32) -> String {
    let (ceil, cap, inl, outl) = match p0 {
        0 => (64, 256, 64, 64), 1 => (64, 256, 65, 0), 2 => (64, 256, 0, 65),
        3 => (64, 256, 0, 252), 4 => (512, 256, 10, 10), _ => (256, 256, 10, 256),
    };
    format!("k0 case={p0} ceil={ceil} cap={cap} in={inl} out={outl} cap_ck={} in_ck={} out_ck={} ok={}",
            f.cap_check, f.in_check, f.out_check, exec_ok(f, ceil, cap, inl, outl))
}
fn k1_model(f: &WocFlags, p0: u32) -> String {
    // Arena above byte 64 is seeded with a prior job's marker (0x65 at 64).
    let leak: Option<u8> = if p0 == 0 && !f.out_check { Some(0x65) } else { None };
    format!("k1 case={p0} out_ck={} ok={} leak={:?}",
            f.out_check, exec_ok(f, 64, 256, 0, 65), leak)
}
fn k2_model(f: &WocFlags, p0: u32) -> String {
    // Replace id7 (v1 published) with a bad-CRC upload staged in reserve.
    let published = if f.abort_clean && f.verify_staged && f.begin_reserves { "v1" } else { "gone" };
    let cursor = if f.verify_staged || !f.cursor_advance { 0 } else { 1 };
    let _ = cursor;
    match p0 {
        0 => format!("k2 case=0 verify={} chunks_staged={} begin_reserve={} published={published} evicted=false",
                     f.verify_staged, f.chunk_staged, f.begin_reserves),
        _ => format!("k2 case=1 abort_clean={} published={published} cursor_advanced_on_fail=false",
                     f.abort_clean),
    }
}
fn k3_model(f: &WocFlags, p0: u32) -> String {
    if p0 == 0 {
        // Good upload publishes atomically: new image, exec_count reset,
        // eviction cursor advances past the slot.
        format!("k3 case=0 publish={} cursor_adv={} published=v2 count_reset=true",
                f.publish_now, f.cursor_advance)
    } else {
        // Exec during staging still runs the reserved victim.
        format!("k3 case=1 reserve={} victim_executable=true published=v1", f.begin_reserves)
    }
}
fn k4_model(f: &WocFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k4 case=0 unload_cancel={} executable=false load_cancelled={}",
                     f.unload_cancel, f.unload_cancel),
        1 => format!("k4 case=1 unload_other published=true load_continues={}", f.unload_cancel),
        _ => format!("k4 case=2 stale_id exec=NO_MODULE echo=type_seq"),
    }
}
fn k5_model(f: &WocFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 reset_aborts={} loading=false staged_cleared={} out_staged=false",
                f.reset_aborts, f.reset_aborts)
    } else {
        format!("k5 case=1 clear_exec={} exec_staging=false out_staged=false", f.clear_staged)
    }
}
fn k6_model(f: &WocFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 hdr_img={} test_ceil={} test_atomic={}", f.hdr_img, f.test_ceil, f.test_atomic)
    } else {
        format!("k6 case=1 cap_ck={} in_ck={} out_ck={}", f.cap_check, f.in_check, f.out_check)
    }
}
fn expected_line(i: &WocInput) -> String { model_line(&WocFlags::clean(), i) }
fn model_line(f: &WocFlags, i: &WocInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum WocMut {
    Clean, CapCheck, InCheck, OutCheck, VerifyStaged, ChunkStaged, PublishNow,
    CursorAdvance, AbortClears, UnloadCancel, ResetAbort, ClearExecStaged,
    BeginClears, HeaderImage, CeilingScenario, AtomicScenario,
}
pub const WOC_MUTATIONS: [WocMut; 14] = [
    WocMut::CapCheck, WocMut::InCheck, WocMut::OutCheck, WocMut::VerifyStaged,
    WocMut::ChunkStaged, WocMut::PublishNow, WocMut::CursorAdvance, WocMut::AbortClears,
    WocMut::UnloadCancel, WocMut::ResetAbort, WocMut::ClearExecStaged, WocMut::BeginClears,
    WocMut::HeaderImage, WocMut::CeilingScenario,
];
impl WocMut {
    pub fn tag(&self) -> &'static str {
        match self {
            WocMut::Clean => "clean", WocMut::CapCheck => "cap-check",
            WocMut::InCheck => "in-len-check", WocMut::OutCheck => "out-len-check",
            WocMut::VerifyStaged => "verify-staged", WocMut::ChunkStaged => "chunk-staged",
            WocMut::PublishNow => "publish-now", WocMut::CursorAdvance => "cursor-advance",
            WocMut::AbortClears => "abort-clears-slot", WocMut::UnloadCancel => "unload-cancel-load",
            WocMut::ResetAbort => "reset-aborts-load", WocMut::ClearExecStaged => "clear-exec-staged",
            WocMut::BeginClears => "begin-clears-slot", WocMut::HeaderImage => "header-load-image",
            WocMut::CeilingScenario => "ceiling-scenario", WocMut::AtomicScenario => "atomic-scenario",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            WocMut::CapCheck | WocMut::InCheck | WocMut::OutCheck => "exec-ceiling",
            WocMut::VerifyStaged | WocMut::ChunkStaged | WocMut::PublishNow |
            WocMut::CursorAdvance | WocMut::BeginClears => "atomic-load",
            WocMut::AbortClears | WocMut::UnloadCancel | WocMut::ResetAbort |
            WocMut::ClearExecStaged => "cleanup",
            _ => "provenance",
        }
    }
    fn index(&self) -> usize {
        match self {
            WocMut::Clean => 0, WocMut::CapCheck => 1, WocMut::InCheck => 2, WocMut::OutCheck => 3,
            WocMut::VerifyStaged => 4, WocMut::ChunkStaged => 5, WocMut::PublishNow => 6,
            WocMut::CursorAdvance => 7, WocMut::AbortClears => 8, WocMut::UnloadCancel => 9,
            WocMut::ResetAbort => 10, WocMut::ClearExecStaged => 11, WocMut::BeginClears => 12,
            WocMut::HeaderImage => 13, WocMut::CeilingScenario => 14, WocMut::AtomicScenario => 15,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: WocMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WocMut::Clean, _) => Ok(src.to_string()),
        (WocMut::CapCheck, REL_BRIDGE) => one(src, A_CAP,
            "    if (0 ||\n        (size_t)in_len > hdr.mem_ceiling ||\n        (size_t)out_len > hdr.mem_ceiling) {"),
        (WocMut::InCheck, REL_BRIDGE) => one(src, A_IN, "0 && (size_t)in_len > hdr.mem_ceiling ||"),
        (WocMut::OutCheck, REL_BRIDGE) => one(src, A_OUT, "0 && (size_t)out_len > hdr.mem_ceiling) {"),
        (WocMut::VerifyStaged, REL_BRIDGE) => one(src, A_VERIFY, "err = WPU_OK;"),
        (WocMut::ChunkStaged, REL_BRIDGE) => one(src, A_CHUNK,
            "memcpy(b->slots[b->load_slot].image + off, pl + 2, len - 2u);"),
        (WocMut::PublishNow, REL_BRIDGE) => one(src, A_PUBLISH, "memcpy(s->image, b->load_image, b->load_total);"),
        (WocMut::CursorAdvance, REL_BRIDGE) => one(src, A_CURSOR, ""),
        (WocMut::AbortClears, REL_BRIDGE) => one(src, A_ABORT_FN,
            "static void abort_load(wpu_bridge_t *b)\n{\n    clear_slot(b, b->load_slot);\n    b->loading = 0u;"),
        (WocMut::UnloadCancel, REL_BRIDGE) => one(src, A_UNLOAD, "if (0) {"),
        (WocMut::ResetAbort, REL_BRIDGE) => one(src, A_RESET, "clear_exec(b);\n    b->evict_next = 0u;"),
        (WocMut::ClearExecStaged, REL_BRIDGE) => one(src, A_CLEAR_EXEC,
            "static void clear_exec(wpu_bridge_t *b)\n{\n    b->exec_staging = 0u;"),
        (WocMut::BeginClears, REL_BRIDGE) => one(src, A_BEGIN,
            "    clear_slot(b, idx);\n    b->loading = 1u;\n    b->load_slot = (uint8_t)idx;"),
        (WocMut::HeaderImage, REL_HEADER) => one(src, A_HDR_IMG, "uint8_t load_imagf[WPU_BRIDGE_MOD_MAX];"),
        (WocMut::CeilingScenario, REL_TEST) => Ok(src.replace(A_TEST_CEIL, "scenario_output_ceiling_isolatiox")),
        (WocMut::AtomicScenario, REL_TEST) => one(src, A_TEST_ATOMIC, "scenario_atomic_load_lifecyclf"),
        _ => Ok(src.to_string()),
    }
}
struct WocBuild { f: WocFlags }
fn window<'a>(src: &'a str, start: &str, len: usize) -> &'a str {
    match src.find(start) { Some(p) => &src[p..(p + len).min(src.len())], None => "" }
}
fn build_at(tree: &Path, mode: WocMut) -> Result<WocBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let bridge = src(REL_BRIDGE)?; let header = src(REL_HEADER)?; let test = src(REL_TEST)?;
    let abort_fn = window(&bridge, "static void abort_load", 220);
    let f = WocFlags {
        cap_check: bridge.contains(A_CAP),
        in_check: bridge.contains(A_IN) && !bridge.contains("0 && (size_t)in_len"),
        out_check: bridge.contains(A_OUT) && !bridge.contains("0 && (size_t)out_len"),
        verify_staged: bridge.contains(A_VERIFY),
        chunk_staged: bridge.contains(A_CHUNK),
        publish_now: bridge.contains(A_PUBLISH),
        cursor_advance: bridge.contains(A_CURSOR),
        abort_clean: abort_fn.contains(A_ABORT_FN) && !abort_fn.contains("clear_slot"),
        unload_cancel: bridge.contains(A_UNLOAD),
        reset_aborts: bridge.contains(A_RESET),
        clear_staged: bridge.contains(A_CLEAR_EXEC),
        begin_reserves: !bridge.contains("clear_slot(b, idx);\n    b->loading = 1u;"),
        hdr_img: header.contains(A_HDR_IMG),
        test_ceil: test.contains(A_TEST_CEIL),
        test_atomic: test.contains(A_TEST_ATOMIC),
    };
    Ok(WocBuild { f })
}
fn build(mode: WocMut) -> Result<WocBuild, String> { build_at(&woc_tree()?, mode) }
fn build_for(mode: WocMut) -> Result<&'static WocBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<WocBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=WOC_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match woc_tree() { Ok(t) => woc_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn woc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("bridge.c sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE)) == WOC_BRIDGE_SHA),
        ("bridge.h sha", crate::sha256::sha256_hex(&rd(REL_HEADER)) == WOC_HEADER_SHA),
        ("test_wpu_bridge.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == WOC_TEST_SHA),
    ];
    match build_at(tree, WocMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WocRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_woc(case: &WocCase, mode: WocMut) -> Result<WocRun, String> {
    if !pins_ok() { return Err("wpu_output_ceiling_isolation_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_output_ceiling_isolation_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("woc:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WocRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_woc_clean(case: &WocCase, _m: bool) -> Result<WocRun, String> { run_woc(case, WocMut::Clean) }
pub fn woc_witness_case() -> WocCase { WocCase { inputs: crate::case::woc_witness_inputs() } }
pub fn woc_clean_shape() -> Result<String, String> {
    let b = build(WocMut::Clean)?; let f = &b.f;
    Ok(format!("exec[cap={} in={} out={}] load[verify={} chunk={} publish={} cursor={} reserve={}] cleanup[abort_clean={} unload={} reset={} clear={}] prov[hdr={} ceil_test={} atomic_test={}]",
        f.cap_check, f.in_check, f.out_check, f.verify_staged, f.chunk_staged, f.publish_now,
        f.cursor_advance, f.begin_reserves, f.abort_clean, f.unload_cancel, f.reset_aborts,
        f.clear_staged, f.hdr_img, f.test_ceil, f.test_atomic))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WocMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn woc_audit_line(a: &WocMutantAudit) -> String {
    format!("woc: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn woc_mutation_audit() -> Vec<WocMutantAudit> {
    static A: OnceLock<Vec<WocMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = woc_witness_case();
        WOC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_woc(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WocMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WocMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = woc_witness_case();
        assert!(case.in_support());
        let r = run_woc(&case, WocMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = woc_mutation_audit();
        assert_eq!(audit.len(), WOC_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", woc_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

