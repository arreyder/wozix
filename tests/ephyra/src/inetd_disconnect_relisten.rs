//! ROCK Slice 103 `inetd_disconnect_relisten_contract` (A2-1535):
//! pin the A2-1531 (`f4ab83b2`) Part 1 `P0-INETD-REACCEPT-ON-DISCONNECT`.
//!
//! The kernel PTY has no hangup: closing the master only EOFs the
//! slave side, and `serve()` then blocked in `waitpid(pid, 0, 0)`
//! forever, so inetd never returned to the accept loop and a chip
//! session's listener (closed at accept) left TCP 23 dead. The fix:
//! `child_terminate()` polls `WNOHANG` inside a grace window
//! (`INETD_GRACE_TICKS`), escalates `SIGTERM`, then `SIGKILL` on the
//! reap deadline (`INETD_REAP_TICKS`) with the only blocking reap
//! inside the SIGKILL branch; `relisten()` retries the chip bind a
//! bounded 16 tries so a transient `R_STATE` never kills the daemon.
//!
//! This slice models both loops in Rust over the constants parsed
//! from the pinned `inetd.c` (grace/reap ticks, relisten bound) —
//! tick-exact scenarios for exits on their own, on SIGTERM, on
//! SIGKILL, exactly at the grace boundary, and after the reap
//! deadline — and probes the controlling statements (`WNOHANG`
//! first, TERM before KILL, single bounded blocking reap) plus the
//! host-test reconnect/relisten anchors and the bridge script
//! wiring. Ten faithful mutants must all be killed with a
//! structured audit (`idr: mutation <tag> killed=<bool> sig=<kind>`
//! + JSON), clean witness first, and zero `sig=build-error` kills.

use crate::case::{IdrCase, IdrInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const IDR_REV: &str = "f4ab83b2725ed893c1c4a489614a99ca1880ddd0";

pub const IDR_INETD_SHA: &str = "dd1e38b1579f0412ef6491053d407185d059f55bb86a2cf8f4bb8d5493af2f6f";
pub const IDR_HOST_TEST_SHA: &str = "8c0eae575c6099f6d3c92fe287971f09eb1b46cddc558c655a08da014003505e";
pub const IDR_SCRIPT_SHA: &str = "a73ba252f9444dd0e3432441df0ec6dd0fac6394c071e1dfa6d8f69bc492b6c6";

const REL_INETD: &str = "apps/maux/inetd.c";
const REL_HOST_TEST: &str = "apps/maux/inetd_bridge_host_test.c";
const REL_SCRIPT: &str = "scripts/test-maux-inetd-bridge-host.sh";

fn idr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_INETD, sha: IDR_INETD_SHA },
        PinFile { rel: REL_HOST_TEST, sha: IDR_HOST_TEST_SHA },
        PinFile { rel: REL_SCRIPT, sha: IDR_SCRIPT_SHA },
    ]
}

fn idr_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_INETD_RELISTEN_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1531"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1531 tree (env, sibling, root, git objects).
pub fn idr_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&idr_candidates(), IDR_REV, &idr_files())
}

fn text_pins(inetd: &str, host: &str, script: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("inetd grace ticks", inetd.contains("INETD_GRACE_TICKS 2")),
        ("inetd reap ticks", inetd.contains("INETD_REAP_TICKS 30")),
        ("inetd wnohang poll", inetd.contains("waitpid(pid, &st, WNOHANG)")),
        ("inetd sigterm branch", inetd.contains("(void)kill(pid, SIGTERM);")),
        ("inetd sigkill branch", inetd.contains("(void)kill(pid, SIGKILL);")),
        ("inetd bounded reap", inetd.contains("while (waitpid(pid, &st, 0) < 0 && errno == EINTR)")),
        ("inetd relisten bound", inetd.contains("tries < 16")),
        ("inetd relisten success", inetd.contains("if (id >= 0)\n            return id;")),
        ("inetd a2-1531 notes", inetd.contains("A2-1531: the kernel PTY has no hangup") && inetd.contains("A2-1531: after an abrupt peer FIN/RST")),
        ("host reconnect mode", host.contains("static int run_reconnect(const char *expect, const struct inetd_service *svc)")),
        ("host serve returned check", host.contains("check(b1_exited, \"serve() returned after the abrupt disconnect\")")),
        ("host child gone check", host.contains("check(c1_gone, \"child signalled and reaped at session end\")")),
        ("host second session check", host.contains("check(s2_ok, \"session 2 relayed on the re-armed listener\")")),
        ("host hang repro check", host.contains("check(!b1_exited, \"pre-fix serve() still stuck in waitpid after the disconnect\")")),
        ("host relisten mode", host.contains("static int run_relisten(void)")),
        ("host relisten settle check", host.contains("check(id == 1, \"relisten succeeds once the chip settles\")")),
        ("host relisten retries check", host.contains("check(calls == 3, \"relisten retries the failed binds\")")),
        ("script reconnect run", script.contains("\"$BIN\" --expect reconnect")),
        ("script relisten run", script.contains("\"$BIN\" --expect relisten")),
        ("script repro mode", script.contains("--repro")),
        ("script pass line", script.contains("test-maux-inetd-bridge-host: PASS (0 MAME)")),
    ]
}

pub fn idr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("inetd.c sha", crate::sha256::sha256_hex(&rd(REL_INETD)) == IDR_INETD_SHA),
        ("inetd_bridge_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST_TEST)) == IDR_HOST_TEST_SHA),
        ("test-maux-inetd-bridge-host.sh sha", crate::sha256::sha256_hex(&rd(REL_SCRIPT)) == IDR_SCRIPT_SHA),
    ];
    v.extend(text_pins(&txt(REL_INETD), &txt(REL_HOST_TEST), &txt(REL_SCRIPT)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match idr_tree() {
        Ok(t) => idr_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum IdrMut {
    Clean,
    IdrGraceZero,
    IdrGraceHuge,
    IdrReapShort,
    IdrReapHuge,
    IdrTermSendsKill,
    IdrBlockingWait,
    IdrRelistenTriesSmall,
    IdrRelistenTriesHuge,
    IdrHostTestAnchorRemoved,
    IdrScriptAnchorRemoved,
}

pub const IDR_MUTATIONS: [IdrMut; 10] = [
    IdrMut::IdrGraceZero,
    IdrMut::IdrGraceHuge,
    IdrMut::IdrReapShort,
    IdrMut::IdrReapHuge,
    IdrMut::IdrTermSendsKill,
    IdrMut::IdrBlockingWait,
    IdrMut::IdrRelistenTriesSmall,
    IdrMut::IdrRelistenTriesHuge,
    IdrMut::IdrHostTestAnchorRemoved,
    IdrMut::IdrScriptAnchorRemoved,
];

impl IdrMut {
    pub fn tag(self) -> &'static str {
        match self {
            IdrMut::Clean => "clean",
            IdrMut::IdrGraceZero => "IdrGraceZero",
            IdrMut::IdrGraceHuge => "IdrGraceHuge",
            IdrMut::IdrReapShort => "IdrReapShort",
            IdrMut::IdrReapHuge => "IdrReapHuge",
            IdrMut::IdrTermSendsKill => "IdrTermSendsKill",
            IdrMut::IdrBlockingWait => "IdrBlockingWait",
            IdrMut::IdrRelistenTriesSmall => "IdrRelistenTriesSmall",
            IdrMut::IdrRelistenTriesHuge => "IdrRelistenTriesHuge",
            IdrMut::IdrHostTestAnchorRemoved => "IdrHostTestAnchorRemoved",
            IdrMut::IdrScriptAnchorRemoved => "IdrScriptAnchorRemoved",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            IdrMut::Clean => "clean",
            IdrMut::IdrGraceZero | IdrMut::IdrGraceHuge => "grace",
            IdrMut::IdrReapShort | IdrMut::IdrReapHuge => "reap_deadline",
            IdrMut::IdrTermSendsKill | IdrMut::IdrBlockingWait => "escalation",
            IdrMut::IdrRelistenTriesSmall | IdrMut::IdrRelistenTriesHuge => "relisten_bound",
            IdrMut::IdrHostTestAnchorRemoved | IdrMut::IdrScriptAnchorRemoved => "anchors",
        }
    }
    fn index(self) -> usize {
        if self == IdrMut::Clean {
            return 0;
        }
        IDR_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: IdrMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (IdrMut::Clean, _) => Ok(src.to_string()),
        (IdrMut::IdrGraceZero, REL_INETD) =>
            one(src, "INETD_GRACE_TICKS 2", "INETD_GRACE_TICKS 0"),
        (IdrMut::IdrGraceHuge, REL_INETD) =>
            one(src, "INETD_GRACE_TICKS 2", "INETD_GRACE_TICKS 99"),
        (IdrMut::IdrReapShort, REL_INETD) =>
            one(src, "INETD_REAP_TICKS 30", "INETD_REAP_TICKS 3"),
        (IdrMut::IdrReapHuge, REL_INETD) =>
            one(src, "INETD_REAP_TICKS 30", "INETD_REAP_TICKS 999"),
        (IdrMut::IdrTermSendsKill, REL_INETD) =>
            one(src, "(void)kill(pid, SIGTERM);", "(void)kill(pid, SIGKILL);"),
        (IdrMut::IdrBlockingWait, REL_INETD) =>
            one(src, "pid_t w = waitpid(pid, &st, WNOHANG);", "pid_t w = waitpid(pid, &st, 0);"),
        (IdrMut::IdrRelistenTriesSmall, REL_INETD) =>
            one(src, "tries < 16", "tries < 4"),
        (IdrMut::IdrRelistenTriesHuge, REL_INETD) =>
            one(src, "tries < 16", "tries < 99"),
        (IdrMut::IdrHostTestAnchorRemoved, REL_HOST_TEST) =>
            one(src,
                "    check(id == 1, \"relisten succeeds once the chip settles\");\n    check(calls == 3, \"relisten retries the failed binds\");\n",
                ""),
        (IdrMut::IdrScriptAnchorRemoved, REL_SCRIPT) =>
            one(src,
                "echo \"== fixed tree: --expect reconnect (abrupt close, then session 2) ==\"\nrm -f \"$MARKER\" \"$CHILD_PID\"\nA2_BRIDGE_MARKER=\"$MARKER\" A2_BRIDGE_CHILD_PID=\"$CHILD_PID\" A2_BRIDGE_STUBBORN=1 \\\n    \"$BIN\" --expect reconnect --conf \"$ROOT/etc/inetd.conf\"\n",
                ""),
        _ => Ok(src.to_string()),
    }
}

// ---- loop models -------------------------------------------------------------

fn fn_body(text: &str, sig: &str) -> String {
    let Some(start) = text.find(sig) else { return String::new() };
    let Some(open) = text[start..].find('{').map(|i| start + i) else { return String::new() };
    let mut depth = 0i32;
    for (i, ch) in text[open..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return text[start..open + i + 1].to_string();
                }
            }
            _ => {}
        }
    }
    String::new()
}

fn parse_define_u64(text: &str, name: &str) -> u64 {
    let Some(i) = text.find(name) else { return 0 };
    let tail = &text[i + name.len()..];
    let digits: String = tail.chars().skip_while(|c| *c == ' ' || *c == '\t').take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

/// Tick-exact `child_terminate` loop: WNOHANG check first, then the
/// grace/SIGTERM check, then the reap-deadline SIGKILL (which reaps
/// blocking and returns). A TERM-fatal child exits 2 ticks after TERM.
fn simulate_terminate(grace: u64, reap: u64, exit_at: Option<u64>, term_fatal: bool) -> (u32, u32, u32) {
    let mut exit = exit_at;
    let mut termed = false;
    for tick in 0..2000u64 {
        if exit == Some(tick) {
            return (1, termed as u32, 0);
        }
        if !termed && tick >= grace {
            termed = true;
            if term_fatal {
                exit = Some(tick + 2);
            }
        }
        if tick >= reap {
            return (1, termed as u32, 1);
        }
    }
    (0, termed as u32, 0)
}

struct IdrBuild {
    inetd: String,
    host: String,
    script: String,
    grace: u64,
    reap: u64,
    tries: u64,
    term_body: String,
    relisten_body: String,
}

fn probe(build: &IdrBuild, inp: &IdrInput) -> bool {
    let b = &build.term_body;
    match inp.p0 {
        0 => matches!((b.find("waitpid(pid, &st, WNOHANG)"), b.find("SIGTERM")), (Some(a), Some(c)) if a < c),
        1 => matches!((b.find("SIGTERM"), b.find("SIGKILL")), (Some(a), Some(c)) if a < c),
        2 => b.matches("waitpid(pid, &st, 0)").count() == 1 && b.contains("while (waitpid(pid, &st, 0) < 0 && errno == EINTR)"),
        3 => build.relisten_body.contains("tries < 16"),
        4 => build.host.contains("static int run_relisten(void)")
            && build.host.contains("relisten succeeds once the chip settles")
            && build.host.contains("relisten retries the failed binds"),
        _ => build.script.contains("\"$BIN\" --expect reconnect")
            && build.script.contains("\"$BIN\" --expect relisten")
            && build.script.contains("--repro"),
    }
}

fn model_line(build: &IdrBuild, inp: &IdrInput) -> String {
    match inp.kind {
        0 => {
            let (exit_at, fatal) = [(Some(1u64), true), (Some(999), true), (None, false), (Some(2), true), (Some(40), false)][inp.p0 as usize];
            let (reaped, term, kill) = simulate_terminate(build.grace, build.reap, exit_at, fatal);
            format!("0 {} {} {}", reaped, term, kill)
        }
        1 => {
            let fails = inp.p0 as u64;
            let attempts = (fails + 1).min(build.tries);
            let ok = fails + 1 <= build.tries;
            format!("1 {} {}", if ok { 1 } else { 0 }, attempts)
        }
        _ => format!("2 {}", if probe(build, inp) { 1 } else { 0 }),
    }
}

fn expected_line(inp: &IdrInput) -> String {
    match inp.kind {
        0 => ["0 1 0 0", "0 1 1 0", "0 1 1 1", "0 1 0 0", "0 1 1 1"][inp.p0 as usize].to_string(),
        1 => {
            let fails = inp.p0 as u64;
            if fails + 1 <= 16 {
                format!("1 1 {}", fails + 1)
            } else {
                "1 0 16".to_string()
            }
        }
        _ => "2 1".to_string(),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct IdrRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: IdrMut) -> Result<&'static IdrBuild, String> {
    static B: [OnceLock<Result<IdrBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: IdrMut) -> Result<IdrBuild, String> {
    let tree = idr_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let inetd = mutated(mode, REL_INETD, &rd(REL_INETD)?)?;
    let relisten_body = fn_body(&inetd, "static int relisten(unsigned port)");
    let tries = relisten_body
        .find("tries < ")
        .and_then(|i| relisten_body[i + "tries < ".len()..].chars().take_while(|c| c.is_ascii_digit()).collect::<String>().parse().ok())
        .unwrap_or(0);
    Ok(IdrBuild {
        grace: parse_define_u64(&inetd, "INETD_GRACE_TICKS"),
        reap: parse_define_u64(&inetd, "INETD_REAP_TICKS"),
        tries,
        term_body: fn_body(&inetd, "static void child_terminate(pid_t pid)"),
        relisten_body,
        inetd,
        host: mutated(mode, REL_HOST_TEST, &rd(REL_HOST_TEST)?)?,
        script: mutated(mode, REL_SCRIPT, &rd(REL_SCRIPT)?)?,
    })
}

pub fn run_idr(case: &IdrCase, mode: IdrMut) -> Result<IdrRun, String> {
    if !pins_ok() {
        return Err("inetd_disconnect_relisten_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("inetd_disconnect_relisten_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("idr:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.inetd, &build.host, &build.script) {
        if !ok {
            failures.push(format!("idr:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(IdrRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_idr_clean(case: &IdrCase, _mutate: bool) -> Result<IdrRun, String> {
    run_idr(case, IdrMut::Clean)
}

/// One tripwire per `IDR_MUTATIONS` family.
pub fn idr_witness_case() -> IdrCase {
    IdrCase { inputs: crate::case::idr_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct IdrMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn idr_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `idr: mutation <tag> killed=<bool> sig=<kind>`.
pub fn idr_audit_line(a: &IdrMutantAudit) -> String {
    format!("idr: mutation {} killed={} sig={}", a.mutant, a.killed, idr_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn idr_mutation_audit() -> Vec<IdrMutantAudit> {
    static A: OnceLock<Vec<IdrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = idr_witness_case();
        let mut v = Vec::new();
        for m in IDR_MUTATIONS {
            let (killed, by) = match run_idr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(IdrMutantAudit {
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
pub fn write_audit_json(audit: &[IdrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = idr_witness_case();
        assert!(case.in_support());
        let r = run_idr(&case, IdrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        // Clean witness first (SKILL rule): a broken helper must fail
        // here loudly, not masquerade as mutant kills.
        clean_witness_passes();
        let audit = idr_mutation_audit();
        assert_eq!(audit.len(), IDR_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", idr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("idr:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = IdrCase {
            inputs: vec![
                IdrInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                IdrInput { kind: 1, p0: 17, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::idr_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = idr_witness_case();
        for cand in crate::case::idr_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
