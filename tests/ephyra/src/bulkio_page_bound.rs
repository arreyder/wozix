//! ROCK Slice 107 `bulkio_page_bound_and_bench_contract`
//! (A2-1542): pin A2-1539 (`7616875e`).
//!
//! The descending/penalty-free rewrite of the `bulkio.s copy`
//! walk was measured and rejected: the single-pair descending
//! form folds the operand by -1 and pays the same abs,x
//! page-cross penalty (15.0 cyc/B again), while a correct
//! page+partial candidate needs two operand pairs and assembles
//! to 296 B against the 256-B LC page. The playbook carries the
//! Rejected row so the finding is not re-attempted blindly. The
//! A2-1539 bench repair single-sources the driver ABI cells
//! (`kbind.inc`/`bulkio.inc`/`vfsp1.inc`, no hardcoded
//! `K_PRC_USER_PTR`), seeds `$53=A2K_TMPFS_NONE` and `$52=bank`,
//! always measures the optimized variant, and adds cross-bank
//! (`aux42`) VFS cases with the bank as a 4th parameter.
//!
//! This slice probes the `copy` routine window-scoped (ascending
//! `@load`/`@store` walk, page loop, operand-pair increments),
//! parses the candidate-vs-page arithmetic from the pinned
//! playbook row and `bulkio.cfg`, and probes the bench script
//! and driver repair invariants. Ten faithful mutants must all
//! be killed with a structured audit (`bpb: mutation <tag>
//! killed=<bool> sig=<kind>` + JSON), clean witness first, and
//! zero `sig=build-error` / `sig=struct`-only kills.

use crate::case::{BpbCase, BpbInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const BPB_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

pub const BPB_BENCH_SHA: &str = "c2c428e2aff3926b4ed4842ba848f5687f7e26879dd1e674e6aa2effa6edd224";
pub const BPB_PLAYBOOK_SHA: &str = "61ed52a9d1cd9a7645fdc65c53457e91d354380ec37fbabf5db8a2bf20512f5f";
pub const BPB_BULKIO_SHA: &str = "f06a68cc1c83a217128f216b73e53b9f5cf5841951d5e963abce75dbc3f5445c";
pub const BPB_DRIVER_SHA: &str = "1df0a646cb9c189fa48f25e352ed7cc0ed9aeec223976bb11f28aa8a8ed6dfa5";
pub const BPB_CFG_SHA: &str = "9b6d9aae332743d81e05d1678f9e38974056033cfdf5281a2df37f24df68afcf";

const REL_BENCH: &str = "scripts/bench-bulkio-copy.py";
const REL_PLAYBOOK: &str = "docs/architecture/maux-optimization-playbook.md";
const REL_BULKIO: &str = "os/maux/direct/bulkio.s";
const REL_DRIVER: &str = "os/maux/direct/test/bulkio_bench.s";
const REL_CFG: &str = "os/maux/direct/bulkio.cfg";

fn bpb_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_BENCH, sha: BPB_BENCH_SHA },
        PinFile { rel: REL_PLAYBOOK, sha: BPB_PLAYBOOK_SHA },
        PinFile { rel: REL_BULKIO, sha: BPB_BULKIO_SHA },
        PinFile { rel: REL_DRIVER, sha: BPB_DRIVER_SHA },
        PinFile { rel: REL_CFG, sha: BPB_CFG_SHA },
    ]
}

fn bpb_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_BULKIO_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1539"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1539 tree (env, sibling, root, git objects).
pub fn bpb_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&bpb_candidates(), BPB_REV, &bpb_files())
}

fn text_pins(bench: &str, playbook: &str, bulkio: &str, driver: &str, cfg: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("bench optimized always", bench.contains("# the optimized variant is always measured")),
        ("bench cross bank 42", bench.contains("CROSS_BANK = 42")),
        ("bench cross lengths", bench.contains("CROSS_BANK_LENGTHS = [1, 7, 16, 64, 96, 128, 255]")),
        ("bench bank param", bench.contains("bytes([low, high, kind, bank])")),
        ("bench aux bank fmt", bench.contains("'aux%d' % bank")),
        ("playbook descending row", playbook.contains("| **Descending / penalty-free rewrite of the `bulkio.s copy` walk** | HOST |")),
        ("playbook candidate 296", playbook.contains("assembles to **296 B -- 40 B over the 256-B LC page**")),
        ("playbook penalty decomp", playbook.contains("`lda abs,x` 5.0 + `sta abs,x` 5.0 + `inx` 2.0 + `bne` 3.0")),
        ("playbook a2-1539 section", playbook.contains("### A2-1539 bulk copy re-measure")),
        ("bulkio copy ascending", bulkio.contains("@load:  lda $FFFF,x\n@store: sta $FFFF,x\n        inx\n        bne @load")),
        ("bulkio page loop", bulkio.contains("inc @load+2\n        inc @store+2\n        dec pages\n        bpl @load")),
        ("driver tmpfs seed", driver.contains("sta $53") && driver.contains("A2K_TMPFS_NONE")),
        ("driver bank seed", driver.contains("sta $52")),
        ("driver kbind include", driver.contains(".include \"kbind.inc\"")),
        ("driver bank param cell", driver.contains("BENCH_BANK  = $13")),
        ("cfg lc page 256", cfg.contains("start = $E100, size = $0100")),
    ]
}

pub fn bpb_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("bench-bulkio-copy.py sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == BPB_BENCH_SHA),
        ("playbook sha", crate::sha256::sha256_hex(&rd(REL_PLAYBOOK)) == BPB_PLAYBOOK_SHA),
        ("bulkio.s sha", crate::sha256::sha256_hex(&rd(REL_BULKIO)) == BPB_BULKIO_SHA),
        ("bulkio_bench.s sha", crate::sha256::sha256_hex(&rd(REL_DRIVER)) == BPB_DRIVER_SHA),
        ("bulkio.cfg sha", crate::sha256::sha256_hex(&rd(REL_CFG)) == BPB_CFG_SHA),
    ];
    v.extend(text_pins(&txt(REL_BENCH), &txt(REL_PLAYBOOK), &txt(REL_BULKIO), &txt(REL_DRIVER), &txt(REL_CFG)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match bpb_tree() {
        Ok(t) => bpb_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BpbMut {
    Clean,
    BpbCandidateSizeShrunk,
    BpbCopyWalkDescending,
    BpbCopyPageLoopBroken,
    BpbBenchOptimizedConditional,
    BpbCrossBankRemoved,
    BpbBankParamDropped,
    BpbDriverTmpfsSeedRemoved,
    BpbDriverBankSeedRemoved,
    BpbDriverHardcodedPtr,
    BpbPlaybookRowRemoved,
}

pub const BPB_MUTATIONS: [BpbMut; 10] = [
    BpbMut::BpbCandidateSizeShrunk,
    BpbMut::BpbCopyWalkDescending,
    BpbMut::BpbCopyPageLoopBroken,
    BpbMut::BpbBenchOptimizedConditional,
    BpbMut::BpbCrossBankRemoved,
    BpbMut::BpbBankParamDropped,
    BpbMut::BpbDriverTmpfsSeedRemoved,
    BpbMut::BpbDriverBankSeedRemoved,
    BpbMut::BpbDriverHardcodedPtr,
    BpbMut::BpbPlaybookRowRemoved,
];

impl BpbMut {
    pub fn tag(self) -> &'static str {
        match self {
            BpbMut::Clean => "clean",
            BpbMut::BpbCandidateSizeShrunk => "BpbCandidateSizeShrunk",
            BpbMut::BpbCopyWalkDescending => "BpbCopyWalkDescending",
            BpbMut::BpbCopyPageLoopBroken => "BpbCopyPageLoopBroken",
            BpbMut::BpbBenchOptimizedConditional => "BpbBenchOptimizedConditional",
            BpbMut::BpbCrossBankRemoved => "BpbCrossBankRemoved",
            BpbMut::BpbBankParamDropped => "BpbBankParamDropped",
            BpbMut::BpbDriverTmpfsSeedRemoved => "BpbDriverTmpfsSeedRemoved",
            BpbMut::BpbDriverBankSeedRemoved => "BpbDriverBankSeedRemoved",
            BpbMut::BpbDriverHardcodedPtr => "BpbDriverHardcodedPtr",
            BpbMut::BpbPlaybookRowRemoved => "BpbPlaybookRowRemoved",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            BpbMut::Clean => "clean",
            BpbMut::BpbCopyWalkDescending | BpbMut::BpbCopyPageLoopBroken => "page_bound",
            BpbMut::BpbCandidateSizeShrunk | BpbMut::BpbPlaybookRowRemoved => "candidate_record",
            BpbMut::BpbBenchOptimizedConditional | BpbMut::BpbCrossBankRemoved | BpbMut::BpbBankParamDropped => "bench_repair",
            BpbMut::BpbDriverTmpfsSeedRemoved | BpbMut::BpbDriverBankSeedRemoved | BpbMut::BpbDriverHardcodedPtr => "driver_seeds",
        }
    }
    fn index(self) -> usize {
        if self == BpbMut::Clean {
            return 0;
        }
        BPB_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: BpbMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (BpbMut::Clean, _) => Ok(src.to_string()),
        (BpbMut::BpbCandidateSizeShrunk, REL_PLAYBOOK) =>
            one(src, "assembles to **296 B -- 40 B over the 256-B LC page**", "assembles to **216 B -- fits the 256-B LC page**"),
        (BpbMut::BpbCopyWalkDescending, REL_BULKIO) =>
            one(src, "@store: sta $FFFF,x\n        inx\n        bne @load", "@store: sta $FFFF,x\n        dex\n        bne @load"),
        (BpbMut::BpbCopyPageLoopBroken, REL_BULKIO) =>
            one(src, "        inx\n        bne @load\n        inc @load+2", "        inx\n        beq @load\n        inc @load+2"),
        (BpbMut::BpbBenchOptimizedConditional, REL_BENCH) =>
            one(src,
                "    # the optimized variant is always measured; ioshim (removed from the\n    # tree after A2-1057) only adds the main:$1F00 shim window when present.\n    variants = [('baseline', work / 'baseline-page.bin', None),\n                ('optimized', work / 'optimized-page.bin',\n                 work / 'ioshim.bin' if ioshim is not None else None)]",
                "    variants = [('baseline', work / 'baseline-page.bin', None)]\n    if ioshim is not None:\n        variants.append(('optimized', work / 'optimized-page.bin', work / 'ioshim.bin'))"),
        (BpbMut::BpbCrossBankRemoved, REL_BENCH) =>
            one(src, "CROSS_BANK_LENGTHS = [1, 7, 16, 64, 96, 128, 255]\n", ""),
        (BpbMut::BpbBankParamDropped, REL_BENCH) =>
            one(src, "bytes([low, high, kind, bank])", "bytes([low, high, kind])"),
        (BpbMut::BpbDriverTmpfsSeedRemoved, REL_DRIVER) =>
            one(src, "        lda #$FF\n        sta $53                 ; A2K_TMPFS_NONE: never the tmpfs branch\n", "        lda #$FF\n"),
        (BpbMut::BpbDriverBankSeedRemoved, REL_DRIVER) =>
            one(src, "        lda BENCH_BANK\n        sta $52                 ; the live bulk bank vfs_copy selects\n", "        lda BENCH_BANK\n"),
        (BpbMut::BpbDriverHardcodedPtr, REL_DRIVER) =>
            one(src, "        .include \"kbind.inc\"", "K_PRC_USER_PTR = $2EA3"),
        (BpbMut::BpbPlaybookRowRemoved, REL_PLAYBOOK) =>
            one(src, "| **Descending / penalty-free rewrite of the `bulkio.s copy` walk** | HOST |", ""),
        _ => Ok(src.to_string()),
    }
}

// ---- probes ------------------------------------------------------------------

/// Window-scoped `copy:`…`@done:` body of bulkio.s.
fn copy_window(bulkio: &str) -> String {
    let Some(start) = bulkio.find("\ncopy:") else { return String::new() };
    match bulkio[start..].find("@done:") {
        Some(end) => bulkio[start..start + end + "@done:".len()].to_string(),
        None => String::new(),
    }
}

fn parse_num_after(text: &str, anchor: &str) -> u64 {
    let Some(i) = text.find(anchor) else { return 0 };
    text[i + anchor.len()..].chars().take_while(|c| c.is_ascii_hexdigit()).collect::<String>().parse::<u64>().unwrap_or(0)
}

struct BpbBuild {
    bench: String,
    playbook: String,
    bulkio: String,
    driver: String,
    cfg: String,
    window: String,
    candidate_b: u64,
    page_b: u64,
}

fn probe(b: &BpbBuild, inp: &BpbInput) -> bool {
    match inp.kind {
        0 => match inp.p0 {
            0 => b.window.contains("@load:  lda $FFFF,x")
                && b.window.contains("@store: sta $FFFF,x")
                && b.window.contains("inx\n        bne @load"),
            1 => b.window.contains("bne @load")
                && b.window.contains("inc @load+2")
                && b.window.contains("inc @store+2")
                && b.window.contains("dec pages")
                && b.window.contains("bpl @load"),
            2 => b.candidate_b > b.page_b && b.candidate_b == 296 && b.page_b == 256,
            3 => b.playbook.contains("`lda abs,x` 5.0 + `sta abs,x` 5.0 + `inx` 2.0 + `bne` 3.0")
                && b.playbook.contains("page-cross penalty follows the *folded operand's* page"),
            _ => b.playbook.contains("Operand-unrolled `bulkio.s` copy loop")
                && b.playbook.contains("256-B LC page cannot hold"),
        },
        1 => match inp.p0 {
            0 => b.bench.contains("# the optimized variant is always measured")
                && b.bench.contains("('optimized', work / 'optimized-page.bin',"),
            1 => b.bench.contains("CROSS_BANK = 42")
                && b.bench.contains("CROSS_BANK_LENGTHS = [1, 7, 16, 64, 96, 128, 255]"),
            2 => b.bench.contains("bytes([low, high, kind, bank])"),
            3 => b.bench.contains("'aux%d' % bank")
                && b.bench.contains("'aux{}:0x4000:{}'.format(bank, length)"),
            _ => b.bench.contains("'xbank-read-%d'") && b.bench.contains("'xbank-write-%d'"),
        },
        _ => match inp.p0 {
            0 => b.driver.contains("sta $53") && b.driver.contains("A2K_TMPFS_NONE"),
            1 => b.driver.contains("lda BENCH_BANK\n        sta $52"),
            2 => b.driver.contains(".include \"kbind.inc\"")
                && b.driver.contains(".include \"../bulkio.inc\"")
                && b.driver.contains(".include \"../../vfs/vfsp1.inc\""),
            3 => !b.driver.contains("$2EA3") && b.driver.contains("sta K_PRC_USER_PTR"),
            4 => b.driver.contains("BENCH_BANK  = $13"),
            _ => b.playbook.contains("| **Descending / penalty-free rewrite of the `bulkio.s copy` walk** | HOST |"),
        },
    }
}

fn model_line(b: &BpbBuild, inp: &BpbInput) -> String {
    format!("{} {}", inp.kind, if probe(b, inp) { 1 } else { 0 })
}

fn expected_line(inp: &BpbInput) -> String {
    format!("{} 1", inp.kind)
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct BpbRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: BpbMut) -> Result<&'static BpbBuild, String> {
    static B: [OnceLock<Result<BpbBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: BpbMut) -> Result<BpbBuild, String> {
    let tree = bpb_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let bulkio = mutated(mode, REL_BULKIO, &rd(REL_BULKIO)?)?;
    let playbook = mutated(mode, REL_PLAYBOOK, &rd(REL_PLAYBOOK)?)?;
    let cfg = rd(REL_CFG)?;
    let candidate_b = {
        let row = playbook.find("Descending / penalty-free rewrite").map(|i| &playbook[i..]).unwrap_or("");
        parse_num_after(row, "assembles to **")
    };
    let page_b = {
        let digits: String = cfg.find("size = $").map(|i| cfg[i + "size = $".len()..].chars().take_while(|c| c.is_ascii_hexdigit()).collect()).unwrap_or_default();
        u64::from_str_radix(&digits, 16).unwrap_or(0)
    };
    Ok(BpbBuild {
        window: copy_window(&bulkio),
        candidate_b,
        page_b,
        bench: mutated(mode, REL_BENCH, &rd(REL_BENCH)?)?,
        playbook,
        bulkio,
        driver: mutated(mode, REL_DRIVER, &rd(REL_DRIVER)?)?,
        cfg,
    })
}

pub fn run_bpb(case: &BpbCase, mode: BpbMut) -> Result<BpbRun, String> {
    if !pins_ok() {
        return Err("bulkio_page_bound_and_bench_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("bulkio_page_bound_and_bench_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("bpb:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.bench, &build.playbook, &build.bulkio, &build.driver, &build.cfg) {
        if !ok {
            failures.push(format!("bpb:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(BpbRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_bpb_clean(case: &BpbCase, _mutate: bool) -> Result<BpbRun, String> {
    run_bpb(case, BpbMut::Clean)
}

/// One tripwire per `BPB_MUTATIONS` family.
pub fn bpb_witness_case() -> BpbCase {
    BpbCase { inputs: crate::case::bpb_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct BpbMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn bpb_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `bpb: mutation <tag> killed=<bool> sig=<kind>`.
pub fn bpb_audit_line(a: &BpbMutantAudit) -> String {
    format!("bpb: mutation {} killed={} sig={}", a.mutant, a.killed, bpb_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn bpb_mutation_audit() -> Vec<BpbMutantAudit> {
    static A: OnceLock<Vec<BpbMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = bpb_witness_case();
        let mut v = Vec::new();
        for m in BPB_MUTATIONS {
            let (killed, by) = match run_bpb(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(BpbMutantAudit {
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
pub fn write_audit_json(audit: &[BpbMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = bpb_witness_case();
        assert!(case.in_support());
        let r = run_bpb(&case, BpbMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        // Clean witness first (SKILL rule): a broken helper must fail
        // here loudly, not masquerade as mutant kills.
        clean_witness_passes();
        let audit = bpb_mutation_audit();
        assert_eq!(audit.len(), BPB_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", bpb_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("bpb:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = BpbCase {
            inputs: vec![
                BpbInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                BpbInput { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::bpb_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = bpb_witness_case();
        for cand in crate::case::bpb_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
