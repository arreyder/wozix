//! ROCK Slice 105 `pty_open_exclusivity_contract` (A2-1538):
//! pin A2-1533 (`6aaba13d`).
//!
//! `b1_pty_open` enforces one end per direction per PTY pair: a
//! second open of an already-held master (or slave) direction
//! refuses with `K_ERR_AGAIN`, while the complementary direction
//! coexists and a closed pair re-opens freely. Without it, inetd's
//! telnet child shared pair 0's rings with the console `mshwrap`
//! shell; `pty_open_any`'s whole busy contract rests on the open
//! failing here. The exclusivity regression lives in
//! `scripts/check-direct-pty.py` (second master → RES+44, second
//! slave → RES+45, both `ERR_AGAIN`), the telnet I/O/typeahead/
//! flush invariants in `scripts/test-maux-inetd-telnet-sim.py`,
//! and the NVT byte-decode bridge contract in
//! `inetd_bridge_host_test.c` + `test-maux-inetd-bridge-host.sh`.
//!
//! This slice models the open decision in Rust over flags parsed
//! from the pinned `bank1_pty.inc` (per-direction ref checks,
//! direction select, error code) with isolated per-rule scenarios,
//! plus probes on the checker/sim/bridge assertions. Ten faithful
//! mutants must all be killed with a structured audit (`poe:
//! mutation <tag> killed=<bool> sig=<kind>` + JSON), clean witness
//! first, and zero `sig=build-error` kills.

use crate::case::{PoeCase, PoeInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const POE_REV: &str = "6aaba13d1ff130374040449d75021655db9eb97c";

pub const POE_PTY_INC_SHA: &str = "21cee0faae1fef5981ab9416b9bc309bdafe8c3ced95f2f9410c9817380214e5";
pub const POE_CHECKER_SHA: &str = "261be339cfeef61f8301283c129306832a5beba696bcfb8b4e554554636353cf";
pub const POE_SIM_SHA: &str = "e662150c78d42fb84e953b00fde3eb9524a78e22ff3d162cbec9ae1573e2d852";
pub const POE_HOST_TEST_SHA: &str = "96c245c5e590f634234e04a3c69b092494ba31495bbb0cc629ad9d5231f4c213";
pub const POE_SCRIPT_SHA: &str = "c2ba3565103a8b6933763f39c87d6305d9e2669e21a5bc0b2345af5bd82684d4";

const REL_PTY_INC: &str = "os/maux/direct/bank1_pty.inc";
const REL_CHECKER: &str = "scripts/check-direct-pty.py";
const REL_SIM: &str = "scripts/test-maux-inetd-telnet-sim.py";
const REL_HOST_TEST: &str = "apps/maux/inetd_bridge_host_test.c";
const REL_SCRIPT: &str = "scripts/test-maux-inetd-bridge-host.sh";

fn poe_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PTY_INC, sha: POE_PTY_INC_SHA },
        PinFile { rel: REL_CHECKER, sha: POE_CHECKER_SHA },
        PinFile { rel: REL_SIM, sha: POE_SIM_SHA },
        PinFile { rel: REL_HOST_TEST, sha: POE_HOST_TEST_SHA },
        PinFile { rel: REL_SCRIPT, sha: POE_SCRIPT_SHA },
    ]
}

fn poe_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_PTY_OPEN_TREE") {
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
pub fn poe_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&poe_candidates(), POE_REV, &poe_files())
}

fn text_pins(pty_inc: &str, checker: &str, sim: &str, host_test: &str, script: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("pty master ref check", pty_inc.contains("lda     K_PTY_MREF,x")),
        ("pty slave ref check", pty_inc.contains("@slvref: lda     K_PTY_SREF,x")),
        ("pty direction select", pty_inc.contains("cmp     #K_OFT_PTYS\n        beq     @slvref")),
        ("pty err again on busy", pty_inc.contains("@refd:  beq     @fresh\n        lda     #K_ERR_AGAIN")),
        ("pty a2-1533 note", pty_inc.contains("A2-1533: one end of each direction per pair")),
        ("checker err again name", checker.contains("'ERR_AGAIN'")),
        ("checker second master", checker.contains("sta RES+44")),
        ("checker second slave", checker.contains("sta RES+45")),
        ("checker same-direction note", checker.contains("second open of the SAME direction refuses ERR_AGAIN")),
        ("sim uname relay", sim.contains("'uname -a relayed with its output'")),
        ("sim no usage", sim.contains("'no corrupted-argument usage error'")),
        ("sim typeahead order", sim.contains("'typeahead line {w!r} present and in order'")),
        ("sim session close", sim.contains("'the session closed (inetd tore it down)'")),
        ("sim console ban", sim.contains("CONSOLE_BAN") && sim.contains("'console clean of {ban.decode()!r} ({name})'")),
        ("host bytes mode", host_test.contains("static int run_bytes(const struct inetd_service *svc)")),
        ("host bytes expect", host_test.contains("if (strcmp(expect, \"bytes\") == 0)")),
        ("script bytes case", script.contains("bytes_case typeahead")),
        ("script bytes cmp", script.contains("cmp -s \"$ROOT/build/inetd-bytes-$1.expected\" \"$dump\"")),
        ("script typeahead lines", script.contains("inetd-lines-$1.expected")),
    ]
}

pub fn poe_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("bank1_pty.inc sha", crate::sha256::sha256_hex(&rd(REL_PTY_INC)) == POE_PTY_INC_SHA),
        ("check-direct-pty.py sha", crate::sha256::sha256_hex(&rd(REL_CHECKER)) == POE_CHECKER_SHA),
        ("test-maux-inetd-telnet-sim.py sha", crate::sha256::sha256_hex(&rd(REL_SIM)) == POE_SIM_SHA),
        ("inetd_bridge_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST_TEST)) == POE_HOST_TEST_SHA),
        ("test-maux-inetd-bridge-host.sh sha", crate::sha256::sha256_hex(&rd(REL_SCRIPT)) == POE_SCRIPT_SHA),
    ];
    v.extend(text_pins(&txt(REL_PTY_INC), &txt(REL_CHECKER), &txt(REL_SIM), &txt(REL_HOST_TEST), &txt(REL_SCRIPT)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match poe_tree() {
        Ok(t) => poe_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PoeMut {
    Clean,
    PoeMasterCheckRemoved,
    PoeSlaveCheckRemoved,
    PoeDirectionSelectInverted,
    PoeErrAgainWrong,
    PoeCheckerSecondMasterRemoved,
    PoeCheckerSecondSlaveRemoved,
    PoeSimTypeaheadRemoved,
    PoeSimConsoleBanRemoved,
    PoeBridgeBytesExpectedRemoved,
    PoeHostBytesModeRemoved,
}

pub const POE_MUTATIONS: [PoeMut; 10] = [
    PoeMut::PoeMasterCheckRemoved,
    PoeMut::PoeSlaveCheckRemoved,
    PoeMut::PoeDirectionSelectInverted,
    PoeMut::PoeErrAgainWrong,
    PoeMut::PoeCheckerSecondMasterRemoved,
    PoeMut::PoeCheckerSecondSlaveRemoved,
    PoeMut::PoeSimTypeaheadRemoved,
    PoeMut::PoeSimConsoleBanRemoved,
    PoeMut::PoeBridgeBytesExpectedRemoved,
    PoeMut::PoeHostBytesModeRemoved,
];

impl PoeMut {
    pub fn tag(self) -> &'static str {
        match self {
            PoeMut::Clean => "clean",
            PoeMut::PoeMasterCheckRemoved => "PoeMasterCheckRemoved",
            PoeMut::PoeSlaveCheckRemoved => "PoeSlaveCheckRemoved",
            PoeMut::PoeDirectionSelectInverted => "PoeDirectionSelectInverted",
            PoeMut::PoeErrAgainWrong => "PoeErrAgainWrong",
            PoeMut::PoeCheckerSecondMasterRemoved => "PoeCheckerSecondMasterRemoved",
            PoeMut::PoeCheckerSecondSlaveRemoved => "PoeCheckerSecondSlaveRemoved",
            PoeMut::PoeSimTypeaheadRemoved => "PoeSimTypeaheadRemoved",
            PoeMut::PoeSimConsoleBanRemoved => "PoeSimConsoleBanRemoved",
            PoeMut::PoeBridgeBytesExpectedRemoved => "PoeBridgeBytesExpectedRemoved",
            PoeMut::PoeHostBytesModeRemoved => "PoeHostBytesModeRemoved",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            PoeMut::Clean => "clean",
            PoeMut::PoeMasterCheckRemoved | PoeMut::PoeSlaveCheckRemoved => "ref_checks",
            PoeMut::PoeDirectionSelectInverted => "direction_select",
            PoeMut::PoeErrAgainWrong => "busy_error",
            PoeMut::PoeCheckerSecondMasterRemoved | PoeMut::PoeCheckerSecondSlaveRemoved => "checker_regression",
            PoeMut::PoeSimTypeaheadRemoved | PoeMut::PoeSimConsoleBanRemoved => "telnet_sim",
            PoeMut::PoeBridgeBytesExpectedRemoved | PoeMut::PoeHostBytesModeRemoved => "bridge_bytes",
        }
    }
    fn index(self) -> usize {
        if self == PoeMut::Clean {
            return 0;
        }
        POE_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: PoeMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PoeMut::Clean, _) => Ok(src.to_string()),
        (PoeMut::PoeMasterCheckRemoved, REL_PTY_INC) =>
            one(src, "        lda     K_PTY_MREF,x\n        bra     @refd\n", ""),
        (PoeMut::PoeSlaveCheckRemoved, REL_PTY_INC) =>
            one(src, "@slvref: lda     K_PTY_SREF,x\n", "@slvref: lda     #0\n"),
        (PoeMut::PoeDirectionSelectInverted, REL_PTY_INC) =>
            one(src, "cmp     #K_OFT_PTYS\n        beq     @slvref", "cmp     #K_OFT_PTYS\n        bne     @slvref"),
        (PoeMut::PoeErrAgainWrong, REL_PTY_INC) =>
            one(src, "@refd:  beq     @fresh\n        lda     #K_ERR_AGAIN", "@refd:  beq     @fresh\n        lda     #K_ERR_NFILE"),
        (PoeMut::PoeCheckerSecondMasterRemoved, REL_CHECKER) =>
            one(src,
                "        lda #FD_PTYM0\n        jsr PRC_PTY_OPEN\n        lda K_RESULT\n        sta RES+44\n",
                ""),
        (PoeMut::PoeCheckerSecondSlaveRemoved, REL_CHECKER) =>
            one(src,
                "        lda #FD_PTYS0\n        jsr PRC_PTY_OPEN\n        lda K_RESULT\n        sta RES+45\n",
                ""),
        (PoeMut::PoeSimTypeaheadRemoved, REL_SIM) =>
            one(src,
                "        check(i >= 0, f'typeahead line {w!r} present and in order', repr(r2))\n",
                ""),
        (PoeMut::PoeSimConsoleBanRemoved, REL_SIM) =>
            one(src,
                "            check(not hit, f'console clean of {ban.decode()!r} ({name})',\n                  '; '.join(hit))\n",
                ""),
        (PoeMut::PoeBridgeBytesExpectedRemoved, REL_SCRIPT) =>
            one(src,
                "printf 'cd home\\nls\\n'       > \"$ROOT/build/inetd-bytes-typeahead.expected\"\n",
                ""),
        (PoeMut::PoeHostBytesModeRemoved, REL_HOST_TEST) =>
            one(src,
                "    if (strcmp(expect, \"bytes\") == 0)\n        return run_bytes(&cfg.svc[idx]);\n",
                ""),
        _ => Ok(src.to_string()),
    }
}

// ---- open-decision model -----------------------------------------------------

struct PoeBuild {
    pty_inc: String,
    checker: String,
    sim: String,
    host_test: String,
    script: String,
    check_enabled: bool,
    master_check: bool,
    slave_check: bool,
    dir_inverted: bool,
    err_code: u32,
}

/// (mref, sref, want_slave) per scenario; result 1 = ERR_AGAIN, 0 = open.
fn scenario(p0: u32) -> (u32, u32, bool) {
    match p0 {
        0 => (1, 1, false),
        1 => (1, 1, true),
        2 => (0, 1, false),
        3 => (0, 0, true),
        _ => (1, 0, true),
    }
}

fn model_open(b: &PoeBuild, p0: u32) -> u32 {
    let (mref, sref, want_slave) = scenario(p0);
    if !b.check_enabled {
        return 0;
    }
    let slave_branch = if b.dir_inverted { !want_slave } else { want_slave };
    let held = if slave_branch {
        b.slave_check && sref > 0
    } else {
        b.master_check && mref > 0
    };
    if held { b.err_code } else { 0 }
}

fn expected_open(p0: u32) -> u32 {
    match p0 {
        0 | 1 => 1,
        _ => 0,
    }
}

fn probe(b: &PoeBuild, inp: &PoeInput) -> bool {
    match inp.kind {
        1 => match inp.p0 {
            0 => b.checker.contains("'ERR_AGAIN'"),
            1 => b.checker.contains("sta RES+44"),
            2 => b.checker.contains("sta RES+45"),
            3 => b.checker.contains("second open of the SAME direction refuses ERR_AGAIN"),
            _ => b.checker.contains("lda #FD_PTYM0\n        jsr PRC_PTY_OPEN")
                && b.checker.contains("lda #FD_PTYS0\n        jsr PRC_PTY_OPEN"),
        },
        _ => match inp.p0 {
            0 => b.sim.contains("'uname -a relayed with its output'"),
            1 => b.sim.contains("'no corrupted-argument usage error'"),
            2 => b.sim.contains("'typeahead line {w!r} present and in order'"),
            3 => b.sim.contains("'the session closed (inetd tore it down)'"),
            4 => b.sim.contains("CONSOLE_BAN") && b.sim.contains("'console clean of {ban.decode()!r} ({name})'"),
            _ => b.host_test.contains("static int run_bytes(const struct inetd_service *svc)")
                && b.host_test.contains("if (strcmp(expect, \"bytes\") == 0)")
                && b.script.contains("inetd-bytes-typeahead.expected")
                && b.script.contains("cmp -s \"$ROOT/build/inetd-bytes-$1.expected\" \"$dump\""),
        },
    }
}

fn model_line(b: &PoeBuild, inp: &PoeInput) -> String {
    match inp.kind {
        0 => format!("0 {}", model_open(b, inp.p0)),
        _ => format!("{} {}", inp.kind, if probe(b, inp) { 1 } else { 0 }),
    }
}

fn expected_line(inp: &PoeInput) -> String {
    match inp.kind {
        0 => format!("0 {}", expected_open(inp.p0)),
        _ => format!("{} 1", inp.kind),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PoeRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: PoeMut) -> Result<&'static PoeBuild, String> {
    static B: [OnceLock<Result<PoeBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: PoeMut) -> Result<PoeBuild, String> {
    let tree = poe_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let pty_inc = mutated(mode, REL_PTY_INC, &rd(REL_PTY_INC)?)?;
    let err_code = if pty_inc.contains("@refd:  beq     @fresh\n        lda     #K_ERR_AGAIN") {
        1
    } else if pty_inc.contains("@refd:  beq     @fresh\n        lda     #K_ERR_NFILE") {
        2
    } else {
        0
    };
    let open_window = match (pty_inc.find("b1_pty_open:"), pty_inc.find("@fresh:")) {
        (Some(a), Some(b)) if a < b => &pty_inc[a..b],
        _ => "",
    };
    Ok(PoeBuild {
        check_enabled: pty_inc.contains("@refd:  beq     @fresh"),
        master_check: open_window.contains("lda     K_PTY_MREF,x"),
        slave_check: pty_inc.contains("@slvref: lda     K_PTY_SREF,x"),
        dir_inverted: pty_inc.contains("cmp     #K_OFT_PTYS\n        bne     @slvref"),
        err_code,
        pty_inc,
        checker: mutated(mode, REL_CHECKER, &rd(REL_CHECKER)?)?,
        sim: mutated(mode, REL_SIM, &rd(REL_SIM)?)?,
        host_test: mutated(mode, REL_HOST_TEST, &rd(REL_HOST_TEST)?)?,
        script: mutated(mode, REL_SCRIPT, &rd(REL_SCRIPT)?)?,
    })
}

pub fn run_poe(case: &PoeCase, mode: PoeMut) -> Result<PoeRun, String> {
    if !pins_ok() {
        return Err("pty_open_exclusivity_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("pty_open_exclusivity_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("poe:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.pty_inc, &build.checker, &build.sim, &build.host_test, &build.script) {
        if !ok {
            failures.push(format!("poe:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PoeRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_poe_clean(case: &PoeCase, _mutate: bool) -> Result<PoeRun, String> {
    run_poe(case, PoeMut::Clean)
}

/// One tripwire per `POE_MUTATIONS` family.
pub fn poe_witness_case() -> PoeCase {
    PoeCase { inputs: crate::case::poe_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PoeMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn poe_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `poe: mutation <tag> killed=<bool> sig=<kind>`.
pub fn poe_audit_line(a: &PoeMutantAudit) -> String {
    format!("poe: mutation {} killed={} sig={}", a.mutant, a.killed, poe_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn poe_mutation_audit() -> Vec<PoeMutantAudit> {
    static A: OnceLock<Vec<PoeMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = poe_witness_case();
        let mut v = Vec::new();
        for m in POE_MUTATIONS {
            let (killed, by) = match run_poe(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(PoeMutantAudit {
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
pub fn write_audit_json(audit: &[PoeMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = poe_witness_case();
        assert!(case.in_support());
        let r = run_poe(&case, PoeMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        // Clean witness first (SKILL rule): a broken helper must fail
        // here loudly, not masquerade as mutant kills.
        clean_witness_passes();
        let audit = poe_mutation_audit();
        assert_eq!(audit.len(), POE_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", poe_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("poe:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 6, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = PoeCase {
            inputs: vec![
                PoeInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                PoeInput { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::poe_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = poe_witness_case();
        for cand in crate::case::poe_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
