//! A2-1178: ROCK-P2 `nfscp` slice — RFC 1094 NFSv2 / XDR command flows
//! (`ls` READDIR, `cat`/`get` READ, `put` CREATE/WRITE) against a
//! deterministic in-process Rust UDP mock NFS server and a flow oracle,
//! differential against the real MAME-qualified `apps/maux/nfscp.c`
//! (read-only A2-1156 source). Mutations `Xid` (reply-xid check removed)
//! and `Bounds` (READ length check removed) must both be caught and
//! shrink to minimal witnesses.

use a2_ephyra_adapter::case::{NfsBlob, NfsCmd, NfsFault, NfsFlowCase, NfsProc, nfscp_flow_gen};
use a2_ephyra_adapter::nfscp::{
    NFS_CAP_TIMEOUT_MS, NfsMut, nfscp_c_path, run_nfscp_flow, run_nfscp_flow_timeout,
};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn blob(path: &str, data: &[u8]) -> NfsBlob {
    NfsBlob { path: path.into(), data: data.to_vec() }
}

fn case(cmd: NfsCmd, path: &str, local: &[u8], files: Vec<NfsBlob>, fault: Option<NfsFault>) -> NfsFlowCase {
    NfsFlowCase {
        cmd,
        path: path.into(),
        local: local.to_vec(),
        files,
        fault,
        readdir_page: 0,
        use_pmap: false,
    }
}

fn pat(n: usize) -> Vec<u8> {
    (0..n).map(|i| (i % 251) as u8).collect()
}

fn assert_pass(c: &NfsFlowCase, mode: NfsMut) {
    match run_nfscp_flow(c, mode) {
        Ok(r) => assert!(r.passed, "case must pass under {mode:?}: {c:?}\n{r:?}"),
        Err(e) => panic!("nfscp harness error: {e}"),
    }
}

#[test]
fn nfscp_artifacts_resolve() {
    assert!(nfscp_c_path().is_ok(), "read-only nfscp.c must resolve (set A2_NFSCP_C)");
}

#[test]
fn nfscp_valid_pins() {
    // cat: multi-chunk file, exact bytes.
    assert_pass(&case(NfsCmd::Cat, "A.TXT", &[], vec![blob("A.TXT", &pat(600))], None), NfsMut::Clean);
    // Empty file: one zero-length READ.
    assert_pass(&case(NfsCmd::Cat, "A.TXT", &[], vec![blob("A.TXT", &[])], None), NfsMut::Clean);
    // ls root and subdirectory: exact listing.
    assert_pass(
        &case(NfsCmd::Ls, "", &[], vec![blob("A.TXT", &pat(10)), blob("SUB/B.BIN", &pat(5))], None),
        NfsMut::Clean,
    );
    assert_pass(
        &case(NfsCmd::Ls, "SUB", &[], vec![blob("SUB/B.BIN", &pat(5))], None),
        NfsMut::Clean,
    );
    // get writes the exact bytes to the local file.
    assert_pass(&case(NfsCmd::Get, "A.TXT", &[], vec![blob("A.TXT", &pat(700))], None), NfsMut::Clean);
    // put: new file in the root and the EEXIST fallback (existing file).
    assert_pass(&case(NfsCmd::Put, "NEW.TXT", &pat(600), vec![blob("A.TXT", &pat(10))], None), NfsMut::Clean);
    assert_pass(&case(NfsCmd::Put, "A.TXT", &pat(500), vec![blob("A.TXT", &pat(10))], None), NfsMut::Clean);
    // put into a subdirectory (parent LOOKUP).
    assert_pass(
        &case(NfsCmd::Put, "SUB/NEW.BIN", &pat(384), vec![blob("SUB/X.TXT", &pat(3))], None),
        NfsMut::Clean,
    );
    // Portmapper flow.
    let mut pmap = case(NfsCmd::Cat, "A.TXT", &[], vec![blob("A.TXT", &pat(600))], None);
    pmap.use_pmap = true;
    assert_pass(&pmap, NfsMut::Clean);
}

#[test]
fn nfscp_faults_fail_closed() {
    let files = vec![blob("A.TXT", &pat(600))];
    // Stale xid: the clean client skips it, retransmits, gets a normal
    // reply; with -t 1 the operation still succeeds.
    assert_pass(&case(NfsCmd::Cat, "A.TXT", &[], files.clone(), Some(NfsFault::Stale { proc: NfsProc::Read })), NfsMut::Clean);
    // Short READ data: fails closed.
    assert_pass(&case(NfsCmd::Cat, "A.TXT", &[], files.clone(), Some(NfsFault::ReadCount { count: 100 })), NfsMut::Clean);
    // Truncated reply, NFS error, accept error, denied, short packet.
    for fault in [
        NfsFault::Trunc { proc: NfsProc::Read, at: 12 },
        NfsFault::NfsErr { proc: NfsProc::Lookup, status: 2 },
        NfsFault::AcceptErr { proc: NfsProc::Read, status: 2 },
        NfsFault::Denied { proc: NfsProc::Getattr },
        NfsFault::Short { proc: NfsProc::Read },
    ] {
        let cmd = match fault {
            NfsFault::Denied { .. } => NfsCmd::Ls,
            _ => NfsCmd::Cat,
        };
        assert_pass(&case(cmd, "A.TXT", &[], files.clone(), Some(fault)), NfsMut::Clean);
    }
    // Dropped replies: one retransmission still succeeds, three time out.
    assert_pass(
        &case(NfsCmd::Cat, "A.TXT", &[], files.clone(), Some(NfsFault::Drop { proc: NfsProc::Read, times: 1 })),
        NfsMut::Clean,
    );
    assert_pass(
        &case(NfsCmd::Cat, "A.TXT", &[], files.clone(), Some(NfsFault::Drop { proc: NfsProc::Read, times: 3 })),
        NfsMut::Clean,
    );
    // READDIR faults.
    assert_pass(&case(NfsCmd::Ls, "", &[], files.clone(), Some(NfsFault::ReaddirCycle)), NfsMut::Clean);
    assert_pass(&case(NfsCmd::Ls, "", &[], files.clone(), Some(NfsFault::ReaddirTrunc)), NfsMut::Clean);
    // MOUNT status error.
    assert_pass(&case(NfsCmd::Cat, "A.TXT", &[], files.clone(), Some(NfsFault::MountErr { status: 13 })), NfsMut::Clean);
}

#[test]
fn nfscp_shrink_candidates_are_bounded_and_smaller() {
    let c = case(
        NfsCmd::Cat,
        "A.TXT",
        &pat(600),
        vec![blob("A.TXT", &pat(600)), blob("B.BIN", &pat(100))],
        Some(NfsFault::ReadCount { count: 100 }),
    );
    let cands = nfscp_flow_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 60, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn nfscp_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2178)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("nfscp_shrink"),
        nfscp_flow_gen(),
        |c: &NfsFlowCase| c.in_support(),
        |c: &NfsFlowCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("nfscp_mutate"),
        nfscp_flow_gen(),
        |c: &NfsFlowCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn nfscp_property() {
    let config = Config::default()
        .name("nfscp_flows")
        .seed(0xA2179)
        .tests(60)
        .budget(Duration::from_secs(1800))
        .timeout(Duration::from_secs(2400))
        .no_regressions();
    let report = check(&config, nfscp_flow_gen(), |case: NfsFlowCase| {
        assert_pass(&case, NfsMut::Clean);
    });
    assert!(report.passed(), "nfscp property failed:\n{report}");
}

#[test]
fn nfscp_mutation_negative_controls() {
    // XID: a stale READ reply must be skipped. Without the check the
    // mutated client accepts the 0xEE payload as this read's answer.
    let stale = case(
        NfsCmd::Cat,
        "A.TXT",
        &[],
        vec![blob("A.TXT", &pat(600))],
        Some(NfsFault::Stale { proc: NfsProc::Read }),
    );
    assert_pass(&stale, NfsMut::Clean);
    let mutated = run_nfscp_flow(&stale, NfsMut::Xid).expect("run");
    assert!(!mutated.passed, "xid mutation must fail: {mutated:?}");
    assert_eq!(mutated.failure_signature.as_deref(), Some("nfscp:stdout"), "{mutated:?}");
    let r1 = run_nfscp_flow(&stale, NfsMut::Xid).expect("replay 1");
    let r2 = run_nfscp_flow(&stale, NfsMut::Xid).expect("replay 2");
    assert_eq!(r1.failure_signature, r2.failure_signature);
    assert_eq!((r1.rc, r1.stdout_len), (r2.rc, r2.stdout_len));

    // BOUNDS: a short READ must fail closed. Without the check the
    // mutated client copies past the payload.
    let short = case(
        NfsCmd::Cat,
        "A.TXT",
        &[],
        vec![blob("A.TXT", &pat(600))],
        Some(NfsFault::ReadCount { count: 1 }),
    );
    assert_pass(&short, NfsMut::Clean);
    let mutated2 = run_nfscp_flow(&short, NfsMut::Bounds).expect("run");
    assert!(!mutated2.passed, "bounds mutation must fail: {mutated2:?}");
    assert_eq!(mutated2.failure_signature.as_deref(), Some("nfscp:rc"), "{mutated2:?}");

    // Both mutations must shrink to a witness of the right kind.
    for mode in [NfsMut::Xid, NfsMut::Bounds, NfsMut::NoEof] {
        let config = Config::default()
            .name(format!("nfscp_mutation_{mode:?}"))
            .seed(0xA217A)
            .tests(80)
            .budget(Duration::from_secs(1200))
            .timeout(Duration::from_secs(1800))
            .failures(2)
            .no_regressions();
        let report = check(&config, nfscp_flow_gen(), |case: NfsFlowCase| {
            let res = run_nfscp_flow(&case, mode).expect("driver run");
            if !res.passed {
                ephyra::signature(
                    res.failure_signature.clone().unwrap_or_else(|| "nfscp:unknown".into()),
                );
                assert_pass(&case, mode);
            }
        });
        assert!(!report.passed(), "{mode:?} search must fail");
        let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
        assert!(
            signatures.iter().any(|s| s.starts_with("nfscp:")),
            "expected an nfscp signature in {signatures:?} ({mode:?})"
        );
    }
}

// ---- A2-1188: RFC 1094 READDIR eof + multi-datagram pagination ----

fn page_case(files: &[&str], page: u8, fault: Option<NfsFault>) -> NfsFlowCase {
    NfsFlowCase {
        cmd: NfsCmd::Ls,
        path: String::new(),
        local: Vec::new(),
        files: files
            .iter()
            .map(|p| NfsBlob { path: (*p).into(), data: Vec::new() })
            .collect(),
        fault,
        readdir_page: page,
        use_pmap: false,
    }
}

#[test]
fn nfscp_readdir_pagination() {
    // Eight entries, three per page: eof=0, eof=0, eof=1.
    let eight = ["A.TXT", "B.BIN", "C.DAT", "D.LST", "E.TXT", "F.BIN", "G.DAT", "H.LST"];
    let r = run_nfscp_flow(&page_case(&eight, 3, None), NfsMut::Clean).expect("run");
    assert!(r.passed, "8 entries in 3-entry pages: {r:?}");
    assert!(r.checks.pages_ok, "pagination proof: {r:?}");
    assert_eq!(r.readdir_calls, 3, "8 entries / 3 per page = 3 READDIR RPCs");
    assert_eq!((r.rc, r.stdout_len), (0, 8 * 6));

    // One entry per page: eight eof=0 pages then the eof=1 page.
    let three = ["A.TXT", "B.BIN", "C.DAT"];
    let r = run_nfscp_flow(&page_case(&three, 1, None), NfsMut::Clean).expect("run");
    assert!(r.passed, "one-entry pages: {r:?}");
    assert_eq!(r.readdir_calls, 3);

    // A page larger than the directory is one reply with eof=1.
    let r = run_nfscp_flow(&page_case(&["A.TXT"], 3, None), NfsMut::Clean).expect("run");
    assert!(r.passed, "page larger than the dir: {r:?}");
    assert_eq!(r.readdir_calls, 1);

    // A subdirectory listing paginates the same way.
    let mut sub = page_case(&["SUB/X.TXT", "SUB/Y.BIN"], 0, None);
    sub.path = "SUB".into();
    sub.readdir_page = 1;
    let r = run_nfscp_flow(&sub, NfsMut::Clean).expect("run");
    assert!(r.passed, "subdirectory pages: {r:?}");
    assert_eq!(r.readdir_calls, 2);
}

#[test]
fn nfscp_readdir_faults_fail_closed() {
    // A non-advancing cookie with eof=0: the first entry is written, then
    // the client refuses to loop ("directory made no progress").
    let cyc = page_case(&["A.TXT", "B.BIN"], 0, Some(NfsFault::ReaddirCycle));
    assert_pass(&cyc, NfsMut::Clean);
    let r = run_nfscp_flow(&cyc, NfsMut::Clean).expect("run");
    assert_eq!(r.rc, 1, "cycle: {r:?}");
    assert_eq!(r.stdout_len, 6, "the completed first entry is written");

    // The page ends after value_follows=0 without the eof word: the
    // entry in it is written, then the list is rejected as truncated.
    let noe = page_case(&["A.TXT", "B.BIN"], 0, Some(NfsFault::ReaddirNoEof));
    assert_pass(&noe, NfsMut::Clean);
    let r = run_nfscp_flow(&noe, NfsMut::Clean).expect("run");
    assert_eq!((r.rc, r.stdout_len), (1, 6), "missing eof word: {r:?}");

    // An entry cut before its cookie writes nothing.
    let tr = page_case(&["A.TXT", "B.BIN"], 0, Some(NfsFault::ReaddirTrunc));
    assert_pass(&tr, NfsMut::Clean);
    let r = run_nfscp_flow(&tr, NfsMut::Clean).expect("run");
    assert_eq!((r.rc, r.stdout_len), (1, 0), "truncated entry: {r:?}");

    // One advancing entry per reply with eof=0 forever: the client's page
    // guard stops the stream after 0x10000 pages.
    let cap = page_case(&["A.TXT"], 0, Some(NfsFault::ReaddirCap));
    let r = run_nfscp_flow_timeout(&cap, NfsMut::Clean, NFS_CAP_TIMEOUT_MS).expect("run");
    assert!(r.passed, "page guard: {r:?}");
    assert_eq!(r.rc, 1);
    assert_eq!(r.stdout_len, 0x10001 * 2, "one 'x\\n' per page");

    // The eof mutation (A2-1188): ignoring the eof word stops a two-page
    // listing after the first page; the clean client reads both.
    let two = page_case(&["A.TXT", "B.BIN"], 1, None);
    assert_pass(&two, NfsMut::Clean);
    let r = run_nfscp_flow(&two, NfsMut::Clean).expect("run");
    assert_eq!(r.readdir_calls, 2);
    let mutated = run_nfscp_flow(&two, NfsMut::NoEof).expect("run");
    assert!(!mutated.passed, "eof mutation must fail: {mutated:?}");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("nfscp:stdout"),
        "{mutated:?}"
    );
    assert_eq!(mutated.stdout_len, 6, "only the first page is listed");
    let m1 = run_nfscp_flow(&two, NfsMut::NoEof).expect("replay 1");
    let m2 = run_nfscp_flow(&two, NfsMut::NoEof).expect("replay 2");
    assert_eq!(m1.failure_signature, m2.failure_signature);
    assert_eq!((m1.rc, m1.stdout_len), (m2.rc, m2.stdout_len));
}

