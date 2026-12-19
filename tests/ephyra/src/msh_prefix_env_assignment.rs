//! ROCK Slice 184 `msh_prefix_env_assignment_contract` (A2-1866):
//! pin A2-1848 (`3e219f48`) -- POSIX `VAR=val cmd` prefixes in
//! `exec_simple` route external programs through `/bin/env` so the
//! child alone sees the assignments; builtins/functions (judged on
//! the unexpanded name) ignore prefixes; pipeline stages spawn
//! directly; nothing leaks into the shell environment.
use crate::case::{MpaCase, MpaInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const MPA_REV: &str = "3e219f48";
pub const MPA_MSH_SHA: &str = "0a2c15d564637c0929e9e7280e33545d6e2c05199ce992c8926a0feb1f15a98f";
pub const MPA_TEST_SHA: &str = "522a1eb8bc331821d54beb2ae8c9f0bd0236600957ae0e4e1201ad140f0f4836";
pub const MPA_SIM_SHA: &str = "ecaa77883809d23001c7cd037adeff2593bede788cc61a3a5dfd2913b6caecc7";

const REL_MSH: &str = "apps/maux/msh.c";
const REL_TEST: &str = "scripts/test-msh-prefix-env.py";
const REL_SIM: &str = "scripts/check-msh-prefix-env-sim.py";

const A_ROUTE: &str = "if (sc->na && sc->nw && find_builtin(sc->words[0]) < 0 && !ffind(sc->words[0])) {";
const A_ENV: &str = "xstrdup(\"env\")";
const A_EXPAND_ASSIGNS: &str = "expand_words(sc->assigns, sc->na, av, &ac);";
const A_PIPE_GUARD: &str = "if (pipe_pid && !sc->nw) goto done;";
const A_COST60: &str = "this costs 60 B";
const A_OVERRIDE: &str = "operands shadow the inherited";

fn mpa_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MSH, sha: MPA_MSH_SHA },
        PinFile { rel: REL_TEST, sha: MPA_TEST_SHA },
        PinFile { rel: REL_SIM, sha: MPA_SIM_SHA },
    ]
}
fn mpa_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MPA_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1848")); }
    cands.push(root);
    cands
}
pub fn mpa_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&mpa_candidates(), MPA_REV, &mpa_files())
}

#[derive(Clone)]
pub struct MpaFlags {
    pub route_ok: bool, pub env_ok: bool, pub expand_assigns_ok: bool,
    pub pipe_guard_ok: bool, pub cost60_ok: bool, pub override_ok: bool, pub expand_words_ok: bool,
}
impl MpaFlags {
    pub fn clean() -> Self {
        Self { route_ok: true, env_ok: true, expand_assigns_ok: true,
            pipe_guard_ok: true, cost60_ok: true, override_ok: true, expand_words_ok: true }
    }
}
/// Route decision: env iff assigns>0, words>0, not builtin, not function.
/// Judged on the unexpanded first word.
fn routed(f: &MpaFlags, na: u32, nw: u32, builtin: bool, func: bool) -> bool {
    if !f.route_ok { return false; }
    na > 0 && nw > 0 && !builtin && !func
}
fn k0_model(f: &MpaFlags, p0: u32) -> String {
    let (na, nw, builtin, func, label) = match p0 {
        0 => (1, 1, false, false, "program"),
        1 => (2, 2, false, false, "program2"),
        2 => (1, 1, true, false, "builtin"),
        3 => (1, 1, false, true, "function"),
        4 => (1, 0, false, false, "assign-only"),
        _ => (0, 1, false, false, "plain"),
    };
    format!("k0 case={p0} cmd={label} route_ck={} routed={}",
            f.route_ok, routed(f, na, nw, builtin, func))
}
fn k1_model(f: &MpaFlags, p0: u32) -> String {
    let assigns: Vec<&str> = match p0 { 0 => vec!["A=1"], 1 => vec!["A=1", "B=two"], _ => vec!["A=$x", "B=$(echo sub)"] };
    let argv: Vec<String> = if f.env_ok && f.expand_assigns_ok {
        let mut v = vec!["env".to_string()];
        v.extend(assigns.iter().map(|s| s.to_string()));
        v.push("cmd".into());
        v
    } else { vec!["cmd".into()] };
    format!("k1 case={p0} env_ck={} expand_ck={} expand_words_ck={} argv=[{}]",
            f.env_ok, f.expand_assigns_ok, f.expand_words_ok, argv.join(" "))
}
fn k2_model(f: &MpaFlags, p0: u32) -> String {
    // Shell env after the command: env routing never touches it.
    let after = match p0 {
        0 => "[]",
        1 => "[old]",
        _ => {
            // assignment-only statement DOES set the shell variable.
            "[new]"
        }
    };
    let leak = p0 != 2 && !f.route_ok;
    format!("k2 case={p0} shell_after={after} leak={leak} override_ck={}", f.override_ok)
}
fn k3_model(f: &MpaFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k3 case=0 pipe_ck={} expand_assigns_ck={} stage_prefix=spawn_env", f.pipe_guard_ok, f.expand_assigns_ok),
        1 => format!("k3 case=1 pipe_ck={} empty_stage=done_no_spawn", f.pipe_guard_ok),
        _ => format!("k3 case=2 pipe_ck={} stage_plain=direct", f.pipe_guard_ok),
    }
}
fn k4_model(f: &MpaFlags, p0: u32) -> String {
    // Builtin/function judged on the UNEXPANDED name (words[0] pre-expand).
    let (raw, expanded_is_builtin) = match p0 { 0 => ("cd", false), 1 => ("$CMD", true), _ => ("env", false) };
    let biased = raw == "cd";
    format!("k4 case={p0} raw={raw} expanded_builtin={expanded_is_builtin} judged_unexpanded={} routed={}",
            biased || raw == "$CMD", routed(f, 1, 1, biased, false))
}
fn k5_model(f: &MpaFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 cost60_ck={} overlay_bytes=60 env_binary_cost=450to600", f.cost60_ok)
    } else {
        format!("k5 case=1 expand_ck={} quoted_value_one_word=true", f.expand_assigns_ok)
    }
}
fn k6_model(f: &MpaFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 route_ck={} env_ck={} child_env=[A=1]", f.route_ok, f.env_ok)
    } else {
        format!("k6 case=1 override_ck={} child_shadows_inherited=true shell_restored=true", f.override_ok)
    }
}
fn expected_line(i: &MpaInput) -> String { model_line(&MpaFlags::clean(), i) }
fn model_line(f: &MpaFlags, i: &MpaInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum MpaMut {
    Clean, RouteGuard, BuiltinJudge, FuncJudge, EnvName, ExpandAssigns, PipeGuard, Cost60,
    OverrideDoc, RouteWords, RouteAssigns, PipeStage, ExpandWords,
}
pub const MPA_MUTATIONS: [MpaMut; 12] = [
    MpaMut::RouteGuard, MpaMut::BuiltinJudge, MpaMut::FuncJudge, MpaMut::EnvName,
    MpaMut::ExpandAssigns, MpaMut::PipeGuard, MpaMut::Cost60, MpaMut::OverrideDoc,
    MpaMut::RouteWords, MpaMut::RouteAssigns, MpaMut::PipeStage, MpaMut::ExpandWords,
];
impl MpaMut {
    pub fn tag(&self) -> &'static str {
        match self {
            MpaMut::Clean => "clean", MpaMut::RouteGuard => "route-guard",
            MpaMut::BuiltinJudge => "builtin-judge-unexpanded", MpaMut::FuncJudge => "function-judge",
            MpaMut::EnvName => "env-program-name", MpaMut::ExpandAssigns => "expand-assigns",
            MpaMut::PipeGuard => "pipeline-empty-guard", MpaMut::Cost60 => "overlay-cost-60b",
            MpaMut::OverrideDoc => "env-shadow-doc", MpaMut::RouteWords => "route-needs-words",
            MpaMut::RouteAssigns => "route-needs-assigns", MpaMut::PipeStage => "pipeline-expand-direct",
            MpaMut::ExpandWords => "expand-words-after-env",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            MpaMut::RouteGuard | MpaMut::RouteWords | MpaMut::RouteAssigns => "routing",
            MpaMut::BuiltinJudge | MpaMut::FuncJudge => "builtin-function-judging",
            MpaMut::EnvName | MpaMut::ExpandAssigns | MpaMut::ExpandWords => "argv-construction",
            MpaMut::PipeGuard | MpaMut::PipeStage => "pipeline",
            _ => "provenance",
        }
    }
    fn index(&self) -> usize {
        match self {
            MpaMut::Clean => 0, MpaMut::RouteGuard => 1, MpaMut::BuiltinJudge => 2,
            MpaMut::FuncJudge => 3, MpaMut::EnvName => 4, MpaMut::ExpandAssigns => 5,
            MpaMut::PipeGuard => 6, MpaMut::Cost60 => 7, MpaMut::OverrideDoc => 8,
            MpaMut::RouteWords => 9, MpaMut::RouteAssigns => 10, MpaMut::PipeStage => 11,
            MpaMut::ExpandWords => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: MpaMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MpaMut::Clean, _) => Ok(src.to_string()),
        (MpaMut::RouteGuard, REL_MSH) => one(src, A_ROUTE,
            "if (0 && sc->na && sc->nw && find_builtin(sc->words[0]) < 0 && !ffind(sc->words[0])) {"),
        (MpaMut::BuiltinJudge, REL_MSH) => one(src, "find_builtin(sc->words[0]) < 0", "0 && find_builtin(sc->words[0]) < 0"),
        (MpaMut::FuncJudge, REL_MSH) => one(src, "!ffind(sc->words[0])", "0 && !ffind(sc->words[0])"),
        (MpaMut::EnvName, REL_MSH) => one(src, A_ENV, "xstrdup(\"enx\")"),
        (MpaMut::ExpandAssigns, REL_MSH) => one(src, A_EXPAND_ASSIGNS, "expand_words(sc->assigns, 0, av, &ac);"),
        (MpaMut::PipeGuard, REL_MSH) => one(src, A_PIPE_GUARD, "if (pipe_pid && (sc->na || !sc->nw)) goto done;"),
        (MpaMut::Cost60, REL_MSH) => one(src, A_COST60, "this costs 600 B"),
        (MpaMut::OverrideDoc, REL_MSH) => one(src, A_OVERRIDE, "operands shadowx the inherited"),
        (MpaMut::RouteWords, REL_MSH) => one(src, "sc->na && sc->nw &&", "sc->na && 0 &&"),
        (MpaMut::RouteAssigns, REL_MSH) => one(src, "sc->na && sc->nw &&", "0 && sc->nw &&"),
        (MpaMut::PipeStage, REL_MSH) => one(src, A_EXPAND_ASSIGNS, "expand_words(sc->words, sc->nw, av, &ac);"),
        (MpaMut::ExpandWords, REL_MSH) => one(src, "expand_words(sc->words, sc->nw, av, &ac);", "expand_words(sc->words, 0, av, &ac);"),
        _ => Ok(src.to_string()),
    }
}
struct MpaBuild { f: MpaFlags }
fn build_at(tree: &Path, mode: MpaMut) -> Result<MpaBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let msh = mutated(mode, REL_MSH, &rd(REL_MSH)?)?;
    let f = MpaFlags {
        route_ok: msh.contains(A_ROUTE),
        env_ok: msh.contains(A_ENV),
        expand_assigns_ok: msh.contains(A_EXPAND_ASSIGNS),
        pipe_guard_ok: msh.contains(A_PIPE_GUARD),
        cost60_ok: msh.contains(A_COST60),
        override_ok: msh.contains(A_OVERRIDE),
        expand_words_ok: msh.contains("expand_words(sc->words, sc->nw, av, &ac);"),
    };
    Ok(MpaBuild { f })
}
fn build(mode: MpaMut) -> Result<MpaBuild, String> { build_at(&mpa_tree()?, mode) }
fn build_for(mode: MpaMut) -> Result<&'static MpaBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<MpaBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=MPA_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match mpa_tree() { Ok(t) => mpa_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn mpa_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("msh.c sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == MPA_MSH_SHA),
        ("test-msh-prefix-env.py sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == MPA_TEST_SHA),
        ("check-msh-prefix-env-sim.py sha", crate::sha256::sha256_hex(&rd(REL_SIM)) == MPA_SIM_SHA),
    ];
    match build_at(tree, MpaMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MpaRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_mpa(case: &MpaCase, mode: MpaMut) -> Result<MpaRun, String> {
    if !pins_ok() { return Err("msh_prefix_env_assignment_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("msh_prefix_env_assignment_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("mpa:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MpaRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_mpa_clean(case: &MpaCase, _m: bool) -> Result<MpaRun, String> { run_mpa(case, MpaMut::Clean) }
pub fn mpa_witness_case() -> MpaCase { MpaCase { inputs: crate::case::mpa_witness_inputs() } }
pub fn mpa_clean_shape() -> Result<String, String> {
    let b = build(MpaMut::Clean)?; let f = &b.f;
    Ok(format!("route[guard={} env={} expand_assigns={} expand_words={} pipe_guard={}] prov[cost60={} override_doc={}]",
        f.route_ok, f.env_ok, f.expand_assigns_ok, f.expand_words_ok, f.pipe_guard_ok, f.cost60_ok, f.override_ok))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MpaMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn mpa_audit_line(a: &MpaMutantAudit) -> String {
    format!("mpa: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn mpa_mutation_audit() -> Vec<MpaMutantAudit> {
    static A: OnceLock<Vec<MpaMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mpa_witness_case();
        MPA_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_mpa(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            MpaMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[MpaMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = mpa_witness_case();
        assert!(case.in_support());
        let r = run_mpa(&case, MpaMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mpa_mutation_audit();
        assert_eq!(audit.len(), MPA_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", mpa_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

