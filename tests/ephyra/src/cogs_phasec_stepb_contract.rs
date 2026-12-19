//! ROCK Slice 81 `cogs_phasec_stepb_contract` (A2-1439): pin the shipped
//! A2-1429 (`fa3b97f7`) unified Step B six-caller contract HOST-side. The
//! pinned `scripts/bench-cogs-phase-c.py` is imported under `python3` and
//! its real `summarize_step_b()`/`summarize()` are driven with crafted
//! records, so the checks observe behavior rather than text:
//!
//!   all six callers required when `--step-b` is active;
//!   `fallback` with a non-zero rc accepted, rc 0 rejected;
//!   `ok` with rc != 0 rejected; missing/unknown/rc-less/status-less
//!   step_b records rejected; plain Phase C runs stay optional.
//!
//! The pinned `scripts/build-direct-workstation-image.sh` (`CLASSIC`) and
//! `scripts/build-playground-card.sh` (`TOOLS`, sourced by the image
//! script) must list all six callers between them -- the structural check
//! that would have caught the missing `/bin/sha256sum` found by A2-1429 --
//! and the pinned `scripts/test-cogs-callers.py` must build its needle
//! lists with `needles.append(...)` (A2-1425 merge hygiene).
//!
//! Seven targeted mutations of the pinned sources must all be killed.

use crate::case::PsCase;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;

pub const PS_BENCH_SHA: &str =
    "57ac812d3390b19a2f033339ab9d85d2948900bfe234f151cb740bcee291e206";
pub const PS_IMAGE_SHA: &str =
    "d5111d4d310d5d86698fc2887c8e3bd3778e723ea7627862927fe77b0cf31878";
pub const PS_NEEDLES_SHA: &str =
    "19ac868c6486743a788bb8c0fe1e29e6a9952153e415c6a96d100ac5f492f6fb";
pub const PS_PLAY_SHA: &str =
    "55979aebd8382cb7c8a76eff42298a4f8460a0d4be466f1970bdeaa5b13c3333";
pub const PS_REV: &str = "fa3b97f7376e8605565e948313964936f77eba1d";

const REL_BENCH: &str = "scripts/bench-cogs-phase-c.py";
const REL_IMAGE: &str = "scripts/build-direct-workstation-image.sh";
const REL_NEEDLES: &str = "scripts/test-cogs-callers.py";
const REL_PLAY: &str = "scripts/build-playground-card.sh";

/// The six unified Step B callers (A2-1429).
pub const PS_CALLERS: [&str; 6] = [
    "cogsfetch", "httpget", "sha256sum", "rand", "timesync", "host",
];

/// Resolve the pinned A2-1429 tree via `pin_tree` (env, sibling
/// `a2-1429`, root, then git objects -- no `A2_*_TREE` needed).
pub fn ps_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(
        &ps_candidates(),
        PS_REV,
        &[
            crate::pin_tree::PinFile { rel: REL_BENCH, sha: PS_BENCH_SHA },
            crate::pin_tree::PinFile { rel: REL_IMAGE, sha: PS_IMAGE_SHA },
            crate::pin_tree::PinFile { rel: REL_NEEDLES, sha: PS_NEEDLES_SHA },
            crate::pin_tree::PinFile { rel: REL_PLAY, sha: PS_PLAY_SHA },
        ],
    )
}

fn ps_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_STEPB_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1429"));
    }
    cands.push(root);
    cands
}

pub fn ps_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let b = String::from_utf8_lossy(&rd(REL_BENCH)).into_owned();
    let i = String::from_utf8_lossy(&rd(REL_IMAGE)).into_owned();
    let n = String::from_utf8_lossy(&rd(REL_NEEDLES)).into_owned();
    let p = String::from_utf8_lossy(&rd(REL_PLAY)).into_owned();
    vec![
        ("bench-cogs-phase-c.py sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == PS_BENCH_SHA),
        ("build-direct-workstation-image.sh sha", crate::sha256::sha256_hex(&rd(REL_IMAGE)) == PS_IMAGE_SHA),
        ("test-cogs-callers.py sha", crate::sha256::sha256_hex(&rd(REL_NEEDLES)) == PS_NEEDLES_SHA),
        ("build-playground-card.sh sha", crate::sha256::sha256_hex(&rd(REL_PLAY)) == PS_PLAY_SHA),
        ("STEP_B_CALLERS", b.contains("STEP_B_CALLERS = (")),
        ("summarize_step_b", b.contains("def summarize_step_b(")),
        ("fallback rc0 rule", b.contains("fallback with rc 0")),
        ("ok rc rule", b.contains("ok with rc %d")),
        ("CLASSIC list", i.contains("CLASSIC=\"")),
        ("image sources playground TOOLS", i.contains("build-playground-card.sh")),
        ("needles.append", n.contains("needles.append(")),
        ("TOOLS list", p.contains("TOOLS=\"")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match ps_tree() {
        Ok(t) => ps_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PsMut {
    Clean,
    BenchDropCaller,
    BenchAllowFallbackRc0,
    BenchAllowOkRc,
    ImageDropSha256sum,
    ImageDropCogsfetch,
    PlayDropHttpget,
    NeedlesLiteralList,
}

pub const PS_MUTATIONS: [PsMut; 7] = [
    PsMut::BenchDropCaller,
    PsMut::BenchAllowFallbackRc0,
    PsMut::BenchAllowOkRc,
    PsMut::ImageDropSha256sum,
    PsMut::ImageDropCogsfetch,
    PsMut::PlayDropHttpget,
    PsMut::NeedlesLiteralList,
];

impl PsMut {
    fn tag(self) -> &'static str {
        match self {
            PsMut::Clean => "clean",
            PsMut::BenchDropCaller => "bench_drop_caller",
            PsMut::BenchAllowFallbackRc0 => "bench_allow_fallback_rc0",
            PsMut::BenchAllowOkRc => "bench_allow_ok_rc",
            PsMut::ImageDropSha256sum => "image_drop_sha256sum",
            PsMut::ImageDropCogsfetch => "image_drop_cogsfetch",
            PsMut::PlayDropHttpget => "play_drop_httpget",
            PsMut::NeedlesLiteralList => "needles_literal_list",
        }
    }
    fn index(self) -> usize {
        if self == PsMut::Clean {
            return 0;
        }
        PS_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

const CALLERS_BLOCK: &str = "STEP_B_CALLERS = (\"cogsfetch\", \"httpget\", \"sha256sum\", \"rand\", \"timesync\",\n                  \"host\")";
const CALLERS_BLOCK_5: &str = "STEP_B_CALLERS = (\"cogsfetch\", \"httpget\", \"rand\", \"timesync\",\n                  \"host\")";
const FALLBACK_RC0_BLOCK: &str = "        if rec[\"status\"] == \"fallback\" and rec[\"rc\"] == 0:\n            bad.append(\"%s: fallback with rc 0\" % caller)\n";
const OK_RC_LINE: &str = "        if rec[\"status\"] == \"ok\" and rec[\"rc\"] != 0:";
const CLASSIC_ANCHOR: &str = "cogsctl cogsbench cogsfetch sha256sum";
const TOOLS_ANCHOR: &str = " hexdump httpget inetd";
const NEEDLES_ANCHOR: &str = "needles.append(\"resolve-once:\")";

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

struct PsSources {
    bench: String,
    image: String,
    needles: String,
    play: String,
}

fn ps_read(tree: &Path) -> Result<PsSources, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    Ok(PsSources {
        bench: rd(REL_BENCH)?,
        image: rd(REL_IMAGE)?,
        needles: rd(REL_NEEDLES)?,
        play: rd(REL_PLAY)?,
    })
}

fn ps_patched(mut srcs: PsSources, mode: PsMut) -> Result<PsSources, String> {
    srcs.bench = match mode {
        PsMut::BenchDropCaller => one(&srcs.bench, CALLERS_BLOCK, CALLERS_BLOCK_5)?,
        PsMut::BenchAllowFallbackRc0 => one(&srcs.bench, FALLBACK_RC0_BLOCK, "")?,
        PsMut::BenchAllowOkRc => one(&srcs.bench, OK_RC_LINE, "        if 0:")?,
        _ => srcs.bench,
    };
    srcs.image = match mode {
        PsMut::ImageDropSha256sum => {
            one(&srcs.image, CLASSIC_ANCHOR, "cogsctl cogsbench cogsfetch")?
        }
        PsMut::ImageDropCogsfetch => {
            one(&srcs.image, CLASSIC_ANCHOR, "cogsctl cogsbench sha256sum")?
        }
        _ => srcs.image,
    };
    srcs.play = match mode {
        PsMut::PlayDropHttpget => one(&srcs.play, TOOLS_ANCHOR, " hexdump inetd")?,
        _ => srcs.play,
    };
    srcs.needles = match mode {
        PsMut::NeedlesLiteralList => one(&srcs.needles, NEEDLES_ANCHOR, "needles = [\"resolve-once:\"]")?,
        _ => srcs.needles,
    };
    Ok(srcs)
}

// ---- checks --------------------------------------------------------------

struct PsVerdict {
    bench: Vec<String>,
    image: Vec<String>,
    needles: Vec<String>,
}

const BENCH_DRIVER: &str = r#"import importlib.util, sys

SIX = ["cogsfetch", "httpget", "sha256sum", "rand", "timesync", "host"]
fails = []

def want(label, cond):
    if not cond:
        fails.append(label)

def rec(caller, status="ok", rc=0):
    return {"kind": "step_b", "caller": caller, "status": status, "rc": rc}

def main():
    spec = importlib.util.spec_from_file_location("a2_bench", sys.argv[1])
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    want("callers_exact", [str(x) for x in mod.STEP_B_CALLERS] == SIX)
    s = mod.summarize_step_b([rec(c) for c in SIX])
    want("all_six_ok", bool(s["ok"]) and not s["missing"] and not s["bad"])
    s = mod.summarize_step_b([rec(c) for c in SIX if c != "sha256sum"])
    want("missing_detected", (not s["ok"]) and s["missing"] == ["sha256sum"])
    s = mod.summarize_step_b(
        [rec(c, "fallback", 2) if c == "timesync" else rec(c) for c in SIX])
    want("fallback_nonzero_accepted", bool(s["ok"]))
    s = mod.summarize_step_b(
        [rec(c, "fallback", 0) if c == "rand" else rec(c) for c in SIX])
    want("fallback_rc0_rejected",
         (not s["ok"]) and any("fallback with rc 0" in b for b in s["bad"]))
    s = mod.summarize_step_b([rec(c, rc=127 if c == "sha256sum" else 0) for c in SIX])
    want("ok_nonzero_rejected",
         (not s["ok"]) and any("ok with rc" in b for b in s["bad"]))
    s = mod.summarize_step_b([rec(c) for c in SIX] + [rec("nope")])
    want("unknown_rejected", not s["ok"])
    s = mod.summarize_step_b(
        [{k: v for k, v in rec(c).items() if k != "rc"} for c in SIX])
    want("rc_missing_rejected", not s["ok"])
    s = mod.summarize_step_b([rec(c, "maybe") for c in SIX])
    want("status_rejected", not s["ok"])
    plain = mod.summarize([], require_step_b=False)
    want("optional_plain", "step_b" not in plain)
    forced = mod.summarize([], require_step_b=True)
    want("required_forced", (forced.get("step_b") or {}).get("ok") is False)
    if fails:
        print("FAIL " + " ".join(fails))
        return 1
    print("PASS")
    return 0

sys.exit(main())
"#;

fn bench_reasons(bench_src: &str, tag: &str) -> Result<Vec<String>, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-ps-{}-{tag}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let script = dir.join("bench.py");
    let driver = dir.join("driver.py");
    std::fs::write(&script, bench_src).map_err(|e| e.to_string())?;
    std::fs::write(&driver, BENCH_DRIVER).map_err(|e| e.to_string())?;
    let py = std::env::var("A2_PYTHON").unwrap_or_else(|_| "python3".to_string());
    let out = Command::new(&py)
        .arg("-I")
        .arg("-B")
        .arg(&driver)
        .arg(&script)
        .output()
        .map_err(|e| format!("spawn {py}: {e}"))?;
    let stdout = String::from_utf8_lossy(&out.stdout);
    let stderr = String::from_utf8_lossy(&out.stderr);
    let mut reasons = Vec::new();
    for line in stdout.lines().chain(stderr.lines()) {
        if let Some(rest) = line.strip_prefix("FAIL ") {
            for r in rest.split_whitespace() {
                reasons.push(r.to_string());
            }
        }
    }
    if !out.status.success() && reasons.is_empty() {
        reasons.push(format!("driver_error: {}", stderr.lines().last().unwrap_or("")));
    }
    Ok(reasons)
}

fn words_of(src: &str, key: &str) -> Option<Vec<String>> {
    let pat = format!("{key}=\"");
    let start = src.find(&pat)? + pat.len();
    let end = src[start..].find('"')? + start;
    Some(src[start..end].split_whitespace().map(|s| s.to_string()).collect())
}

fn image_reasons(image: &str, play: &str) -> Vec<String> {
    let mut reasons = Vec::new();
    let tools = match words_of(play, "TOOLS") {
        Some(v) => v,
        None => {
            reasons.push("playground TOOLS list missing".to_string());
            Vec::new()
        }
    };
    let classic = match words_of(image, "CLASSIC") {
        Some(v) => v,
        None => {
            reasons.push("image CLASSIC list missing".to_string());
            Vec::new()
        }
    };
    if !image.contains("build-playground-card.sh") {
        reasons.push("image does not source the playground tool list".to_string());
    }
    for c in PS_CALLERS {
        if !tools.iter().any(|t| t == c) && !classic.iter().any(|t| t == c) {
            reasons.push(format!("caller {c} missing from the workstation image tool list"));
        }
    }
    reasons
}

fn needles_reasons(src: &str) -> Vec<String> {
    let mut reasons = Vec::new();
    if src.matches("needles.append(").count() < 8 {
        reasons.push("append-style construction missing (fewer than 8 needles.append calls)".to_string());
    }
    if src.contains("needles = [\"") || src.contains("needles = ('") || src.contains("needles = (\"") {
        reasons.push("needle list built from a literal collection".to_string());
    }
    if !src.contains("needles = []") {
        reasons.push("no empty needle init".to_string());
    }
    reasons
}

fn verdict(mode: PsMut) -> Result<&'static PsVerdict, String> {
    static V: [OnceLock<Result<PsVerdict, String>>; 8] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    V[mode.index()]
        .get_or_init(|| {
            let tree = ps_tree()?;
            let srcs = ps_read(&tree)?;
            let srcs = if mode == PsMut::Clean { srcs } else { ps_patched(srcs, mode)? };
            Ok(PsVerdict {
                bench: bench_reasons(&srcs.bench, mode.tag())?,
                image: image_reasons(&srcs.image, &srcs.play),
                needles: needles_reasons(&srcs.needles),
            })
        })
        .as_ref()
        .map_err(|e| e.clone())
}

// ---- the run -------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PsRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_ps(case: &PsCase, mode: PsMut) -> Result<PsRun, String> {
    if !pins_ok() {
        return Err("cogs_phasec_stepb_contract: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_ps_clean(case: &PsCase, _mutate: bool) -> Result<PsRun, String> {
    run_case(case, PsMut::Clean)
}

fn run_case(case: &PsCase, mode: PsMut) -> Result<PsRun, String> {
    if !case.in_support() {
        return Err("cogs_phasec_stepb_contract: case out of support".into());
    }
    let v = verdict(mode)?;
    let mut kinds: Vec<u8> = case.inputs.iter().map(|i| i.kind).collect();
    kinds.sort_unstable();
    kinds.dedup();
    let mut axes: Vec<(u8, bool)> = Vec::new();
    for k in kinds {
        let ok = match k {
            0 => v.bench.is_empty(),
            1 => v.image.is_empty(),
            2 => v.needles.is_empty(),
            _ => return Err(format!("cogs_phasec_stepb_contract: unknown axis {k}")),
        };
        axes.push((k, ok));
    }
    let passed = pins_ok() && axes.iter().all(|(_, ok)| *ok);
    let failure_signature = if passed {
        None
    } else {
        let (k, _) = axes.iter().find(|(_, ok)| !ok).unwrap();
        let reasons = match k {
            0 => &v.bench,
            1 => &v.image,
            _ => &v.needles,
        };
        let name = match k {
            0 => "bench",
            1 => "image",
            _ => "needles",
        };
        Some(format!(
            "ps:{name}:{}",
            reasons.first().cloned().unwrap_or_else(|| "failed".to_string())
        ))
    };
    let transcript = format!(
        "bench={:?} image={:?} needles={:?} axes={:?}",
        v.bench, v.image, v.needles, axes
    );
    Ok(PsRun {
        passed,
        failure_signature,
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `PS_MUTATIONS`.
pub fn ps_witness_case() -> PsCase {
    PsCase { inputs: crate::case::ps_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = ps_witness_case();
        assert!(case.in_support());
        let r = run_ps(&case, PsMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = ps_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in PS_MUTATIONS {
            let r = run_ps(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 3, "distinct signatures: {sigs:?}");
    }
}
