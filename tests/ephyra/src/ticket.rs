//! NUC-CI failure tickets (A2-1110; watcher-compatible per A2-1116):
//! compact, atomically-written JSON files for `coordination/ci-failures/`
//! `inotify` pickup.
//!
//! The ticket carries the **A2-1111 `ci-failure-ticket` schema v1** fields
//! that `scripts/ci-failure-watcher.py` requires and validates
//! (`schema_version` 1, `sha`, `branch`, `pipeline_id`, `failing_step`,
//! `timestamp_utc`, `counterexample_summary`, `log_tail`), plus the
//! richer `a2-ci-failure-v1` extras (`schema`, `utc`, `repo_sha`,
//! `failing_slice`, `seed`, `shrunk_case`, `replay_identical`,
//! `log_lines`) that the watcher ignores. Any ticket this module writes
//! must pass `validate_ticket()` without quarantine.
//!
//! `a2-ephyra campaign --failure-ticket <file>` (or
//! `--failure-ticket-dir <dir>`) writes one ticket per failing slice and
//! **zero** files when every slice passes. The writer uses a unique temp
//! file in the destination directory plus `rename`, so a watcher never
//! sees a partial JSON document.
//!
//! `--force-failure <slice>` is the deliberate negative-control mode: the
//! campaign re-runs that slice under its mutation control, marks it failed
//! and emits a ticket, so the CI contract itself can be exercised without
//! a real regression.

use crate::campaign::CampaignManifest;
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

pub const TICKET_SCHEMA: &str = "a2-ci-failure-v1";

/// What the campaign captured for a failing slice: the exact shrunk
/// counterexample (typed JSON + Ephyra's debug rendering) and whether two
/// fresh replays of it agree.
#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct FailureRecord {
    /// First failing oracle signature (`b1c:pstat_model`, ...).
    pub signature: Option<String>,
    /// Seed whose run produced the original failure.
    pub seed: u64,
    /// The typed counterexample as JSON.
    pub shrunk_case: Value,
    /// Ephyra's `Debug` rendering of the shrunk counterexample.
    pub shrunk_debug: String,
    /// Two fresh replays produced identical verdicts and signatures.
    pub replay_identical: bool,
}

/// The machine contract consumed by the coordination failure watcher.
///
/// Field order/documentation mirrors `ci-failure-ticket.py`
/// (`SCHEMA_VERSION = 1`, `REQUIRED_FIELDS`); the a2-ephyra extras follow
/// and are ignored by the watcher.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct FailureTicket {
    // -- A2-1111 `ci-failure-ticket` schema v1 (watcher-required) --
    pub schema_version: u32,
    pub sha: String,
    pub branch: String,
    pub pipeline_id: String,
    pub failing_step: String,
    pub timestamp_utc: String,
    pub counterexample_summary: String,
    pub log_tail: String,
    // -- a2-ci-failure-v1 extras (watcher ignores; richer CI data) --
    pub schema: String,
    pub utc: String,
    pub repo_sha: String,
    pub failing_slice: String,
    pub seed: u64,
    pub shrunk_case: Value,
    pub replay_identical: bool,
    pub log_lines: Vec<String>,
}

/// Where tickets go: one exact file (first failing slice) or one file per
/// failing slice inside a directory.
#[derive(Clone, Debug)]
pub enum TicketTarget {
    File(PathBuf),
    Dir(PathBuf),
}

/// RFC 3339 UTC from the system clock, no chrono dependency
/// (Howard Hinnant's civil-from-days).
pub fn utc_now_rfc3339() -> String {
    let secs = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let days = (secs / 86_400) as i64;
    let rem = secs % 86_400;
    let (h, m, s) = (rem / 3600, (rem % 3600) / 60, rem % 60);
    let (y, mo, d) = civil_from_days(days);
    format!("{y:04}-{mo:02}-{d:02}T{h:02}:{m:02}:{s:02}Z")
}

fn civil_from_days(z: i64) -> (i64, u32, u32) {
    let z = z + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let m = if mp < 10 { mp + 3 } else { mp - 9 } as u32;
    (if m <= 2 { y + 1 } else { y }, m, d)
}

/// Worktree commit (`git -C <root> rev-parse HEAD`); `unknown` outside a
/// checkout.
pub fn repo_sha(root: &Path) -> String {
    std::process::Command::new("git")
        .arg("-C")
        .arg(root)
        .args(["rev-parse", "HEAD"])
        .output()
        .ok()
        .filter(|o| o.status.success())
        .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "unknown".into())
}

/// A compact tail of the campaign's own summary lines, newest last.
pub fn log_tail(manifest: &CampaignManifest, max: usize) -> Vec<String> {
    let mut lines: Vec<String> = manifest
        .slices
        .iter()
        .map(|s| {
            format!(
                "slice {}: run={} passed={} failed={} discarded={} {:.2}s",
                s.slice, s.cases_run, s.passed, s.failed, s.discarded, s.wall_seconds
            )
        })
        .collect();
    for s in &manifest.slices {
        if let Some(f) = &s.failure {
            lines.push(format!(
                "failure {}: seed={} signature={} replay_identical={} case={}",
                s.slice,
                f.seed,
                f.signature.as_deref().unwrap_or("?"),
                f.replay_identical,
                f.shrunk_debug.chars().take(200).collect::<String>()
            ));
        }
    }
    while lines.len() > max {
        lines.remove(0);
    }
    lines
}

pub fn branch_name(root: &Path) -> String {
    std::process::Command::new("git")
        .arg("-C")
        .arg(root)
        .args(["rev-parse", "--abbrev-ref", "HEAD"])
        .output()
        .ok()
        .filter(|o| o.status.success())
        .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "unknown".into())
}

/// Read an environment variable, treating unset and empty values alike
/// (ci may export an empty CI_STEP_NAME/CI_PIPELINE_NUMBER).
fn nonempty_env(name: &str) -> Option<String> {
    std::env::var(name).ok().filter(|value| !value.is_empty())
}

fn ticket_for(slice: &crate::campaign::SliceReport, tail: &[String]) -> FailureTicket {
    let rec = slice.failure.clone().unwrap_or_default();
    let utc = utc_now_rfc3339();
    let root = crate::driver::root();
    let sha = repo_sha(&root);
    let signature = rec.signature.as_deref().unwrap_or("failure");
    let case_brief: String = rec.shrunk_debug.chars().take(200).collect();
    FailureTicket {
        // A2-1111 required fields (all non-empty; schema_version == 1).
        schema_version: 1,
        sha: sha.clone(),
        branch: branch_name(&root),
        pipeline_id: nonempty_env("CI_PIPELINE_NUMBER").unwrap_or_else(|| "local".into()),
        failing_step: nonempty_env("CI_STEP_NAME")
            .unwrap_or_else(|| format!("a2-ephyra-campaign:{}", slice.slice)),
        timestamp_utc: utc.clone(),
        counterexample_summary: format!(
            "{} {} at seed {}; replay_identical={}; case={}",
            slice.slice, signature, rec.seed, rec.replay_identical, case_brief
        ),
        log_tail: tail.join("\n"),
        // a2-ci-failure-v1 extras.
        schema: TICKET_SCHEMA.into(),
        utc,
        repo_sha: sha,
        failing_slice: slice.slice.clone(),
        seed: rec.seed,
        shrunk_case: rec.shrunk_case,
        replay_identical: rec.replay_identical,
        log_lines: tail.to_vec(),
    }
}

/// Atomically write a ticket (temp file + rename) for every failing slice.
/// Returns the paths written; an all-green manifest writes nothing (and
/// does not create a missing destination directory).
pub fn emit_failure_tickets(
    manifest: &CampaignManifest,
    target: &TicketTarget,
) -> Result<Vec<PathBuf>, String> {
    let failing: Vec<&crate::campaign::SliceReport> = manifest
        .slices
        .iter()
        .filter(|s| s.failed > 0 || s.failure.is_some())
        .collect();
    if failing.is_empty() {
        return Ok(Vec::new());
    }
    if let TicketTarget::Dir(d) = target {
        std::fs::create_dir_all(d).map_err(|e| format!("create {}: {e}", d.display()))?;
    }
    let tail = log_tail(manifest, 25);
    let mut written = Vec::new();
    for (i, slice) in failing.iter().enumerate() {
        let ticket = ticket_for(slice, &tail);
        let path = match target {
            TicketTarget::File(p) if i == 0 => p.clone(),
            TicketTarget::File(p) => {
                let stem = p.file_stem().and_then(|s| s.to_str()).unwrap_or("ticket");
                let ext = p.extension().and_then(|s| s.to_str()).unwrap_or("json");
                p.with_file_name(format!("{stem}-{}.{ext}", slice.slice))
            }
            TicketTarget::Dir(d) => d.join(format!(
                "a2-ci-failure-{}-{}.json",
                ticket.utc.replace([':', '-'], ""),
                slice.slice
            )),
        };
        if let Some(parent) = path.parent() {
            std::fs::create_dir_all(parent).map_err(|e| format!("create {}: {e}", parent.display()))?;
        }
        let text = serde_json::to_string_pretty(&ticket)
            .map_err(|e| format!("serialize ticket: {e}"))?;
        let tmp = path.with_extension(format!(
            "json.tmp-{}-{}",
            std::process::id(),
            i
        ));
        std::fs::write(&tmp, text).map_err(|e| format!("write {}: {e}", tmp.display()))?;
        std::fs::rename(&tmp, &path)
            .map_err(|e| format!("rename {} -> {}: {e}", tmp.display(), path.display()))?;
        written.push(path);
    }
    Ok(written)
}
