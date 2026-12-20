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
//! A2-2343: the RAM frontier lengths above plus len=600 (RAM and ROM)
//! carry three-value contracts in `scripts/perf-contracts.json`
//! (objective < measured baseline < ceiling, ceiling <= fitted bound).
//! ROM lengths other than 600 have no measured anchor and stay on the
//! fitted guardrail alone (see `perf_contract_for_case`).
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

pub const PERF_CONTRACTS_SCHEMA: &str = "a2-perf-contracts-v1";
/// A2-2179: shared three-value perf contracts (objective, qualified
/// baseline, bounded-tolerance enforced ceiling).  The file is included at
/// compile time so the ROCK guardrails, the Python dogfood scorer and the
/// ratchet helper all read one source of truth.
pub const PERF_CONTRACTS_JSON: &str =
    include_str!("../../../scripts/perf-contracts.json");

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct PerfContract {
    pub name: String,
    pub kind: String,
    pub unit: String,
    pub objective: f64,
    pub baseline: f64,
    pub tolerance_pct: f64,
    pub ceiling: f64,
    pub qualified: bool,
    pub qualified_by: String,
    pub source: String,
    #[serde(default)]
    pub xfail_issue: Option<String>,
    #[serde(default)]
    pub recorded_real_s: Option<f64>,
    #[serde(default)]
    pub recorded_emu_s: Option<f64>,
    /// A2-2343: optional baseline provenance (`YYYY-MM-DDTHH:MM:SSZ`).
    #[serde(default)]
    pub recorded_utc: Option<String>,
    /// A2-2343: optional qualification commit (40 lower-hex chars).
    #[serde(default)]
    pub recorded_sha: Option<String>,
}

#[derive(Clone, Debug, Deserialize)]
struct PerfContractFile {
    schema: String,
    max_tolerance_pct: f64,
    #[serde(default)]
    max_baseline_age_days: Option<f64>,
    contracts: Vec<PerfContract>,
}

/// Default stale-baseline bound when the document omits it (mirrors Python).
pub const DEFAULT_MAX_BASELINE_AGE_DAYS: f64 = 180.0;

fn valid_recorded_utc(s: &str) -> bool {
    parse_utc_days(s).is_some()
}

fn valid_recorded_sha(s: &str) -> bool {
    s.len() == 40 && s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

/// Days since civil epoch for a strict `YYYY-MM-DDTHH:MM:SSZ` timestamp
/// (Howard Hinnant's days_from_civil); None when malformed/out of range.
pub fn parse_utc_days(s: &str) -> Option<i64> {
    let b = s.as_bytes();
    if b.len() != 20 || b[4] != b'-' || b[7] != b'-' || b[10] != b'T'
        || b[13] != b':' || b[16] != b':' || b[19] != b'Z'
        || !s.is_ascii() {
        return None;
    }
    // A2-2468: require plain ASCII digits in every numeric field (mirror
    // Python's strict regex/strptime: no +/- signs, whitespace, Unicode
    // digits, year 0, or leap-second 60).
    let num = |lo: usize, hi: usize| -> Option<i64> {
        let part = &s[lo..hi];
        if part.bytes().all(|b| b.is_ascii_digit()) {
            part.parse::<i64>().ok()
        } else {
            None
        }
    };
    let (y, mo, d) = (num(0, 4)?, num(5, 7)?, num(8, 10)?);
    let (hh, mm, ss) = (num(11, 13)?, num(14, 16)?, num(17, 19)?);
    if y == 0 || !(1..=12).contains(&mo) || !(1..=31).contains(&d)
        || hh > 23 || mm > 59 || ss > 59 {
        return None;
    }
    // Reject impossible month days (Feb 30 etc.) via round-trip bound:
    // days_from_civil is monotonic, so check d within rolled month length.
    let leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    let mdays = [31, if leap { 29 } else { 28 }, 31, 30, 31, 30,
                 31, 31, 30, 31, 30, 31][(mo - 1) as usize];
    if d > mdays {
        return None;
    }
    let yy = if mo <= 2 { y - 1 } else { y };
    let era = if yy >= 0 { yy } else { yy - 399 } / 400;
    let yoe = yy - era * 400;
    let mp = (mo + 9) % 12;
    let doy = (153 * mp + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    Some(era * 146097 + doe - 719468)
}

/// A2-2343: flag stale/missing baseline provenance (mirrors Python
/// `baseline_freshness_warnings`).  `now_utc` is injected for tests;
/// `head_sha` enables sha-drift checks when supplied.
pub fn baseline_freshness_warnings(
    contracts: &[PerfContract],
    max_age_days: f64,
    now_utc: &str,
    head_sha: Option<&str>,
) -> Vec<String> {
    let mut warnings = Vec::new();
    let now_days = match parse_utc_days(now_utc) {
        Some(d) => d,
        None => {
            warnings.push(format!("now_utc {now_utc} is not YYYY-MM-DDTHH:MM:SSZ"));
            return warnings;
        }
    };
    if !(max_age_days > 0.0) || max_age_days > 3650.0 {
        warnings.push(format!("max_baseline_age_days {max_age_days} outside (0, 3650]"));
    }
    for c in contracts {
        match (&c.recorded_utc, &c.recorded_sha) {
            (None, None) => warnings.push(format!(
                "{}: no recorded_utc/recorded_sha baseline provenance (freshness unknown)",
                c.name)),
            (Some(utc), sha) => {
                match parse_utc_days(utc) {
                    Some(days) => {
                        let age = (now_days - days) as f64;
                        if age < 0.0 {
                            warnings.push(format!("{}: recorded_utc {utc} is in the future", c.name));
                        } else if age > max_age_days {
                            warnings.push(format!(
                                "{}: baseline recorded_utc {utc} is stale ({age:.0} days > max {max_age_days:.0} days)",
                                c.name));
                        }
                    }
                    None => warnings.push(format!(
                        "{}: recorded_utc {utc} is not YYYY-MM-DDTHH:MM:SSZ", c.name)),
                }
                match sha {
                    Some(s) if valid_recorded_sha(s) => {
                        if let Some(head) = head_sha {
                            if s != head {
                                warnings.push(format!(
                                    "{}: recorded_sha {s} != head sha {head} (baseline predates current head)",
                                    c.name));
                            }
                        }
                    }
                    Some(s) => warnings.push(format!(
                        "{}: recorded_sha {s} is not a 40-hex commit sha", c.name)),
                    None => warnings.push(format!(
                        "{}: recorded_utc present but recorded_sha missing (sha drift unknown)",
                        c.name)),
                }
            }
            (None, Some(_)) => warnings.push(format!(
                "{}: recorded_sha present but recorded_utc missing (age unknown)", c.name)),
        }
    }
    warnings
}

/// Stamp fresh qualification provenance onto a (ratcheted) contract.
pub fn stamp_contract_provenance(
    contract: &PerfContract,
    recorded_utc: &str,
    recorded_sha: &str,
) -> Result<PerfContract, String> {
    if !valid_recorded_utc(recorded_utc) {
        return Err(format!("recorded_utc {recorded_utc} is not YYYY-MM-DDTHH:MM:SSZ"));
    }
    if !valid_recorded_sha(recorded_sha) {
        return Err(format!("recorded_sha {recorded_sha} is not a 40-hex commit sha"));
    }
    let mut updated = contract.clone();
    updated.recorded_utc = Some(recorded_utc.to_string());
    updated.recorded_sha = Some(recorded_sha.to_string());
    Ok(updated)
}

/// Enforced ceiling = baseline + bounded tolerance (seconds ceil to 0.01,
/// cycles ceil to the next whole cycle).  Mirrors the Python helper.
pub fn contract_ceiling(unit: &str, baseline: f64, tolerance_pct: f64) -> Result<f64, String> {
    if !baseline.is_finite() || baseline <= 0.0 {
        return Err("baseline must be finite and > 0".into());
    }
    if !tolerance_pct.is_finite() || tolerance_pct <= 0.0 || tolerance_pct > 25.0 {
        return Err("tolerance_pct must be in (0, 25]".into());
    }
    let raw = baseline * (1.0 + tolerance_pct / 100.0);
    match unit {
        // Subtract a tiny epsilon before ceil so exact decimal products
        // such as 3.1 * 1.1 do not round up due to binary float noise.
        // A2-2195: skip the epsilon for sub-epsilon values so tiny valid
        // contracts still round up like Python Decimal (never to 0).
        "cycles" => {
            let adjusted = if raw > 1e-6 { raw - 1e-9 } else { raw };
            Ok(adjusted.ceil())
        }
        "s" => {
            let scaled = raw * 100.0;
            let adjusted = if scaled > 1e-5 { scaled - 1e-7 } else { scaled };
            Ok(adjusted.ceil() / 100.0)
        }
        other => Err(format!("unknown perf contract unit: {other}")),
    }
}

/// Parse and validate the shared contract table (A2-2195: also accepts a
/// supplied JSON document so host tests can exercise malformed-document
/// gaps without rebuilding the crate's embedded table).
pub fn parse_perf_contracts(json: &str) -> Result<Vec<PerfContract>, String> {
    let file: PerfContractFile = serde_json::from_str(json)
        .map_err(|e| format!("perf contracts JSON: {e}"))?;
    if file.schema != PERF_CONTRACTS_SCHEMA {
        return Err(format!("perf contract schema {} != {}", file.schema, PERF_CONTRACTS_SCHEMA));
    }
    if !file.max_tolerance_pct.is_finite()
        || file.max_tolerance_pct <= 0.0
        || file.max_tolerance_pct > 25.0
    {
        return Err(format!("perf max_tolerance_pct {} outside (0, 25]", file.max_tolerance_pct));
    }
    if let Some(age) = file.max_baseline_age_days {
        if !age.is_finite() || age <= 0.0 || age > 3650.0 {
            return Err(format!(
                "perf max_baseline_age_days {age} outside (0, 3650]"));
        }
    }
    if file.contracts.is_empty() {
        return Err("perf contract table is empty".into());
    }
    let mut names = std::collections::BTreeSet::new();
    for c in &file.contracts {
        if c.name.trim().is_empty() || c.kind.trim().is_empty()
            || c.qualified_by.trim().is_empty() || c.source.trim().is_empty()
        {
            return Err(format!("perf contract {} missing provenance/name", c.name));
        }
        if !names.insert(c.name.clone()) {
            return Err(format!("duplicate perf contract: {}", c.name));
        }
        // A2-2195 audit: mirror the Python kind/unit/name-prefix contract so
        // a dogfood latency row cannot masquerade as a ROCK cycle guardrail.
        let (want_unit, prefix) = match c.kind.as_str() {
            "dogfood-latency" => ("s", "dogfood:"),
            "rock-perf-guardrail" => ("cycles", "rock:"),
            other => return Err(format!("perf contract {} unknown kind {other}", c.name)),
        };
        if !c.name.starts_with(prefix) {
            return Err(format!("perf contract {} name must start with {prefix} for kind {}",
                               c.name, c.kind));
        }
        if c.unit != want_unit {
            return Err(format!("perf contract {} unit {} does not match kind {} (want {})",
                               c.name, c.unit, c.kind, want_unit));
        }
        if !c.qualified {
            return Err(format!("perf contract {} is not qualified", c.name));
        }
        if !(c.objective.is_finite() && c.baseline.is_finite() && c.ceiling.is_finite())
            || !(c.objective > 0.0 && c.objective < c.baseline && c.baseline < c.ceiling)
        {
            return Err(format!("perf contract {} must have 0 < objective < baseline < ceiling", c.name));
        }
        if !(c.tolerance_pct > 0.0 && c.tolerance_pct <= file.max_tolerance_pct) {
            return Err(format!("perf contract {} tolerance {} exceeds bound", c.name, c.tolerance_pct));
        }
        let want = contract_ceiling(&c.unit, c.baseline, c.tolerance_pct)?;
        if (want - c.ceiling).abs() > 1e-9 {
            return Err(format!("perf contract {} ceiling {} != baseline+tolerance {}",
                               c.name, c.ceiling, want));
        }
        // A2-2494: mirror the Python validator's du pin. The A2-1949
        // qualified baseline (110.5 s) is the origin of every legitimate
        // downward ratchet, so a raised baseline -- or a ceiling reaching
        // the stale 130 s gate -- is a manual upward edit, not a ratchet.
        if c.name == "dogfood:du /bin" && (c.baseline > 110.5 || c.ceiling >= 130.0) {
            return Err(format!(
                "perf contract {} baseline {} / ceiling {} re-derives the stale 130 s du gate (max qualified baseline 110.5)",
                c.name, c.baseline, c.ceiling));
        }
        if let Some(issue) = &c.xfail_issue {
            if issue.trim().is_empty() {
                return Err(format!(
                    "perf contract {} xfail_issue must be a non-empty string",
                    c.name));
            }
        }
        if c.xfail_issue.is_some() {
            if c.kind != "dogfood-latency" {
                return Err(format!(
                    "perf contract {} xfail_issue is only supported for dogfood-latency",
                    c.name));
            }
            match (c.recorded_real_s, c.recorded_emu_s) {
                (Some(real), Some(emu))
                    if real.is_finite() && real > 0.0
                        && emu.is_finite() && emu > 0.0 => {
                    // A2-2254/A2-2431: recorded EMU evidence must equal
                    // the live qualified baseline it justifies (mirrors the
                    // Python windows/XFAIL binding in os-dogfood-score.py).
                    if (emu - c.baseline).abs() > 1e-9 {
                        return Err(format!(
                            "perf contract {} xfail recorded_emu_s {} must equal qualified baseline {}",
                            c.name, emu, c.baseline));
                    }
                }
                _ => return Err(format!(
                    "perf contract {} xfail recorded baselines must be finite and > 0",
                    c.name)),
            }
        } else if c.recorded_real_s.is_some() || c.recorded_emu_s.is_some() {
            return Err(format!("perf contract {} recorded baseline requires xfail_issue", c.name));
        }
        // A2-2343/A2-2431: optional provenance is a complete pair when
        // present (mirrors Python validate_contract_doc).
        if c.recorded_utc.is_some() != c.recorded_sha.is_some() {
            return Err(format!(
                "perf contract {} recorded_utc and recorded_sha must be present together",
                c.name));
        }
        // A2-2343: optional provenance must be well-formed when present.
        if let Some(utc) = &c.recorded_utc {
            if !valid_recorded_utc(utc) {
                return Err(format!(
                    "perf contract {} recorded_utc {utc} is not YYYY-MM-DDTHH:MM:SSZ",
                    c.name));
            }
        }
        if let Some(sha) = &c.recorded_sha {
            if !valid_recorded_sha(sha) {
                return Err(format!(
                    "perf contract {} recorded_sha {sha} is not a 40-hex commit sha",
                    c.name));
            }
        }
    }
    Ok(file.contracts)
}

/// Parse and validate the embedded shared contract table.  A malformed
/// file, an unbounded tolerance, an inconsistent ceiling or an unqualified
/// baseline is an error rather than a silently skipped perf gate.
pub fn perf_contracts() -> Result<Vec<PerfContract>, String> {
    parse_perf_contracts(PERF_CONTRACTS_JSON)
}

/// Document freshness bound (A2-2343), defaulting like the Python scorer.
pub fn perf_max_baseline_age_days() -> Result<f64, String> {
    let file: PerfContractFile = serde_json::from_str(PERF_CONTRACTS_JSON)
        .map_err(|e| format!("perf contracts JSON: {e}"))?;
    Ok(file.max_baseline_age_days.unwrap_or(DEFAULT_MAX_BASELINE_AGE_DAYS))
}

pub fn find_perf_contract(name: &str) -> Result<PerfContract, String> {
    perf_contracts()?
        .into_iter()
        .find(|c| c.name == name)
        .ok_or_else(|| format!("unknown perf contract: {name}"))
}

/// A2-2179: downward-only ratchet helper for ROCK perf contracts.
/// Returns Ok(None) when apply=false (proposal only); requires qualified=true
/// and measured strictly below baseline, and refuses any ceiling that would
/// not move down.  Objective is never changed.  A2-2431: an applied result
/// clears stale recorded_utc/recorded_sha; use `ratchet_perf_contract_stamped`
/// (or `stamp_contract_provenance`) to attach a fresh pair.
pub fn ratchet_perf_contract(
    contract: &PerfContract,
    measured: f64,
    qualified: bool,
    apply: bool,
) -> Result<Option<PerfContract>, String> {
    if !qualified {
        return Err("ratchet refused: explicit qualified=true is required".into());
    }
    if !measured.is_finite() || measured <= 0.0 {
        return Err("ratchet refused: measured must be finite and > 0".into());
    }
    if contract.unit == "cycles" && measured.fract() != 0.0 {
        return Err("ratchet refused: cycle measurement must be integral".into());
    }
    if contract.unit == "s" {
        // A2-2468: mirror Python's <=2 decimal seconds precision check.
        let scaled = measured * 100.0;
        if !scaled.is_finite() || (scaled - scaled.round()).abs() > 1e-6 {
            return Err(
                "ratchet refused: seconds measurement must have <= 2 decimals"
                    .into(),
            );
        }
    }
    if measured >= contract.baseline {
        return Err(format!(
            "ratchet refused: measured {measured} not strictly below baseline {}; ceilings never move up",
            contract.baseline
        ));
    }
    if measured <= contract.objective {
        return Err(format!(
            "ratchet refused: measured {measured} is at/below aspirational objective {}; \
             lower the objective explicitly before ratcheting the baseline",
            contract.objective
        ));
    }
    let new_ceiling = contract_ceiling(&contract.unit, measured, contract.tolerance_pct)?;
    if new_ceiling >= contract.ceiling {
        return Err(format!(
            "ratchet refused: recomputed ceiling {new_ceiling} does not move down from {}",
            contract.ceiling
        ));
    }
    let mut updated = contract.clone();
    updated.baseline = measured;
    updated.ceiling = new_ceiling;
    // A2-2254: an XFAIL ratchet moves recorded EMU evidence with the
    // baseline (mirrors ratchet_contract in the Python scorer).
    if updated.xfail_issue.is_some() {
        updated.recorded_emu_s = Some(measured);
    }
    if !(updated.objective < updated.baseline && updated.baseline < updated.ceiling) {
        return Err("ratchet refused: three-value ordering would break".into());
    }
    if !apply {
        return Ok(None);
    }
    // A2-2431: never carry old qualification provenance across an applied
    // ratchet.  The stamped helper below attaches a fresh pair.
    updated.recorded_utc = None;
    updated.recorded_sha = None;
    Ok(Some(updated))
}

/// A2-2431: qualified downward ratchet with a fresh provenance pair.
/// Invalid recorded_utc/recorded_sha fail before any ratchet is returned;
/// proposal mode validates the pair and returns Ok(None).
pub fn ratchet_perf_contract_stamped(
    contract: &PerfContract,
    measured: f64,
    qualified: bool,
    apply: bool,
    recorded_utc: &str,
    recorded_sha: &str,
) -> Result<Option<PerfContract>, String> {
    if !valid_recorded_utc(recorded_utc) {
        return Err(format!(
            "recorded_utc {recorded_utc} is not YYYY-MM-DDTHH:MM:SSZ"));
    }
    if !valid_recorded_sha(recorded_sha) {
        return Err(format!(
            "recorded_sha {recorded_sha} is not a 40-hex commit sha"));
    }
    match ratchet_perf_contract(contract, measured, qualified, apply)? {
        None => Ok(None),
        Some(updated) => {
            stamp_contract_provenance(&updated, recorded_utc, recorded_sha).map(Some)
        }
    }
}

/// Adversarial-case contract lookup (A2-2343: extended beyond len=600).
///
/// RAM cases at the measured frontier lengths 0/1/25/100/255/256/600 map
/// to their three-value contracts (objective, qualified measured
/// baseline, enforced ceiling); run_perf asserts the contract ceiling
/// never exceeds (loosens) the fitted guardrail, so a stale code bound
/// cannot silently disagree with a ratcheted contract.  ROM cases map
/// only at len=600 (the sole measured ROM anchor); ROM at other lengths
/// has no measured baseline to qualify, so it remains governed solely
/// by the explicitly non-ratcheted fitted guardrail (`cycle_bound_for`)
/// until a measured anchor exists — never by a fabricated baseline.
pub fn perf_contract_for_case(case: &crate::case::CopyCase) -> Result<Option<PerfContract>, String> {
    use crate::case::CardState;
    let name = match case.card_state {
        CardState::Rom => match case.length {
            600 => "rock:perf-copyin-rom-600",
            _ => return Ok(None),
        },
        _ => match case.length {
            0 => "rock:perf-copyin-ram-0",
            1 => "rock:perf-copyin-ram-1",
            25 => "rock:perf-copyin-ram-25",
            100 => "rock:perf-copyin-ram-100",
            255 => "rock:perf-copyin-ram-255",
            256 => "rock:perf-copyin-ram-256",
            600 => "rock:perf-copyin-ram-600",
            _ => return Ok(None),
        },
    };
    Ok(Some(find_perf_contract(name)?))
}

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
    // A2-2179: the anchor contract's enforced ceiling may ratchet below the
    // fitted formula after a qualified improvement, so use it as the bound;
    // it may never exceed (loosen) the fitted guardrail.
    let fitted = cycle_bound_for(&cc, false);
    let bound = match perf_contract_for_case(&cc)? {
        Some(contract) => {
            let ceiling = contract.ceiling as u64;
            if ceiling > fitted {
                return Err(format!(
                    "perf contract {} ceiling {} exceeds guardrail bound {}",
                    contract.name, contract.ceiling, fitted
                ));
            }
            ceiling
        }
        None => fitted,
    };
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
