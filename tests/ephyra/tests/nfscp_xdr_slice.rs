//! A2-1163: ROCK-P2 `nfscp_xdr` slice — RFC 1057 SunRPC v2 / RFC 1094
//! NFSv2 request framing, xid matching (stale replies skipped and
//! retransmitted), malformed/truncated reply rejection, 512 B datagram
//! bounds and per-op reply decoding, differential against the real
//! `apps/maux/nfscp.c` wire layer (read-only A2-1156 source, symbol-
//! interposed scripted UDP transport). Mutations: `Xid` (no xid check)
//! and `Trunc` (short READ clamped) must both fail and shrink.

use a2_ephyra_adapter::case::{NFSCP_FH_LEN, NfsCase, NfsOp, NfsReply, nfscp_xdr_gen};
use a2_ephyra_adapter::nfscp_xdr::{build_request, nfscp_c_path, run_nfscp_xdr, NfsMut};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn fh() -> Vec<u8> {
    (0..NFSCP_FH_LEN).map(|i| (i * 7 + 1) as u8).collect()
}

fn base() -> NfsCase {
    NfsCase {
        op: NfsOp::Portmap,
        auth: false,
        fh: fh(),
        name: "a".into(),
        dir: "/export".into(),
        prog: 100005,
        vers: 1,
        port: 2049,
        offset: 0,
        data: Vec::new(),
        read_count: 0,
        replies: Vec::new(),
    }
}

fn pmap(replies: Vec<NfsReply>) -> NfsCase {
    NfsCase { replies, ..base() }
}

fn read(replies: Vec<NfsReply>) -> NfsCase {
    NfsCase { op: NfsOp::Read, read_count: 8, replies, ..base() }
}

fn hexs(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn assert_pass(c: &NfsCase, mode: NfsMut) {
    match run_nfscp_xdr(c, mode) {
        Ok(r) => assert!(r.passed, "case must pass under {mode:?}: {c:?}\n{r:?}"),
        Err(e) => panic!("nfscp harness error: {e}"),
    }
}

#[test]
fn nfscp_xdr_artifacts_resolve() {
    assert!(nfscp_c_path().is_ok(), "read-only nfscp.c must resolve (set A2_NFSCP_C)");
}

#[test]
fn nfscp_xdr_request_pins() {
    // Portmapper GETPORT, AUTH_NULL: exact call bytes (xid, CALL, RPCv2,
    // prog/vers/proc, null cred + verifier, prog/vers/UDP/port=0).
    let c = pmap(Vec::new());
    let (err, req) = build_request(&c);
    assert!(!err);
    assert_eq!(
        hexs(&req),
        "4e4653440000000000000002000186a0000000020000000300000000000000000000000000000000000186a5000000010000001100000000"
    );

    // AUTH_UNIX ("maux", uid/gid 0, no groups) grows the call by 28 B.
    let mut cu = c.clone();
    cu.auth = true;
    let (err, req) = build_request(&cu);
    assert!(!err);
    assert_eq!(req.len(), 80);
    assert!(hexs(&req).contains("0000000100000018"));

    // A mount argument that cannot fit the 512 B request buffer fails
    // closed with E2BIG before any datagram is sent.
    let mut big = base();
    big.op = NfsOp::Mount;
    big.dir = "d".repeat(600);
    let r = run_nfscp_xdr(&big, NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == -1 && r.errno == 7 && r.nsent == 0, "{r:?}");
}

#[test]
fn nfscp_xdr_reply_vectors() {
    // Valid portmap reply: the port comes back big-endian.
    let r = run_nfscp_xdr(&pmap(vec![NfsReply::Valid]), NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == 0, "{r:?}");

    // Stale xid first: skipped, then the real answer.
    let r = run_nfscp_xdr(&pmap(vec![NfsReply::Stale, NfsReply::Valid]), NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == 0 && r.nsent == 1 && r.nused == 2, "{r:?}");

    // Garbage then the real answer.
    let r = run_nfscp_xdr(
        &pmap(vec![NfsReply::Garbage { seed: 3, len: 16 }, NfsReply::Valid]),
        NfsMut::Clean,
    )
    .expect("run");
    assert!(r.passed && r.rc == 0, "{r:?}");

    // Truncated header is fatal (our xid, malformed).
    let r = run_nfscp_xdr(&pmap(vec![NfsReply::Trunc { at: 10 }]), NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == -1 && r.errno == 0, "{r:?}");

    // MSG_DENIED -> EACCES; accept error -> EIO; port 0 -> ENOENT.
    let r = run_nfscp_xdr(&pmap(vec![NfsReply::Denied]), NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == -1 && r.errno == 13, "{r:?}");
    let r = run_nfscp_xdr(&pmap(vec![NfsReply::AcceptErr { st: 2 }]), NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == -1 && r.errno == 5, "{r:?}");
    let r = run_nfscp_xdr(&pmap(vec![NfsReply::NfsErr { st: 0 }]), NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == -1 && r.errno == 2, "{r:?}");

    // Silence is retransmitted NFSCP_RETRY extra times, then ETIMEDOUT.
    let r = run_nfscp_xdr(&pmap(vec![NfsReply::Silent]), NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == -1 && r.errno == 110 && r.nsent == 3 && r.nused == 3, "{r:?}");

    // READ: valid 8-byte body; a declared count beyond the bytes present
    // fails closed `short read data`.
    let r = run_nfscp_xdr(&read(vec![NfsReply::Valid]), NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == 0, "{r:?}");
    let r = run_nfscp_xdr(&read(vec![NfsReply::ShortData { count: 8 }]), NfsMut::Clean).expect("run");
    assert!(r.passed && r.rc == -1 && r.errno == 5, "{r:?}");

    // A reply past the 512 B datagram bound is read truncated.
    let r = run_nfscp_xdr(&read(vec![NfsReply::Oversize]), NfsMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
}

#[test]
fn nfscp_xdr_shrink_candidates_are_bounded_and_smaller() {
    let case = NfsCase {
        replies: vec![
            NfsReply::Garbage { seed: 1, len: 64 },
            NfsReply::Trunc { at: 40 },
            NfsReply::Silent,
            NfsReply::Valid,
        ],
        data: vec![7; 100],
        ..base()
    };
    let cands = nfscp_xdr_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 60, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate not smaller");
        assert!(c.in_support(), "candidate out of support");
    }
}

#[test]
fn nfscp_xdr_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA21163)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("nfscp_xdr_shrink"),
        nfscp_xdr_gen(),
        |c: &NfsCase| c.in_support(),
        |c: &NfsCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("nfscp_xdr_mutate"),
        nfscp_xdr_gen(),
        |c: &NfsCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn nfscp_xdr_property() {
    let config = Config::default()
        .name("nfscp_xdr_framing")
        .seed(0xA21164)
        .tests(40)
        .budget(Duration::from_secs(900))
        .timeout(Duration::from_secs(1200))
        .no_regressions();
    let report = check(&config, nfscp_xdr_gen(), |case: NfsCase| {
        assert_pass(&case, NfsMut::Clean);
    });
    assert!(report.passed(), "nfscp_xdr property failed:\n{report}");
}

#[test]
fn nfscp_xdr_mutation_negative_controls() {
    // XID: a stale reply must be skipped. Without the check the truncated
    // stale header becomes this call's malformed answer.
    let c = pmap(vec![NfsReply::Stale, NfsReply::Valid]);
    assert_pass(&c, NfsMut::Clean);
    let mutated = run_nfscp_xdr(&c, NfsMut::Xid).expect("run");
    assert!(!mutated.passed, "xid mutation must fail: {mutated:?}");
    assert_eq!(mutated.failure_signature.as_deref(), Some("nfscp_xdr:verdict"), "{mutated:?}");
    let r1 = run_nfscp_xdr(&c, NfsMut::Xid).expect("replay 1");
    let r2 = run_nfscp_xdr(&c, NfsMut::Xid).expect("replay 2");
    assert_eq!(r1.failure_signature, r2.failure_signature);
    assert_eq!((r1.rc, r1.errno, r1.nsent, r1.nused), (r2.rc, r2.errno, r2.nsent, r2.nused));

    // TRUNC: a short READ count must fail closed. Clamping it returns
    // short data instead.
    let c2 = read(vec![NfsReply::ShortData { count: 8 }]);
    assert_pass(&c2, NfsMut::Clean);
    let mutated2 = run_nfscp_xdr(&c2, NfsMut::Trunc).expect("run");
    assert!(!mutated2.passed, "trunc mutation must fail: {mutated2:?}");
    assert_eq!(mutated2.failure_signature.as_deref(), Some("nfscp_xdr:verdict"), "{mutated2:?}");

    // Both mutations must shrink to a minimal counterexample.
    for mode in [NfsMut::Xid, NfsMut::Trunc] {
        let config = Config::default()
            .name(format!("nfscp_xdr_mutation_{mode:?}"))
            .seed(0xA21165)
            .tests(30)
            .budget(Duration::from_secs(600))
            .timeout(Duration::from_secs(900))
            .failures(2)
            .no_regressions();
        let report = check(&config, nfscp_xdr_gen(), |case: NfsCase| {
            let res = run_nfscp_xdr(&case, mode).expect("driver run");
            if !res.passed {
                assert_pass(&case, mode);
            }
        });
        assert!(!report.passed(), "{mode:?} search must fail");
        let failure = report.failure.as_ref().expect("search must report a failure");
        let debug = failure.counterexample().debug.clone();
        let n_replies = debug.matches("Stale").count()
            + debug.matches("ShortData").count()
            + debug.matches("Valid").count();
        assert!(n_replies <= 2, "shrunk counterexample must keep <=2 replies: {debug}");
    }
}
