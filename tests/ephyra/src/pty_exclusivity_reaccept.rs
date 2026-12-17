//! ROCK Slice 109 `pty_open_exclusivity_and_inetd_reaccept_contract`
//! (A2-1548): pin A2-1533 (`6aaba13d`) with the A2-1543 root cause.
//!
//! The console `mshwrap` relay holds pair 0. Before A2-1533,
//! `b1_pty_open` had no one-end-per-direction rule, so inetd's
//! telnet child (or a second `pty_open_any` caller) shared pair
//! 0's rings with the console shell and session text painted the
//! local screen. The fix: a second same-direction open refuses
//! `K_ERR_AGAIN`, so `pty_open_any` advances to pair 1; combined
//! with inetd's bounded `child_terminate` + master close at
//! `session_end` and the bounded `relisten` retry, an abrupt
//! disconnect tears the session down and the next session
//! re-accepts on the released pair — never on pair 0.
//!
//! This slice models the allocator-plus-teardown sequence in
//! Rust over flags parsed from the pinned `bank1_pty.inc` open
//! window and the pinned `inetd.c` session-end path (exclusivity
//! per direction, release on teardown, fail-closed drop,
//! relisten bound), plus probes on the checker exclusivity /
//! multi-pair assertions and the bridge/sim reaccept contract.
//! Ten faithful mutants must all be killed with a structured
//! audit (`per: mutation <tag> killed=<bool> sig=<kind>` + JSON),
//! clean witness first, and zero `sig=build-error` /
//! `sig=struct`-only kills.

use crate::case::{PerCase, PerInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const PER_REV: &str = "6aaba13d1ff130374040449d75021655db9eb97c";

pub const PER_PTY_INC_SHA: &str = "21cee0faae1fef5981ab9416b9bc309bdafe8c3ced95f2f9410c9817380214e5";
pub const PER_CHECKER_SHA: &str = "261be339cfeef61f8301283c129306832a5beba696bcfb8b4e554554636353cf";
pub const PER_SIM_SHA: &str = "e662150c78d42fb84e953b00fde3eb9524a78e22ff3d162cbec9ae1573e2d852";
pub const PER_HOST_TEST_SHA: &str = "96c245c5e590f634234e04a3c69b092494ba31495bbb0cc629ad9d5231f4c213";
pub const PER_INETD_SHA: &str = "dd1e38b1579f0412ef6491053d407185d059f55bb86a2cf8f4bb8d5493af2f6f";

const REL_PTY_INC: &str = "os/maux/direct/bank1_pty.inc";
const REL_CHECKER: &str = "scripts/check-direct-pty.py";
const REL_SIM: &str = "scripts/test-maux-inetd-telnet-sim.py";
const REL_HOST_TEST: &str = "apps/maux/inetd_bridge_host_test.c";
const REL_INETD: &str = "apps/maux/inetd.c";

fn per_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PTY_INC, sha: PER_PTY_INC_SHA },
        PinFile { rel: REL_CHECKER, sha: PER_CHECKER_SHA },
        PinFile { rel: REL_SIM, sha: PER_SIM_SHA },
        PinFile { rel: REL_HOST_TEST, sha: PER_HOST_TEST_SHA },
        PinFile { rel: REL_INETD, sha: PER_INETD_SHA },
    ]
}

fn per_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_PTY_REACCEPT_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1533"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1533 tree (env, sibling, root, git objects).
pub fn per_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&per_candidates(), PER_REV, &per_files())
}

fn text_pins(pty_inc: &str, checker: &str, sim: &str, host_test: &str, inetd: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("pty master ref check", pty_inc.contains("lda     K_PTY_MREF,x")),
        ("pty slave ref check", pty_inc.contains("@slvref: lda     K_PTY_SREF,x")),
        ("pty err again on busy", pty_inc.contains("@refd:  beq     @fresh\n        lda     #K_ERR_AGAIN")),
        ("checker second master", checker.contains("sta RES+44")),
        ("checker second slave", checker.contains("sta RES+45")),
        ("checker pair1 dup block", checker.contains("lda #FD_PTYS1") && checker.contains("sta RES+31")),
        ("checker err again name", checker.contains("'ERR_AGAIN'")),
        ("sim session close", sim.contains("'the session closed (inetd tore it down)'")),
        ("sim console ban", sim.contains("CONSOLE_BAN")),
        ("host serve returned", host_test.contains("check(b1_exited, \"serve() returned after the abrupt disconnect\")")),
        ("host reconnect mode", host_test.contains("static int run_reconnect(const char *expect, const struct inetd_service *svc)")),
        ("inetd child terminate call", inetd.contains("child_terminate(pid);")),
        ("inetd master close", inetd.contains("close(wr_fd);")),
        ("inetd relisten bound", inetd.contains("tries < 16")),
        ("inetd fail closed drop", inetd.contains("\"inetd: no free PTY pair for %s\\n\", svc->prog);\n            goto close_conn;")),
    ]
}

pub fn per_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("bank1_pty.inc sha", crate::sha256::sha256_hex(&rd(REL_PTY_INC)) == PER_PTY_INC_SHA),
        ("check-direct-pty.py sha", crate::sha256::sha256_hex(&rd(REL_CHECKER)) == PER_CHECKER_SHA),
        ("test-maux-inetd-telnet-sim.py sha", crate::sha256::sha256_hex(&rd(REL_SIM)) == PER_SIM_SHA),
        ("inetd_bridge_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST_TEST)) == PER_HOST_TEST_SHA),
        ("inetd.c sha", crate::sha256::sha256_hex(&rd(REL_INETD)) == PER_INETD_SHA),
    ];
    v.extend(text_pins(&txt(REL_PTY_INC), &txt(REL_CHECKER), &txt(REL_SIM), &txt(REL_HOST_TEST), &txt(REL_INETD)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match per_tree() {
        Ok(t) => per_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PerMut {
    Clean,
    PerExclMasterRemoved,
    PerExclSlaveRemoved,
    PerReleaseRemoved,
    PerFailClosedRemoved,
    PerRelistenTriesSmall,
    PerCheckerDupBlockRemoved,
    PerCheckerSecondMasterRemoved,
    PerHostServeReturnedRemoved,
    PerSimSessionCloseRemoved,
    PerInetdMasterCloseRemoved,
}

pub const PER_MUTATIONS: [PerMut; 10] = [
    PerMut::PerExclMasterRemoved,
    PerMut::PerExclSlaveRemoved,
    PerMut::PerReleaseRemoved,
    PerMut::PerFailClosedRemoved,
    PerMut::PerRelistenTriesSmall,
    PerMut::PerCheckerDupBlockRemoved,
    PerMut::PerCheckerSecondMasterRemoved,
    PerMut::PerHostServeReturnedRemoved,
    PerMut::PerSimSessionCloseRemoved,
    PerMut::PerInetdMasterCloseRemoved,
];

impl PerMut {
    pub fn tag(self) -> &'static str {
        match self {
            PerMut::Clean => "clean",
            PerMut::PerExclMasterRemoved => "PerExclMasterRemoved",
            PerMut::PerExclSlaveRemoved => "PerExclSlaveRemoved",
            PerMut::PerReleaseRemoved => "PerReleaseRemoved",
            PerMut::PerFailClosedRemoved => "PerFailClosedRemoved",
            PerMut::PerRelistenTriesSmall => "PerRelistenTriesSmall",
            PerMut::PerCheckerDupBlockRemoved => "PerCheckerDupBlockRemoved",
            PerMut::PerCheckerSecondMasterRemoved => "PerCheckerSecondMasterRemoved",
            PerMut::PerHostServeReturnedRemoved => "PerHostServeReturnedRemoved",
            PerMut::PerSimSessionCloseRemoved => "PerSimSessionCloseRemoved",
            PerMut::PerInetdMasterCloseRemoved => "PerInetdMasterCloseRemoved",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            PerMut::Clean => "clean",
            PerMut::PerExclMasterRemoved | PerMut::PerExclSlaveRemoved => "exclusivity",
            PerMut::PerReleaseRemoved | PerMut::PerInetdMasterCloseRemoved => "teardown_release",
            PerMut::PerFailClosedRemoved | PerMut::PerRelistenTriesSmall => "fail_closed_relisten",
            PerMut::PerCheckerDupBlockRemoved | PerMut::PerCheckerSecondMasterRemoved => "checker_regression",
            PerMut::PerHostServeReturnedRemoved | PerMut::PerSimSessionCloseRemoved => "reaccept_proof",
        }
    }
    fn index(self) -> usize {
        if self == PerMut::Clean {
            return 0;
        }
        PER_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: PerMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PerMut::Clean, _) => Ok(src.to_string()),
        (PerMut::PerExclMasterRemoved, REL_PTY_INC) =>
            one(src, "        lda     K_PTY_MREF,x\n        bra     @refd\n", ""),
        (PerMut::PerExclSlaveRemoved, REL_PTY_INC) =>
            one(src, "@slvref: lda     K_PTY_SREF,x\n", "@slvref: lda     #0\n"),
        (PerMut::PerReleaseRemoved, REL_INETD) =>
            one(src, "    child_terminate(pid);               /* A2-1531: no unbounded waitpid */\n", ""),
        (PerMut::PerFailClosedRemoved, REL_INETD) =>
            one(src,
                "            fprintf(stderr, \"inetd: no free PTY pair for %s\\n\", svc->prog);\n            goto close_conn;",
                "            fprintf(stderr, \"inetd: no free PTY pair for %s\\n\", svc->prog);\n            /* keep serving anyway */"),
        (PerMut::PerRelistenTriesSmall, REL_INETD) =>
            one(src, "tries < 16", "tries < 2"),
        (PerMut::PerCheckerDupBlockRemoved, REL_CHECKER) =>
            one(src,
                "        lda #FD_PTYS1\n        jsr PRC_PTY_OPEN\n        sta RES+29\n        lda #2\n        sta P_FD\n        lda RES+29\n        sta P_TMP2\n        jsr PRC_SET_FDOBJ\n        ldx #1\n        lda PTY_SREF,x\n        sta RES+31\n",
                ""),
        (PerMut::PerCheckerSecondMasterRemoved, REL_CHECKER) =>
            one(src,
                "        lda #FD_PTYM0\n        jsr PRC_PTY_OPEN\n        lda K_RESULT\n        sta RES+44\n",
                ""),
        (PerMut::PerHostServeReturnedRemoved, REL_HOST_TEST) =>
            one(src,
                "    check(b1_exited, \"serve() returned after the abrupt disconnect\");\n",
                ""),
        (PerMut::PerSimSessionCloseRemoved, REL_SIM) =>
            one(src,
                "    check(re.search(r'(?m)^W5HTTP 0 .*close=([1-9]\\d*)', o1) is not None,\n          'the session closed (inetd tore it down)',\n          next((m[0] for m in re.finditer(r'(?m)^W5HTTP 0 .*$', o1)), ''))\n",
                ""),
        (PerMut::PerInetdMasterCloseRemoved, REL_INETD) =>
            one(src,
                "        close(wr_fd);                   /* the master; slave is the child's */\n",
                ""),
        _ => Ok(src.to_string()),
    }
}

// ---- allocator + teardown model ------------------------------------------------

struct PerBuild {
    pty_inc: String,
    checker: String,
    sim: String,
    host_test: String,
    inetd: String,
    excl_master: bool,
    excl_slave: bool,
    release: bool,
    fail_closed: bool,
    relisten_tries: u64,
}

fn open_window(pty_inc: &str) -> &str {
    match (pty_inc.find("b1_pty_open:"), pty_inc.find("@fresh:")) {
        (Some(a), Some(b)) if a < b => &pty_inc[a..b],
        _ => "",
    }
}

fn model_seq(b: &PerBuild, p0: u32) -> String {
    match p0 {
        0 => {
            // console holds pair0; session1 allocs pair1; teardown
            // releases (close master + child_terminate) or leaks.
            let second = if b.release { 1 } else { 2 };
            format!("1,{}", second)
        }
        1 => {
            // pair0 slave-held only: master opens, slave refuses →
            // allocator advances unless the slave check is gone.
            if b.excl_slave { "1".to_string() } else { "0".to_string() }
        }
        2 => {
            if b.fail_closed { "-1".to_string() } else { "0".to_string() }
        }
        3 => {
            if b.excl_master { "1".to_string() } else { "0".to_string() }
        }
        _ => {
            // relisten after 2 failed binds: attempts = min(3, tries)
            let attempts = 3.min(b.relisten_tries);
            let ok = if 3 <= b.relisten_tries { 1 } else { 0 };
            format!("{} {}", ok, attempts)
        }
    }
}

fn expected_seq(p0: u32) -> String {
    match p0 {
        0 => "1,1".to_string(),
        1 => "1".to_string(),
        2 => "-1".to_string(),
        3 => "1".to_string(),
        _ => "1 3".to_string(),
    }
}

fn probe(b: &PerBuild, inp: &PerInput) -> bool {
    match inp.kind {
        1 => match inp.p0 {
            0 => b.checker.contains("sta RES+44"),
            1 => b.checker.contains("sta RES+45"),
            2 => b.checker.contains("lda #FD_PTYS1") && b.checker.contains("sta RES+31"),
            3 => b.checker.contains("'ERR_AGAIN'"),
            _ => b.checker.contains("lda #FD_PTYS0\n        jsr PRC_PTY_OPEN"),
        },
        _ => match inp.p0 {
            0 => b.host_test.contains("check(b1_exited, \"serve() returned after the abrupt disconnect\")"),
            1 => b.host_test.contains("static int run_reconnect(const char *expect, const struct inetd_service *svc)"),
            2 => b.sim.contains("'the session closed (inetd tore it down)'"),
            3 => b.inetd.contains("child_terminate(pid);"),
            4 => b.inetd.contains("tries < 16"),
            _ => b.sim.contains("CONSOLE_BAN") && b.sim.contains("'console clean of {ban.decode()!r} ({name})'"),
        },
    }
}

fn model_line(b: &PerBuild, inp: &PerInput) -> String {
    match inp.kind {
        0 => format!("0 {}", model_seq(b, inp.p0)),
        _ => format!("{} {}", inp.kind, if probe(b, inp) { 1 } else { 0 }),
    }
}

fn expected_line(inp: &PerInput) -> String {
    match inp.kind {
        0 => format!("0 {}", expected_seq(inp.p0)),
        _ => format!("{} 1", inp.kind),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PerRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: PerMut) -> Result<&'static PerBuild, String> {
    static B: [OnceLock<Result<PerBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: PerMut) -> Result<PerBuild, String> {
    let tree = per_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let pty_inc = mutated(mode, REL_PTY_INC, &rd(REL_PTY_INC)?)?;
    let inetd = mutated(mode, REL_INETD, &rd(REL_INETD)?)?;
    let win = open_window(&pty_inc);
    let relisten_tries = inetd
        .find("tries < ")
        .and_then(|i| inetd[i + "tries < ".len()..].chars().take_while(|c| c.is_ascii_digit()).collect::<String>().parse().ok())
        .unwrap_or(0);
    Ok(PerBuild {
        excl_master: win.contains("lda     K_PTY_MREF,x"),
        excl_slave: pty_inc.contains("@slvref: lda     K_PTY_SREF,x"),
        release: {
            let w = inetd.find("session_end:").map(|i| &inetd[i..]).unwrap_or("");
            w.contains("close(wr_fd);") && w.contains("child_terminate(pid);")
        },
        fail_closed: inetd.contains("\"inetd: no free PTY pair for %s\\n\", svc->prog);\n            goto close_conn;"),
        relisten_tries,
        pty_inc,
        checker: mutated(mode, REL_CHECKER, &rd(REL_CHECKER)?)?,
        sim: mutated(mode, REL_SIM, &rd(REL_SIM)?)?,
        host_test: mutated(mode, REL_HOST_TEST, &rd(REL_HOST_TEST)?)?,
        inetd,
    })
}

pub fn run_per(case: &PerCase, mode: PerMut) -> Result<PerRun, String> {
    if !pins_ok() {
        return Err("pty_open_exclusivity_and_inetd_reaccept_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("pty_open_exclusivity_and_inetd_reaccept_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("per:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.pty_inc, &build.checker, &build.sim, &build.host_test, &build.inetd) {
        if !ok {
            failures.push(format!("per:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PerRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_per_clean(case: &PerCase, _mutate: bool) -> Result<PerRun, String> {
    run_per(case, PerMut::Clean)
}

/// One tripwire per `PER_MUTATIONS` family.
pub fn per_witness_case() -> PerCase {
    PerCase { inputs: crate::case::per_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PerMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn per_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `per: mutation <tag> killed=<bool> sig=<kind>`.
pub fn per_audit_line(a: &PerMutantAudit) -> String {
    format!("per: mutation {} killed={} sig={}", a.mutant, a.killed, per_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn per_mutation_audit() -> Vec<PerMutantAudit> {
    static A: OnceLock<Vec<PerMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = per_witness_case();
        let mut v = Vec::new();
        for m in PER_MUTATIONS {
            let (killed, by) = match run_per(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(PerMutantAudit {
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
pub fn write_audit_json(audit: &[PerMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = per_witness_case();
        assert!(case.in_support());
        let r = run_per(&case, PerMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        // Clean witness first (SKILL rule): a broken helper must fail
        // here loudly, not masquerade as mutant kills.
        clean_witness_passes();
        let audit = per_mutation_audit();
        assert_eq!(audit.len(), PER_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", per_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("per:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = PerCase {
            inputs: vec![
                PerInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                PerInput { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::per_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = per_witness_case();
        for cand in crate::case::per_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
