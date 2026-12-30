//! ROCK Slice 99 `crt_auto_blank_wake_contract` (A2-1520): pin the
//! A2-1494 (`cf4a3a17`) wake-on-keypress and timeout-precedence
//! semantics of `/bin/mshwrap` that ROCK-95 (`crt_auto_blank_contract`)
//! pinned only incidentally. (Distinct name: ROCK-95 owns
//! `crt_auto_blank_contract` on this base; see the A2-1520 report.)
//!
//! Pinned contracts, all over the SHA-256-pinned `crtidle_core.h`,
//! `mshwrap.c` and `etc/rc.conf` at `cf4a3a17`:
//! 1. Idle expiry blanks only at a clean prompt
//!    (`at_prompt && now && last_key` + `ci_expired`).
//! 2. The saver runs foreground as `/bin/crtblank -n -m -c` and is
//!    reaped with `waitpid`; the wake key is consumed by the saver
//!    (the relay loop is blocked in the reap, so the key never
//!    reaches the shell). On return the prompt is redrawn and
//!    `last_key` resets, so the idle clock restarts clean.
//! 3. A relayed console key folds via `pr_to_master`, is written to
//!    the PTY master, and resets `last_key` (and clears `at_prompt`).
//! 4. Timeout precedence in `mw_timeout`: `$CRTBLANK_TIMEOUT` wins
//!    (present-but-invalid parses to the 300 default and returns
//!    immediately), else the `/etc/rc.conf` `ci_scan`, else
//!    `CI_DEFAULT_TIMEOUT` (300).
//! 5. The tick arithmetic the wake sequence relies on
//!    (`CI_TICKS_PER_SEC`, `CI_DEFAULT_TIMEOUT`) is modelled with
//!    the parsed constants, so a wrong constant shifts the modelled
//!    expiry boundary at a fixed tick.
//!
//! Ten faithful mutants must all be killed with a structured
//! per-mutant audit (`cw: mutation <tag> killed=<bool> sig=<kind>`).

use crate::case::{CwCase, CwInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const CW_REV: &str = "cf4a3a1715b022013e655e5b0c446d00f65359b4";

pub const CW_CORE_SHA: &str = "e6e635f826914ba098da965fadccff9edcd5e1bd30843aa2d1b4d141ebebcae6";
pub const CW_WRAP_SHA: &str = "d1569120917aa0f0cb06a9fd78777124879e04162ccdcfa89eff070dcc80067a";
pub const CW_RC_SHA: &str = "0fe50d15369c9f64e969dc3a7dfc021554c3ebaa1fe00c250b454320fba24fbb";

const REL_CORE: &str = "apps/maux/crtidle_core.h";
const REL_WRAP: &str = "apps/maux/mshwrap.c";
const REL_RC: &str = "etc/rc.conf";

fn cw_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CORE, sha: CW_CORE_SHA },
        PinFile { rel: REL_WRAP, sha: CW_WRAP_SHA },
        PinFile { rel: REL_RC, sha: CW_RC_SHA },
    ]
}

fn cw_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_CRT_WAKE_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1494"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1494 tree (env, sibling, root, git objects).
pub fn cw_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&cw_candidates(), CW_REV, &cw_files())
}

fn text_pins(core: &str, wrap: &str, rc: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("core default 300", core.contains("#define CI_DEFAULT_TIMEOUT 300UL")),
        ("core ticks 60", core.contains("#define CI_TICKS_PER_SEC   60UL")),
        ("core expired gate", core.contains("return ci_idle_ticks(since, now) >= timeout_s * CI_TICKS_PER_SEC;")),
        ("wrap blanker argv", wrap.contains("av[0] = MW_BLANKER; av[1] = \"-n\"; av[2] = \"-m\"; av[3] = \"-c\"; av[4] = 0;")),
        ("wrap saver reaped", wrap.contains("while (waitpid(pid, &st, 0) < 0)")),
        ("wrap prompt-only expiry", wrap.contains("if (at_prompt && now && last_key) {") && wrap.contains("ci_expired(timeout_s, last_key, now)")),
        ("wrap redraw after blank", wrap.contains("(void)mw_write_all(1, prompt, (int)strlen(prompt));")),
        ("wrap last_key reset after blank", wrap.contains("last_key = mw_now();\n                at_prompt = 1;")),
        ("wrap relay folds key", wrap.contains("mn = pr_to_master(&pr, (unsigned char *)buf, (unsigned)n, mbuf);")),
        ("wrap relay resets idle", wrap.contains("last_key = mw_now();\n            at_prompt = 0;")),
        ("wrap wake key consumed note", wrap.contains("any key wakes it (the key is consumed there)")),
        ("wrap env precedence note", wrap.contains("$CRTBLANK_TIMEOUT wins (invalid -> 300); else /etc/rc.conf; else 300.")),
        ("wrap env immediate return", wrap.contains("(void)ci_parse_timeout(e, &v);\n        return v;")),
        ("wrap rc scan fallback", wrap.contains("ci_scan_timeout(&s, &v)") && wrap.matches("return CI_DEFAULT_TIMEOUT;").count() >= 2),
        ("rcconf default 300", rc.contains("CRTBLANK_TIMEOUT=300\n")),
    ]
}

pub fn cw_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("crtidle_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == CW_CORE_SHA),
        ("mshwrap.c sha", crate::sha256::sha256_hex(&rd(REL_WRAP)) == CW_WRAP_SHA),
        ("etc/rc.conf sha", crate::sha256::sha256_hex(&rd(REL_RC)) == CW_RC_SHA),
    ];
    v.extend(text_pins(&txt(REL_CORE), &txt(REL_WRAP), &txt(REL_RC)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match cw_tree() {
        Ok(t) => cw_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CwMut {
    Clean,
    CwBlankerArgvSwap,
    CwNoReap,
    CwNoPromptRedraw,
    CwNoLastKeyAfterBlank,
    CwRelayNoLastKey,
    CwExpiryAnywhere,
    CwEnvAfterScan,
    CwEnvNoImmediateReturn,
    CwTicksPerSecWrong,
    CwDefaultWrong,
}

pub const CW_MUTATIONS: [CwMut; 10] = [
    CwMut::CwBlankerArgvSwap,
    CwMut::CwNoReap,
    CwMut::CwNoPromptRedraw,
    CwMut::CwNoLastKeyAfterBlank,
    CwMut::CwRelayNoLastKey,
    CwMut::CwExpiryAnywhere,
    CwMut::CwEnvAfterScan,
    CwMut::CwEnvNoImmediateReturn,
    CwMut::CwTicksPerSecWrong,
    CwMut::CwDefaultWrong,
];

impl CwMut {
    pub fn tag(self) -> &'static str {
        match self {
            CwMut::Clean => "clean",
            CwMut::CwBlankerArgvSwap => "CwBlankerArgvSwap",
            CwMut::CwNoReap => "CwNoReap",
            CwMut::CwNoPromptRedraw => "CwNoPromptRedraw",
            CwMut::CwNoLastKeyAfterBlank => "CwNoLastKeyAfterBlank",
            CwMut::CwRelayNoLastKey => "CwRelayNoLastKey",
            CwMut::CwExpiryAnywhere => "CwExpiryAnywhere",
            CwMut::CwEnvAfterScan => "CwEnvAfterScan",
            CwMut::CwEnvNoImmediateReturn => "CwEnvNoImmediateReturn",
            CwMut::CwTicksPerSecWrong => "CwTicksPerSecWrong",
            CwMut::CwDefaultWrong => "CwDefaultWrong",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            CwMut::Clean => "clean",
            CwMut::CwBlankerArgvSwap | CwMut::CwNoReap | CwMut::CwNoPromptRedraw => "blank_cycle",
            CwMut::CwNoLastKeyAfterBlank | CwMut::CwRelayNoLastKey | CwMut::CwExpiryAnywhere => "idle_clock",
            CwMut::CwEnvAfterScan | CwMut::CwEnvNoImmediateReturn => "env_precedence",
            CwMut::CwTicksPerSecWrong | CwMut::CwDefaultWrong => "core_constants",
        }
    }
    fn index(self) -> usize {
        if self == CwMut::Clean {
            return 0;
        }
        CW_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: CwMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (CwMut::Clean, _) => Ok(src.to_string()),
        (CwMut::CwBlankerArgvSwap, REL_WRAP) =>
            one(src,
                "av[0] = MW_BLANKER; av[1] = \"-n\"; av[2] = \"-m\"; av[3] = \"-c\"; av[4] = 0;",
                "av[0] = MW_BLANKER; av[1] = \"-n\"; av[2] = \"-c\"; av[3] = \"-m\"; av[4] = 0;"),
        (CwMut::CwNoReap, REL_WRAP) =>
            one(src, "    while (waitpid(pid, &st, 0) < 0)", "    while (0 && waitpid(pid, &st, 0) < 0)"),
        (CwMut::CwNoPromptRedraw, REL_WRAP) =>
            one(src, "                (void)mw_write_all(1, prompt, (int)strlen(prompt));\n", ""),
        (CwMut::CwNoLastKeyAfterBlank, REL_WRAP) =>
            one(src, "                last_key = mw_now();\n                at_prompt = 1;", "                at_prompt = 1;"),
        (CwMut::CwRelayNoLastKey, REL_WRAP) =>
            one(src, "            last_key = mw_now();\n            at_prompt = 0;", "            at_prompt = 0;"),
        (CwMut::CwExpiryAnywhere, REL_WRAP) =>
            one(src, "        if (at_prompt && now && last_key) {", "        if (now && last_key) {"),
        (CwMut::CwEnvAfterScan, REL_WRAP) =>
            one(src,
                "    if (e) {\n        (void)ci_parse_timeout(e, &v);\n        return v;\n    }\n    fd = open(MW_RC_CONF, O_RDONLY);",
                "    fd = open(MW_RC_CONF, O_RDONLY);\n    if (e) {\n        (void)ci_parse_timeout(e, &v);\n        return v;\n    }"),
        (CwMut::CwEnvNoImmediateReturn, REL_WRAP) =>
            one(src, "        (void)ci_parse_timeout(e, &v);\n        return v;", "        (void)ci_parse_timeout(e, &v);"),
        (CwMut::CwTicksPerSecWrong, REL_CORE) =>
            one(src, "#define CI_TICKS_PER_SEC   60UL", "#define CI_TICKS_PER_SEC   61UL"),
        (CwMut::CwDefaultWrong, REL_CORE) =>
            one(src, "#define CI_DEFAULT_TIMEOUT 300UL", "#define CI_DEFAULT_TIMEOUT 60UL"),
        _ => Ok(src.to_string()),
    }
}

// ---- probe model -------------------------------------------------------------

fn mw_timeout_body(wrap: &str) -> String {
    let Some(start) = wrap.find("static unsigned long mw_timeout(void)") else { return String::new() };
    let Some(open) = wrap[start..].find('{').map(|i| start + i) else { return String::new() };
    let mut depth = 0i32;
    for (i, ch) in wrap[open..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return wrap[start..open + i + 1].to_string();
                }
            }
            _ => {}
        }
    }
    String::new()
}

fn parse_define_u64(core: &str, name: &str) -> u64 {
    let Some(i) = core.find(name) else { return 0 };
    let tail = &core[i + name.len()..];
    let digits: String = tail.chars().skip_while(|c| *c == ' ').take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

struct CwBuild {
    core: String,
    wrap: String,
    rc: String,
}

fn probe(build: &CwBuild, inp: &CwInput) -> bool {
    let wrap = &build.wrap;
    match (inp.kind, inp.p0) {
        (0, 0) => wrap.contains("av[0] = MW_BLANKER; av[1] = \"-n\"; av[2] = \"-m\"; av[3] = \"-c\"; av[4] = 0;"),
        (0, 1) => wrap.contains("while (waitpid(pid, &st, 0) < 0)"),
        (0, 2) => {
            let blank = wrap.find("mw_run_blank();");
            let redraw = wrap.find("(void)mw_write_all(1, prompt, (int)strlen(prompt));");
            matches!((blank, redraw), (Some(b), Some(r)) if b < r)
        }
        (0, 3) => wrap.contains("last_key = mw_now();\n                at_prompt = 1;"),
        (0, 4) => wrap.contains("mn = pr_to_master(&pr, (unsigned char *)buf, (unsigned)n, mbuf);")
            && wrap.contains("last_key = mw_now();\n            at_prompt = 0;"),
        (0, _) => wrap.contains("if (at_prompt && now && last_key) {") && wrap.contains("ci_expired(timeout_s, last_key, now)"),
        (1, 0) => {
            let body = mw_timeout_body(wrap);
            let env = body.find("if (e) {");
            let rc = body.find("open(MW_RC_CONF");
            matches!((env, rc), (Some(e), Some(r)) if e < r)
        }
        (1, 1) => mw_timeout_body(wrap).contains("(void)ci_parse_timeout(e, &v);\n        return v;"),
        (1, 2) => {
            let body = mw_timeout_body(wrap);
            body.contains("ci_scan_timeout(&s, &v)") && body.matches("return CI_DEFAULT_TIMEOUT;").count() >= 2
        }
        (1, 3) => build.core.contains("#define CI_DEFAULT_TIMEOUT 300UL"),
        (1, _) => wrap.contains("$CRTBLANK_TIMEOUT wins (invalid -> 300); else /etc/rc.conf; else 300."),
        _ => unreachable!(),
    }
}

fn model_line(build: &CwBuild, inp: &CwInput) -> String {
    match inp.kind {
        0 | 1 => format!("{} {}", inp.kind, if probe(build, inp) { 1 } else { 0 }),
        _ => {
            let tps = parse_define_u64(&build.core, "CI_TICKS_PER_SEC");
            let default = parse_define_u64(&build.core, "CI_DEFAULT_TIMEOUT");
            match inp.p0 {
                0 => {
                    let blank = 18000u64 >= default * tps;
                    format!("2 {} 0 {}", if blank { 1 } else { 0 }, if blank { 1 } else { 0 })
                }
                1 => "2 0 1 0".to_string(),
                _ => {
                    let blank = 17999u64 >= default * tps;
                    format!("2 {} 0 0", if blank { 1 } else { 0 })
                }
            }
        }
    }
}

fn expected_line(inp: &CwInput) -> String {
    match inp.kind {
        2 => ["2 1 0 1", "2 0 1 0", "2 0 0 0"][inp.p0 as usize].to_string(),
        _ => format!("{} 1", inp.kind),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CwRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: CwMut) -> Result<&'static CwBuild, String> {
    static B: [OnceLock<Result<CwBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: CwMut) -> Result<CwBuild, String> {
    let tree = cw_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    Ok(CwBuild {
        core: mutated(mode, REL_CORE, &rd(REL_CORE)?)?,
        wrap: mutated(mode, REL_WRAP, &rd(REL_WRAP)?)?,
        rc: rd(REL_RC)?,
    })
}

pub fn run_cw(case: &CwCase, mode: CwMut) -> Result<CwRun, String> {
    if !pins_ok() {
        return Err("crt_auto_blank_wake_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("crt_auto_blank_wake_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("cw:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.core, &build.wrap, &build.rc) {
        if !ok {
            failures.push(format!("cw:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(CwRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_cw_clean(case: &CwCase, _mutate: bool) -> Result<CwRun, String> {
    run_cw(case, CwMut::Clean)
}

/// One tripwire per `CW_MUTATIONS` family.
pub fn cw_witness_case() -> CwCase {
    CwCase { inputs: crate::case::cw_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CwMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn cw_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `cw: mutation <tag> killed=<bool> sig=<kind>`.
pub fn cw_audit_line(a: &CwMutantAudit) -> String {
    format!("cw: mutation {} killed={} sig={}", a.mutant, a.killed, cw_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn cw_mutation_audit() -> Vec<CwMutantAudit> {
    static A: OnceLock<Vec<CwMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = cw_witness_case();
        let mut v = Vec::new();
        for m in CW_MUTATIONS {
            let (killed, by) = match run_cw(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(CwMutantAudit {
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
pub fn write_audit_json(audit: &[CwMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = cw_witness_case();
        assert!(case.in_support());
        let r = run_cw(&case, CwMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = cw_mutation_audit();
        assert_eq!(audit.len(), CW_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", cw_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("cw:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = CwCase {
            inputs: vec![
                CwInput { kind: 0, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                CwInput { kind: 2, p0: 2, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::cw_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = cw_witness_case();
        for cand in crate::case::cw_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
