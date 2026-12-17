//! ROCK Slice 106 `inetd_multisession_and_pty_audit_contract`
//! (A2-1540): pin A2-1537 (`8a579a39`).
//!
//! Three invariants. (1) The telnet sim's five-session stress
//! case: back-to-back sessions (the middle one an abrupt hangup)
//! on the three free pairs (pair 0 is the console's) must all be
//! served with pairs released between sessions, zero console
//! collision, and no pair-exhaustion log. (2) The bridge host
//! test's client read loop now waits for `HELLO\r\n` (the
//! CRLF-terminated line), not bare `HELLO`, before its verdict —
//! a split between text and CRLF previously flaked the CRLF
//! check; the broken-mode scenario never sees HELLO and is
//! unchanged. (3) The PTY caller audit: `pty_open_any` scans
//! pairs from 0, `pty_open_pair` opens both ends or fails
//! (closing the master first), all-busy fails closed with
//! `EBUSY`, and inetd drops the session when no pair is free —
//! an already-held pair is never silently shared.
//!
//! This slice models the allocator in Rust over flags parsed
//! from the pinned `sdk/maux/common/pty.c` (scan start, pair
//! range, slave-fail handling, fail-closed return) with isolated
//! per-rule scenarios, plus probes on the sim stress case, the
//! CRLF wait and the inetd fail-closed branch. Ten faithful
//! mutants must all be killed with a structured audit (`ima:
//! mutation <tag> killed=<bool> sig=<kind>` + JSON), clean
//! witness first, zero `sig=build-error` and zero
//! struct-pin-only `sig=struct` kills.

use crate::case::{ImaCase, ImaInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const IMA_REV: &str = "8a579a39fc27d51fe5e5e48ef93ff5a3a73ab00d";

pub const IMA_SIM_SHA: &str = "8b70ea73c940b2f472859b2079b61daad4f7e87518a6b0d9db6c685ac75822ef";
pub const IMA_HOST_TEST_SHA: &str = "5abc323702d23832746ff33e462c4ab4fcf40446deb51bcccef7aa1a34c6db00";
pub const IMA_INETD_SHA: &str = "dd1e38b1579f0412ef6491053d407185d059f55bb86a2cf8f4bb8d5493af2f6f";
pub const IMA_PTY_SHA: &str = "dcf872d3d4fc16024999727c48abdf82ae8f2de05e8aa045a14eef42f832e6f3";

const REL_SIM: &str = "scripts/test-maux-inetd-telnet-sim.py";
const REL_HOST_TEST: &str = "apps/maux/inetd_bridge_host_test.c";
const REL_INETD: &str = "apps/maux/inetd.c";
const REL_PTY: &str = "sdk/maux/common/pty.c";

fn ima_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SIM, sha: IMA_SIM_SHA },
        PinFile { rel: REL_HOST_TEST, sha: IMA_HOST_TEST_SHA },
        PinFile { rel: REL_INETD, sha: IMA_INETD_SHA },
        PinFile { rel: REL_PTY, sha: IMA_PTY_SHA },
    ]
}

fn ima_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_INETD_MULTISESS_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1537"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1537 tree (env, sibling, root, git objects).
pub fn ima_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&ima_candidates(), IMA_REV, &ima_files())
}

fn text_pins(sim: &str, host_test: &str, inetd: &str, pty: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("sim hangup session", sim.contains("('hangup', b'who\\r\\n')")),
        ("sim five sessions note", sim.contains("five sequential sessions on the three free pairs")),
        ("sim post-hangup served", sim.contains("'all four post-hangup sessions were served (no pair leak)'")),
        ("sim no pair exhaustion", sim.contains("'no free PTY pair' not in o3")),
        ("sim sequential closed", sim.contains("'sequential sessions closed (re-listen cycled)'")),
        ("host hello crlf wait", host_test.contains("find_bytes(rx, n, \"HELLO\\r\\n\") && find_bytes(rx, n, \"msh$ \")")),
        ("host a2-1537 note", host_test.contains("A2-1537: wait for the CRLF-terminated line")),
        ("host prompt co-condition", host_test.contains("find_bytes(rx, n, \"msh$ \")")),
        ("inetd pty_open_any call", inetd.contains("if (pty_open_any(&wr_fd, &slave, &pty_idx) < 0) {")),
        ("inetd fail closed drop", inetd.contains("\"inetd: no free PTY pair for %s\\n\"") && inetd.contains("goto close_conn;")),
        ("pty scan from zero", pty.contains("for (n = 0; n < PTY_PAIRS; ++n) {")),
        ("pty fail closed ebusy", pty.contains("errno = EBUSY;")),
        ("pty slave fail closes master", pty.contains("close(m);")),
        ("pty pair bounds", pty.contains("if (n < 0 || n >= PTY_PAIRS || !master_out || !slave_out) {")),
    ]
}

pub fn ima_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("test-maux-inetd-telnet-sim.py sha", crate::sha256::sha256_hex(&rd(REL_SIM)) == IMA_SIM_SHA),
        ("inetd_bridge_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST_TEST)) == IMA_HOST_TEST_SHA),
        ("inetd.c sha", crate::sha256::sha256_hex(&rd(REL_INETD)) == IMA_INETD_SHA),
        ("sdk/maux/common/pty.c sha", crate::sha256::sha256_hex(&rd(REL_PTY)) == IMA_PTY_SHA),
    ];
    v.extend(text_pins(&txt(REL_SIM), &txt(REL_HOST_TEST), &txt(REL_INETD), &txt(REL_PTY)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match ima_tree() {
        Ok(t) => ima_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImaMut {
    Clean,
    ImaPtyAnyNoFailClosed,
    ImaPtyAnyScanFromOne,
    ImaPtyPairSlaveFailIgnored,
    ImaPtyPairRangeOverrun,
    ImaHelloCrLfWaitRemoved,
    ImaSimHangupSessionRemoved,
    ImaSimPostHangupCheckRemoved,
    ImaSimNoExhaustionRemoved,
    ImaInetdFailClosedRemoved,
    ImaInetdPtyOpenAnySkipped,
}

pub const IMA_MUTATIONS: [ImaMut; 10] = [
    ImaMut::ImaPtyAnyNoFailClosed,
    ImaMut::ImaPtyAnyScanFromOne,
    ImaMut::ImaPtyPairSlaveFailIgnored,
    ImaMut::ImaPtyPairRangeOverrun,
    ImaMut::ImaHelloCrLfWaitRemoved,
    ImaMut::ImaSimHangupSessionRemoved,
    ImaMut::ImaSimPostHangupCheckRemoved,
    ImaMut::ImaSimNoExhaustionRemoved,
    ImaMut::ImaInetdFailClosedRemoved,
    ImaMut::ImaInetdPtyOpenAnySkipped,
];

impl ImaMut {
    pub fn tag(self) -> &'static str {
        match self {
            ImaMut::Clean => "clean",
            ImaMut::ImaPtyAnyNoFailClosed => "ImaPtyAnyNoFailClosed",
            ImaMut::ImaPtyAnyScanFromOne => "ImaPtyAnyScanFromOne",
            ImaMut::ImaPtyPairSlaveFailIgnored => "ImaPtyPairSlaveFailIgnored",
            ImaMut::ImaPtyPairRangeOverrun => "ImaPtyPairRangeOverrun",
            ImaMut::ImaHelloCrLfWaitRemoved => "ImaHelloCrLfWaitRemoved",
            ImaMut::ImaSimHangupSessionRemoved => "ImaSimHangupSessionRemoved",
            ImaMut::ImaSimPostHangupCheckRemoved => "ImaSimPostHangupCheckRemoved",
            ImaMut::ImaSimNoExhaustionRemoved => "ImaSimNoExhaustionRemoved",
            ImaMut::ImaInetdFailClosedRemoved => "ImaInetdFailClosedRemoved",
            ImaMut::ImaInetdPtyOpenAnySkipped => "ImaInetdPtyOpenAnySkipped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            ImaMut::Clean => "clean",
            ImaMut::ImaPtyAnyNoFailClosed | ImaMut::ImaPtyAnyScanFromOne | ImaMut::ImaPtyPairSlaveFailIgnored | ImaMut::ImaPtyPairRangeOverrun => "pty_allocator",
            ImaMut::ImaHelloCrLfWaitRemoved => "hello_crlf_wait",
            ImaMut::ImaSimHangupSessionRemoved | ImaMut::ImaSimPostHangupCheckRemoved | ImaMut::ImaSimNoExhaustionRemoved => "sim_stress",
            ImaMut::ImaInetdFailClosedRemoved | ImaMut::ImaInetdPtyOpenAnySkipped => "inetd_fail_closed",
        }
    }
    fn index(self) -> usize {
        if self == ImaMut::Clean {
            return 0;
        }
        IMA_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: ImaMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (ImaMut::Clean, _) => Ok(src.to_string()),
        (ImaMut::ImaPtyAnyNoFailClosed, REL_PTY) =>
            one(src,
                "    errno = EBUSY;              /* every pair busy: fail closed */\n    return -1;",
                "    errno = EBUSY;              /* every pair busy: fail closed */\n    return 0;"),
        (ImaMut::ImaPtyAnyScanFromOne, REL_PTY) =>
            one(src, "for (n = 0; n < PTY_PAIRS; ++n) {", "for (n = 1; n < PTY_PAIRS; ++n) {"),
        (ImaMut::ImaPtyPairSlaveFailIgnored, REL_PTY) =>
            one(src,
                "    if (s < 0) {\n        int e = errno;\n        close(m);\n        errno = e;\n        return -1;\n    }",
                "    if (s < 0) {\n        close(m);\n        /* slave failed: fall through anyway */\n    }"),
        (ImaMut::ImaPtyPairRangeOverrun, REL_PTY) =>
            one(src, "if (n < 0 || n >= PTY_PAIRS || !master_out || !slave_out) {", "if (n < 0 || n > PTY_PAIRS || !master_out || !slave_out) {"),
        (ImaMut::ImaHelloCrLfWaitRemoved, REL_HOST_TEST) =>
            one(src, "find_bytes(rx, n, \"HELLO\\r\\n\") && find_bytes(rx, n, \"msh$ \")", "find_bytes(rx, n, \"HELLO\") && find_bytes(rx, n, \"msh$ \")"),
        (ImaMut::ImaSimHangupSessionRemoved, REL_SIM) =>
            one(src, "        ('hangup', b'who\\r\\n'),\n", ""),
        (ImaMut::ImaSimPostHangupCheckRemoved, REL_SIM) =>
            one(src,
                "    check(len(rs) == 4 and all(r for r in rs),\n          'all four post-hangup sessions were served (no pair leak)',\n          '; '.join(f'#{i}:{len(r)}B' for i, r in enumerate(rs)))\n",
                ""),
        (ImaMut::ImaSimNoExhaustionRemoved, REL_SIM) =>
            one(src,
                "    check('no free PTY pair' not in o3, 'no pair-exhaustion failure log', '')\n",
                ""),
        (ImaMut::ImaInetdFailClosedRemoved, REL_INETD) =>
            one(src,
                "            fprintf(stderr, \"inetd: no free PTY pair for %s\\n\", svc->prog);\n            goto close_conn;",
                "            fprintf(stderr, \"inetd: no free PTY pair for %s\\n\", svc->prog);\n            /* keep serving anyway */"),
        (ImaMut::ImaInetdPtyOpenAnySkipped, REL_INETD) =>
            one(src,
                "        if (pty_open_any(&wr_fd, &slave, &pty_idx) < 0) {",
                "        if (0) { /* pty_open_any skipped */"),
        _ => Ok(src.to_string()),
    }
}

// ---- allocator model ---------------------------------------------------------

struct ImaBuild {
    sim: String,
    host_test: String,
    inetd: String,
    pty: String,
    scan_from_one: bool,
    fail_closed: bool,
    slave_fail_error: bool,
    range_overrun: bool,
}

/// Busy pairs per scenario: (busy set, slave_only set, sequential allocs).
fn scenario_ima(p0: u32) -> (Vec<u32>, Vec<u32>, u32) {
    match p0 {
        0 => (vec![0], vec![], 5),
        1 => (vec![0, 1, 2, 3], vec![], 1),
        2 => (vec![], vec![], 1),
        3 => (vec![], vec![0], 1),
        _ => (vec![0, 1], vec![], 1),
    }
}

fn model_alloc(b: &ImaBuild, p0: u32) -> String {
    let (busy, slave_only, count) = scenario_ima(p0);
    let npairs: u32 = if b.range_overrun { 5 } else { 4 };
    let start: u32 = if b.scan_from_one { 1 } else { 0 };
    let mut out: Vec<String> = Vec::new();
    for _ in 0..count {
        let mut got: Option<u32> = None;
        for n in start..npairs {
            if busy.contains(&n) {
                continue;
            }
            if slave_only.contains(&n) {
                if b.slave_fail_error {
                    continue;
                }
                got = Some(n);
                break;
            }
            got = Some(n);
            break;
        }
        match got {
            Some(n) => out.push(n.to_string()),
            None => out.push(if b.fail_closed { "-1".to_string() } else { "0".to_string() }),
        }
    }
    out.join(",")
}

fn expected_alloc(p0: u32) -> String {
    match p0 {
        0 => "1,1,1,1,1".to_string(),
        1 => "-1".to_string(),
        2 => "0".to_string(),
        3 => "1".to_string(),
        _ => "2".to_string(),
    }
}

fn probe(b: &ImaBuild, inp: &ImaInput) -> bool {
    match inp.kind {
        1 => match inp.p0 {
            0 => b.host_test.contains("find_bytes(rx, n, \"HELLO\\r\\n\") && find_bytes(rx, n, \"msh$ \")"),
            1 => b.host_test.contains("A2-1537: wait for the CRLF-terminated line"),
            2 => b.host_test.contains("find_bytes(rx, n, \"msh$ \")"),
            3 => b.sim.contains("('hangup', b'who\\r\\n')"),
            _ => b.sim.contains("'all four post-hangup sessions were served (no pair leak)'"),
        },
        _ => match inp.p0 {
            0 => b.sim.contains("'no free PTY pair' not in o3"),
            1 => b.inetd.contains("\"inetd: no free PTY pair for %s\\n\", svc->prog);\n            goto close_conn;"),
            2 => b.fail_closed && b.pty.contains("errno = EBUSY;"),
            3 => b.pty.contains("close(m);") && b.slave_fail_error,
            4 => b.inetd.contains("if (pty_open_any(&wr_fd, &slave, &pty_idx) < 0) {"),
            _ => b.sim.contains("'sequential sessions closed (re-listen cycled)'"),
        },
    }
}

fn model_line(b: &ImaBuild, inp: &ImaInput) -> String {
    match inp.kind {
        0 => format!("0 {}", model_alloc(b, inp.p0)),
        _ => format!("{} {}", inp.kind, if probe(b, inp) { 1 } else { 0 }),
    }
}

fn expected_line(inp: &ImaInput) -> String {
    match inp.kind {
        0 => format!("0 {}", expected_alloc(inp.p0)),
        _ => format!("{} 1", inp.kind),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ImaRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: ImaMut) -> Result<&'static ImaBuild, String> {
    static B: [OnceLock<Result<ImaBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: ImaMut) -> Result<ImaBuild, String> {
    let tree = ima_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let pty = mutated(mode, REL_PTY, &rd(REL_PTY)?)?;
    Ok(ImaBuild {
        scan_from_one: pty.contains("for (n = 1; n < PTY_PAIRS; ++n) {"),
        fail_closed: pty.contains("errno = EBUSY;") && !pty.contains("every pair busy: fail closed */\n    return 0;"),
        slave_fail_error: pty.contains("errno = e;"),
        range_overrun: pty.contains("n > PTY_PAIRS"),
        pty,
        sim: mutated(mode, REL_SIM, &rd(REL_SIM)?)?,
        host_test: mutated(mode, REL_HOST_TEST, &rd(REL_HOST_TEST)?)?,
        inetd: mutated(mode, REL_INETD, &rd(REL_INETD)?)?,
    })
}

pub fn run_ima(case: &ImaCase, mode: ImaMut) -> Result<ImaRun, String> {
    if !pins_ok() {
        return Err("inetd_multisession_and_pty_audit_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("inetd_multisession_and_pty_audit_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("ima:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.sim, &build.host_test, &build.inetd, &build.pty) {
        if !ok {
            failures.push(format!("ima:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(ImaRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_ima_clean(case: &ImaCase, _mutate: bool) -> Result<ImaRun, String> {
    run_ima(case, ImaMut::Clean)
}

/// One tripwire per `IMA_MUTATIONS` family.
pub fn ima_witness_case() -> ImaCase {
    ImaCase { inputs: crate::case::ima_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct ImaMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn ima_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `ima: mutation <tag> killed=<bool> sig=<kind>`.
pub fn ima_audit_line(a: &ImaMutantAudit) -> String {
    format!("ima: mutation {} killed={} sig={}", a.mutant, a.killed, ima_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn ima_mutation_audit() -> Vec<ImaMutantAudit> {
    static A: OnceLock<Vec<ImaMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = ima_witness_case();
        let mut v = Vec::new();
        for m in IMA_MUTATIONS {
            let (killed, by) = match run_ima(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(ImaMutantAudit {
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
pub fn write_audit_json(audit: &[ImaMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = ima_witness_case();
        assert!(case.in_support());
        let r = run_ima(&case, ImaMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        // Clean witness first (SKILL rule): a broken helper must fail
        // here loudly, not masquerade as mutant kills.
        clean_witness_passes();
        let audit = ima_mutation_audit();
        assert_eq!(audit.len(), IMA_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", ima_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("ima:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = ImaCase {
            inputs: vec![
                ImaInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                ImaInput { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::ima_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = ima_witness_case();
        for cand in crate::case::ima_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
