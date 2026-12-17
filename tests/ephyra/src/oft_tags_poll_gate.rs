//! ROCK Slice 102 `oft_tags_and_poll_gate_contract` (A2-1532): pin
//! the A2-1509 (`c81ad644`) OFT-tag uniqueness guard and the
//! multi-fd `maux_poll` PTY read gate.
//!
//! Two invariants from the A2-1498/A2-1509 line:
//! 1. `OFT_*` `OFT_TYPE` tags are pairwise distinct. A2-1381 gave
//!    `OFT_PTYM` the value 6 beside `OFT_SOCK equ 6`; ca65 accepts
//!    duplicate equates silently and every kernel dispatch is an
//!    equality chain, so sockets were dispatched as PTY masters.
//!    `scripts/check-oft-tags.py` is the static guard (TAG regex,
//!    hex `$` values, clash iff a *different* name reuses a value),
//!    wired into `scripts/test-direct-minix.sh`.
//! 2. In `apps/maux/a2xterm.c` the multi-fd poll mask also carries
//!    the X11 socket, so the blocking PTY `read(from[0], ...)` runs
//!    only when the PTY's OWN bit is set:
//!    `if(ready>0 && (ready & (int)MAUX_POLL_FD(from[0])))` —
//!    otherwise a non-ready PTY fd blocks the loop. The single-fd
//!    branch polls `MAUX_POLL_FD(from[0])` directly.
//!
//! This slice models the checker's `scan()` over the checker's own
//! self-test fixture shapes (plus hex and same-name controls), with
//! hex handling and the clash condition derived from the pinned
//! script text, and probes the poll gate at its controlling
//! statement. Ten faithful mutants must all be killed with a
//! structured audit (`otp: mutation <tag> killed=<bool> sig=<kind>`
//! + JSON), clean witness first.

use crate::case::{OtpCase, OtpInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const OTP_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

pub const OTP_SCRIPT_SHA: &str = "42346a5f3351a171fc08fd7cbb4e0989006b6e033ec885c7495a7410b93d9470";
pub const OTP_MINIX_SHA: &str = "27ae6a4df6fbd35a0569939e2ebab2bf660f32afe6191659752855135724551d";
pub const OTP_XTERM_SHA: &str = "e77d1fb3df7300a3d428aa4be2407e3e5a8f1784346a979181ecaf0ef5c9178a";

const REL_SCRIPT: &str = "scripts/check-oft-tags.py";
const REL_MINIX: &str = "scripts/test-direct-minix.sh";
const REL_XTERM: &str = "apps/maux/a2xterm.c";

fn otp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SCRIPT, sha: OTP_SCRIPT_SHA },
        PinFile { rel: REL_MINIX, sha: OTP_MINIX_SHA },
        PinFile { rel: REL_XTERM, sha: OTP_XTERM_SHA },
    ]
}

fn otp_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_OFT_TAGS_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1509"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1509 tree (env, sibling, root, git objects).
pub fn otp_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&otp_candidates(), OTP_REV, &otp_files())
}

fn text_pins(script: &str, minix: &str, xterm: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("script tag regex", script.contains("OFT_[A-Z0-9_]+")),
        ("script clash condition", script.contains("if value in seen and seen[value] != name:")),
        ("script hex dollar parse", script.contains("startswith('$')")),
        ("script distinct message", script.contains("OFT_* tags distinct")),
        ("script duplicate message", script.contains("duplicate OFT tag value(s)")),
        ("script self-test good fixture", script.contains("OFT_PTYM equ 7")),
        ("script self-test dup fixture", script.contains("OFT_PTYM equ 6")),
        ("script self-test pass", script.contains("check-oft-tags --self-test:")),
        ("script a2-1381 note", script.contains("A2-1381 added `OFT_PTYM equ 6`")),
        ("minix wiring", minix.contains("python3 -I -B scripts/check-oft-tags.py")),
        ("minix wiring context", minix.contains("check-oft-tags")),
        ("xterm gate own bit", xterm.contains("(ready & (int)MAUX_POLL_FD(from[0]))")),
        ("xterm gate line", xterm.contains("if(ready>0 && (ready & (int)MAUX_POLL_FD(from[0]))) {")),
        ("xterm pty read", xterm.contains("n=read(from[0],req,sizeof req);")),
        ("xterm single-fd poll", xterm.contains("ready=maux_poll(MAUX_POLL_FD(from[0]),(unsigned long)clock()+1UL);")),
        ("xterm wmask own bit", xterm.contains("unsigned char wmask=(unsigned char)MAUX_POLL_FD(from[0]);")),
        ("xterm a2-1509 note", xterm.contains("A2-1509: the mask carries the X11 socket as well")),
    ]
}

pub fn otp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("check-oft-tags.py sha", crate::sha256::sha256_hex(&rd(REL_SCRIPT)) == OTP_SCRIPT_SHA),
        ("test-direct-minix.sh sha", crate::sha256::sha256_hex(&rd(REL_MINIX)) == OTP_MINIX_SHA),
        ("a2xterm.c sha", crate::sha256::sha256_hex(&rd(REL_XTERM)) == OTP_XTERM_SHA),
    ];
    v.extend(text_pins(&txt(REL_SCRIPT), &txt(REL_MINIX), &txt(REL_XTERM)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match otp_tree() {
        Ok(t) => otp_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OtpMut {
    Clean,
    OtpTagRegexBroken,
    OtpClashConditionWrong,
    OtpHexBroken,
    OtpGateRemoved,
    OtpGateWrongFd,
    OtpReadOutsideGate,
    OtpWiringRemoved,
    OtpSelfTestDupRemoved,
    OtpDistinctMsgWrong,
    OtpPollSingleRemoved,
}

pub const OTP_MUTATIONS: [OtpMut; 10] = [
    OtpMut::OtpTagRegexBroken,
    OtpMut::OtpClashConditionWrong,
    OtpMut::OtpHexBroken,
    OtpMut::OtpGateRemoved,
    OtpMut::OtpGateWrongFd,
    OtpMut::OtpReadOutsideGate,
    OtpMut::OtpWiringRemoved,
    OtpMut::OtpSelfTestDupRemoved,
    OtpMut::OtpDistinctMsgWrong,
    OtpMut::OtpPollSingleRemoved,
];

impl OtpMut {
    pub fn tag(self) -> &'static str {
        match self {
            OtpMut::Clean => "clean",
            OtpMut::OtpTagRegexBroken => "OtpTagRegexBroken",
            OtpMut::OtpClashConditionWrong => "OtpClashConditionWrong",
            OtpMut::OtpHexBroken => "OtpHexBroken",
            OtpMut::OtpGateRemoved => "OtpGateRemoved",
            OtpMut::OtpGateWrongFd => "OtpGateWrongFd",
            OtpMut::OtpReadOutsideGate => "OtpReadOutsideGate",
            OtpMut::OtpWiringRemoved => "OtpWiringRemoved",
            OtpMut::OtpSelfTestDupRemoved => "OtpSelfTestDupRemoved",
            OtpMut::OtpDistinctMsgWrong => "OtpDistinctMsgWrong",
            OtpMut::OtpPollSingleRemoved => "OtpPollSingleRemoved",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            OtpMut::Clean => "clean",
            OtpMut::OtpTagRegexBroken | OtpMut::OtpClashConditionWrong | OtpMut::OtpHexBroken => "tag_scan",
            OtpMut::OtpGateRemoved | OtpMut::OtpGateWrongFd | OtpMut::OtpReadOutsideGate
            | OtpMut::OtpPollSingleRemoved => "poll_gate",
            OtpMut::OtpWiringRemoved | OtpMut::OtpSelfTestDupRemoved | OtpMut::OtpDistinctMsgWrong => "wiring",
        }
    }
    fn index(self) -> usize {
        if self == OtpMut::Clean {
            return 0;
        }
        OTP_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: OtpMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (OtpMut::Clean, _) => Ok(src.to_string()),
        (OtpMut::OtpTagRegexBroken, REL_SCRIPT) =>
            one(src, "OFT_[A-Z0-9_]+", "OFT_[A-Z]+"),
        (OtpMut::OtpClashConditionWrong, REL_SCRIPT) =>
            one(src, "seen[value] != name", "seen[value] == name"),
        (OtpMut::OtpHexBroken, REL_SCRIPT) =>
            one(src, "startswith('$')", "startswith('#')"),
        (OtpMut::OtpGateRemoved, REL_XTERM) =>
            one(src, "if(ready>0 && (ready & (int)MAUX_POLL_FD(from[0]))) {", "if(1) {"),
        (OtpMut::OtpGateWrongFd, REL_XTERM) =>
            one(src, "(ready & (int)MAUX_POLL_FD(from[0]))", "(ready & (int)MAUX_POLL_FD(from[1]))"),
        (OtpMut::OtpReadOutsideGate, REL_XTERM) =>
            one(src,
                "if(ready>0 && (ready & (int)MAUX_POLL_FD(from[0]))) {\n            n=read(from[0],req,sizeof req);",
                "n=read(from[0],req,sizeof req);\n        if(ready>0 && (ready & (int)MAUX_POLL_FD(from[0]))) {"),
        (OtpMut::OtpWiringRemoved, REL_MINIX) =>
            one(src, "python3 -I -B scripts/check-oft-tags.py\n", ""),
        (OtpMut::OtpSelfTestDupRemoved, REL_SCRIPT) =>
            one(src, "OFT_SOCK equ 6\\nOFT_PTYM equ 6\\nOFT_PTYS equ 7", "OFT_SOCK equ 6\\nOFT_PTYM equ 9\\nOFT_PTYS equ 7"),
        (OtpMut::OtpDistinctMsgWrong, REL_SCRIPT) =>
            one(src, "OFT_* tags distinct", "OFT_* tags checked"),
        (OtpMut::OtpPollSingleRemoved, REL_XTERM) =>
            one(src,
                "int has_event, ready=maux_poll(MAUX_POLL_FD(from[0]),(unsigned long)clock()+1UL);",
                "int has_event, ready=0;"),
        _ => Ok(src.to_string()),
    }
}

// ---- tag-scan model ----------------------------------------------------------

const FIXTURES: [&str; 6] = [
    "OFT_FREE equ 0\nOFT_PIPE_R equ 1\nOFT_SOCK equ 6\nOFT_PTYM equ 7\nOFT_PTYS equ 8\n",
    "OFT_FREE equ 0\nOFT_PIPE_R equ 1\nOFT_SOCK equ 6\nOFT_PTYM equ 6\nOFT_PTYS equ 7\n",
    "OFT_FREE equ 0\nOFT_PIPE_R equ 1\nOFT_SOCK equ 6\nOFT_PTYM equ 7\nOFT_PTYS equ 7\n",
    "OFT_FREE equ 0\nOFT_PIPE_R equ 1\nOFT_SOCK equ $6\nOFT_PTYM equ 6\nOFT_PTYS equ 8\n",
    "OFT_FREE equ 0\nOFT_PIPE_R equ 1\nOFT_SOCK equ $6\nOFT_PTYM equ $7\nOFT_PTYS equ $8\n",
    "OFT_FREE equ 0\nOFT_PIPE_R equ 1\nOFT_SOCK equ 6\nOFT_SOCK equ 6\nOFT_PTYM equ 7\nOFT_PTYS equ 8\n",
];

fn scan_fixture(text: &str, hex_enabled: bool, clash_on_diff: bool) -> (usize, u32) {
    let mut seen: BTreeMap<u32, String> = BTreeMap::new();
    let mut clashes = 0usize;
    let mut first_val = 0u32;
    for line in text.lines() {
        let toks: Vec<&str> = line.split_whitespace().collect();
        if toks.len() < 3 || !toks[0].starts_with("OFT_") || toks[1] != "equ" {
            continue;
        }
        let (name, raw) = (toks[0], toks[2]);
        let value: u32 = if let Some(hex) = raw.strip_prefix('$') {
            if hex_enabled {
                u32::from_str_radix(hex, 16).unwrap_or(0)
            } else {
                0
            }
        } else {
            raw.parse().unwrap_or(0)
        };
        if let Some(prev) = seen.get(&value) {
            let is_clash = if clash_on_diff { prev != name } else { prev == name };
            if is_clash {
                if clashes == 0 {
                    first_val = value;
                }
                clashes += 1;
            }
        } else {
            seen.insert(value, name.to_string());
        }
    }
    (clashes, first_val)
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct OtpRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

struct OtpBuild {
    script: String,
    minix: String,
    xterm: String,
}

fn probe(build: &OtpBuild, inp: &OtpInput) -> bool {
    let x = &build.xterm;
    match (inp.kind, inp.p0) {
        (1, 0) => matches!((x.find("if(ready>0 && (ready & (int)MAUX_POLL_FD(from[0]))) {"), x.find("n=read(from[0],req,sizeof req);")), (Some(a), Some(b)) if a < b),
        (1, 1) => x.contains("(ready & (int)MAUX_POLL_FD(from[0]))"),
        (1, 2) => {
            let lines: Vec<&str> = x.lines().collect();
            let g = lines.iter().position(|l| l.contains("if(ready>0 && (ready & (int)MAUX_POLL_FD(from[0])))"));
            let r = lines.iter().position(|l| l.contains("n=read(from[0],req,sizeof req);"));
            matches!((g, r), (Some(g), Some(r)) if r > g && r - g <= 2)
        }
        (1, 3) => x.contains("A2-1509: the mask carries the X11 socket as well"),
        (1, 4) => x.contains("ready=maux_poll(MAUX_POLL_FD(from[0]),(unsigned long)clock()+1UL);"),
        (1, _) => x.contains("unsigned char wmask=(unsigned char)MAUX_POLL_FD(from[0]);"),
        (2, 0) => build.minix.contains("python3 -I -B scripts/check-oft-tags.py"),
        (2, 1) => build.script.contains("OFT_[A-Z0-9_]+"),
        (2, 2) => build.script.contains("seen[value] != name"),
        (2, 3) => build.script.contains("startswith('$')"),
        (2, 4) => build.script.contains("dup = 'OFT_FREE equ 0\\nOFT_PIPE_R equ 1\\nOFT_SOCK equ 6\\nOFT_PTYM equ 6\\nOFT_PTYS equ 7\\n'"),
        _ => build.script.contains("OFT_* tags distinct"),
    }
}

fn model_line(build: &OtpBuild, inp: &OtpInput) -> String {
    match inp.kind {
        0 => {
            let hex_enabled = build.script.contains("startswith('$')");
            let clash_on_diff = build.script.contains("seen[value] != name");
            let (n, v) = scan_fixture(FIXTURES[inp.p0 as usize], hex_enabled, clash_on_diff);
            format!("0 {} {}", n, v)
        }
        _ => format!("{} {}", inp.kind, if probe(build, inp) { 1 } else { 0 }),
    }
}

fn expected_line(inp: &OtpInput) -> String {
    match inp.kind {
        0 => ["0 0 0", "0 1 6", "0 1 7", "0 1 6", "0 0 0", "0 0 0"][inp.p0 as usize].to_string(),
        _ => format!("{} 1", inp.kind),
    }
}

fn build_for(mode: OtpMut) -> Result<&'static OtpBuild, String> {
    static B: [OnceLock<Result<OtpBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: OtpMut) -> Result<OtpBuild, String> {
    let tree = otp_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    Ok(OtpBuild {
        script: mutated(mode, REL_SCRIPT, &rd(REL_SCRIPT)?)?,
        minix: mutated(mode, REL_MINIX, &rd(REL_MINIX)?)?,
        xterm: mutated(mode, REL_XTERM, &rd(REL_XTERM)?)?,
    })
}

pub fn run_otp(case: &OtpCase, mode: OtpMut) -> Result<OtpRun, String> {
    if !pins_ok() {
        return Err("oft_tags_and_poll_gate_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("oft_tags_and_poll_gate_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("otp:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.script, &build.minix, &build.xterm) {
        if !ok {
            failures.push(format!("otp:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(OtpRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_otp_clean(case: &OtpCase, _mutate: bool) -> Result<OtpRun, String> {
    run_otp(case, OtpMut::Clean)
}

/// One tripwire per `OTP_MUTATIONS` family.
pub fn otp_witness_case() -> OtpCase {
    OtpCase { inputs: crate::case::otp_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct OtpMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn otp_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `otp: mutation <tag> killed=<bool> sig=<kind>`.
pub fn otp_audit_line(a: &OtpMutantAudit) -> String {
    format!("otp: mutation {} killed={} sig={}", a.mutant, a.killed, otp_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn otp_mutation_audit() -> Vec<OtpMutantAudit> {
    static A: OnceLock<Vec<OtpMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = otp_witness_case();
        let mut v = Vec::new();
        for m in OTP_MUTATIONS {
            let (killed, by) = match run_otp(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(OtpMutantAudit {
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
pub fn write_audit_json(audit: &[OtpMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = otp_witness_case();
        assert!(case.in_support());
        let r = run_otp(&case, OtpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = otp_mutation_audit();
        assert_eq!(audit.len(), OTP_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", otp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("otp:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 3, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = OtpCase {
            inputs: vec![
                OtpInput { kind: 0, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                OtpInput { kind: 2, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::otp_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = otp_witness_case();
        for cand in crate::case::otp_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
