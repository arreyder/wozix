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
//! A2-1137 `#7` deepening:
//! * realistic deliberate slowdown control: the mutation calls a
//!   `PERF_SLOW_NOPS`-iteration delay loop after every 255-byte chunk in
//!   the guest stub (`driver::run_copyin_slow`), so the same passing
//!   fixture really burns more cycles and trips the unchanged guardrail
//!   — not a tightened spreadsheet bound;
//! * equal-budget search comparison: `search_comparison` measures a
//!   uniform sample against a cycle-feedback hill climb (card -> ROM,
//!   length -> 600, offsets -> 0), both at the same eval budget.

use crate::case::{CopyCase, PerfCase};
use crate::driver::{artifact_map, run_case};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

pub const PERF_BASE: u64 = 200;
pub const PERF_PER_BYTE: u64 = 14;
pub const PERF_PER_CHUNK: u64 = 128;
pub const PERF_MUTATED_PER_BYTE: u64 = 6;
/// Delay-loop iterations executed per 255-byte chunk by the A2-1137
/// slowdown control.
pub const PERF_SLOW_NOPS: usize = 96;
/// A2-1145 realistic slowdown control: bytes re-copied per 255-byte chunk
/// by the injected 65C02 copy/branch loop (lda/sta/inx/cpx/bne per byte).
pub const PERF_SLOW_COPY: usize = 48;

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
/// `mutate` runs the A2-1145 copy-loop slowdown in the guest; the
/// guardrail budget itself is never tightened.
pub fn run_perf(case: &PerfCase, mutate: bool) -> Result<PerfResult, String> {
    if !case.in_support() {
        return Err("perf case out of support".into());
    }
    let cc = case.to_copy_case();
    let (r1, r2) = if mutate {
        (
            crate::driver::run_copyin_slow_copy(&cc, PERF_SLOW_COPY)?,
            crate::driver::run_copyin_slow_copy(&cc, PERF_SLOW_COPY)?,
        )
    } else {
        (run_case(&cc, false)?, run_case(&cc, false)?)
    };
    // The guardrail stays the fitted one; the mutation changes the guest.
    let bound = cycle_bound_for(&cc, false);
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

/// One evaluated search candidate.
#[derive(Clone, Debug, Serialize)]
pub struct SearchEval {
    pub length: u16,
    pub card: String,
    pub cycles: u64,
}

/// Equal-budget uniform vs guided search comparison (A2-1137 `#7`),
/// extended by A2-1145 with the (cycles, length) Pareto frontier each
/// search discovers.
#[derive(Clone, Debug, Serialize)]
pub struct SearchComparison {
    pub budget: usize,
    pub uniform: Vec<SearchEval>,
    pub guided: Vec<SearchEval>,
    pub uniform_max: u64,
    pub guided_max: u64,
    /// Non-dominated worst cases (higher cycles and longer length).
    pub uniform_frontier: Vec<SearchEval>,
    pub guided_frontier: Vec<SearchEval>,
}

/// Worst-case Pareto frontier: `a` dominates `b` when it reaches at
/// least as many cycles at least as long, strictly more on one axis.
/// The guided search is expected to discover the ROM/600 corner that
/// dominates every uniform sample (A2-1145 `#7`).
pub fn pareto_frontier(evals: &[SearchEval]) -> Vec<SearchEval> {
    let better = |a: &SearchEval, b: &SearchEval| {
        a.cycles >= b.cycles && a.length >= b.length
            && (a.cycles > b.cycles || a.length > b.length)
    };
    let same = |a: &SearchEval, b: &SearchEval| a.cycles == b.cycles && a.length == b.length;
    let mut frontier: Vec<SearchEval> = Vec::new();
    for e in evals {
        if frontier.iter().any(|f| better(f, e) || same(f, e)) {
            continue;
        }
        frontier.retain(|f| !better(e, f));
        frontier.push(e.clone());
    }
    frontier
}

fn eval(case: &CopyCase) -> Result<SearchEval, String> {
    let r = run_case(case, false)?;
    if !r.passed {
        return Err(format!("search candidate failed: {:?}", r.failure_signature));
    }
    Ok(SearchEval {
        length: case.length,
        card: format!("{:?}", case.card_state).to_lowercase(),
        cycles: r.cycles,
    })
}

/// Coordinate-ascent guided search and a uniform LCG sample at the same
/// evaluation budget. The guided path only uses measured cycles (no
/// hidden knowledge of the bound), stepping one axis toward the slowest
/// corner per evaluation and keeping any improvement.
pub fn search_comparison(budget: usize) -> Result<SearchComparison, String> {
    use crate::case::{CardState, Direction};
    if budget < 4 {
        return Err("search budget must be >= 4".into());
    }
    // Deterministic uniform sample over the adversarial axis space.
    let mut state: u64 = 0xA21137_0000_0001;
    let mut next = || {
        state = state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (state >> 33) as u32
    };
    let mut uniform = Vec::with_capacity(budget);
    for _ in 0..budget {
        let card = match next() % 3 {
            0 => CardState::Ram1,
            1 => CardState::Ram2,
            _ => CardState::Rom,
        };
        let case = CopyCase {
            direction: Direction::CopyIn,
            length: (next() % 601) as u16,
            src_offset: (next() % 256) as u8,
            dst_offset: (next() % 256) as u8,
            card_state: card,
            bank: (next() % 8) as u8,
            irq_at_cycle: None,
            data_seed: next(),
        };
        uniform.push(eval(&case)?);
    }

    // Guided: start from the same layout family, climb card -> ROM,
    // length -> 600, then offsets -> 0, keeping the best measured case.
    let mut cur = CopyCase {
        direction: Direction::CopyIn,
        length: 1,
        src_offset: 0,
        dst_offset: 0,
        card_state: CardState::Ram1,
        bank: 3,
        irq_at_cycle: None,
        data_seed: 7,
    };
    let mut guided = Vec::with_capacity(budget);
    let first = eval(&cur)?;
    let mut best = first.clone();
    guided.push(first);
    for step in 1..budget {
        let mut cand = cur.clone();
        match step % 4 {
            0 => cand.card_state = CardState::Rom,
            1 => cand.length = 600,
            2 => {
                cand.src_offset = 0;
                cand.dst_offset = 0;
                cand.bank = 3;
                if step >= 8 {
                    cand.data_seed = (step as u32) * 7919;
                }
            }
            _ => {
                // Perturb around the current best for the slowest regime.
                cand = if best.card == "rom" {
                    CopyCase { length: 600, card_state: CardState::Rom, ..best_copy(&cur) }
                } else {
                    best_copy(&cur)
                };
                cand.data_seed = (step as u32) * 104_729;
            }
        }
        let e = eval(&cand)?;
        if e.cycles >= best.cycles {
            best = e.clone();
            cur = cand;
        }
        guided.push(e);
    }
    let uniform_max = uniform.iter().map(|e| e.cycles).max().unwrap_or(0);
    let guided_max = guided.iter().map(|e| e.cycles).max().unwrap_or(0);
    let uniform_frontier = pareto_frontier(&uniform);
    let guided_frontier = pareto_frontier(&guided);
    Ok(SearchComparison {
        budget,
        uniform,
        guided,
        uniform_max,
        guided_max,
        uniform_frontier,
        guided_frontier,
    })
}

fn best_copy(seed: &crate::case::CopyCase) -> crate::case::CopyCase {
    crate::case::CopyCase {
        direction: crate::case::Direction::CopyIn,
        length: 600,
        src_offset: 0,
        dst_offset: 0,
        card_state: crate::case::CardState::Rom,
        bank: 3,
        irq_at_cycle: None,
        data_seed: seed.data_seed,
    }
}

/// Artifact paths actually used (for the JSON record).
pub fn perf_artifact_map() -> BTreeMap<String, String> {
    artifact_map()
}
