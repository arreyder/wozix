//! ROCK Slice 82 `bench_cmd_audit_contract` (A2-1445): pin the shipped
//! A2-1432 (`f8767423`) `scripts/bench-cmd-audit.py` HOST-side. The pinned
//! runner is materialized through `pin_tree` (git-object fallback: the
//! A2-1432 worktree is pruned and the file is not in this branch's tree)
//! and driven under `python3 -I -B` against synthetic mock fixtures, so
//! the checks observe behavior rather than text:
//!
//!   classification: clean / missing-help / broken-flag / stubbed /
//!   timeout; destructive names are skipped without a probe; live names
//!   outside the in-tree manifest are inherited-only;
//!   summary: per-verdict counts, missing-on-target, inherited-only list;
//!   exit/guards: no transport is a hard error (never a serial default),
//!   the serial guard refuses `/dev/ttyUSB0` without --allow-physical,
//!   missing required arguments and malformed fixtures exit non-zero;
//!   report shape: required JSON keys, sorted keys, byte-identical
//!   reruns of both JSON and Markdown.
//!
//! Eight targeted mutations of the pinned script must all be killed.

use crate::case::BcCase;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;

pub const BC_BENCH_SHA: &str =
    "8d8597dfab9317411028488b25c8cfac8df5b0f5441ee3c0a911f70f8b259564";
pub const BC_REV: &str = "f87674232f55437b323ef84bccb528b83dc35f43";

const REL_BENCH: &str = "scripts/bench-cmd-audit.py";

/// Resolve the pinned A2-1432 tree via `pin_tree` (env, sibling
/// `a2-1432`, root, then git objects -- the pruned-worktree fallback).
pub fn bc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(
        &bc_candidates(),
        BC_REV,
        &[crate::pin_tree::PinFile { rel: REL_BENCH, sha: BC_BENCH_SHA }],
    )
}

fn bc_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_BENCH_CMD_AUDIT_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1432"));
    }
    cands.push(root);
    cands
}

pub fn bc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let s = String::from_utf8_lossy(&rd(REL_BENCH)).into_owned();
    vec![
        ("bench-cmd-audit.py sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == BC_BENCH_SHA),
        ("classify", s.contains("def classify(")),
        ("destructive allowlist", s.contains("DESTRUCTIVE = {")),
        ("verdicts", s.contains("VERDICTS = (")),
        ("sorted JSON", s.contains("sort_keys=True")),
        ("serial guard", s.contains("refusing serial device without")),
        ("no-transport guard", s.contains("no transport selected")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match bc_tree() {
        Ok(t) => bc_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BcMut {
    Clean,
    ClassifyNoStub,
    ClassifyUsageAny,
    ClassifyOkBadExit,
    SkipDestructiveOff,
    InheritedOnlyOff,
    NoTransportGuard,
    SerialGuardOff,
    JsonUnsorted,
}

pub const BC_MUTATIONS: [BcMut; 8] = [
    BcMut::ClassifyNoStub,
    BcMut::ClassifyUsageAny,
    BcMut::ClassifyOkBadExit,
    BcMut::SkipDestructiveOff,
    BcMut::InheritedOnlyOff,
    BcMut::NoTransportGuard,
    BcMut::SerialGuardOff,
    BcMut::JsonUnsorted,
];

impl BcMut {
    fn tag(self) -> &'static str {
        match self {
            BcMut::Clean => "clean",
            BcMut::ClassifyNoStub => "classify_no_stub",
            BcMut::ClassifyUsageAny => "classify_usage_any",
            BcMut::ClassifyOkBadExit => "classify_ok_bad_exit",
            BcMut::SkipDestructiveOff => "skip_destructive_off",
            BcMut::InheritedOnlyOff => "inherited_only_off",
            BcMut::NoTransportGuard => "no_transport_guard",
            BcMut::SerialGuardOff => "serial_guard_off",
            BcMut::JsonUnsorted => "json_unsorted",
        }
    }
    fn index(self) -> usize {
        if self == BcMut::Clean {
            return 0;
        }
        BC_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

const STUB_LINE: &str = "    if RE_STUB_REAL.search(text):";
const USAGE_LINE: &str = "    if not RE_USAGE.search(text):";
const EXIT_LINE: &str = "    if exit_code != 0:";
const DESTRUCTIVE_LINE: &str = "        if name in DESTRUCTIVE:";
const INHERITED_LINE: &str = "        if name not in in_tree:";
const SERIAL_GUARD_LINE: &str = "        if not allow_physical:";
const AP_ERROR_BLOCK: &str = "        ap.error(\n            \"no transport selected: pass --mock-fixture PATH (HOST tests) \"\n            \"or an explicit owner-authorized bench transport; refusing \"\n            \"to open any serial device by default\"\n        )";

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched(src: &str, mode: BcMut) -> Result<String, String> {
    match mode {
        BcMut::Clean => Ok(src.to_string()),
        BcMut::ClassifyNoStub => one(src, STUB_LINE, "    if False:"),
        BcMut::ClassifyUsageAny => one(src, USAGE_LINE, "    if False:"),
        BcMut::ClassifyOkBadExit => one(src, EXIT_LINE, "    if False:"),
        BcMut::SkipDestructiveOff => one(src, DESTRUCTIVE_LINE, "        if False:"),
        BcMut::InheritedOnlyOff => one(src, INHERITED_LINE, "        if False:"),
        BcMut::NoTransportGuard => {
            one(src, AP_ERROR_BLOCK, "        print(\"no transport selected\")\n        return 0")
        }
        BcMut::SerialGuardOff => one(src, SERIAL_GUARD_LINE, "        if False:"),
        BcMut::JsonUnsorted => one(src, "sort_keys=True", "sort_keys=False"),
    }
}

// ---- checks --------------------------------------------------------------

const BC_STUB: &str = r#"def shipped_names(root):
    return (
        ["clean", "usagebad", "stub", "broken", "slow", "rm", "missing"],
        ["clean", "usagebad", "stub", "broken", "slow", "rm", "missing"],
        [],
    )
"#;

const BC_DRIVER: &str = r#"import json, subprocess, sys
from pathlib import Path

script = Path(sys.argv[1]).resolve()
work = Path(sys.argv[2]).resolve()
fails = []

def want(label, cond):
    if not cond:
        fails.append(label)

def run(args):
    return subprocess.run(
        [sys.executable, "-I", "-B", str(script), "--root", str(work)] + args,
        capture_output=True, text=True, cwd=str(work))

fixture = {
    "bin": ["clean", "usagebad", "stub", "broken", "slow", "rm", "liveonly"],
    "results": {
        "clean": {"exit": 0, "stdout": "usage: clean [-h]\n"},
        "usagebad": {"exit": 0, "stdout": "usagebad runs\n"},
        "stub": {"exit": 0, "stdout": "not implemented yet\n"},
        "broken": {"exit": 1, "stdout": "usage: broken [-h]\n"},
        "slow": {"timeout": True},
        "rm": {"exit": 0, "stdout": "usage: rm\n"},
    },
}
(work / "fixture.json").write_text(json.dumps(fixture))
j1, m1, j2, m2 = (work / n for n in ("r1.json", "r1.md", "r2.json", "r2.md"))
p = run(["--mock-fixture", str(work / "fixture.json"),
         "--json-out", str(j1), "--md-out", str(m1)])
want("run_exit_zero", p.returncode == 0)
want("run_wrote_line", p.stdout.startswith("wrote "))
rep = json.loads(j1.read_text())
rows = rep.get("rows") or []
names = {r.get("name"): r.get("verdict") for r in rows}
want("classify_clean", names.get("clean") == "clean")
want("classify_stub", names.get("stub") == "stubbed")
want("classify_missing_help", names.get("usagebad") == "missing-help")
want("classify_broken", names.get("broken") == "broken-flag")
want("classify_timeout", names.get("slow") == "timeout")
want("summary_destructive", names.get("rm") == "skipped-destructive")
want("summary_inherited", names.get("liveonly") == "inherited-only")
want("summary_counts", rep.get("counts") == {
    "clean": 1, "missing-help": 1, "broken-flag": 1, "stubbed": 1,
    "timeout": 1, "skipped-destructive": 1, "inherited-only": 1})
want("summary_missing", rep.get("missing_on_target") == ["missing"])
want("summary_inherited_list", rep.get("inherited_only") == ["liveonly"])
want("summary_live_in_tree", (rep.get("live_count"), rep.get("in_tree_count")) == (7, 7))
want("row_shape", all(set(r) == {"name", "verdict", "detail"}
                      and isinstance(r.get("detail"), str) and r.get("detail")
                      for r in rows))
want("report_keys", set(rep) == {"live_count", "in_tree_count",
     "missing_on_target", "inherited_only", "counts", "rows"})
want("json_keys_sorted", list(rep.keys()) == sorted(rep.keys()))
md = m1.read_text()
want("md_summary", "- clean: 1" in md and "- skipped-destructive: 1" in md)
want("md_row", "| stub | stubbed |" in md)
p2 = run(["--mock-fixture", str(work / "fixture.json"),
          "--json-out", str(j2), "--md-out", str(m2)])
want("rerun_zero", p2.returncode == 0)
want("deterministic", j1.read_bytes() == j2.read_bytes()
     and m1.read_bytes() == m2.read_bytes())

g = run(["--json-out", str(work / "g.json"), "--md-out", str(work / "g.md")])
got = (g.stdout or "") + (g.stderr or "")
want("guard_no_transport", g.returncode != 0 and "refusing" in got)
s = run(["--serial-device", "/dev/ttyUSB0",
         "--json-out", str(work / "s.json"), "--md-out", str(work / "s.md")])
sgot = (s.stdout or "") + (s.stderr or "")
want("guard_serial", s.returncode != 0 and "refusing" in sgot)
ma = run(["--mock-fixture", str(work / "fixture.json"),
          "--json-out", str(work / "ma.json")])
want("missing_arg", ma.returncode == 2 and "required" in (ma.stderr or ""))
bad = work / "bad.json"
bad.write_text("{not json")
bf = run(["--mock-fixture", str(bad),
          "--json-out", str(work / "bf.json"), "--md-out", str(work / "bf.md")])
want("bad_fixture", bf.returncode != 0)

if fails:
    print("FAIL " + " ".join(fails))
    sys.exit(1)
print("PASS")
sys.exit(0)
"#;

fn bc_reasons(bench_src: &str, tag: &str) -> Result<Vec<String>, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-bc-{}-{tag}", std::process::id())));
    let scripts = dir.join("scripts");
    std::fs::create_dir_all(&scripts).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(scripts.join("bench-cmd-audit.py"), bench_src).map_err(|e| e.to_string())?;
    std::fs::write(scripts.join("audit-bin-commands.py"), BC_STUB).map_err(|e| e.to_string())?;
    let driver = dir.join("driver.py");
    std::fs::write(&driver, BC_DRIVER).map_err(|e| e.to_string())?;
    let py = std::env::var("A2_PYTHON").unwrap_or_else(|_| "python3".to_string());
    let out = Command::new(&py)
        .arg("-I")
        .arg("-B")
        .arg(&driver)
        .arg(scripts.join("bench-cmd-audit.py"))
        .arg(&dir)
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

fn axis_of(label: &str) -> u8 {
    match label {
        "guard_no_transport" | "guard_serial" | "missing_arg" | "bad_fixture" => 1,
        "json_keys_sorted" | "report_keys" | "row_shape" | "deterministic" | "rerun_zero" => 2,
        _ => 0,
    }
}

fn verdict(mode: BcMut) -> Result<&'static Vec<String>, String> {
    static V: [OnceLock<Result<Vec<String>, String>>; 9] = [
        OnceLock::new(),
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
            let tree = bc_tree()?;
            let src = std::fs::read_to_string(tree.join(REL_BENCH))
                .map_err(|e| format!("read {REL_BENCH}: {e}"))?;
            let src = patched(&src, mode)?;
            bc_reasons(&src, mode.tag())
        })
        .as_ref()
        .map_err(|e| e.clone())
}

// ---- the run -------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct BcRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_bc(case: &BcCase, mode: BcMut) -> Result<BcRun, String> {
    if !pins_ok() {
        return Err("bench_cmd_audit_contract: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_bc_clean(case: &BcCase, _mutate: bool) -> Result<BcRun, String> {
    run_case(case, BcMut::Clean)
}

fn run_case(case: &BcCase, mode: BcMut) -> Result<BcRun, String> {
    if !case.in_support() {
        return Err("bench_cmd_audit_contract: case out of support".into());
    }
    let labels = verdict(mode)?;
    let mut kinds: Vec<u8> = case.inputs.iter().map(|i| i.kind).collect();
    kinds.sort_unstable();
    kinds.dedup();
    let mut axes: Vec<(u8, bool)> = Vec::new();
    for k in kinds {
        if k > 2 {
            return Err(format!("bench_cmd_audit_contract: unknown axis {k}"));
        }
        let ok = !labels.iter().any(|l| axis_of(l) == k);
        axes.push((k, ok));
    }
    let passed = pins_ok() && axes.iter().all(|(_, ok)| *ok);
    let failure_signature = if passed {
        None
    } else {
        let (k, _) = axes.iter().find(|(_, ok)| !ok).unwrap();
        let name = match k {
            0 => "classify_summary",
            1 => "exit_guards",
            _ => "report_shape",
        };
        let label = labels
            .iter()
            .find(|l| axis_of(l) == *k)
            .cloned()
            .unwrap_or_else(|| "failed".to_string());
        Some(format!("bc:{name}:{label}"))
    };
    let transcript = format!("labels={labels:?} axes={axes:?}");
    Ok(BcRun {
        passed,
        failure_signature,
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `BC_MUTATIONS`.
pub fn bc_witness_case() -> BcCase {
    BcCase { inputs: crate::case::bc_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = bc_witness_case();
        assert!(case.in_support());
        let r = run_bc(&case, BcMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = bc_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in BC_MUTATIONS {
            let r = run_bc(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}
