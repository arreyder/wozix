//! ROCK Slice 98 `cogs_xport_lifetime_harness_contract` (A2-1517):
//! pin the A2-1499 (`2dac8dea`) regression *harness* invariants.
//!
//! Naming note: the brief names this slice
//! `cogs_xport_lifetime_contract`, but that name (and test file)
//! already landed as ROCK-96 (A2-1504) on this base, pinning the
//! production invariants behaviourally (static default transport,
//! sibling-frame open + clobber + poll/submit/close, ASan when
//! uncapped). ROCK-98 is the harness companion: it pins the exact
//! files the A2-1499 brief lists that ROCK-96 did not —
//! `sdk/maux/common/test/cogs_open_host_test.c` (the fake static
//! `fx_xport`, `open_in_sibling_frame`, the 768-byte volatile
//! `clobber_stack`, and the poll/close-after-pop checks) and
//! `scripts/test-cogs-async.py` (the sanitized runner: clang
//! preference, `-fsanitize-address-use-after-return=always`,
//! `ASAN_OPTIONS=detect_stack_use_after_return=1`, and the
//! sanitized `cogs_open_host_test` run) — plus the production
//! bind-site invariants as text probes. A regression that weakens
//! the harness (drops the ASan flag, shrinks the clobber, deletes
//! the after-pop checks) must fail here even if production code is
//! untouched. Thirteen faithful mutants must all be killed.

use crate::case::{HnCase, HnInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const HN_REV: &str = "2dac8deae0474cbc45ed3f1a6fa28e5c9edb9554";

pub const HN_PORT_SHA: &str = "b6457573c86b098b497a3855bfe80ee246058323f3e75037e58d9ebc3a99d2d0";
pub const HN_PORT_H_SHA: &str = "d7001f34755285047a32c51e0c5b3e7741c95ac1b4eb3e0051c2bed73880aa97";
pub const HN_OPEN_SHA: &str = "fcf68fd3c1eeff585056f4a36202fa97e2e69d66cb29a006af808c9f912d5f22";
pub const HN_FETCH_SHA: &str = "1e70a1d4c54758407a973b888492ed594c0bafb65791d52a6c6ee2026f7ecac6";
pub const HN_HOST_TEST_SHA: &str = "a6a50b7ff1327212d2289b38864dce68f5db8534a4611a76583975520c48121e";
pub const HN_SCRIPT_SHA: &str = "9152ba5b73546494ed65ae2202094bc0b7533669e82871c823b349258facb779";

const REL_PORT: &str = "sdk/maux/common/cogs_port.c";
const REL_PORT_H: &str = "sdk/maux/include/cogs_port.h";
const REL_OPEN: &str = "sdk/maux/common/cogs_open.c";
const REL_FETCH: &str = "apps/maux/cogsfetch.c";
const REL_HOST_TEST: &str = "sdk/maux/common/test/cogs_open_host_test.c";
const REL_SCRIPT: &str = "scripts/test-cogs-async.py";

fn hn_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PORT, sha: HN_PORT_SHA },
        PinFile { rel: REL_PORT_H, sha: HN_PORT_H_SHA },
        PinFile { rel: REL_OPEN, sha: HN_OPEN_SHA },
        PinFile { rel: REL_FETCH, sha: HN_FETCH_SHA },
        PinFile { rel: REL_HOST_TEST, sha: HN_HOST_TEST_SHA },
        PinFile { rel: REL_SCRIPT, sha: HN_SCRIPT_SHA },
    ]
}

fn hn_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_XPORT_HARNESS_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1499"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1499 tree (env, sibling, root, git objects).
pub fn hn_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&hn_candidates(), HN_REV, &hn_files())
}

fn text_pins(port: &str, port_h: &str, open: &str, fetch: &str, host: &str, script: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("port static const default", port.contains("static const struct cogs_aq_xport default_xport = {")),
        ("port returns instance", port.contains("return &default_xport;")),
        ("port_h declares default", port_h.contains("const struct cogs_aq_xport *cogs_port_xport_default(void);")),
        ("open binds default", open.contains("cogs_aq_open(aq, cogs_port_xport_default(), port)")),
        ("open no stack xport", !open.contains("struct cogs_aq_xport x;")),
        ("fetch const ptr", fetch.contains("const struct cogs_aq_xport *xport;")),
        ("fetch binds default", fetch.contains("xport = cogs_port_xport_default();")),
        ("fetch no stack xport", !fetch.contains("struct cogs_aq_xport xport;")),
        ("host fx static const", host.contains("static const struct cogs_aq_xport fx_xport = {")),
        ("host fx ops order", host.contains("fx_acquire, fx_release, fx_send, fx_recv, fx_now")),
        ("host fx returns instance", host.contains("return &fx_xport;")),
        ("host fx copy", host.contains("*x = fx_xport;")),
        ("host sibling frame", host.contains("static int open_in_sibling_frame(struct cogs_aq *aq, struct cogs_port *port)")),
        ("host clobber stack", host.contains("static void clobber_stack(void)") && host.contains("volatile unsigned char buf[768];")),
        ("host poll after pop", host.contains("\"poll after the opener's frame popped\"")),
        ("host close after pop", host.contains("\"close after the opener's frame popped releases\"")),
        ("host use-after-return note", host.contains("detect_stack_use_after_return=1")),
        ("script sanitized runner", script.contains("def run_unit_sanitized(tmp, name, sources):")),
        ("script asan flag", script.contains("\"-fsanitize-address-use-after-return=always\"")),
        ("script asan detect", script.contains("ASAN_OPTIONS=\"detect_stack_use_after_return=1\"")),
        ("script clang preferred", script.contains("shutil.which(\"clang\") or \"gcc\"")),
        ("script sanitized host test", script.contains("run_unit_sanitized(tmp, \"cogs_open_host_test\",")),
        ("script asan pass check", script.contains("passes under ASan+UBSan")),
    ]
}

pub fn hn_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("cogs_port.c sha", crate::sha256::sha256_hex(&rd(REL_PORT)) == HN_PORT_SHA),
        ("cogs_port.h sha", crate::sha256::sha256_hex(&rd(REL_PORT_H)) == HN_PORT_H_SHA),
        ("cogs_open.c sha", crate::sha256::sha256_hex(&rd(REL_OPEN)) == HN_OPEN_SHA),
        ("cogsfetch.c sha", crate::sha256::sha256_hex(&rd(REL_FETCH)) == HN_FETCH_SHA),
        ("cogs_open_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST_TEST)) == HN_HOST_TEST_SHA),
        ("test-cogs-async.py sha", crate::sha256::sha256_hex(&rd(REL_SCRIPT)) == HN_SCRIPT_SHA),
    ];
    v.extend(text_pins(&txt(REL_PORT), &txt(REL_PORT_H), &txt(REL_OPEN), &txt(REL_FETCH), &txt(REL_HOST_TEST), &txt(REL_SCRIPT)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match hn_tree() {
        Ok(t) => hn_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HnMut {
    Clean,
    HnFxNotStatic,
    HnFxReturnStack,
    HnNoSiblingFrame,
    HnWeakClobber,
    HnNoPollAfterPop,
    HnNoCloseAfterPop,
    HnAsanFlagWrong,
    HnAsanDetectOff,
    HnNoSanitizedRun,
    HnClangNotPreferred,
    HnPortNotStatic,
    HnOpenStackLocal,
    HnFetchStackLocal,
}

pub const HN_MUTATIONS: [HnMut; 13] = [
    HnMut::HnFxNotStatic,
    HnMut::HnFxReturnStack,
    HnMut::HnNoSiblingFrame,
    HnMut::HnWeakClobber,
    HnMut::HnNoPollAfterPop,
    HnMut::HnNoCloseAfterPop,
    HnMut::HnAsanFlagWrong,
    HnMut::HnAsanDetectOff,
    HnMut::HnNoSanitizedRun,
    HnMut::HnClangNotPreferred,
    HnMut::HnPortNotStatic,
    HnMut::HnOpenStackLocal,
    HnMut::HnFetchStackLocal,
];

impl HnMut {
    pub fn tag(self) -> &'static str {
        match self {
            HnMut::Clean => "clean",
            HnMut::HnFxNotStatic => "HnFxNotStatic",
            HnMut::HnFxReturnStack => "HnFxReturnStack",
            HnMut::HnNoSiblingFrame => "HnNoSiblingFrame",
            HnMut::HnWeakClobber => "HnWeakClobber",
            HnMut::HnNoPollAfterPop => "HnNoPollAfterPop",
            HnMut::HnNoCloseAfterPop => "HnNoCloseAfterPop",
            HnMut::HnAsanFlagWrong => "HnAsanFlagWrong",
            HnMut::HnAsanDetectOff => "HnAsanDetectOff",
            HnMut::HnNoSanitizedRun => "HnNoSanitizedRun",
            HnMut::HnClangNotPreferred => "HnClangNotPreferred",
            HnMut::HnPortNotStatic => "HnPortNotStatic",
            HnMut::HnOpenStackLocal => "HnOpenStackLocal",
            HnMut::HnFetchStackLocal => "HnFetchStackLocal",
        }
    }
    fn family(self) -> &'static str {
        match self {
            HnMut::Clean => "clean",
            HnMut::HnFxNotStatic | HnMut::HnFxReturnStack => "host_fx_xport",
            HnMut::HnNoSiblingFrame | HnMut::HnWeakClobber | HnMut::HnNoPollAfterPop
            | HnMut::HnNoCloseAfterPop => "host_lifetime_case",
            HnMut::HnAsanFlagWrong | HnMut::HnAsanDetectOff | HnMut::HnNoSanitizedRun
            | HnMut::HnClangNotPreferred => "asan_runner",
            HnMut::HnPortNotStatic | HnMut::HnOpenStackLocal | HnMut::HnFetchStackLocal => "production_bind",
        }
    }
    fn index(self) -> usize {
        if self == HnMut::Clean {
            return 0;
        }
        HN_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: HnMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (HnMut::Clean, _) => Ok(src.to_string()),
        (HnMut::HnFxNotStatic, REL_HOST_TEST) =>
            one(src, "static const struct cogs_aq_xport fx_xport = {", "const struct cogs_aq_xport fx_xport = {"),
        (HnMut::HnFxReturnStack, REL_HOST_TEST) =>
            one(src, "{\n    return &fx_xport;\n}", "{\n    struct cogs_aq_xport local = fx_xport;\n    return &local;\n}"),
        (HnMut::HnNoSiblingFrame, REL_HOST_TEST) =>
            one(src,
                "static int open_in_sibling_frame(struct cogs_aq *aq, struct cogs_port *port)\n{\n    return cogs_open_default(aq, port, 0);\n}\n\n",
                ""),
        (HnMut::HnWeakClobber, REL_HOST_TEST) =>
            one(src, "volatile unsigned char buf[768];", "volatile unsigned char buf[8];"),
        (HnMut::HnNoPollAfterPop, REL_HOST_TEST) =>
            one(src,
                "        check(cogs_aq_poll(&aq, &ev) == 0,\n              \"poll after the opener's frame popped\");\n",
                ""),
        (HnMut::HnNoCloseAfterPop, REL_HOST_TEST) =>
            one(src,
                "        check(fake_lease == 0,\n              \"close after the opener's frame popped releases\");\n",
                ""),
        (HnMut::HnAsanFlagWrong, REL_SCRIPT) =>
            one(src, "\"-fsanitize-address-use-after-return=always\"", "\"-fsanitize-address-use-after-scope\""),
        (HnMut::HnAsanDetectOff, REL_SCRIPT) =>
            one(src, "ASAN_OPTIONS=\"detect_stack_use_after_return=1\"", "ASAN_OPTIONS=\"detect_stack_use_after_return=0\""),
        (HnMut::HnNoSanitizedRun, REL_SCRIPT) =>
            one(src,
                "        run_unit_sanitized(tmp, \"cogs_open_host_test\",\n                           [os.path.join(COMMON, \"cogs_async.c\"),\n                            os.path.join(COMMON, \"cogs_open.c\"),\n                            os.path.join(TEST, \"cogs_open_host_test.c\")])\n",
                ""),
        (HnMut::HnClangNotPreferred, REL_SCRIPT) =>
            one(src, "shutil.which(\"clang\") or \"gcc\"", "\"gcc\""),
        (HnMut::HnPortNotStatic, REL_PORT) =>
            one(src, "static const struct cogs_aq_xport default_xport = {", "const struct cogs_aq_xport default_xport = {"),
        (HnMut::HnOpenStackLocal, REL_OPEN) =>
            one(src,
                "    return cogs_aq_open(aq, cogs_port_xport_default(), port);",
                "    {\n        struct cogs_aq_xport x;\n        if (cogs_port_xport(&x, port) != 0)\n            return -1;\n        return cogs_aq_open(aq, &x, port);\n    }"),
        (HnMut::HnFetchStackLocal, REL_FETCH) =>
            one(src, "    const struct cogs_aq_xport *xport;", "    struct cogs_aq_xport xport;"),
        _ => Ok(src.to_string()),
    }
}

// ---- probe model -------------------------------------------------------------

struct HnBuild {
    port: String,
    open: String,
    fetch: String,
    host: String,
    script: String,
}

fn probe(build: &HnBuild, inp: &HnInput) -> bool {
    match (inp.kind, inp.p0) {
        (0, 0) => build.host.contains("static const struct cogs_aq_xport fx_xport = {"),
        (0, 1) => build.host.contains("return &fx_xport;"),
        (0, 2) => build.host.contains("static int open_in_sibling_frame(struct cogs_aq *aq, struct cogs_port *port)"),
        (0, 3) => build.host.contains("static void clobber_stack(void)") && build.host.contains("volatile unsigned char buf[768];"),
        (0, 4) => build.host.contains("\"poll after the opener's frame popped\""),
        (0, _) => build.host.contains("\"close after the opener's frame popped releases\""),
        (1, 0) => build.script.contains("def run_unit_sanitized(tmp, name, sources):"),
        (1, 1) => build.script.contains("\"-fsanitize-address-use-after-return=always\""),
        (1, 2) => build.script.contains("ASAN_OPTIONS=\"detect_stack_use_after_return=1\""),
        (1, 3) => build.script.contains("run_unit_sanitized(tmp, \"cogs_open_host_test\","),
        (1, _) => build.script.contains("shutil.which(\"clang\") or \"gcc\""),
        (2, 0) => build.port.contains("static const struct cogs_aq_xport default_xport = {"),
        (2, 1) => build.port.contains("return &default_xport;"),
        (2, 2) => build.open.contains("cogs_aq_open(aq, cogs_port_xport_default(), port)"),
        (2, 3) => build.fetch.contains("const struct cogs_aq_xport *xport;") && build.fetch.contains("xport = cogs_port_xport_default();"),
        _ => !build.open.contains("struct cogs_aq_xport x;") && !build.fetch.contains("struct cogs_aq_xport xport;"),
    }
}

fn model_line(build: &HnBuild, inp: &HnInput) -> String {
    format!("{} {}", inp.kind, if probe(build, inp) { 1 } else { 0 })
}

fn expected_line(inp: &HnInput) -> String {
    format!("{} 1", inp.kind)
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HnRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: HnMut) -> Result<&'static HnBuild, String> {
    static B: [OnceLock<Result<HnBuild, String>>; 14] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: HnMut) -> Result<HnBuild, String> {
    let tree = hn_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    Ok(HnBuild {
        port: mutated(mode, REL_PORT, &rd(REL_PORT)?)?,
        open: mutated(mode, REL_OPEN, &rd(REL_OPEN)?)?,
        fetch: mutated(mode, REL_FETCH, &rd(REL_FETCH)?)?,
        host: mutated(mode, REL_HOST_TEST, &rd(REL_HOST_TEST)?)?,
        script: mutated(mode, REL_SCRIPT, &rd(REL_SCRIPT)?)?,
    })
}

pub fn run_hn(case: &HnCase, mode: HnMut) -> Result<HnRun, String> {
    if !pins_ok() {
        return Err("cogs_xport_lifetime_harness_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("cogs_xport_lifetime_harness_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("hn:line{i}:exp={e}:got={g}"));
        }
    }
    // Structural pins re-evaluated on the mode's copies (port_h is clean:
    // no mutant touches it, so its pinned text is read from the tree).
    let port_h = std::fs::read_to_string(hn_tree()?.join(REL_PORT_H)).unwrap_or_default();
    for (name, ok) in text_pins(&build.port, &port_h, &build.open, &build.fetch, &build.host, &build.script) {
        if !ok {
            failures.push(format!("hn:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(HnRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_hn_clean(case: &HnCase, _mutate: bool) -> Result<HnRun, String> {
    run_hn(case, HnMut::Clean)
}

/// One tripwire per `HN_MUTATIONS` family.
pub fn hn_witness_case() -> HnCase {
    HnCase { inputs: crate::case::hn_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HnMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

/// Per-mutant audit: replay the witness against the mutant's texts;
/// 100% killed is the slice contract.
pub fn hn_mutation_audit() -> Vec<HnMutantAudit> {
    static A: OnceLock<Vec<HnMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = hn_witness_case();
        let mut v = Vec::new();
        for m in HN_MUTATIONS {
            let (killed, by) = match run_hn(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".into()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(HnMutantAudit {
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
pub fn write_audit_json(audit: &[HnMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = hn_witness_case();
        assert!(case.in_support());
        let r = run_hn(&case, HnMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = hn_mutation_audit();
        assert_eq!(audit.len(), HN_MUTATIONS.len());
        for a in &audit {
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = HnCase {
            inputs: vec![
                HnInput { kind: 0, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                HnInput { kind: 2, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::hn_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = hn_witness_case();
        for cand in crate::case::hn_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
