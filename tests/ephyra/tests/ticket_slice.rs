//! A2-1110/A2-1116: NUC-CI failure-ticket contract — 0 tickets on a
//! green campaign, a valid atomic `a2-ci-failure-v1` ticket (with the
//! exact shrunk counterexample and 2x replay confirmation) on the
//! deliberate `--force-failure` negative control, and an exact
//! compatibility run through the real a2-1111
//! `scripts/ci-failure-watcher.py --once` (no quarantine).

use a2_ephyra_adapter::campaign::{run_campaign_ci, run_campaign_ci_with_force};
use a2_ephyra_adapter::ticket::{TICKET_SCHEMA, TicketTarget, emit_failure_tickets};
use std::path::PathBuf;
use std::process::Command;

fn temp_dir(tag: &str) -> PathBuf {
    let p = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-ticket-{}-{tag}", std::process::id())));
    let _ = std::fs::remove_dir_all(&p);
    p
}

#[test]
fn green_campaign_writes_zero_tickets() {
    let m = run_campaign_ci(&[0xA2110E, 0xA2110F], 2);
    assert!(
        m.slices.iter().all(|s| s.failed == 0 && s.failure.is_none()),
        "green campaign must have no failures: {:?}",
        m.slices
            .iter()
            .filter(|s| s.failed > 0 || s.failure.is_some())
            .map(|s| s.slice.clone())
            .collect::<Vec<_>>()
    );

    let dir = temp_dir("green");
    let paths = emit_failure_tickets(&m, &TicketTarget::Dir(dir.clone())).expect("emit dir");
    assert!(paths.is_empty(), "green campaign must write 0 tickets");
    assert!(!dir.exists(), "green campaign must not create the ticket directory");

    let file = dir.join("ticket.json");
    let paths = emit_failure_tickets(&m, &TicketTarget::File(file.clone())).expect("emit file");
    assert!(paths.is_empty(), "green campaign must write 0 ticket files");
    assert!(!file.exists(), "green campaign must not create a ticket file");
}

#[test]
fn forced_failure_writes_valid_atomic_ticket() {
    let seeds = [0xA21110u64, 0xA21111];
    let m = run_campaign_ci_with_force(&seeds, 2, Some("b1c"));
    let s = m
        .slices
        .iter()
        .find(|s| s.slice == "b1c")
        .expect("b1c slice present");
    assert!(s.failed >= 1, "forced slice must be marked failed: {s:?}");
    let rec = s.failure.as_ref().expect("captured failure record");
    assert!(rec.replay_identical, "2x replay must be identical: {rec:?}");
    assert_eq!(rec.signature.as_deref(), Some("b1c:pstat_model"));
    assert!(
        rec.shrunk_case.get("pstat_slot").is_some(),
        "shrunk case must be the typed JSON: {}",
        rec.shrunk_case
    );

    let dir = temp_dir("forced");
    let paths = emit_failure_tickets(&m, &TicketTarget::Dir(dir.clone())).expect("emit");
    assert_eq!(paths.len(), 1, "one ticket per failing slice: {paths:?}");
    let text = std::fs::read_to_string(&paths[0]).expect("ticket readable");
    let v: serde_json::Value = serde_json::from_str(&text).expect("ticket parses");
    assert_eq!(v["schema"], TICKET_SCHEMA);
    assert_eq!(v["failing_slice"], "b1c");
    assert_eq!(v["seed"], rec.seed);
    assert_eq!(v["shrunk_case"], rec.shrunk_case);
    assert_eq!(v["replay_identical"], true);
    assert!(v["utc"].as_str().unwrap_or("").ends_with('Z'), "utc: {}", v["utc"]);
    assert!(
        v["repo_sha"].as_str().unwrap_or("").len() >= 8,
        "repo_sha: {}",
        v["repo_sha"]
    );
    assert!(!v["log_tail"].as_str().unwrap_or("").is_empty());
    // A2-1111 watcher-required fields, all present and non-empty.
    for f in [
        "schema_version", "sha", "branch", "pipeline_id", "failing_step",
        "timestamp_utc", "counterexample_summary", "log_tail",
    ] {
        assert!(
            !v[f].is_null() && v[f] != "",
            "required A2-1111 field {f} missing/empty: {v}"
        );
    }
    assert_eq!(v["schema_version"], 1);
    // CI_STEP_NAME (e.g. ci's `trunk-ci`) wins when non-empty;
    // unset or empty falls back to the slice-specific step.
    let expected_step = std::env::var("CI_STEP_NAME")
        .ok()
        .filter(|step| !step.is_empty())
        .unwrap_or_else(|| "a2-ephyra-campaign:b1c".to_string());
    assert_eq!(v["failing_step"], expected_step);

    // Atomic: no temp-file residue in the destination directory.
    let leftovers: Vec<String> = std::fs::read_dir(&dir)
        .expect("dir")
        .filter_map(|e| e.ok())
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .filter(|n| n.contains(".tmp-"))
        .collect();
    assert!(leftovers.is_empty(), "temp residue: {leftovers:?}");

    // Deterministic: the same forced run yields the same shrunk case. The
    // capture is re-run directly (A2-1206) instead of staging a second
    // 24-slice campaign; it is the same `--force-failure b1c` path the
    // campaign uses, with the same seeds and case budget.
    let rec2 = a2_ephyra_adapter::campaign::find_failure("b1c", &seeds, 2, true)
        .expect("second forced run must also capture");
    assert_eq!(rec2.shrunk_case, rec.shrunk_case);
    assert_eq!(rec2.signature, rec.signature);

    let _ = std::fs::remove_dir_all(&dir);
}

/// The tickets this adapter emits must pass the real A2-1111 watcher's
/// validation and routing: `--once` over a temp watch dir moves the file
/// into `processed/` and never creates `quarantine/`.
#[test]
fn watcher_accepts_ticket_without_quarantine() {
    let watcher = std::env::var("A2_CI_WATCHER")
        .map(PathBuf::from)
        .unwrap_or_else(|_| {
            let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
            let sibling = manifest.join("../../../a2-1111/scripts/ci-failure-watcher.py");
            if sibling.exists() {
                sibling
            } else {
                // A2-2898: standalone clones have no a2-1111 sibling;
                // the watcher is tracked in this repo under scripts/.
                manifest.join("../../scripts/ci-failure-watcher.py")
            }
        });
    let watcher = watcher.canonicalize().unwrap_or(watcher);
    assert!(
        watcher.exists(),
        "ci-failure-watcher.py not found at {} (set A2_CI_WATCHER)",
        watcher.display()
    );

    let m = run_campaign_ci_with_force(&[0xA21112, 0xA21113], 2, Some("b1c"));
    let dir = temp_dir("watcher");
    let paths = emit_failure_tickets(&m, &TicketTarget::Dir(dir.clone())).expect("emit");
    assert_eq!(paths.len(), 1, "one ticket: {paths:?}");

    let out = Command::new("python3")
        .arg(&watcher)
        .args(["--watch-dir"])
        .arg(&dir)
        .arg("--once")
        .output()
        .expect("run watcher");
    let stdout = String::from_utf8_lossy(&out.stdout).into_owned();
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "watcher failed: {stdout}\n{stderr}");
    assert!(
        stdout.contains("processed"),
        "watcher did not process the ticket: {stdout}"
    );
    assert!(!dir.join("quarantine").exists(), "ticket was quarantined: {stdout}");
    let processed: Vec<_> = std::fs::read_dir(dir.join("processed"))
        .expect("processed dir")
        .filter_map(|e| e.ok())
        .collect();
    assert_eq!(processed.len(), 1, "exactly one processed ticket: {processed:?}");
    assert!(dir.join("processed").is_dir());
    // A second delivery of the same (sha, failing_step) is a dedup, not a
    // quarantine: still no quarantine directory afterwards.
    let again = emit_failure_tickets(&m, &TicketTarget::Dir(dir.clone())).expect("emit again");
    assert_eq!(again.len(), 1);
    let out2 = Command::new("python3")
        .arg(&watcher)
        .args(["--watch-dir"])
        .arg(&dir)
        .arg("--once")
        .output()
        .expect("run watcher 2");
    let stdout2 = String::from_utf8_lossy(&out2.stdout);
    assert!(out2.status.success() && stdout2.contains("duplicate"),
            "second ticket must dedup: {stdout2}");
    assert!(!dir.join("quarantine").exists(), "dedup must not quarantine");
    let _ = std::fs::remove_dir_all(&dir);
}

