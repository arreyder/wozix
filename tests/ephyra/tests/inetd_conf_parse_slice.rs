//! A2-1276: ROCK Slice 43 `inetd_conf_parse` -- the A2-1246 revision of
//! `apps/maux/inetd_conf.h` (the `/etc/inetd.conf` parser behind the
//! default-on `ENABLE_INETD=AUTO` `inetd`/`telnetd:23` service) against the
//! pinned guest code and an independent Rust reference model.

use a2_ephyra_adapter::case::{IcpCase, icp_gen};
use a2_ephyra_adapter::inetd_conf_parse::{
    ICP_ARG_MAX, ICP_LINE_MAX, ICP_MAX_ARGS, ICP_MAX_SERVICES, ICP_PROG_MAX, IcpMut,
    diff_report, icp_header, icp_pins, icp_reference, icp_tree, run_icp, run_icp_clean,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &IcpCase) {
    match run_icp(c, IcpMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!(
                    "clean case failed: {r:?}\n{}",
                    diff_report(c).unwrap_or_default()
                );
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

/// Assert the reference model literal **and** that the pinned parser
/// matches it.
fn pin(text: &[u8], rc: i32, err: Option<&str>, n: usize) -> IcpCase {
    let r = icp_reference(text);
    let show = String::from_utf8_lossy(text);
    assert_eq!(r.rc, rc, "reference rc for {show:?}");
    assert_eq!(r.err.as_deref(), err, "reference err for {show:?}");
    assert_eq!(r.svc.len(), n, "reference n for {show:?}");
    let c = IcpCase::new(text);
    pass(&c);
    c
}

fn expect(c: &IcpCase, m: IcpMut, sig: &str) {
    let run = run_icp(c, m).unwrap_or_else(|e| panic!("{}: run: {e}", m.tag()));
    assert!(!run.passed, "{} must fail:\n{run:?}", m.tag());
    assert_eq!(
        run.failure_signature.as_deref(),
        Some(sig),
        "{} signature (dut {:?} ref {:?})",
        m.tag(),
        run.dut,
        run.reference
    );
}

fn highbit(text: &[u8]) -> Vec<u8> {
    text.iter().map(|b| b | 0x80).collect()
}

fn pad(prefix: &[u8], byte: u8, n: usize, tail: &[u8]) -> Vec<u8> {
    let mut v = prefix.to_vec();
    v.extend(std::iter::repeat(byte).take(n));
    v.extend_from_slice(tail);
    v
}

#[test]
fn icp_pins_and_header() {
    let tree = icp_tree().expect("A2-1263 tree");
    let pins = icp_pins(&tree);
    for (name, ok) in &pins {
        assert!(*ok, "source pin failed: {name} in {}", tree.display());
    }
    let h = icp_header().expect("header dump");
    assert_eq!(h.tag, "clean");
    assert_eq!(h.line_max, ICP_LINE_MAX);
    assert_eq!(h.arg_max, ICP_ARG_MAX);
    assert_eq!(h.max_args, ICP_MAX_ARGS);
    assert_eq!(h.prog_max, ICP_PROG_MAX);
    assert_eq!(h.max_services, ICP_MAX_SERVICES);
}

#[test]
fn icp_contract_pins() {
    // The shipped host test's surface, plus the ordering and bound edges.
    let c = pin(b"23 tcp /bin/telnetd\n", 0, None, 1);
    let r = icp_reference(&c.text);
    assert_eq!(r.svc[0].port, 23);
    assert_eq!(r.svc[0].proto, "tcp");
    assert_eq!(r.svc[0].prog, "/bin/telnetd");
    assert_eq!(r.svc[0].nargs, 1);
    assert_eq!(r.svc[0].args[0], "/bin/telnetd");
    let c = pin(b"80 TCP /bin/httpd -r /www\n", 0, None, 1);
    let r = icp_reference(&c.text);
    assert_eq!(r.svc[0].nargs, 3);
    assert_eq!(r.svc[0].args[1], "-r");
    assert_eq!(r.svc[0].args[2], "/www");
    pin(b"# comment\n\n   23   tcp   /bin/telnetd   # inline\n\t\n", 0, None, 1);
    pin(b"23 tcp /bin/telnetd\n80 tcp /bin/httpd\n", 0, None, 2);
    pin(b"", 0, None, 0);
    pin(b"23 tcp /bin/telnetd", 0, None, 1); // no trailing terminator
    pin(b"23\ttcp\t/bin/telnetd\n", 0, None, 1); // tab separators

    // Ports: 1..65535, `strtol` semantics, duplicates.
    let bad_ports: [&[u8]; 7] = [
        b"0 tcp /bin/x\n",
        b"65536 tcp /bin/x\n",
        b"99999999999999999999 tcp /bin/x\n",
        b"x tcp /bin/x\n",
        b"23x tcp /bin/x\n",
        b"-1 tcp /bin/x\n",
        b"0x17 tcp /bin/x\n",
    ];
    for bad in bad_ports {
        pin(bad, -1, Some("bad port"), 0);
    }
    pin(b"1 tcp /bin/x\n", 0, None, 1);
    pin(b"65535 tcp /bin/x\n", 0, None, 1);
    pin(b"40000 tcp /bin/x\n", 0, None, 1);
    pin(b"+23 tcp /bin/x\n", 0, None, 1);
    pin(b"0023 tcp /bin/x\n", 0, None, 1);
    // Services parsed before a failing line stay visible in the table.
    pin(b"23 tcp /bin/a\n23 tcp /bin/b\n", -1, Some("duplicate port"), 1);

    // Field validation, in the shipped order.
    pin(b"23 tcp\n", -1, Some("need <port> <proto> <program>"), 0);
    pin(b"23\n", -1, Some("need <port> <proto> <program>"), 0);
    pin(b"0 udp /bin/x\n", -1, Some("unsupported proto (only tcp)"), 0);
    pin(b"0 tcp bin/x\n", -1, Some("program must be an absolute path"), 0);
    pin(b"23 udp /bin/x\n", -1, Some("unsupported proto (only tcp)"), 0);
    pin(b"23 tcp5 /bin/x\n", -1, Some("unsupported proto (only tcp)"), 0);
    pin(b"23 tcp bin/x\n", -1, Some("program must be an absolute path"), 0);
    pin(b"23 tcp /x a b c\n", 0, None, 1); // prog + 3 args = nargs 4
    pin(b"23 tcp /x a b c d\n", -1, Some("too many args"), 0);
    pin(b"23 tcp /x a b c d e\n", -1, Some("too many args"), 0);
    pin(b"1 tcp /a\n2 tcp /b\n3 tcp /c\n4 tcp /d\n", 0, None, 4);
    pin(
        b"1 tcp /a\n2 tcp /b\n3 tcp /c\n4 tcp /d\n5 tcp /e\n",
        -1,
        Some("too many services"),
        4,
    );
    // The capacity check comes before the field validation.
    pin(
        b"1 tcp /a\n2 tcp /b\n3 tcp /c\n4 tcp /d\n0 udp bin/x\n",
        -1,
        Some("too many services"),
        4,
    );
    // 17 fields: the tokenizer caps at 16.
    pin(
        b"23 tcp /x a b c d e f g h i j k l m n\n",
        -1,
        Some("too many fields"),
        0,
    );

    // Line bound: 199 bytes parse (a pure comment), 200 reject.
    pin(&pad(b"# ", b'a', 197, b"\n"), 0, None, 0);
    pin(&pad(b"# ", b'a', 198, b"\n"), -1, Some("line too long"), 0);
    // `args[0] == prog`, so a program path is also bounded by the 32-byte
    // arg limit; the 64-byte path check only fires past it.
    pin(&pad(b"23 tcp /", b'p', 30, b"\n"), 0, None, 1); // path 31
    pin(&pad(b"23 tcp /", b'p', 31, b"\n"), -1, Some("arg too long"), 0); // path 32
    pin(&pad(b"23 tcp /", b'p', 62, b"\n"), -1, Some("arg too long"), 0); // path 63
    pin(&pad(b"23 tcp /", b'p', 63, b"\n"), -1, Some("program path too long"), 0); // path 64
    // Arg bound: 31 bytes store, 32 reject.
    pin(&pad(b"23 tcp /x ", b'a', 31, b"\n"), 0, None, 1);
    pin(&pad(b"23 tcp /x ", b'a', 32, b"\n"), -1, Some("arg too long"), 0);
}

#[test]
fn icp_high_bit_and_terminators() {
    // A2-1246: every byte with the high bit set, CR / LF / CRLF.
    pin(&highbit(b"23 tcp /bin/telnetd\n"), 0, None, 1);
    pin(&highbit(b"23 tcp /bin/msh\r80 tcp /bin/httpd\r"), 0, None, 2);
    pin(&highbit(b"# comment\r23 tcp /bin/msh\r"), 0, None, 1);
    pin(&highbit(b"23 tcp /bin/msh\r\n"), 0, None, 1);
    pin(&highbit(b"23\xa0tcp\xa0/bin/telnetd\n"), 0, None, 1);
    pin(&highbit(b"23 TCP /bin/msh a b\n"), 0, None, 1);
    pin(b"23 tcp /bin/msh\r", 0, None, 1);
    pin(b"23 tcp /bin/msh\r\n80 tcp /bin/httpd\r\n", 0, None, 2);
    pin(b"23 tcp /bin/msh\r\n\r\n# c\r\n", 0, None, 1);
    pin(&highbit(b"23 udp /bin/x\n"), -1, Some("unsupported proto (only tcp)"), 0);
    pin(&highbit(b"23 tcp bin/x\n"), -1, Some("program must be an absolute path"), 0);
    // A high-bit NUL (0x80) masks to an embedded 0x00 and truncates the
    // C-string view of the line.
    let c = pin(b"23 tcp /bin/msh\x80 80 tcp /x\n", 0, None, 1);
    let r = icp_reference(&c.text);
    assert_eq!(r.svc[0].prog, "/bin/msh");
    assert_eq!(r.svc[0].nargs, 1);
    pin(b"23 tcp \x80\n", -1, Some("need <port> <proto> <program>"), 0);
    pin(b"23 tcp /x\r\x80\n80 tcp /y\n", 0, None, 2);
}

#[test]
fn icp_mutation_negative_controls() {
    // Every mutation is a semantic failure with an exact signature.
    expect(&IcpCase::new(&highbit(b"23 tcp /bin/msh\n")), IcpMut::MaskDrop, "icp:parse");
    expect(
        &IcpCase::new(b"23 tcp /bin/msh\r80 tcp /bin/httpd\r"),
        IcpMut::CRNotTerm,
        "icp:svc",
    );
    expect(
        &IcpCase::new(&pad(b"", b' ', 199, b"\n")),
        IcpMut::LineCapTight,
        "icp:parse",
    );
    expect(
        &IcpCase::new(b"23 tcp /bin/msh # c\n"),
        IcpMut::HashDollar,
        "icp:svc",
    );
    expect(&IcpCase::new(b"80 TCP /bin/httpd\n"), IcpMut::ProtoUpper, "icp:parse");
    expect(&IcpCase::new(b"23 tcp bin/x\n"), IcpMut::AbsLoose, "icp:parse");
    expect(&IcpCase::new(b"0 tcp /bin/x\n"), IcpMut::PortZero, "icp:parse");
    expect(&IcpCase::new(b"65536 tcp /bin/x\n"), IcpMut::PortTop, "icp:parse");
    expect(
        &IcpCase::new(b"23 tcp /bin/a\n23 tcp /bin/b\n"),
        IcpMut::DupMiss,
        "icp:parse",
    );
    expect(
        &IcpCase::new(b"1 tcp /a\n2 tcp /b\n3 tcp /c\n4 tcp /d\n"),
        IcpMut::SvcCapEarly,
        "icp:parse",
    );
    expect(
        &IcpCase::new(&pad(b"23 tcp /x ", b'a', 31, b"\n")),
        IcpMut::ArgCapEarly,
        "icp:parse",
    );
    expect(
        &IcpCase::new(&pad(b"23 tcp /", b'p', 62, b"\n")),
        IcpMut::ProgCapEarly,
        "icp:err",
    );
    expect(&IcpCase::new(b"23 tcp /bin/msh\n"), IcpMut::NargsOff, "icp:svc");
    expect(
        &IcpCase::new(b"23 tcp /bin/msh -x\n"),
        IcpMut::ArgvShift,
        "icp:svc",
    );
    expect(&IcpCase::new(b"23 tcp /bin/msh\n"), IcpMut::ProtoStore, "icp:svc");
    expect(
        &IcpCase::new(b"\n23 tcp /bin/msh\n"),
        IcpMut::BlankReject,
        "icp:parse",
    );
    expect(
        &IcpCase::new(b"23 tcp /x a b c d e f\n"),
        IcpMut::TokArray8,
        "icp:err",
    );
}

#[test]
fn icp_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1274)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("icp_shrink"),
        icp_gen(),
        |c: &IcpCase| c.in_support(),
        |c: &IcpCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("icp_mutate"),
        icp_gen(),
        |c: &IcpCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn icp_property() {
    let config = Config::default()
        .name("icp_cases")
        .seed(0xA2_1275)
        .tests(80)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, icp_gen(), |case: IcpCase| {
        pass(&case);
    });
    assert!(report.passed(), "inetd_conf_parse property failed:\n{report}");
}

#[test]
fn icp_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("icp_mutation")
        .seed(0xA2_1276)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, icp_gen(), |case: IcpCase| {
        let res = run_icp_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "icp:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("icp:")),
        "witness signatures: {signatures:?}"
    );
    assert!(
        signatures.iter().any(|s| *s == "icp:parse"),
        "the primary mutation must be witnessed as icp:parse: {signatures:?}"
    );
}
