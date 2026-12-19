//! ROCK Slice 108 `msh_fork_lc_reload_and_stage_runner_contract`
//! (A2-1545): pin A2-1530 (`67faa476`).
//!
//! `maux_lc_reload()` used to re-resolve itself through PATH
//! (`find_cmd "msh"`), which since A2-1494/A2-1516 is the console
//! wrapper, not this LC build: every `msh_fork` child (background
//! jobs, substitution, pipes) failed the LC signature check and
//! died rc=126. The fix reloads from the running binary named by
//! argv[0] (`self_path`) first, keeps the PATH lookup only as the
//! A2-837 fallback when that path will not open, and `%`-verifies
//! the overlay against `__maux_lc_sig_ref`. The workstation
//! harness gained named stages (`--list-stages` / `--stage NAME`
//! with validation and preflight build / `--continue` with a
//! per-stage PASS/FAIL table); the default stays fail-fast. The
//! netraw stage drives `scripts/check-net-raw.py`, whose multi-FD
//! `maux_poll` audit builds `./scripts/pollgw` and runs the
//! gateway listen checks.
//!
//! This slice models the reload source resolution in Rust over
//! flags parsed from the pinned `maux_lc_reload` body (argv[0]
//! first vs PATH first, fallback presence, signature check), plus
//! probes on the stage-runner contract and the netraw/poll audit
//! wiring. Ten faithful mutants must all be killed with a
//! structured audit (`mfr: mutation <tag> killed=<bool>
//! sig=<kind>` + JSON), clean witness first, and zero
//! `sig=build-error` / `sig=struct`-only kills.

use crate::case::{MfrCase, MfrInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const MFR_REV: &str = "67faa476d8fb931e7dd4dbbfc12a2fda8121e97e";

pub const MFR_MSH_SHA: &str = "e5ec2d5414a6907105b8eb4d89a2a5a2ad34fe12a2160d2972a18bf94cf67978";
pub const MFR_WS_SHA: &str = "871b5b264785119b611ee584d0a9b0a99b93afc5c0b57d7202659ef3075a1b3e";
pub const MFR_NETRAW_SHA: &str = "26623c26bcfb2d5d0a9e518a85ceec000f68a197c8c89626b07fc89e6b024f26";

const REL_MSH: &str = "apps/maux/msh.c";
const REL_WS: &str = "scripts/test-direct-workstation.sh";
const REL_NETRAW: &str = "scripts/check-net-raw.py";

fn mfr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MSH, sha: MFR_MSH_SHA },
        PinFile { rel: REL_WS, sha: MFR_WS_SHA },
        PinFile { rel: REL_NETRAW, sha: MFR_NETRAW_SHA },
    ]
}

fn mfr_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_MSH_FORK_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1530"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1530 tree (env, sibling, root, git objects).
pub fn mfr_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&mfr_candidates(), MFR_REV, &mfr_files())
}

fn text_pins(msh: &str, ws: &str, netraw: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("msh argv0 first open", msh.contains("int fd = open(sp, O_RDONLY);")),
        ("msh path fallback", msh.contains("if (fd < 0 && find_cmd(\"msh\", cmd_path))")),
        ("msh sig check", msh.contains("if (dst[i] != __maux_lc_sig_ref[i]) _exit(126);")),
        ("msh fork reload call", msh.contains("if (p == 0) maux_lc_reload();")),
        ("msh self_path argv0", msh.contains("static const char *self_path") && msh.contains("reload from the running binary named by argv[0]")),
        ("ws stages list", ws.contains("STAGES=\"image sim boot ssc ksock httpd clients netraw ppp microdrivers slot5 cbank poll banks\"")),
        ("ws list-stages", ws.contains("--list-stages)")),
        ("ws stage validation", ws.contains("unknown stage '$2'")),
        ("ws continue mode", ws.contains("mode=continue")),
        ("ws failfast default", ws.contains("set -euo pipefail")),
        ("ws netraw stage call", ws.contains("timeout 900 python3 -I -B scripts/check-net-raw.py")),
        ("netraw pollgw build", netraw.contains("'./scripts/pollgw'")),
        ("netraw poll pass text", netraw.contains("SDK fcntl/poll PASS")),
    ]
}

pub fn mfr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("msh.c sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == MFR_MSH_SHA),
        ("test-direct-workstation.sh sha", crate::sha256::sha256_hex(&rd(REL_WS)) == MFR_WS_SHA),
        ("check-net-raw.py sha", crate::sha256::sha256_hex(&rd(REL_NETRAW)) == MFR_NETRAW_SHA),
    ];
    v.extend(text_pins(&txt(REL_MSH), &txt(REL_WS), &txt(REL_NETRAW)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match mfr_tree() {
        Ok(t) => mfr_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MfrMut {
    Clean,
    MfrReloadPathFirst,
    MfrReloadNoFallback,
    MfrReloadSigCheckRemoved,
    MfrStagesPollDropped,
    MfrListStagesRemoved,
    MfrStageValidationRemoved,
    MfrContinueRemoved,
    MfrNetrawStageDropped,
    MfrPollgwBuildRemoved,
    MfrForkReloadCallRemoved,
}

pub const MFR_MUTATIONS: [MfrMut; 10] = [
    MfrMut::MfrReloadPathFirst,
    MfrMut::MfrReloadNoFallback,
    MfrMut::MfrReloadSigCheckRemoved,
    MfrMut::MfrStagesPollDropped,
    MfrMut::MfrListStagesRemoved,
    MfrMut::MfrStageValidationRemoved,
    MfrMut::MfrContinueRemoved,
    MfrMut::MfrNetrawStageDropped,
    MfrMut::MfrPollgwBuildRemoved,
    MfrMut::MfrForkReloadCallRemoved,
];

impl MfrMut {
    pub fn tag(self) -> &'static str {
        match self {
            MfrMut::Clean => "clean",
            MfrMut::MfrReloadPathFirst => "MfrReloadPathFirst",
            MfrMut::MfrReloadNoFallback => "MfrReloadNoFallback",
            MfrMut::MfrReloadSigCheckRemoved => "MfrReloadSigCheckRemoved",
            MfrMut::MfrStagesPollDropped => "MfrStagesPollDropped",
            MfrMut::MfrListStagesRemoved => "MfrListStagesRemoved",
            MfrMut::MfrStageValidationRemoved => "MfrStageValidationRemoved",
            MfrMut::MfrContinueRemoved => "MfrContinueRemoved",
            MfrMut::MfrNetrawStageDropped => "MfrNetrawStageDropped",
            MfrMut::MfrPollgwBuildRemoved => "MfrPollgwBuildRemoved",
            MfrMut::MfrForkReloadCallRemoved => "MfrForkReloadCallRemoved",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            MfrMut::Clean => "clean",
            MfrMut::MfrReloadPathFirst | MfrMut::MfrReloadNoFallback | MfrMut::MfrReloadSigCheckRemoved => "reload_resolution",
            MfrMut::MfrStagesPollDropped | MfrMut::MfrListStagesRemoved | MfrMut::MfrStageValidationRemoved | MfrMut::MfrContinueRemoved => "stage_runner",
            MfrMut::MfrNetrawStageDropped | MfrMut::MfrPollgwBuildRemoved | MfrMut::MfrForkReloadCallRemoved => "audit_contract",
        }
    }
    fn index(self) -> usize {
        if self == MfrMut::Clean {
            return 0;
        }
        MFR_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: MfrMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MfrMut::Clean, _) => Ok(src.to_string()),
        (MfrMut::MfrReloadPathFirst, REL_MSH) =>
            one(src,
                "    int fd = open(sp, O_RDONLY);\n    if (fd < 0 && find_cmd(\"msh\", cmd_path))\n        fd = open(cmd_path, O_RDONLY);",
                "    int fd;\n    if (find_cmd(\"msh\", cmd_path))\n        sp = cmd_path;\n    fd = open(sp, O_RDONLY);"),
        (MfrMut::MfrReloadNoFallback, REL_MSH) =>
            one(src,
                "    int fd = open(sp, O_RDONLY);\n    if (fd < 0 && find_cmd(\"msh\", cmd_path))\n        fd = open(cmd_path, O_RDONLY);",
                "    int fd = open(sp, O_RDONLY);"),
        (MfrMut::MfrReloadSigCheckRemoved, REL_MSH) =>
            one(src,
                "        if (dst[i] != __maux_lc_sig_ref[i]) _exit(126);",
                "        if (0) _exit(126); /* sig check removed */"),
        (MfrMut::MfrStagesPollDropped, REL_WS) =>
            one(src,
                "STAGES=\"image sim boot ssc ksock httpd clients netraw ppp microdrivers slot5 cbank poll banks\"",
                "STAGES=\"image sim boot ssc ksock httpd clients netraw ppp microdrivers slot5 cbank banks\""),
        (MfrMut::MfrListStagesRemoved, REL_WS) =>
            one(src,
                "    --list-stages)\n        [ $# -eq 1 ] || { usage; exit 2; }\n        printf '%-14s %s\\n' stage description\n        for s in $STAGES; do printf '%-14s %s\\n' \"$s\" \"$(stage_desc \"$s\")\"; done\n        exit 0 ;;\n",
                ""),
        (MfrMut::MfrStageValidationRemoved, REL_WS) =>
            one(src,
                "            *) echo \"test-direct-workstation: unknown stage '$2'\" >&2; usage; exit 2 ;;\n",
                ""),
        (MfrMut::MfrContinueRemoved, REL_WS) =>
            one(src,
                "    --continue)\n        [ $# -eq 1 ] || { usage; exit 2; }\n        mode=continue ;;\n",
                ""),
        (MfrMut::MfrNetrawStageDropped, REL_WS) =>
            one(src,
                "    timeout 900 python3 -I -B scripts/check-net-raw.py \"$W/sim\" \"$W/sp.bin\" \"$W/ws.hdv\" \"$ROOT\"\n",
                ""),
        (MfrMut::MfrPollgwBuildRemoved, REL_NETRAW) =>
            one(src,
                "        subprocess.run(['go', 'build', '-buildvcs=false', '-o', gw, './scripts/pollgw'], cwd=root, check=True)\n",
                ""),
        (MfrMut::MfrForkReloadCallRemoved, REL_MSH) =>
            one(src,
                "    if (p == 0) maux_lc_reload();\n",
                ""),
        _ => Ok(src.to_string()),
    }
}

// ---- reload-resolution model ---------------------------------------------------

struct MfrBuild {
    msh: String,
    ws: String,
    netraw: String,
    window: String,
    argv0_first: bool,
    has_fallback: bool,
    sig_check: bool,
}

fn reload_window(msh: &str) -> String {
    let Some(start) = msh.find("static NOINLINE void maux_lc_reload(void)") else { return String::new() };
    let Some(open) = msh[start..].find('{').map(|i| start + i) else { return String::new() };
    let mut depth = 0i32;
    for (i, ch) in msh[open..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return msh[start..open + i + 1].to_string();
                }
            }
            _ => {}
        }
    }
    String::new()
}

/// (argv0 opens, PATH resolves) per scenario; source 0=argv0, 1=PATH, 2=fail.
fn scenario_mfr(p0: u32) -> (bool, bool) {
    match p0 {
        0 => (true, true),
        1 => (false, true),
        2 => (false, false),
        _ => (true, false),
    }
}

fn model_source(b: &MfrBuild, p0: u32) -> u32 {
    let (argv0_ok, path_ok) = scenario_mfr(p0);
    if b.argv0_first {
        if argv0_ok { 0 } else if b.has_fallback && path_ok { 1 } else { 2 }
    } else if path_ok {
        1
    } else if argv0_ok {
        0
    } else {
        2
    }
}

fn probe(b: &MfrBuild, inp: &MfrInput) -> bool {
    match inp.kind {
        1 => match inp.p0 {
            0 => b.ws.contains("STAGES=\"image sim boot ssc ksock httpd clients netraw ppp microdrivers slot5 cbank poll banks\""),
            1 => b.ws.contains("--list-stages)") && b.ws.contains("for s in $STAGES; do printf"),
            2 => b.ws.contains("unknown stage '$2'"),
            3 => b.ws.contains("--continue)") && b.ws.contains("mode=continue"),
            _ => {
                let start = b.ws.find("stage_netraw() {").unwrap_or(usize::MAX);
                let end = b.ws[start..].find("\nstage_").map(|i| start + i).unwrap_or(usize::MAX);
                start < end && b.ws[start..end].contains("scripts/check-net-raw.py")
            }
        },
        _ => match inp.p0 {
            0 => b.netraw.contains("'./scripts/pollgw'") && b.netraw.contains("'-buildvcs=false'"),
            1 => b.netraw.contains("SDK fcntl/poll PASS"),
            2 => b.msh.contains("if (p == 0) maux_lc_reload();"),
            3 => b.msh.contains("static const char *self_path") && b.msh.contains("reload from the running binary named by argv[0]"),
            4 => b.ws.contains("set -euo pipefail"),
            _ => matches!((b.ws.find("case \"${1:-}\" in"), b.ws.find("stage_preflight_env \"$ROOT\"")), (Some(a), Some(c)) if a < c),
        },
    }
}

fn model_line(b: &MfrBuild, inp: &MfrInput) -> String {
    match inp.kind {
        0 => {
            if inp.p0 == 4 {
                format!("0 {} {}", model_source(b, 0), if b.sig_check { 1 } else { 0 })
            } else {
                format!("0 {}", model_source(b, inp.p0))
            }
        }
        _ => format!("{} {}", inp.kind, if probe(b, inp) { 1 } else { 0 }),
    }
}

fn expected_line(inp: &MfrInput) -> String {
    match inp.kind {
        0 => {
            if inp.p0 == 4 {
                "0 0 1".to_string()
            } else {
                format!("0 {}", [0, 1, 2, 0][inp.p0 as usize])
            }
        }
        _ => format!("{} 1", inp.kind),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MfrRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: MfrMut) -> Result<&'static MfrBuild, String> {
    static B: [OnceLock<Result<MfrBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: MfrMut) -> Result<MfrBuild, String> {
    let tree = mfr_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let msh = mutated(mode, REL_MSH, &rd(REL_MSH)?)?;
    let window = reload_window(&msh);
    let argv0_open = window.find("int fd = open(sp, O_RDONLY);");
    let find_cmd_at = window.find("find_cmd(\"msh\", cmd_path)");
    Ok(MfrBuild {
        argv0_first: matches!((argv0_open, find_cmd_at), (Some(a), Some(b)) if a < b),
        has_fallback: window.contains("if (fd < 0 && find_cmd(\"msh\", cmd_path))"),
        sig_check: window.contains("if (dst[i] != __maux_lc_sig_ref[i]) _exit(126);"),
        window,
        msh,
        ws: mutated(mode, REL_WS, &rd(REL_WS)?)?,
        netraw: mutated(mode, REL_NETRAW, &rd(REL_NETRAW)?)?,
    })
}

pub fn run_mfr(case: &MfrCase, mode: MfrMut) -> Result<MfrRun, String> {
    if !pins_ok() {
        return Err("msh_fork_lc_reload_and_stage_runner_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("msh_fork_lc_reload_and_stage_runner_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("mfr:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.msh, &build.ws, &build.netraw) {
        if !ok {
            failures.push(format!("mfr:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MfrRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_mfr_clean(case: &MfrCase, _mutate: bool) -> Result<MfrRun, String> {
    run_mfr(case, MfrMut::Clean)
}

/// One tripwire per `MFR_MUTATIONS` family.
pub fn mfr_witness_case() -> MfrCase {
    MfrCase { inputs: crate::case::mfr_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MfrMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn mfr_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `mfr: mutation <tag> killed=<bool> sig=<kind>`.
pub fn mfr_audit_line(a: &MfrMutantAudit) -> String {
    format!("mfr: mutation {} killed={} sig={}", a.mutant, a.killed, mfr_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn mfr_mutation_audit() -> Vec<MfrMutantAudit> {
    static A: OnceLock<Vec<MfrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mfr_witness_case();
        let mut v = Vec::new();
        for m in MFR_MUTATIONS {
            let (killed, by) = match run_mfr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(MfrMutantAudit {
                mutant: m.tag().to_string(),
                family: m.family().to_string(),
                killed,
                killed_by: by,
            });
        }
        v
    }).clone()
}

/// Audit JSON must not use the reserved `a2-ephyra-` /tmp prefix.
pub fn write_audit_json(audit: &[MfrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = mfr_witness_case();
        assert!(case.in_support());
        let r = run_mfr(&case, MfrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        // Clean witness first (SKILL rule): a broken helper must fail
        // here loudly, not masquerade as mutant kills.
        clean_witness_passes();
        let audit = mfr_mutation_audit();
        assert_eq!(audit.len(), MFR_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", mfr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("mfr:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 3, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = MfrCase {
            inputs: vec![
                MfrInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                MfrInput { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::mfr_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = mfr_witness_case();
        for cand in crate::case::mfr_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
