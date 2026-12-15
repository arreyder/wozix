//! Adversarial guest-cycle Pareto guardrails (A2-1098, ROCK-P2e `#7`):
//! exact `a2emu65` cycle counts for COPYIN bulk transfers under
//! adversarial lengths/offsets/card/bank choices, asserted against an
//! explicit upper-bound guardrail fitted from a measured sweep:
//!
//! ```text
//! cycles <= BASE + PER_BYTE*len + PER_CHUNK*ceil(len/255)
//! ```
//!
//! Measured frontier (python `test-copyin.py` run(), src/dst 0):
//! ram1/ram2: len 0→93, 1→130, 25→500, 100→1422, 255→3347, 256→3452,
//! 600→8303 (≈12.6 cyc/B + ~90–128 cycle per-255 chunk step, LC long
//! loop; template short loop below 32 bytes, where len 31 (593 cy) is
//! dominated by len 32 (589 cy) at the switchover).
//! rom: 600→11391 (≈19 cyc/B — always the template short loop).
//! Bounds carry ~8% margin over the worst measured ratio per regime.
//!
//! Mutation control (brief-sanctioned): the per-byte budget is
//! tightened by 8 cycles/byte in the fixture only — a deliberate
//! regression budget that the unmutated guest must violate.

use crate::case::PerfCase;
use crate::driver::{artifact_map, run_case};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

pub const PERF_BASE: u64 = 200;
pub const PERF_PER_BYTE: u64 = 14;
pub const PERF_PER_CHUNK: u64 = 128;
pub const PERF_MUTATED_PER_BYTE: u64 = 6;

pub fn chunks(len: u16) -> u64 {
    (len as u64).div_ceil(255)
}

/// Card-regime guardrail: RAM cards take the LC long loop
/// (14/B + chunk steps); ROM stays in the page-1 template short loop
/// (~19/B, no chunk steps). Mutation tightens either regime by 8/B.
pub fn cycle_bound_for(case: &crate::case::CopyCase, mutate: bool) -> u64 {
    use crate::case::CardState;
    let len = case.length as u64;
    match case.card_state {
        CardState::Rom => {
            let per_byte = if mutate { 12 } else { 20 };
            PERF_BASE + per_byte * len
        }
        _ => {
            let per_byte = if mutate { PERF_MUTATED_PER_BYTE } else { PERF_PER_BYTE };
            PERF_BASE + per_byte * len + PERF_PER_CHUNK * chunks(case.length)
        }
    }
}

pub fn cycle_bound(len: u16, mutate: bool) -> u64 {
    // Ram-regime bound (back-compat for tests calling with a length).
    let per_byte = if mutate { PERF_MUTATED_PER_BYTE } else { PERF_PER_BYTE };
    PERF_BASE + per_byte * len as u64 + PERF_PER_CHUNK * chunks(len)
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct PerfChecks {
    pub copy_ok: bool,
    pub bound_ok: bool,
    pub deterministic_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct PerfResult {
    pub cycles: u64,
    pub bound: u64,
    pub checks: PerfChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub len: u16,
}

/// Run one perf case twice (determinism replay) under the driver.
/// `mutate` tightens only the guardrail budget, never the guest.
pub fn run_perf(case: &PerfCase, mutate: bool) -> Result<PerfResult, String> {
    if !case.in_support() {
        return Err("perf case out of support".into());
    }
    let cc = case.to_copy_case();
    let r1 = run_case(&cc, false)?;
    let r2 = run_case(&cc, false)?;
    let bound = cycle_bound_for(&cc, mutate);
    let checks = PerfChecks {
        copy_ok: r1.passed && r2.passed,
        bound_ok: r1.cycles <= bound,
        deterministic_ok: r1.cycles == r2.cycles,
    };
    let sig = if !checks.copy_ok {
        r1.failure_signature
            .clone()
            .map(|s| s.replace("copyin:", "perf:copy_"))
            .or_else(|| Some("perf:copy_failed".to_string()))
    } else if !checks.deterministic_ok {
        Some("perf:nondeterministic".to_string())
    } else if !checks.bound_ok {
        Some("perf:cycle_bound".to_string())
    } else {
        None
    };
    let passed = sig.is_none();
    Ok(PerfResult {
        cycles: r1.cycles,
        bound,
        checks,
        passed,
        failure_signature: sig,
        len: cc.length,
    })
}

/// Artifact paths actually used (for the JSON record).
pub fn perf_artifact_map() -> BTreeMap<String, String> {
    artifact_map()
}
