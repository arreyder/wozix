//! ROCK Slice 147 `harness_failfast_and_a2xterm_scorer_contract`
//! (A2-1697): pin A2-1692 (`f6a9182d`, a2xterm scorer flat-palette
//! expectation + `--built` direct-image fallback). Per-key
//! observables: AllocColor >=8 expectation for both recognized
//! builds, fail-fast fresh-worktree decision, stage-preflight probe,
//! usage text, and the wpu-runtime gitignore guard. Mutants anchor
//! on pinned lines; each must die by a model-line mismatch.
use crate::case::{HfsCase, HfsInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const HFS_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const HFS_SCORER_SHA: &str = "c828886b00211b26a35c69981fd785d1da3e33ff403fb20169c22c92ecd981b0";
pub const HFS_GATE_SHA: &str = "d31e68c92b98cfa7493186d6dbd9a3fca04fe6c125983119d6f634873af21373";
pub const HFS_PREFLIGHT_SHA: &str = "5109f01d180fcfd8015fc180212dc87534f4405b6ea117d8ae46d7b340cd8996";
pub const HFS_GITIGNORE_SHA: &str = "181314065df2f2fdaf920b1a8b5311daa216a2d6489a06ada5b49cc514d89417";

const REL_SCORER: &str = "scripts/check-a2921-captures.py";
const REL_GATE: &str = "scripts/test-65c02-code.sh";
const REL_PREFLIGHT: &str = "scripts/lib/stage-preflight.sh";
const REL_GITIGNORE: &str = "firmware/wpu-runtime/.gitignore";

fn hfs_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SCORER, sha: HFS_SCORER_SHA }, PinFile { rel: REL_GATE, sha: HFS_GATE_SHA },
        PinFile { rel: REL_PREFLIGHT, sha: HFS_PREFLIGHT_SHA }, PinFile { rel: REL_GITIGNORE, sha: HFS_GITIGNORE_SHA },
    ]
}
fn hfs_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_HFS_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1692")); }
    cands.push(root);
    cands
}
pub fn hfs_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&hfs_candidates(), HFS_REV, &hfs_files()) }

#[derive(Clone, Copy)]
pub struct HfsFlags {
    pub thresh8: bool, pub both_builds: bool, pub has84_note: bool,
    pub no_inv_note: bool, pub build_aware_msg: bool, pub op84_key: bool,
    pub builtin_once: bool, pub probe_fn: bool, pub probe_path: bool,
    pub usage_text: bool, pub hint_text: bool, pub gitignore_build: bool,
    pub flat_fixed_gone: bool,
}
impl HfsFlags {
    pub fn clean() -> Self { Self {
        thresh8: true, both_builds: true, has84_note: true,
        no_inv_note: true, build_aware_msg: true, op84_key: true,
        builtin_once: true, probe_fn: true, probe_path: true,
        usage_text: true, hint_text: true, gitignore_build: true,
        flat_fixed_gone: true,
    } }
}

fn expected_line(i: &HfsInput) -> String { model_line(&HfsFlags::clean(), i) }

fn model_line(f: &HfsFlags, i: &HfsInput) -> String {
    match i.kind {
        0 => {
            // AllocColor expectation: p0 = n84 scen (0,1,7,8,9,20),
            // p1 build: 0 flat65, 1 LC80, 2 unknown-has84, 3 unknown-no84.
            let n84 = [0u32, 1, 7, 8, 9, 20][i.p0 as usize];
            let thresh = if f.thresh8 { 8 } else { 9 };
            let recognized = match i.p1 { 0 | 1 => f.both_builds, _ => false };
            let out = if n84 >= thresh {
                "ok"
            } else if recognized {
                "bad"
            } else if i.p1 == 2 {
                if f.has84_note { "note-has84" } else { "note-none" }
            } else if f.no_inv_note {
                "note-noinv"
            } else {
                "bad"
            };
            format!("k0 n84={n84} build={} out={out}", i.p1)
        }
        1 => {
            // --built fallback: p0 image present, p1 --built flag.
            let missing = i.p0 == 0 && f.probe_fn;
            let action = if i.p1 == 0 {
                "build-always"
            } else if missing && f.builtin_once {
                "build-once"
            } else if i.p1 == 1 && i.p0 == 0 {
                "fail-metadata"
            } else {
                "reuse"
            };
            format!("k1 present={} built_flag={} missing={} action={action}", i.p0, i.p1, missing as u8)
        }
        2 => {
            let tok = match i.p0 {
                0 => if f.probe_fn { "probe-fn" } else { "no-probe" },
                1 => if f.probe_path { "probe-path" } else { "probe-badpath" },
                2 => if f.hint_text { "hint-built-once" } else { "hint-stale" },
                _ => if f.flat_fixed_gone { "flat-fixed-gone" } else { "flat-fixed-stale" },
            };
            format!("k2 scen={} tok={tok}", i.p0)
        }
        3 => {
            let tok = match i.p0 {
                0 => if f.gitignore_build { "ignore-build" } else { "ignore-missing" },
                1 => if f.usage_text { "usage-built-once" } else { "usage-stale" },
                2 => if f.builtin_once { "gate-built-branch" } else { "gate-no-branch" },
                _ => if f.probe_path { "maupath" } else { "badpath" },
            };
            format!("k3 scen={} tok={tok}", i.p0)
        }
        4 => {
            let tok = match i.p0 {
                0 => if f.thresh8 { "ge8" } else { "ge9" },
                1 => if f.both_builds { "lc-or-flat" } else { "lc-only" },
                2 => if f.has84_note { "has84-note" } else { "has84-bad" },
                _ => if f.op84_key { "op84-key" } else { "op84-nokey" },
            };
            format!("k4 scen={} tok={tok}", i.p0)
        }
        5 => {
            // Build-aware message selection: p0 n84<=7 scen, p1 build.
            let n84 = [0u32, 7, 8, 20][i.p0 as usize];
            let build = match i.p1 { 0 => "flat", 1 => "lc", _ => "card" };
            let msg = if n84 >= 8 {
                if f.build_aware_msg { format!("ok-{build}") } else { "ok-plain".into() }
            } else {
                format!("want8-{build}")
            };
            format!("k5 n84={n84} build={build} msg={msg}")
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.op84_key { "op84-first" } else { "op84-missing" },
                1 => if f.no_inv_note { "noinv-note" } else { "noinv-bad" },
                2 => if f.hint_text { "hint-once" } else { "hint-reuse-only" },
                3 => if f.usage_text { "usage-once" } else { "usage-reuse" },
                _ => if f.gitignore_build { "ignore-build/" } else { "ignore-none" },
            };
            format!("k6 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum HfsMut {
    Clean, Thresh8, BothBuilds, Has84Note, NoInvNote, BuildAwareMsg,
    Op84Key, BuiltinOnce, ProbeFn, ProbePath, UsageText, HintText,
    GitignoreBuild, FlatFixedGone,
}
pub const HFS_MUTATIONS: [HfsMut; 13] = [
    HfsMut::Thresh8, HfsMut::BothBuilds, HfsMut::Has84Note, HfsMut::NoInvNote,
    HfsMut::BuildAwareMsg, HfsMut::Op84Key, HfsMut::BuiltinOnce, HfsMut::ProbeFn,
    HfsMut::ProbePath, HfsMut::UsageText, HfsMut::HintText, HfsMut::GitignoreBuild,
    HfsMut::FlatFixedGone,
];
impl HfsMut {
    pub fn tag(&self) -> &'static str {
        match self {
            HfsMut::Clean => "clean", HfsMut::Thresh8 => "thresh8",
            HfsMut::BothBuilds => "both-builds", HfsMut::Has84Note => "has84-note",
            HfsMut::NoInvNote => "noinv-note", HfsMut::BuildAwareMsg => "build-aware-msg",
            HfsMut::Op84Key => "op84-key", HfsMut::BuiltinOnce => "builtin-once",
            HfsMut::ProbeFn => "probe-fn", HfsMut::ProbePath => "probe-path",
            HfsMut::UsageText => "usage-text", HfsMut::HintText => "hint-text",
            HfsMut::GitignoreBuild => "gitignore-build", HfsMut::FlatFixedGone => "flat-fixed-gone",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            HfsMut::Thresh8 | HfsMut::BothBuilds | HfsMut::Has84Note | HfsMut::NoInvNote
            | HfsMut::BuildAwareMsg | HfsMut::Op84Key | HfsMut::FlatFixedGone => "scorer",
            HfsMut::BuiltinOnce | HfsMut::ProbeFn | HfsMut::ProbePath | HfsMut::UsageText | HfsMut::HintText => "failfast",
            _ => "guard",
        }
    }
    fn index(&self) -> usize {
        match self {
            HfsMut::Clean => 0, HfsMut::Thresh8 => 1, HfsMut::BothBuilds => 2,
            HfsMut::Has84Note => 3, HfsMut::NoInvNote => 4, HfsMut::BuildAwareMsg => 5,
            HfsMut::Op84Key => 6, HfsMut::BuiltinOnce => 7, HfsMut::ProbeFn => 8,
            HfsMut::ProbePath => 9, HfsMut::UsageText => 10, HfsMut::HintText => 11,
            HfsMut::GitignoreBuild => 12, HfsMut::FlatFixedGone => 13,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: HfsMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (HfsMut::Clean, _) => Ok(src.to_string()),
        (HfsMut::Thresh8, REL_SCORER) => one(src, "        if n84 >= 8:", "        if n84 >= 9:"),
        (HfsMut::BothBuilds, REL_SCORER) => one(src, "        elif lc_card or flat_card:", "        elif lc_card:"),
        (HfsMut::Has84Note, REL_SCORER) => one(src, "        elif has84:\n            note(", "        elif False:\n            note("),
        (HfsMut::NoInvNote, REL_SCORER) => one(src, "        else:\n            note(\"X11 AllocColor op 84 not examined:", "        else:\n            bad(\"X11 AllocColor op 84 not examined:"),
        (HfsMut::BuildAwareMsg, REL_SCORER) => one(src, "ok(\"X11 AllocColor op 84 exchanges: %d (8-color palette, %s)\"", "ok(\"X11 AllocColor op 84 exchanges: %d\""),
        (HfsMut::Op84Key, REL_SCORER) => one(src, "n84 = ops.get(\"op84\", ops.get(\"AllocColor\", 0))", "n84 = ops.get(\"AllocColor\", 0)"),
        (HfsMut::BuiltinOnce, REL_GATE) => one(src, "        if stage_preflight_direct_image_missing \"$ROOT\"; then", "        if False; then"),
        (HfsMut::ProbeFn, REL_PREFLIGHT) => one(src, "stage_preflight_direct_image_missing() {", "stage_preflight_direct_image_missingX() {"),
        (HfsMut::ProbePath, REL_PREFLIGHT) => one(src, "[ ! -f \"$_sp_root/build/direct/maux/build/MAUXPLAY.SYSTEM\" ]", "[ ! -f \"$_sp_root/build/MAUXPLAY.SYSTEM\" ]"),
        (HfsMut::UsageText, REL_GATE) => one(src, "(--built: reuse the direct-minix image, building it once when missing;", "(--built: reuse the direct-minix image;"),
        (HfsMut::HintText, REL_PREFLIGHT) => one(src, "(--built builds the image once itself when it is missing; A2-1692)", "(--built reuses the image it stages; it does not build one)"),
        (HfsMut::GitignoreBuild, REL_GITIGNORE) => one(src, "build/\n", "buildx/\n"),
        (HfsMut::FlatFixedGone, REL_SCORER) => one(src, "A2-1626 allocates the palette from flat RAM", "A2-1626 allocates the palette from flat ROM"),
        _ => Ok(src.to_string()),
    }
}

struct HfsBuild { f: HfsFlags }
fn build_at(tree: &Path, mode: HfsMut) -> Result<HfsBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let sc = src(REL_SCORER)?; let gate = src(REL_GATE)?; let pre = src(REL_PREFLIGHT)?; let gi = src(REL_GITIGNORE)?;
    let f = HfsFlags {
        thresh8: sc.contains("        if n84 >= 8:"),
        both_builds: sc.contains("        elif lc_card or flat_card:"),
        has84_note: sc.contains("        elif has84:\n            note("),
        no_inv_note: sc.contains("        else:\n            note(\"X11 AllocColor op 84 not examined:"),
        build_aware_msg: sc.contains("ok(\"X11 AllocColor op 84 exchanges: %d (8-color palette, %s)\""),
        op84_key: sc.contains("n84 = ops.get(\"op84\", ops.get(\"AllocColor\", 0))"),
        builtin_once: gate.contains("        if stage_preflight_direct_image_missing \"$ROOT\"; then"),
        probe_fn: pre.contains("stage_preflight_direct_image_missing() {"),
        probe_path: pre.contains("[ ! -f \"$_sp_root/build/direct/maux/build/MAUXPLAY.SYSTEM\" ]"),
        usage_text: gate.contains("(--built: reuse the direct-minix image, building it once when missing;"),
        hint_text: pre.contains("(--built builds the image once itself when it is missing; A2-1692)"),
        gitignore_build: gi.contains("build/\n"),
        flat_fixed_gone: sc.contains("A2-1626 allocates the palette from flat RAM"),
    };
    Ok(HfsBuild { f })
}
fn build(mode: HfsMut) -> Result<HfsBuild, String> { build_at(&hfs_tree()?, mode) }
fn build_for_hfs(mode: HfsMut) -> Result<&'static HfsBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<HfsBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=HFS_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match hfs_tree() { Ok(t) => hfs_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn hfs_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("check-a2921-captures.py sha", crate::sha256::sha256_hex(&rd(REL_SCORER)) == HFS_SCORER_SHA),
        ("test-65c02-code.sh sha", crate::sha256::sha256_hex(&rd(REL_GATE)) == HFS_GATE_SHA),
        ("stage-preflight.sh sha", crate::sha256::sha256_hex(&rd(REL_PREFLIGHT)) == HFS_PREFLIGHT_SHA),
        (".gitignore sha", crate::sha256::sha256_hex(&rd(REL_GITIGNORE)) == HFS_GITIGNORE_SHA),
    ];
    match build_at(tree, HfsMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HfsRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_hfs(case: &HfsCase, mode: HfsMut) -> Result<HfsRun, String> {
    if !pins_ok() { return Err("harness_failfast_and_a2xterm_scorer_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("harness_failfast_and_a2xterm_scorer_contract: case out of support".into()); }
    let build = build_for_hfs(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("hfs:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(HfsRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_hfs_clean(case: &HfsCase, _mutate: bool) -> Result<HfsRun, String> { run_hfs(case, HfsMut::Clean) }
pub fn hfs_witness_case() -> HfsCase { HfsCase { inputs: crate::case::hfs_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HfsMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn hfs_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn hfs_audit_line(a: &HfsMutantAudit) -> String { format!("hfs: mutation {} killed={} sig={}", a.mutant, a.killed, hfs_sig_kind(&a.killed_by)) }
pub fn hfs_mutation_audit() -> Vec<HfsMutantAudit> {
    static A: OnceLock<Vec<HfsMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = hfs_witness_case();
        HFS_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_hfs(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            HfsMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[HfsMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = hfs_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_hfs(&case, HfsMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = hfs_mutation_audit();
        assert_eq!(audit.len(), HFS_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", hfs_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("hfs:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 3, "families: {families:?}");
    }
}
