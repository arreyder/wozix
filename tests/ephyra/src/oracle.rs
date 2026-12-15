//! Property glue and the JSON oracle record (plan §3.3–§3.5).
//!
//! Each oracle check gets its own `assert!` line under its own
//! `ephyra::signature(...)`, so shrinking never drifts between distinct
//! bugs. The record emitted per concrete run carries seed/iteration/replay
//! from Ephyra plus the case, verdict, signature, cycles, and named checks.

use crate::case::{BASE_SHA, CopyCase, Direction, EPHYRA_REV};
use crate::driver::{CaseResult, artifact_map};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

fn require(cond: bool, signature: &str, msg: &str) {
    if !cond {
        ephyra::signature(signature.to_string());
        assert!(cond, "{msg}");
    }
}

/// Run one case through the driver and assert every oracle check in a
/// fixed order (err_cell before cells_preserved, so the mutation control
/// reports `copyin:err_cell` even though the mutated store also disturbs
/// the length cell).
pub fn assert_case(case: &CopyCase, mutate: bool) {
    let r = crate::driver::run_case(case, mutate).expect("a2emu65 driver run");
    let d = match case.direction {
        Direction::CopyIn => "copyin",
        Direction::CopyOut => "copyout",
    };
    require(r.checks.bytes_arrived, &format!("{d}:bytes_arrived"), "bytes differ");
    require(r.checks.guard_before, &format!("{d}:guard_before"), "guard before target moved");
    require(r.checks.guard_after, &format!("{d}:guard_after"), "guard after target moved");
    require(r.checks.err_cell == 0, &format!("{d}:err_cell"), "K_CPY_ERR nonzero on a successful copy");
    require(r.checks.softswitches_main, &format!("{d}:softswitches_main"), "RAMRD/RAMWRT/ALTZP not main");
    require(r.checks.lc_preserved, &format!("{d}:lc_preserved"), "LC state not preserved");
    require(r.checks.sp_preserved, &format!("{d}:sp_preserved"), "SP changed across the call");
    require(r.checks.cells_preserved, &format!("{d}:cells_preserved"), "K_CPY cells changed");
    require(r.checks.irq_marker_ok, &format!("{d}:irq_marker_ok"), "an IRQ ran with I set");
    require(
        r.status_line.starts_with("HALT="),
        &format!("{d}:driver_halt"),
        "a2emu65 did not halt at the halt pc",
    );
}

/// Stable JSON oracle record (plan §3.3). Additive fields only in later
/// phases; `mutated` records whether the deliberate-mutation control was
/// active for this concrete run.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct OracleRecord {
    pub property: String,
    pub seed: u64,
    pub iteration: u64,
    pub replay: String,
    pub base: String,
    pub ephyra_rev: String,
    pub case: CopyCase,
    pub mutated: bool,
    pub verdict: String,
    pub failure_signature: Option<String>,
    pub cycles: u64,
    pub checks: crate::driver::Checks,
    pub status_line: String,
    pub artifacts: BTreeMap<String, String>,
}

impl OracleRecord {
    pub fn concrete(property: &str, case: &CopyCase, mutated: bool, result: &CaseResult) -> OracleRecord {
        OracleRecord {
            property: property.to_string(),
            seed: 0,
            iteration: 0,
            replay: "concrete:0".to_string(),
            base: BASE_SHA.to_string(),
            ephyra_rev: EPHYRA_REV.to_string(),
            case: case.clone(),
            mutated,
            verdict: if result.passed { "pass".into() } else { "fail".into() },
            failure_signature: result.failure_signature.clone(),
            cycles: result.cycles,
            checks: result.checks.clone(),
            status_line: result.status_line.clone(),
            artifacts: artifact_map(),
        }
    }

    pub fn to_json(&self) -> String {
        serde_json::to_string(self).expect("oracle record serializes")
    }
}
