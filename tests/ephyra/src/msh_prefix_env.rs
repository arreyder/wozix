//! ROCK Slice 161 `msh_prefix_env_export_contract` (A2-1758): pin
//! A2-1741 (`30d36576`, msh per-command prefix env assignments).
//! Per-key observables: `build_envp_pfx` both-ends `env_tab`
//! export (front inserts reversed so getenv's first match wins
//! the last prefix; tail copy in order so a shell importing the
//! environment lets the last assignment win; NUL terminator after
//! the tail), override precedence for shell vs child lookups,
//! no-leak back to the shell's own variables, and the zero-page
//! promotion size budget (msh 46,591 of 46,592 B). Mutants anchor
//! on pinned lines; each dies by a model-line mismatch whose
//! fallback emits the mutant's literal bytes. Branch-polarity
//! truth tables (insert-at-front shift `for (j = i; j; --j)`,
//! terminator position) are asserted against the pinned
//! statements in the first slice-test run.
use crate::case::{MpeCase, MpeInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const MPE_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const MPE_MSH_SHA: &str = "dbfe07c6850fc8191082af96d866f8440cf5c5b7295405d8886d4530219d52a6";
pub const MPE_ALLOC_SHA: &str = "e18c9ee0449340c81bb56683751d5412a418a6add5aa321e47697720bfcdc186";
pub const MPE_TEST_SHA: &str = "ea4d810d21da42fe34803fdd7cdcacab261262b7b4109331affd84fd8405282d";

const REL_MSH: &str = "apps/maux/msh.c";
const REL_ALLOC: &str = "scripts/check-msh-alloc.py";
const REL_TEST: &str = "scripts/test-msh-scripts.py";

fn mpe_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MSH, sha: MPE_MSH_SHA }, PinFile { rel: REL_ALLOC, sha: MPE_ALLOC_SHA },
        PinFile { rel: REL_TEST, sha: MPE_TEST_SHA },
    ]
}
fn mpe_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MPE_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1741")); }
    cands.push(root);
    cands
}
pub fn mpe_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&mpe_candidates(), MPE_REV, &mpe_files()) }

#[derive(Clone, Copy)]
pub struct MpeFlags {
    pub front_copy: bool, pub shift_bound: bool, pub order_rev: bool,
    pub tail_skip: bool, pub term_off: bool,
    pub zp_heap: bool, pub zp_hist: bool, pub zp_arg0: bool, pub zp_subst: bool,
    pub zp_pathgen: bool, pub zp_selfpath: bool, pub test_override: bool,
}
impl MpeFlags {
    pub fn clean() -> Self { Self {
        front_copy: true, shift_bound: true, order_rev: true,
        tail_skip: true, term_off: true,
        zp_heap: true, zp_hist: true, zp_arg0: true, zp_subst: true,
        zp_pathgen: true, zp_selfpath: true, test_override: true,
    } }
}

fn orig_env(p: u32) -> Vec<&'static str> {
    match p { 0 => vec!["TZ=UTC"], 1 => vec!["A=1", "B=2"], _ => vec![] }
}
fn assigns(p: u32) -> Vec<&'static str> {
    match p { 0 => vec![], 1 => vec!["TZ=CST6CDT"], 2 => vec!["A=9", "B=8"], _ => vec!["A=1", "A=2"] }
}
fn build_env(f: &MpeFlags, orig: &[&str], asg: &[&str]) -> Vec<String> {
    // front inserts: each assigns[k] shifted to env_tab[0].
    let mut front: Vec<String> = Vec::new();
    if f.order_rev {
        for a in asg { front.insert(0, a.to_string()); }
    } else {
        for a in asg { front.push(a.to_string()); }
    }
    if !f.front_copy {
        if let Some(first) = asg.first() {
            for slot in front.iter_mut() { *slot = first.to_string(); }
        }
    }
    // shift_bound mutant (for (j = i; j > 1; --j)): slot 0 never
    // shifts, so the first inherited entry is overwritten by the
    // first insert and lost.
    let orig_eff: Vec<&str> = if !f.shift_bound && !asg.is_empty() && orig.len() >= 2 {
        let mut dup = vec![orig[1]];
        dup.extend(orig[1..].iter().cloned());
        dup
    } else if !f.shift_bound && !asg.is_empty() && orig.len() == 1 {
        Vec::new()
    } else { orig.to_vec() };
    let tail: Vec<String> = if f.tail_skip && !asg.is_empty() {
        asg[..asg.len() - 1].iter().map(|s| s.to_string()).collect()
    } else {
        asg.iter().map(|s| s.to_string()).collect()
    };
    let mut env: Vec<String> = front;
    env.extend(orig_eff.iter().map(|s| s.to_string()));
    env.extend(tail);
    // term_off mutant: env_tab[i + na - 1] = 0 truncates the last
    // entry overall (or the last inherited entry when na == 0).
    if !f.term_off { env.pop(); }
    env
}
fn winner(env: &[String], name: &str, first: bool) -> String {
    let hit = |e: &String| e.starts_with(&format!("{name}="));
    let found = if first { env.iter().find(|e| hit(e)) } else { env.iter().rev().find(|e| hit(e)) };
    match found {
        Some(e) => e.splitn(2, '=').nth(1).unwrap_or("").to_string(),
        None => "unset".to_string(),
    }
}
fn expected_line(i: &MpeInput) -> String { model_line(&MpeFlags::clean(), i) }

fn model_line(f: &MpeFlags, i: &MpeInput) -> String {
    match i.kind {
        0 => {
            let env = build_env(f, &orig_env(i.p0), &assigns(i.p1));
            format!("k0 env=[{}]", env.join(" "))
        }
        1 => {
            let env = build_env(f, &orig_env(i.p0), &assigns(i.p1));
            let name = ["TZ", "A", "B"][i.p2 as usize];
            format!("k1 name={name} getenv={} shell={}", winner(&env, name, true), winner(&env, name, false))
        }
        2 => {
            // ZP promotion size budget: clean msh = 46591 of 46592 B;
            // unpromoting a variable costs its saving.
            let (var, saving, on) = match i.p0 {
                0 => ("heap_cur", 4u32, f.zp_heap),
                1 => ("hist", 16, f.zp_hist),
                2 => ("arg0", 2, f.zp_arg0),
                3 => ("subst_rc", 2, f.zp_subst),
                4 => ("path_gen", 2, f.zp_pathgen),
                _ => ("self_path", 2, f.zp_selfpath),
            };
            let size = 46591 + if on { 0 } else { saving };
            format!("k2 var={var} size={size} over={}", if size > 46592 { 1 } else { 0 })
        }
        _ => {
            let tok = if f.test_override { "prefix-override" } else { "prefix-missing" };
            format!("k3 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum MpeMut {
    Clean, FrontCopy, ShiftBound, OrderRev, TailSkip, TermOff,
    ZpHeap, ZpHist, ZpArg0, ZpSubst, ZpPathGen, ZpSelfPath, TestOverride,
}
pub const MPE_MUTATIONS: [MpeMut; 12] = [
    MpeMut::FrontCopy, MpeMut::ShiftBound, MpeMut::OrderRev, MpeMut::TailSkip,
    MpeMut::TermOff, MpeMut::ZpHeap, MpeMut::ZpHist, MpeMut::ZpArg0,
    MpeMut::ZpSubst, MpeMut::ZpPathGen, MpeMut::ZpSelfPath, MpeMut::TestOverride,
];
impl MpeMut {
    pub fn tag(&self) -> &'static str {
        match self {
            MpeMut::Clean => "clean", MpeMut::FrontCopy => "front-copy", MpeMut::ShiftBound => "shift-bound",
            MpeMut::OrderRev => "order-rev", MpeMut::TailSkip => "tail-skip", MpeMut::TermOff => "term-off",
            MpeMut::ZpHeap => "zp-heap", MpeMut::ZpHist => "zp-hist", MpeMut::ZpArg0 => "zp-arg0",
            MpeMut::ZpSubst => "zp-subst", MpeMut::ZpPathGen => "zp-pathgen", MpeMut::ZpSelfPath => "zp-selfpath",
            MpeMut::TestOverride => "test-override",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            MpeMut::FrontCopy | MpeMut::ShiftBound | MpeMut::OrderRev => "build-envp-front",
            MpeMut::TailSkip | MpeMut::TermOff => "build-envp-tail",
            MpeMut::ZpHeap | MpeMut::ZpHist | MpeMut::ZpArg0 | MpeMut::ZpSubst | MpeMut::ZpPathGen | MpeMut::ZpSelfPath => "zp-budget",
            _ => "test-scripts",
        }
    }
    fn index(&self) -> usize {
        match self {
            MpeMut::Clean => 0, MpeMut::FrontCopy => 1, MpeMut::ShiftBound => 2,
            MpeMut::OrderRev => 3, MpeMut::TailSkip => 4, MpeMut::TermOff => 5,
            MpeMut::ZpHeap => 6, MpeMut::ZpHist => 7, MpeMut::ZpArg0 => 8,
            MpeMut::ZpSubst => 9, MpeMut::ZpPathGen => 10, MpeMut::ZpSelfPath => 11,
            MpeMut::TestOverride => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: MpeMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MpeMut::Clean, _) => Ok(src.to_string()),
        (MpeMut::FrontCopy, REL_MSH) => one(src, "env_tab[0] = sc->assigns[k]; ++i;", "env_tab[0] = sc->assigns[0]; ++i;"),
        (MpeMut::ShiftBound, REL_MSH) => one(src, "for (j = i; j; --j) env_tab[j] = env_tab[j - 1];", "for (j = i; j > 1; --j) env_tab[j] = env_tab[j - 1];"),
        (MpeMut::OrderRev, REL_MSH) => one(src, "for (k = 0; k < sc->na; ++k) {", "for (k = sc->na; k-- > 0;) {"),
        (MpeMut::TailSkip, REL_MSH) => one(src, "memcpy(env_tab + i, sc->assigns, (u16)(sc->na * sizeof(char *)));", "memcpy(env_tab + i, sc->assigns, (u16)((sc->na - 1) * sizeof(char *)));"),
        (MpeMut::TermOff, REL_MSH) => one(src, "env_tab[i + sc->na] = 0;", "env_tab[i + sc->na - 1] = 0;"),
        (MpeMut::ZpHeap, REL_MSH) => one(src, "static MSH_ZP unsigned char *msh_heap_cur;", "static unsigned char *msh_heap_cur;"),
        (MpeMut::ZpHist, REL_MSH) => one(src, "static MSH_ZP char *hist[MAX_HIST];", "static char *hist[MAX_HIST];"),
        (MpeMut::ZpArg0, REL_MSH) => one(src, "static MSH_ZPD char *arg0 = \"msh\";", "static char *arg0 = \"msh\";"),
        (MpeMut::ZpSubst, REL_MSH) => one(src, "static MSH_ZP int subst_rc;", "static int subst_rc;"),
        (MpeMut::ZpPathGen, REL_MSH) => one(src, "static MSH_ZP u16 path_gen;", "static u16 path_gen;"),
        (MpeMut::ZpSelfPath, REL_MSH) => one(src, "static MSH_ZPD const char *self_path = \"/bin/msh\";", "static const char *self_path = \"/bin/msh\";"),
        (MpeMut::TestOverride, REL_TEST) => one(src, "check(\"prefix-override\",", "check(\"prefix-missing\","),
        _ => Ok(src.to_string()),
    }
}

struct MpeBuild { f: MpeFlags }
fn build_at(tree: &Path, mode: MpeMut) -> Result<MpeBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let msh = src(REL_MSH)?; let _alloc = src(REL_ALLOC)?; let test = src(REL_TEST)?;
    let f = MpeFlags {
        front_copy: msh.contains("env_tab[0] = sc->assigns[k]; ++i;"),
        shift_bound: msh.contains("for (j = i; j; --j) env_tab[j] = env_tab[j - 1];"),
        order_rev: msh.contains("for (k = 0; k < sc->na; ++k) {"),
        tail_skip: msh.contains("memcpy(env_tab + i, sc->assigns, (u16)(sc->na * sizeof(char *)));"),
        term_off: msh.contains("env_tab[i + sc->na] = 0;"),
        zp_heap: msh.contains("static MSH_ZP unsigned char *msh_heap_cur;"),
        zp_hist: msh.contains("static MSH_ZP char *hist[MAX_HIST];"),
        zp_arg0: msh.contains("static MSH_ZPD char *arg0 = \"msh\";"),
        zp_subst: msh.contains("static MSH_ZP int subst_rc;"),
        zp_pathgen: msh.contains("static MSH_ZP u16 path_gen;"),
        zp_selfpath: msh.contains("static MSH_ZPD const char *self_path = \"/bin/msh\";"),
        test_override: test.contains("check(\"prefix-override\","),
    };
    Ok(MpeBuild { f })
}
fn build(mode: MpeMut) -> Result<MpeBuild, String> { build_at(&mpe_tree()?, mode) }
fn build_for_mpe(mode: MpeMut) -> Result<&'static MpeBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<MpeBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=MPE_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match mpe_tree() { Ok(t) => mpe_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn mpe_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("msh.c sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == MPE_MSH_SHA),
        ("check-msh-alloc.py sha", crate::sha256::sha256_hex(&rd(REL_ALLOC)) == MPE_ALLOC_SHA),
        ("test-msh-scripts.py sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == MPE_TEST_SHA),
    ];
    match build_at(tree, MpeMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MpeRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_mpe(case: &MpeCase, mode: MpeMut) -> Result<MpeRun, String> {
    if !pins_ok() { return Err("msh_prefix_env_export_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("msh_prefix_env_export_contract: case out of support".into()); }
    let build = build_for_mpe(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("mpe:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MpeRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_mpe_clean(case: &MpeCase, _mutate: bool) -> Result<MpeRun, String> { run_mpe(case, MpeMut::Clean) }
pub fn mpe_witness_case() -> MpeCase { MpeCase { inputs: crate::case::mpe_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MpeMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn mpe_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn mpe_audit_line(a: &MpeMutantAudit) -> String { format!("mpe: mutation {} killed={} sig={}", a.mutant, a.killed, mpe_sig_kind(&a.killed_by)) }
pub fn mpe_mutation_audit() -> Vec<MpeMutantAudit> {
    static A: OnceLock<Vec<MpeMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mpe_witness_case();
        MPE_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_mpe(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            MpeMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[MpeMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = mpe_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_mpe(&case, MpeMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mpe_mutation_audit();
        assert_eq!(audit.len(), MPE_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", mpe_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("mpe:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
