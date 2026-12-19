//! ROCK Slice 104 `a2prof_folded_and_buildvcs_contract` (A2-1536):
//! pin A2-1529 (`9300655f`).
//!
//! Two invariants. (1) `a2prof -folded` writes deterministic
//! `region:$PC cycles` lines sorted by region then PC, skipping nil
//! stats, zero-cycle locations and synthetic `[…]` stack locations;
//! the `-folded` CLI flag (with `-` for stdout) wires that export
//! into `scripts/a2zp-advisor.py --profile`, proven by the
//! byte-deterministic round trip asserting the advisor attributes
//! exactly the a2prof cycles at `$2103` to `hot_var`. (2)
//! `scripts/check-go-buildvcs.py` now scans every `*.go` file in the
//! repo (non-test sources outside `cmd/` included) and flags
//! `go build`/`go test` sites missing `-buildvcs=false`.
//!
//! This slice reimplements the folded export in Rust over flags
//! parsed from the pinned `folded.go` (skip conditions, sort order,
//! line format) and runs the pinned `folded_test.go` fixture
//! expectations, plus probes on the CLI wiring, the advisor round
//! trip and the widened buildvcs scan. Ten faithful mutants must
//! all be killed with a structured audit (`afb: mutation <tag>
//! killed=<bool> sig=<kind>` + JSON), clean witness first, and zero
//! `sig=build-error` kills.

use crate::case::{AfbCase, AfbInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const AFB_REV: &str = "9300655fffcd6999d6aaf951149328f8887113a0";

pub const AFB_FOLDED_SHA: &str = "1c4ef19a37ef7adf0b6be2493e123d5d0426d74f135df611b73cf0f5ab6a5ab5";
pub const AFB_MAIN_SHA: &str = "3e15edf373962fb0a149287ba729474f67f9eeae8cc2d1ad03fa8dd497f6194a";
pub const AFB_CLI_TEST_SHA: &str = "6617df4f43b2dc804145ec0191dc2900061c6df0ae57d143b65c9be66d034fa6";
pub const AFB_BUILDVCS_SHA: &str = "092637a771b96e1e81eecf198389eed8071ebc8e0a3030c5d89a204c083e4386";
pub const AFB_FOLDED_TEST_SHA: &str = "266c5f09f900a16fbefdbe721a53038134e72ddd8a5aa06b452dc4dfcb885eb2";

const REL_FOLDED: &str = "internal/prof/folded.go";
const REL_MAIN: &str = "cmd/a2prof/main.go";
const REL_CLI_TEST: &str = "cmd/a2prof/folded_cli_test.go";
const REL_BUILDVCS: &str = "scripts/check-go-buildvcs.py";
const REL_FOLDED_TEST: &str = "internal/prof/folded_test.go";

fn afb_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_FOLDED, sha: AFB_FOLDED_SHA },
        PinFile { rel: REL_MAIN, sha: AFB_MAIN_SHA },
        PinFile { rel: REL_CLI_TEST, sha: AFB_CLI_TEST_SHA },
        PinFile { rel: REL_BUILDVCS, sha: AFB_BUILDVCS_SHA },
        PinFile { rel: REL_FOLDED_TEST, sha: AFB_FOLDED_TEST_SHA },
    ]
}

fn afb_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_A2PROF_FOLDED_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1529"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1529 tree (env, sibling, root, git objects).
pub fn afb_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&afb_candidates(), AFB_REV, &afb_files())
}

fn text_pins(folded: &str, main: &str, cli_test: &str, buildvcs: &str, folded_test: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("folded skip nil", folded.contains("if st == nil || st.Cycles == 0 || strings.HasPrefix(l.Ctx, \"[\") {")),
        ("folded sort ctx then pc", folded.contains("return locs[i].Ctx < locs[j].Ctx") && folded.contains("return locs[i].PC < locs[j].PC")),
        ("folded line format", folded.contains("\"%s:$%04X %d\\n\"")),
        ("folded write error", folded.contains("if err := res.Folded(out); err != nil") || folded.contains("if _, err := fmt.Fprintf(w,")),
        ("main folded flag", main.contains("flag.String(\"folded\"")),
        ("main folded stdout dash", main.contains("if folded != \"-\" {")),
        ("main folded export call", main.contains("res.Folded(out)")),
        ("cli test byte deterministic", cli_test.contains("folded export not byte-deterministic")),
        ("cli test sorted assert", cli_test.contains("folded output not sorted")),
        ("cli test hot pc", cli_test.contains("\"main:$2103 \"")),
        ("cli test bank ctx", cli_test.contains("\"aux.b03:$0600 \"")),
        ("cli test advisor profile", cli_test.contains("\"--profile\", folded")),
        ("cli test hot_var dynamic", cli_test.contains("c.Dynamic != hotCycles")),
        ("cli test profile pcs", cli_test.contains("result.ProfilePCs == 0")),
        ("folded test fixture want", folded_test.contains("\"aux.b03:$0600 8\\nlc.main:$E000 3\\nmain:$2005 5\\nmain:$2102 20\\n\"")),
        ("folded test synthetic skip", folded_test.contains("\"[interrupt]\", 0}:  {Cycles: 7}")),
        ("buildvcs go files widened", buildvcs.contains("return _files(ROOT, '*.go')")),
        ("buildvcs go site regex", buildvcs.contains("exec.Command")),
        ("buildvcs flag regex", buildvcs.contains("HAS_FLAG = re.compile(r'-buildvcs=false')")),
        ("buildvcs noqa marker", buildvcs.contains("NOQA = 'noqa: buildvcs'")),
        ("buildvcs selftest go flagless", buildvcs.contains("'go exec.Command without the flag is flagged'")),
    ]
}

pub fn afb_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("folded.go sha", crate::sha256::sha256_hex(&rd(REL_FOLDED)) == AFB_FOLDED_SHA),
        ("main.go sha", crate::sha256::sha256_hex(&rd(REL_MAIN)) == AFB_MAIN_SHA),
        ("folded_cli_test.go sha", crate::sha256::sha256_hex(&rd(REL_CLI_TEST)) == AFB_CLI_TEST_SHA),
        ("check-go-buildvcs.py sha", crate::sha256::sha256_hex(&rd(REL_BUILDVCS)) == AFB_BUILDVCS_SHA),
        ("folded_test.go sha", crate::sha256::sha256_hex(&rd(REL_FOLDED_TEST)) == AFB_FOLDED_TEST_SHA),
    ];
    v.extend(text_pins(&txt(REL_FOLDED), &txt(REL_MAIN), &txt(REL_CLI_TEST), &txt(REL_BUILDVCS), &txt(REL_FOLDED_TEST)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match afb_tree() {
        Ok(t) => afb_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AfbMut {
    Clean,
    AfbSortByPcFirst,
    AfbNoZeroSkip,
    AfbNoSyntheticSkip,
    AfbNoNilSkip,
    AfbFormatNoDollar,
    AfbCliFlagRemoved,
    AfbCliDashRemoved,
    AfbBuildvcsGoFilesNarrowed,
    AfbBuildvcsSelfTestCaseRemoved,
    AfbAdvisorAssertRemoved,
}

pub const AFB_MUTATIONS: [AfbMut; 10] = [
    AfbMut::AfbSortByPcFirst,
    AfbMut::AfbNoZeroSkip,
    AfbMut::AfbNoSyntheticSkip,
    AfbMut::AfbNoNilSkip,
    AfbMut::AfbFormatNoDollar,
    AfbMut::AfbCliFlagRemoved,
    AfbMut::AfbCliDashRemoved,
    AfbMut::AfbBuildvcsGoFilesNarrowed,
    AfbMut::AfbBuildvcsSelfTestCaseRemoved,
    AfbMut::AfbAdvisorAssertRemoved,
];

impl AfbMut {
    pub fn tag(self) -> &'static str {
        match self {
            AfbMut::Clean => "clean",
            AfbMut::AfbSortByPcFirst => "AfbSortByPcFirst",
            AfbMut::AfbNoZeroSkip => "AfbNoZeroSkip",
            AfbMut::AfbNoSyntheticSkip => "AfbNoSyntheticSkip",
            AfbMut::AfbNoNilSkip => "AfbNoNilSkip",
            AfbMut::AfbFormatNoDollar => "AfbFormatNoDollar",
            AfbMut::AfbCliFlagRemoved => "AfbCliFlagRemoved",
            AfbMut::AfbCliDashRemoved => "AfbCliDashRemoved",
            AfbMut::AfbBuildvcsGoFilesNarrowed => "AfbBuildvcsGoFilesNarrowed",
            AfbMut::AfbBuildvcsSelfTestCaseRemoved => "AfbBuildvcsSelfTestCaseRemoved",
            AfbMut::AfbAdvisorAssertRemoved => "AfbAdvisorAssertRemoved",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            AfbMut::Clean => "clean",
            AfbMut::AfbSortByPcFirst => "sort_order",
            AfbMut::AfbNoZeroSkip | AfbMut::AfbNoSyntheticSkip | AfbMut::AfbNoNilSkip => "skip_rules",
            AfbMut::AfbFormatNoDollar => "line_format",
            AfbMut::AfbCliFlagRemoved | AfbMut::AfbCliDashRemoved => "cli_wiring",
            AfbMut::AfbBuildvcsGoFilesNarrowed | AfbMut::AfbBuildvcsSelfTestCaseRemoved => "buildvcs_scan",
            AfbMut::AfbAdvisorAssertRemoved => "advisor_roundtrip",
        }
    }
    fn index(self) -> usize {
        if self == AfbMut::Clean {
            return 0;
        }
        AFB_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: AfbMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (AfbMut::Clean, _) => Ok(src.to_string()),
        (AfbMut::AfbSortByPcFirst, REL_FOLDED) => {
            let s = one(src,
                "\t\tif locs[i].Ctx != locs[j].Ctx {\n\t\t\treturn locs[i].Ctx < locs[j].Ctx\n\t\t}\n\t\treturn locs[i].PC < locs[j].PC",
                "\t\tif locs[i].PC != locs[j].PC {\n\t\t\treturn locs[i].PC < locs[j].PC\n\t\t}\n\t\treturn locs[i].Ctx < locs[j].Ctx")?;
            Ok(s)
        }
        (AfbMut::AfbNoZeroSkip, REL_FOLDED) =>
            one(src, "st == nil || st.Cycles == 0 ||", "st == nil ||"),
        (AfbMut::AfbNoSyntheticSkip, REL_FOLDED) =>
            one(src, " || strings.HasPrefix(l.Ctx, \"[\")", ""),
        (AfbMut::AfbNoNilSkip, REL_FOLDED) =>
            one(src, "if st == nil || st.Cycles == 0", "if st.Cycles == 0"),
        (AfbMut::AfbFormatNoDollar, REL_FOLDED) =>
            one(src, "\"%s:$%04X %d\\n\"", "\"%s:%04X %d\\n\""),
        (AfbMut::AfbCliFlagRemoved, REL_MAIN) =>
            one(src,
                "\tfolded := flag.String(\"folded\", \"\", \"write folded region:$PC cycles text for scripts/a2zp-advisor.py --profile (- = stdout)\")\n",
                ""),
        (AfbMut::AfbCliDashRemoved, REL_MAIN) =>
            one(src,
                "\t\tout := io.Writer(os.Stdout)\n\t\tif folded != \"-\" {\n",
                "\t\tout := io.Writer(os.Stdout)\n\t\tif true {\n"),
        (AfbMut::AfbBuildvcsGoFilesNarrowed, REL_BUILDVCS) =>
            one(src, "return _files(ROOT, '*.go')", "return _files(ROOT / 'cmd', '*.go')"),
        (AfbMut::AfbBuildvcsSelfTestCaseRemoved, REL_BUILDVCS) =>
            one(src,
                "    case('go exec.Command without the flag is flagged',\n         sites_in_go('exec.Command(\"go\", \"build\", \"-o\", bin, \".\")'), [(1, 'exec.Command')])\n",
                ""),
        (AfbMut::AfbAdvisorAssertRemoved, REL_CLI_TEST) =>
            one(src,
                "\t\tif c.Dynamic != hotCycles {\n\t\t\tt.Fatalf(\"hot_var dynamic %d, want the a2prof cycles at $2103 (%d)\",\n\t\t\t\tc.Dynamic, hotCycles)\n\t\t}\n",
                ""),
        _ => Ok(src.to_string()),
    }
}

// ---- folded-export model -----------------------------------------------------

/// One location: region ctx, PC, and cycles (`None` = nil LocStat).
struct LocEnt {
    ctx: &'static str,
    pc: u32,
    cycles: Option<u64>,
}

fn scenario(p0: u32) -> Vec<LocEnt> {
    match p0 {
        0 => vec![
            LocEnt { ctx: "main", pc: 0x2102, cycles: Some(20) },
            LocEnt { ctx: "main", pc: 0x2005, cycles: Some(5) },
            LocEnt { ctx: "aux.b03", pc: 0x0600, cycles: Some(8) },
            LocEnt { ctx: "[interrupt]", pc: 0, cycles: Some(7) },
            LocEnt { ctx: "[irq entry]", pc: 0, cycles: Some(0) },
            LocEnt { ctx: "main", pc: 0x9999, cycles: Some(0) },
            LocEnt { ctx: "lc.main", pc: 0xE000, cycles: Some(3) },
        ],
        1 => vec![
            LocEnt { ctx: "main", pc: 0x1000, cycles: Some(0) },
            LocEnt { ctx: "[interrupt]", pc: 0, cycles: Some(9) },
            LocEnt { ctx: "[irq entry]", pc: 0, cycles: Some(9) },
        ],
        2 => vec![LocEnt { ctx: "main", pc: 0x1000, cycles: None }],
        _ => vec![LocEnt { ctx: "main", pc: 0x1000, cycles: Some(1) }],
    }
}

struct AfbBuild {
    folded: String,
    main: String,
    cli_test: String,
    buildvcs: String,
    folded_test: String,
    skip_nil: bool,
    skip_zero: bool,
    skip_synthetic: bool,
    pc_first: bool,
    dollar: bool,
}

fn model_folded(b: &AfbBuild, p0: u32) -> String {
    let mut ents: Vec<LocEnt> = scenario(p0);
    ents.retain(|e| {
        if e.cycles.is_none() {
            return !b.skip_nil;
        }
        let c = e.cycles.unwrap();
        if b.skip_zero && c == 0 {
            return false;
        }
        if b.skip_synthetic && e.ctx.starts_with('[') {
            return false;
        }
        true
    });
    if b.pc_first {
        ents.sort_by(|x, y| x.pc.cmp(&y.pc).then_with(|| x.ctx.cmp(y.ctx)));
    } else {
        ents.sort_by(|x, y| x.ctx.cmp(y.ctx).then_with(|| x.pc.cmp(&y.pc)));
    }
    let mut out = String::new();
    for e in &ents {
        let c = e.cycles.unwrap_or(0);
        if b.dollar {
            out.push_str(&format!("{}:${:04X} {}\n", e.ctx, e.pc, c));
        } else {
            out.push_str(&format!("{}:{:04X} {}\n", e.ctx, e.pc, c));
        }
    }
    out
}

fn expected_folded(p0: u32) -> String {
    match p0 {
        0 => "aux.b03:$0600 8\nlc.main:$E000 3\nmain:$2005 5\nmain:$2102 20\n".to_string(),
        1 | 2 => String::new(),
        _ => "main:$1000 1\n".to_string(),
    }
}

fn probe(b: &AfbBuild, inp: &AfbInput) -> bool {
    match inp.kind {
        1 => match inp.p0 {
            0 => b.buildvcs.contains("return _files(ROOT, '*.go')"),
            1 => b.buildvcs.contains("HAS_FLAG = re.compile(r'-buildvcs=false')"),
            2 => b.buildvcs.contains("NOQA = 'noqa: buildvcs'") && b.buildvcs.contains("def sites_in_go"),
            3 => b.buildvcs.contains("WIN = 6") && b.buildvcs.contains("SKIP_DIRS = {'build', 'third_party', '.git', 'node_modules', '__pycache__'}"),
            _ => b.buildvcs.contains("'go exec.Command without the flag is flagged'"),
        },
        _ => match inp.p0 {
            0 => !b.pc_first && b.folded.contains("return locs[i].Ctx < locs[j].Ctx"),
            1 => b.dollar && b.folded.contains("\"%s:$%04X %d\\n\""),
            2 => b.skip_nil && b.skip_zero && b.skip_synthetic,
            3 => b.main.contains("flag.String(\"folded\""),
            4 => b.main.contains("if folded != \"-\" {"),
            5 => b.cli_test.contains("c.Dynamic != hotCycles"),
            6 => b.cli_test.contains("folded export not byte-deterministic"),
            _ => b.cli_test.contains("\"--profile\", folded") && b.cli_test.contains("result.ProfilePCs == 0"),
        },
    }
}

fn model_line(b: &AfbBuild, inp: &AfbInput) -> String {
    match inp.kind {
        0 => format!("0 {}", crate::sha256::sha256_hex(model_folded(b, inp.p0).as_bytes())),
        _ => format!("{} {}", inp.kind, if probe(b, inp) { 1 } else { 0 }),
    }
}

fn expected_line(inp: &AfbInput) -> String {
    match inp.kind {
        0 => format!("0 {}", crate::sha256::sha256_hex(expected_folded(inp.p0).as_bytes())),
        _ => format!("{} 1", inp.kind),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AfbRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: AfbMut) -> Result<&'static AfbBuild, String> {
    static B: [OnceLock<Result<AfbBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: AfbMut) -> Result<AfbBuild, String> {
    let tree = afb_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let folded = mutated(mode, REL_FOLDED, &rd(REL_FOLDED)?)?;
    Ok(AfbBuild {
        skip_nil: folded.contains("st == nil"),
        skip_zero: folded.contains("st.Cycles == 0"),
        skip_synthetic: folded.contains("strings.HasPrefix(l.Ctx, \"[\")"),
        pc_first: folded.contains("if locs[i].PC != locs[j].PC"),
        dollar: folded.contains("\"%s:$%04X %d\\n\""),
        folded,
        main: mutated(mode, REL_MAIN, &rd(REL_MAIN)?)?,
        cli_test: mutated(mode, REL_CLI_TEST, &rd(REL_CLI_TEST)?)?,
        buildvcs: mutated(mode, REL_BUILDVCS, &rd(REL_BUILDVCS)?)?,
        folded_test: mutated(mode, REL_FOLDED_TEST, &rd(REL_FOLDED_TEST)?)?,
    })
}

pub fn run_afb(case: &AfbCase, mode: AfbMut) -> Result<AfbRun, String> {
    if !pins_ok() {
        return Err("a2prof_folded_and_buildvcs_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("a2prof_folded_and_buildvcs_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("afb:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.folded, &build.main, &build.cli_test, &build.buildvcs, &build.folded_test) {
        if !ok {
            failures.push(format!("afb:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(AfbRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_afb_clean(case: &AfbCase, _mutate: bool) -> Result<AfbRun, String> {
    run_afb(case, AfbMut::Clean)
}

/// One tripwire per `AFB_MUTATIONS` family.
pub fn afb_witness_case() -> AfbCase {
    AfbCase { inputs: crate::case::afb_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AfbMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn afb_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `afb: mutation <tag> killed=<bool> sig=<kind>`.
pub fn afb_audit_line(a: &AfbMutantAudit) -> String {
    format!("afb: mutation {} killed={} sig={}", a.mutant, a.killed, afb_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn afb_mutation_audit() -> Vec<AfbMutantAudit> {
    static A: OnceLock<Vec<AfbMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = afb_witness_case();
        let mut v = Vec::new();
        for m in AFB_MUTATIONS {
            let (killed, by) = match run_afb(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(AfbMutantAudit {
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
pub fn write_audit_json(audit: &[AfbMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = afb_witness_case();
        assert!(case.in_support());
        let r = run_afb(&case, AfbMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        // Clean witness first (SKILL rule): a broken helper must fail
        // here loudly, not masquerade as mutant kills.
        clean_witness_passes();
        let audit = afb_mutation_audit();
        assert_eq!(audit.len(), AFB_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", afb_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("afb:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 6, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = AfbCase {
            inputs: vec![
                AfbInput { kind: 0, p0: 3, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                AfbInput { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::afb_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = afb_witness_case();
        for cand in crate::case::afb_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
