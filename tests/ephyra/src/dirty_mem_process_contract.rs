//! ROCK slice `dirty_mem_process_contract` (A2-2202): lock the shared
//! host/sim dirty-memory contracts for recycled process banks, repeated
//! execs and cross-process isolation, generalizing A2-2120.
//!
//! The host gate `scripts/test-noinit-dirty-mem.sh` boots the direct-minix
//! vrEmu6502 simulator under 0x00/0xAA/0x55 `--dirty-fill` poison and
//! exercises the flat `/dp` fixture (`scripts/fixtures/noinit-dirty-mem/proc.c`)
//! and real `/bin/ls` / `/bin/lsx` binaries.  This slice:
//!
//! * parses and pins `scripts/dirty-mem-contracts.json` (one source of truth
//!   for the poison fills, probe sizes, scenarios and skip policy);
//! * pins the host script, fixture and skip-audit wiring source markers;
//! * models the bank lifecycle with eight defect classes (boot poison
//!   ignored, recycled `.noinit` cleared, `.bss` not cleared on spawn,
//!   concurrent processes sharing a bank, parent/child aliasing, stale
//!   `.noinit` write, marker replaced by fill, and SKIP counted as PASS).
//!
//! Every mutant must be killed by the witness case with a model-line
//! signature; no build errors and 2x replay identical.

use crate::case::{DmpCase, DmpInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::sync::OnceLock;

pub const DMP_SCHEMA: &str = "a2-dirty-mem-contracts-v1";
pub const DMP_CONTRACTS_JSON: &str =
    include_str!("../../../scripts/dirty-mem-contracts.json");
pub const DMP_HOST_SCRIPT: &str =
    include_str!("../../../scripts/test-noinit-dirty-mem.sh");
pub const DMP_FIXTURE_SRC: &str =
    include_str!("../../../scripts/fixtures/noinit-dirty-mem/proc.c");
pub const DMP_SKIP_AUDIT: &str =
    include_str!("../../../scripts/check-skip-not-pass.py");
pub const DMP_HOST_WIRING: &str =
    include_str!("../../../scripts/test-host-scripts.sh");

pub const DMP_NOINIT_BYTES: usize = 256;
pub const DMP_BSS_BYTES: usize = 512;
pub const DMP_ISO_LOOPS: usize = 128;
pub const DMP_MAX_INPUTS: usize = 16;

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct DmpRecycleContract {
    pub fixture: String,
    pub marker_bytes: Vec<String>,
    pub noinit_bytes: usize,
    pub bss_bytes: usize,
    pub sequence: Vec<String>,
    pub bss_cleared_each_exec: bool,
    pub same_bank_reuse_required: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct DmpIsolationContract {
    pub parent_mode: String,
    pub workers: usize,
    pub worker_markers: Vec<String>,
    pub validate_loops: usize,
    pub parent_marker_preserved: bool,
    pub bss_and_noinit_isolated: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct DmpGreenContract {
    pub programs: Vec<String>,
    pub commands: Vec<String>,
    pub repetitions: usize,
    pub outputs_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct DmpContractFile {
    pub schema: String,
    pub task: String,
    pub base_task: String,
    pub poison_fills: Vec<String>,
    pub fill_bytes: BTreeMap<String, String>,
    pub recycled_bank: DmpRecycleContract,
    pub cross_process_isolation: DmpIsolationContract,
    pub repeated_exec_green: DmpGreenContract,
    pub skip_policy: String,
}

pub fn parse_hex_byte(s: &str) -> Result<u8, String> {
    let t = s.strip_prefix("0x").unwrap_or(s);
    if t.is_empty() || t.len() > 2 {
        return Err(format!("invalid hex byte: {s}"));
    }
    u8::from_str_radix(t, 16).map_err(|_| format!("invalid hex byte: {s}"))
}

pub fn fill_name_to_byte(s: &str) -> Result<u8, String> {
    match s {
        "0x00" => Ok(0x00),
        "0xAA" => Ok(0xAA),
        "0x55" => Ok(0x55),
        _ => Err(format!("unexpected poison fill: {s}")),
    }
}

/// Parse and validate the frozen host/sim contract file plus the source
/// wiring it pins.  A missing marker or drifted value is an error, never a
/// skip.
pub fn dirty_mem_contracts() -> Result<DmpContractFile, String> {
    let c: DmpContractFile = serde_json::from_str(DMP_CONTRACTS_JSON)
        .map_err(|e| format!("dirty-mem contracts JSON: {e}"))?;
    if c.schema != DMP_SCHEMA {
        return Err(format!("dirty-mem schema {} != {}", c.schema, DMP_SCHEMA));
    }
    if c.task != "A2-2202" || c.base_task != "A2-2120" {
        return Err(format!("dirty-mem task {} base {}", c.task, c.base_task));
    }
    if c.poison_fills != ["0x00", "0xAA", "0x55"] {
        return Err(format!("unexpected poison fills {:?}", c.poison_fills));
    }
    let want_fill = [("0x00", "00"), ("0xAA", "AA"), ("0x55", "55")];
    if c.fill_bytes.len() != want_fill.len() {
        return Err("dirty-mem fill_bytes length drift".into());
    }
    for (name, byte) in want_fill {
        let got = c.fill_bytes.get(name).map(String::as_str);
        if got != Some(byte) {
            return Err(format!("dirty-mem fill {name} bytes {got:?} != {byte}"));
        }
        if parse_hex_byte(byte)? != fill_name_to_byte(name)? {
            return Err(format!("dirty-mem fill {name} inconsistent"));
        }
    }
    let rb = &c.recycled_bank;
    if rb.fixture != "/dp"
        || rb.marker_bytes != ["0xAA", "0x55"]
        || rb.noinit_bytes != DMP_NOINIT_BYTES
        || rb.bss_bytes != DMP_BSS_BYTES
        || rb.sequence != ["expect_boot", "fill_marker", "expect_prev_marker", "repeat_expect"]
        || !rb.bss_cleared_each_exec
        || !rb.same_bank_reuse_required
    {
        return Err(format!("dirty-mem recycled_bank contract drift: {rb:?}"));
    }
    let cp = &c.cross_process_isolation;
    if cp.parent_mode != "/dp iso2"
        || cp.workers != 2
        || cp.worker_markers != ["0xAA", "0x55"]
        || cp.validate_loops != DMP_ISO_LOOPS
        || !cp.parent_marker_preserved
        || !cp.bss_and_noinit_isolated
    {
        return Err(format!("dirty-mem isolation contract drift: {cp:?}"));
    }
    let rg = &c.repeated_exec_green;
    if rg.programs != ["/bin/ls", "/bin/lsx"]
        || rg.commands != ["-al /", "/bin"]
        || rg.repetitions != 4
        || !rg.outputs_identical
    {
        return Err(format!("dirty-mem green contract drift: {rg:?}"));
    }
    if !c.skip_policy.contains("SKIP never counts as PASS") {
        return Err("dirty-mem skip_policy missing SKIP-never-PASS rule".into());
    }

    // Source pins: the contract file is not dead documentation.
    for needle in [
        "scripts/dirty-mem-contracts.json",
        "scripts/lib/skip-guard.sh",
        "skip_or_fail",
        "PROC_FILLS",
        "iso2",
        "/dp",
        "ls-repeat",
        "lsx-repeat",
        "if len(full) > 127",
        "SKIP never counts as PASS",
    ] {
        if !DMP_HOST_SCRIPT.contains(needle) {
            return Err(format!("host script missing pin: {needle}"));
        }
    }
    for needle in [
        "NLEN 256",
        "BLEN 512",
        "ISO_LOOPS 128",
        "__attribute__((section(\".noinit\")))",
        "maux_spawn",
        "maux_wait",
        "DIRTYPROC ISO2 PASS",
        "\"iso\"",
        "\"iso2\"",
    ] {
        if !DMP_FIXTURE_SRC.contains(needle) {
            return Err(format!("fixture missing pin: {needle}"));
        }
    }
    if !DMP_SKIP_AUDIT.contains("\"scripts/test-noinit-dirty-mem.sh\"") {
        return Err("skip audit missing noinit gate entry".into());
    }
    if !DMP_HOST_WIRING.contains("scripts/test-noinit-dirty-mem.sh") {
        return Err("host-scripts missing noinit wiring".into());
    }
    Ok(c)
}

pub fn dirty_mem_clean_shape() -> Result<String, String> {
    let c = dirty_mem_contracts()?;
    let case = dmp_witness_case();
    Ok(format!(
        "contracts[schema={} fills={} recycle(noinit={} bss={}) iso(workers={} loops={}) green={}x{}] witness[inputs={}]",
        c.schema,
        c.poison_fills.join(","),
        c.recycled_bank.noinit_bytes,
        c.recycled_bank.bss_bytes,
        c.cross_process_isolation.workers,
        c.cross_process_isolation.validate_loops,
        c.repeated_exec_green.programs.len(),
        c.repeated_exec_green.repetitions,
        case.inputs.len()
    ))
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum DmpMut {
    Clean,
    ClearNoinitOnRecycle,
    ZeroNoinitOnBoot,
    SkipBssClear,
    ShareConcurrentBank,
    ParentAliasedWithChild,
    SkipCountsAsPass,
    StaleNoinitWrite,
    ReplaceMarkerWithFill,
}
pub const DMP_MUTATIONS: [DmpMut; 8] = [
    DmpMut::ClearNoinitOnRecycle,
    DmpMut::ZeroNoinitOnBoot,
    DmpMut::SkipBssClear,
    DmpMut::ShareConcurrentBank,
    DmpMut::ParentAliasedWithChild,
    DmpMut::SkipCountsAsPass,
    DmpMut::StaleNoinitWrite,
    DmpMut::ReplaceMarkerWithFill,
];
impl DmpMut {
    pub fn tag(&self) -> &'static str {
        match self {
            DmpMut::Clean => "clean",
            DmpMut::ClearNoinitOnRecycle => "clear-noinit-on-recycle",
            DmpMut::ZeroNoinitOnBoot => "zero-noinit-on-boot",
            DmpMut::SkipBssClear => "skip-bss-clear",
            DmpMut::ShareConcurrentBank => "share-concurrent-bank",
            DmpMut::ParentAliasedWithChild => "parent-aliased-with-child",
            DmpMut::SkipCountsAsPass => "skip-counts-as-pass",
            DmpMut::StaleNoinitWrite => "stale-noinit-write",
            DmpMut::ReplaceMarkerWithFill => "replace-marker-with-fill",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            DmpMut::Clean => "clean",
            DmpMut::ClearNoinitOnRecycle
            | DmpMut::ZeroNoinitOnBoot
            | DmpMut::StaleNoinitWrite
            | DmpMut::ReplaceMarkerWithFill => "recycled-bank",
            DmpMut::SkipBssClear => "bss-clear",
            DmpMut::ShareConcurrentBank | DmpMut::ParentAliasedWithChild => "isolation",
            DmpMut::SkipCountsAsPass => "skip-policy",
        }
    }
    pub fn index(&self) -> usize {
        match self {
            DmpMut::Clean => 0,
            DmpMut::ClearNoinitOnRecycle => 1,
            DmpMut::ZeroNoinitOnBoot => 2,
            DmpMut::SkipBssClear => 3,
            DmpMut::ShareConcurrentBank => 4,
            DmpMut::ParentAliasedWithChild => 5,
            DmpMut::SkipCountsAsPass => 6,
            DmpMut::StaleNoinitWrite => 7,
            DmpMut::ReplaceMarkerWithFill => 8,
        }
    }
}

#[derive(Clone, Copy)]
struct Bank {
    noinit: u8,
    bss: u8,
}

fn new_bank(fill: u8, mode: DmpMut) -> Bank {
    Bank {
        noinit: if mode == DmpMut::ZeroNoinitOnBoot { 0 } else { fill },
        bss: 0,
    }
}

fn write_noinit(bank: &mut Bank, v: u8, mode: DmpMut) {
    if mode != DmpMut::StaleNoinitWrite {
        bank.noinit = v;
    }
}

fn recycled_noinit(bank: &Bank, fill: u8, mode: DmpMut) -> u8 {
    if mode == DmpMut::ReplaceMarkerWithFill {
        fill
    } else if mode == DmpMut::ClearNoinitOnRecycle {
        0
    } else {
        bank.noinit
    }
}

fn spawn_clears_bss(bank: &mut Bank, mode: DmpMut) {
    if mode != DmpMut::SkipBssClear {
        bank.bss = 0;
    }
}

/// Model one scenario input, returning its transcript line and any
/// contract violations (empty on the clean model).
fn model_line(mode: DmpMut, inp: &DmpInput) -> (String, Vec<String>) {
    let mut viol: Vec<String> = Vec::new();
    match inp.kind {
        0 => {
            // Fresh process in a boot-poisoned bank.
            let bank = new_bank(inp.fill, mode);
            if bank.noinit != inp.fill {
                viol.push(format!(
                    "boot-poison:fill{:02X}:got{:02X}",
                    inp.fill, bank.noinit
                ));
            }
            if bank.bss != 0 {
                viol.push(format!("boot-bss-dirty:0x{:02X}", bank.bss));
            }
            (
                format!(
                    "k0 fill={:02X} marker={:02X} noinit={:02X} bss={:02X}",
                    inp.fill, inp.marker, bank.noinit, bank.bss
                ),
                viol,
            )
        }
        1 => {
            // Process 1 boots, writes the other marker over .noinit and
            // dirties .bss; process 2 reuses the same bank.
            let mut bank = new_bank(inp.fill, mode);
            if bank.noinit != inp.fill {
                viol.push(format!(
                    "recycle-boot-poison:fill{:02X}:got{:02X}",
                    inp.fill, bank.noinit
                ));
            }
            write_noinit(&mut bank, inp.marker, mode);
            bank.bss = 0xA5;
            spawn_clears_bss(&mut bank, mode);
            let got = recycled_noinit(&bank, inp.fill, mode);
            if got != inp.marker {
                viol.push(format!(
                    "recycled-marker:fill{:02X}:want{:02X}:got{:02X}",
                    inp.fill, inp.marker, got
                ));
            }
            if bank.bss != 0 {
                viol.push(format!("recycled-bss-dirty:0x{:02X}", bank.bss));
            }
            (
                format!(
                    "k1 fill={:02X} marker={:02X} got={:02X} bss={:02X}",
                    inp.fill, inp.marker, got, bank.bss
                ),
                viol,
            )
        }
        2 => {
            // Repeated execs recycle one bank: the fill process dirties
            // .bss and writes marker; each repeated spawn must see marker
            // and a zeroed .bss.
            let mut bank = new_bank(inp.fill, mode);
            if bank.noinit != inp.fill {
                viol.push(format!(
                    "repeat-boot-poison:fill{:02X}:got{:02X}",
                    inp.fill, bank.noinit
                ));
            }
            write_noinit(&mut bank, inp.marker, mode);
            bank.bss = 0xA5;
            let reps = (inp.aux & 3) as usize + 2;
            let mut seen = Vec::new();
            for _ in 0..reps {
                spawn_clears_bss(&mut bank, mode);
                let got = recycled_noinit(&bank, inp.fill, mode);
                if got != inp.marker {
                    viol.push(format!(
                        "repeat-marker:fill{:02X}:want{:02X}:got{:02X}",
                        inp.fill, inp.marker, got
                    ));
                    break;
                }
                if bank.bss != 0 {
                    viol.push(format!("repeat-bss-dirty:0x{:02X}", bank.bss));
                    break;
                }
                seen.push(got);
            }
            (
                format!(
                    "k2 fill={:02X} marker={:02X} reps={} seen={:?}",
                    inp.fill, inp.marker, reps, seen
                ),
                viol,
            )
        }
        3 => {
            // Two concurrent children with 0xAA and 0x55 markers validate
            // their own .noinit/.bss for 128 loops; the parent bank must
            // stay byte-identical.
            let parent = new_bank(inp.fill, mode);
            if parent.noinit != inp.fill {
                viol.push(format!(
                    "iso-boot-poison:fill{:02X}:got{:02X}",
                    inp.fill, parent.noinit
                ));
            }
            let workers = [0xAAu8, 0x55u8];
            let mut checked = 0usize;
            if mode == DmpMut::ShareConcurrentBank {
                // Both workers share one bank: interleaved writes make at
                // least one worker validate the other's marker.
                let shared = Bank { noinit: 0x55, bss: !0x55u8 };
                for marker in workers {
                    if shared.noinit != marker || shared.bss != !marker {
                        viol.push(format!(
                            "isolation-shared-bank:marker{:02X}:noinit{:02X}:bss{:02X}",
                            marker, shared.noinit, shared.bss
                        ));
                    }
                }
            } else {
                for marker in workers {
                    let mut w = new_bank(inp.fill, mode);
                    spawn_clears_bss(&mut w, mode);
                    w.noinit = marker;
                    w.bss = !marker;
                    for _ in 0..DMP_ISO_LOOPS {
                        if w.noinit != marker || w.bss != !marker {
                            viol.push(format!(
                                "isolation-worker-corrupt:marker{:02X}",
                                marker
                            ));
                            break;
                        }
                        checked += 1;
                    }
                }
            }
            let mut parent_noinit = parent.noinit;
            let mut parent_bss = parent.bss;
            if mode == DmpMut::ParentAliasedWithChild {
                // Worker 0 (0xAA) aliases the parent bank and clobbers it.
                parent_noinit = 0xAA;
                parent_bss = !0xAAu8;
            }
            if parent_noinit != inp.fill || parent_bss != 0 {
                viol.push(format!(
                    "isolation-parent-corrupted:fill{:02X}:noinit{:02X}:bss{:02X}",
                    inp.fill, parent_noinit, parent_bss
                ));
            }
            (
                format!(
                    "k3 fill={:02X} workers={:02X},{:02X} loops={} checked={} parent={:02X}/{:02X}",
                    inp.fill, workers[0], workers[1], DMP_ISO_LOOPS,
                    checked, parent_noinit, parent_bss
                ),
                viol,
            )
        }
        _ => {
            // Missing prerequisites must deny (fail), never report PASS.
            let present = (inp.aux & 1) == 1;
            let allowed = if !present && mode == DmpMut::SkipCountsAsPass {
                true
            } else {
                present
            };
            if present && !allowed {
                viol.push("skip-policy-present-denied".into());
            }
            if !present && allowed {
                viol.push("skip-counted-as-pass".into());
            }
            (
                format!(
                    "k4 prereq_present={} allowed={}",
                    present, allowed
                ),
                viol,
            )
        }
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DmpRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_dmp(case: &DmpCase, mode: DmpMut) -> Result<DmpRun, String> {
    if !case.in_support() {
        return Err("dirty_mem_process_contract: case out of support".into());
    }
    let mut failures: Vec<String> = Vec::new();
    let mut lines: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let (line, viols) = model_line(mode, inp);
        for v in viols {
            failures.push(format!("dmp:line{i}:{v}"));
        }
        lines.push(format!("i{i}:{line}"));
    }
    let transcript = format!("mode={}\n{}", mode.tag(), lines.join("\n"));
    Ok(DmpRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_dmp_clean(case: &DmpCase, _m: bool) -> Result<DmpRun, String> {
    run_dmp(case, DmpMut::Clean)
}

fn mk(kind: u8, fill: u8, marker: u8, aux: u8) -> DmpInput {
    DmpInput { kind, fill, marker, aux }
}

pub fn dmp_witness_inputs() -> Vec<DmpInput> {
    vec![
        mk(0, 0x00, 0xAA, 0), // fresh 00 boot poison
        mk(0, 0xAA, 0x55, 1), // fresh AA boot poison
        mk(0, 0x55, 0xAA, 2), // fresh 55 boot poison
        mk(1, 0xAA, 0x55, 0), // recycled AA -> 55 marker
        mk(1, 0x55, 0xAA, 1), // recycled 55 -> AA marker
        mk(2, 0x00, 0x55, 2), // repeated execs 4x
        mk(2, 0xAA, 0x55, 3), // repeated execs 5x
        mk(3, 0x00, 0xAA, 0), // isolation, parent 00
        mk(3, 0xAA, 0xAA, 0), // isolation, parent AA
        mk(3, 0x55, 0x55, 0), // isolation, parent 55
        mk(4, 0xAA, 0x55, 0), // missing prerequisite -> deny
        mk(4, 0xAA, 0x55, 1), // present prerequisite -> allow
    ]
}

pub fn dmp_witness_case() -> DmpCase {
    DmpCase { inputs: dmp_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DmpMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn sig_kind(k: &str) -> String {
    if k == "survived" {
        "survived".into()
    } else if k.starts_with("build-error:") {
        "build-error".into()
    } else {
        k.split(':').nth(2).unwrap_or("fail").to_string()
    }
}

pub fn dmp_audit_line(a: &DmpMutantAudit) -> String {
    format!(
        "dmp: mutation {} killed={} sig={}",
        a.mutant,
        a.killed,
        sig_kind(&a.killed_by)
    )
}

pub fn dmp_mutation_audit() -> Vec<DmpMutantAudit> {
    static A: OnceLock<Vec<DmpMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = dmp_witness_case();
        DMP_MUTATIONS
            .iter()
            .map(|&m| {
                let (killed, by) = match run_dmp(&case, m) {
                    Ok(r) if !r.passed => {
                        (true, r.failure_signature.unwrap_or_else(|| "witness".into()))
                    }
                    Ok(_) => (false, "survived".to_string()),
                    Err(e) => (true, format!("build-error:{e}")),
                };
                DmpMutantAudit {
                    mutant: m.tag().into(),
                    family: m.family().into(),
                    killed,
                    killed_by: by,
                }
            })
            .collect()
    })
    .clone()
}

pub fn write_audit_json(
    audit: &[DmpMutantAudit],
    path: &std::path::Path,
) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeSet;

    #[test]
    fn clean_witness_and_contracts() {
        dirty_mem_contracts().expect("contracts");
        let case = dmp_witness_case();
        assert!(case.in_support());
        let r = run_dmp(&case, DmpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        dirty_mem_contracts().expect("contracts");
        let audit = dmp_mutation_audit();
        assert_eq!(audit.len(), DMP_MUTATIONS.len());
        assert!(audit.len() >= 8);
        for a in &audit {
            eprintln!("{}", dmp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(
                !a.killed_by.starts_with("build-error:"),
                "{}: {}",
                a.mutant,
                a.killed_by
            );
        }
        let families: BTreeSet<&str> =
            audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
