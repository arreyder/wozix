//! A2-1110: NUC-CI failure-ticket contract — 0 tickets on a green
//! campaign, and a valid atomic `a2-ci-failure-v1` ticket (with the exact
//! shrunk counterexample and 2x replay confirmation) on the deliberate
//! `--force-failure` negative control.

use a2_ephyra_adapter::campaign::{run_campaign, run_campaign_with_force};
use a2_ephyra_adapter::ticket::{TICKET_SCHEMA, TicketTarget, emit_failure_tickets};
use std::path::PathBuf;

fn temp_dir(tag: &str) -> PathBuf {
    let p = std::env::temp_dir().join(format!("a2ephyra-ticket-{}-{tag}", std::process::id()));
    let _ = std::fs::remove_dir_all(&p);
    p
}

#[test]
fn green_campaign_writes_zero_tickets() {
    let m = run_campaign(&[0xA2110E, 0xA2110F], 2);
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
    let m = run_campaign_with_force(&seeds, 2, Some("b1c"));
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
    assert!(!v["log_tail"].as_array().unwrap_or(&vec![]).is_empty());

    // Atomic: no temp-file residue in the destination directory.
    let leftovers: Vec<String> = std::fs::read_dir(&dir)
        .expect("dir")
        .filter_map(|e| e.ok())
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .filter(|n| n.contains(".tmp-"))
        .collect();
    assert!(leftovers.is_empty(), "temp residue: {leftovers:?}");

    // Deterministic: the same forced run yields the same shrunk case.
    let m2 = run_campaign_with_force(&seeds, 2, Some("b1c"));
    let rec2 = m2
        .slices
        .iter()
        .find(|s| s.slice == "b1c")
        .unwrap()
        .failure
        .as_ref()
        .expect("second forced run must also capture");
    assert_eq!(rec2.shrunk_case, rec.shrunk_case);
    assert_eq!(rec2.signature, rec.signature);

    let _ = std::fs::remove_dir_all(&dir);
}
