//! A2-1280: ROCK Slice 45 `httpd_core_parse` -- the A2-1263 revision of
//! `apps/maux/httpd_core.h` (the Wozix httpd request parser, router and
//! response formatters) against the pinned header and an independent Rust
//! reference model. Complements the `httpd_guestbook` slice, which pins
//! the A2-1234 revision through the full httpd state machine.

use a2_ephyra_adapter::case::{HcpCase, HcpOp, HcpPut, HcpSnap, hcp_gen};
use a2_ephyra_adapter::httpd_core_parse::{
    HCP_LITERALS, HcpMut, HcpRec, HCP_CORE_REL, hcp_diff_report, hcp_error, hcp_head, hcp_index,
    hcp_metrics, hcp_pins, hcp_reference, hcp_tree, run_hcp, run_hcp_clean,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &HcpCase) {
    match run_hcp(c, HcpMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!(
                    "clean case failed: {r:?}\n{}",
                    hcp_diff_report(c).unwrap_or_default()
                );
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

fn parse_case(text: &[u8]) -> HcpCase {
    HcpCase::new(vec![HcpOp::Parse { text: text.to_vec() }])
}

fn route_case(path: &[u8]) -> HcpCase {
    HcpCase::new(vec![HcpOp::Route { path: path.to_vec() }])
}

fn ci_case(s: &[u8], n: usize, lit: &[u8]) -> HcpCase {
    HcpCase::new(vec![HcpOp::Ci { s: s.to_vec(), n, lit: lit.to_vec() }])
}

fn head_case(code: i32, ctype: Option<&[u8]>, bodylen: i64, cap: i32) -> HcpCase {
    HcpCase::new(vec![HcpOp::Head {
        code,
        ctype: ctype.map(|c| c.to_vec()),
        bodylen,
        cap,
    }])
}

fn error_case(code: i32, cap: i32) -> HcpCase {
    HcpCase::new(vec![HcpOp::Error { code, cap }])
}

fn put_case(cap: i32, items: Vec<HcpPut>) -> HcpCase {
    HcpCase::new(vec![HcpOp::Put { cap, items }])
}

fn page_case(which: u8, cap: i32, hostname: Option<&[u8]>, fields: &[(usize, u64)]) -> HcpCase {
    let mut snap = HcpSnap::default();
    snap.hostname = hostname.map(|h| h.to_vec());
    for (i, v) in fields {
        snap.v[*i] = *v;
    }
    HcpCase::new(vec![HcpOp::Page { which, cap, snap }])
}

/// Assert the reference model's decision **and** that the pinned header
/// matches it.
fn pin(c: &HcpCase) -> Vec<HcpRec> {
    pass(c);
    hcp_reference(c)
}

fn parse_pin(text: &[u8], rc: i32, route: i32) -> (Vec<u8>, Vec<u8>) {
    let c = parse_case(text);
    let r = pin(&c);
    match &r[0] {
        HcpRec::Parse { rc: got, nonce: false, req, route: got_route } => {
            assert_eq!(*got, rc, "parse rc for {:?}", String::from_utf8_lossy(text));
            assert_eq!(*got_route, route, "route for {:?}", String::from_utf8_lossy(text));
            (req.method.clone(), req.path.clone())
        }
        other => panic!("parse record: {other:?}"),
    }
}

fn expect(c: &HcpCase, m: HcpMut, sig: &str) {
    let run = run_hcp(c, m).unwrap_or_else(|e| panic!("{}: run: {e}", m.tag()));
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

fn contains(hay: &[u8], needle: &[u8]) -> bool {
    hay.windows(needle.len()).any(|w| w == needle)
}

fn pad(prefix: &[u8], byte: u8, n: usize, tail: &[u8]) -> Vec<u8> {
    let mut v = prefix.to_vec();
    v.extend(std::iter::repeat(byte).take(n));
    v.extend_from_slice(tail);
    v
}

#[test]
fn hcp_pins_and_source() {
    let tree = hcp_tree().expect("A2-1263 tree");
    let pins = hcp_pins(&tree);
    for (name, ok) in &pins {
        assert!(*ok, "source pin failed: {name} in {}", tree.display());
    }
    assert_eq!(pins.len(), 6, "all six pin families must be checked");
    // The reference model's page literals are the pinned source's own
    // C string bodies, so a re-pin cannot split them.
    let src = std::fs::read_to_string(tree.join(HCP_CORE_REL)).expect("read header");
    for (name, frag) in HCP_LITERALS {
        assert!(src.contains(frag), "reference literal {name} not in the pinned source");
    }
}

#[test]
fn hcp_contract_pins() {
    // Request line: methods, paths, versions and terminators.
    assert_eq!(parse_pin(b"GET / HTTP/1.0\r\n\r\n", 0, 200), (b"GET".to_vec(), b"/".to_vec()));
    assert_eq!(
        parse_pin(b"GET /index.html HTTP/1.1\n", 0, 200),
        (b"GET".to_vec(), b"/index.html".to_vec())
    );
    parse_pin(b"HEAD /metrics HTTP/1.0\n", 0, 200);
    // The query is not part of the path.
    assert_eq!(
        parse_pin(b"GET /x?y=1 HTTP/1.0\n", 0, 404),
        (b"GET".to_vec(), b"/x".to_vec())
    );
    // The version needs a dot; minor may be empty.
    parse_pin(b"GET / HTTP/1\n", 400, 200);
    parse_pin(b"GET / HTTP/1.\n", 0, 200);
    parse_pin(b"GET / HTTP/1.10\n", 0, 200);
    // No version token at all is accepted.
    parse_pin(b"GET /", 0, 200);
    // CR ends the path scan; no space means no version.
    assert_eq!(parse_pin(b"GET /x\r\nHTTP/1.0\n", 0, 404), (b"GET".to_vec(), b"/x".to_vec()));
    // Methods are case-sensitive; everything not GET/HEAD/POST is 405.
    parse_pin(b"PUT /x HTTP/1.0\n", 405, 404);
    parse_pin(b"get / HTTP/1.0\n", 405, 200);
    parse_pin(b"DELETE / HTTP/1.0\n", 405, 200);
    // A missing leading slash is 400, a double space too (the empty
    // path then fails the route's own leading-slash check).
    parse_pin(b"GET x HTTP/1.0\n", 400, 400);
    parse_pin(b"GET  / HTTP/1.0\n", 400, 400);
    // An embedded NUL ends both the stored C-string view of the path and
    // the route's scan (the bytes after it are stored but unreadable).
    assert_eq!(
        parse_pin(b"GET /a\x00b HTTP/1.0\n", 0, 404),
        (b"GET".to_vec(), b"/a".to_vec())
    );
    // Path bound: 159 stored bytes (the slash plus 158) fit, 160 is 414.
    let ok_path = pad(b"GET /", b'a', 158, b" HTTP/1.0\n");
    let ok = parse_case(&ok_path);
    match &hcp_reference(&ok)[0] {
        HcpRec::Parse { rc, req, .. } => {
            assert_eq!(*rc, 0);
            assert_eq!(req.path.len(), 159);
        }
        other => panic!("{other:?}"),
    }
    pass(&ok);
    let big_path = pad(b"GET /", b'a', 159, b" HTTP/1.0\n");
    match &hcp_reference(&parse_case(&big_path))[0] {
        HcpRec::Parse { rc, .. } => assert_eq!(*rc, 414),
        other => panic!("{other:?}"),
    }
    pass(&parse_case(&big_path));
    // Empty text: the parser never touches the struct.
    match &hcp_reference(&parse_case(b""))[0] {
        HcpRec::Parse { rc, nonce, .. } => {
            assert_eq!(*rc, 400);
            assert!(*nonce);
        }
        other => panic!("{other:?}"),
    }
    pass(&parse_case(b""));

    // Headers are only scanned for POST.
    match &hcp_reference(&parse_case(
        b"POST /guestbook HTTP/1.0\r\nContent-Length: 5\r\n\
          Content-Type: application/x-www-form-urlencoded\r\n\r\nabcde",
    ))[0]
    {
        HcpRec::Parse { rc, req, .. } => {
            assert_eq!(*rc, 0);
            assert_eq!(req.body_off, 96);
            assert_eq!(req.body_len, 5);
            assert_eq!(req.form_type, 1);
        }
        other => panic!("{other:?}"),
    }
    pass(&parse_case(
        b"POST /guestbook HTTP/1.0\r\nContent-Length: 5\r\n\
          Content-Type: application/x-www-form-urlencoded\r\n\r\nabcde",
    ));
    for (text, want_len, want_form) in [
        (&b"POST / HTTP/1.0\r\nContent-Length: 32768\r\n\r\n"[..], -1, 0),
        (b"POST / HTTP/1.0\r\nContent-Length: abc\r\n\r\n", -1, 0),
        (b"POST / HTTP/1.0\r\nContent-Length: 32767\r\n\r\n", 32767, 0),
        (b"POST / HTTP/1.0\r\nContent-Length: 65535\r\n\r\n", -1, 0),
        (b"POST / HTTP/1.0\r\nContent-Length: 5\r\n\r\n", 5, 0),
        (b"POST / HTTP/1.0\r\ncontent-type: application/x-www-form-urlencoded\r\n\r\n", 0, 1),
        (b"POST / HTTP/1.0\r\nContent-Type: application/x-www-form-urlencode\r\n\r\n", 0, 0),
        (b"POST / HTTP/1.0\r\nContent-Type: application/x-www-form-urlencodedxx\r\n\r\n", 0, 1),
        (b"POST / HTTP/1.0\r\nContent-Length: 5", 5, 0),
    ] {
        match &hcp_reference(&parse_case(text))[0] {
            HcpRec::Parse { rc, req, .. } => {
                assert_eq!(*rc, 0, "{text:?}");
                assert_eq!(req.body_len, want_len, "{text:?}");
                assert_eq!(req.form_type, want_form, "{text:?}");
            }
            other => panic!("{other:?}"),
        }
        pass(&parse_case(text));
    }
    // A GET ignores its headers.
    match &hcp_reference(&parse_case(b"GET / HTTP/1.0\r\nContent-Length: 5\r\n\r\n"))[0] {
        HcpRec::Parse { req, .. } => {
            assert_eq!(req.body_off, 0);
            assert_eq!(req.body_len, 0);
        }
        other => panic!("{other:?}"),
    }
    pass(&parse_case(b"GET / HTTP/1.0\r\nContent-Length: 5\r\n\r\n"));

    // Routing: built-ins, traversal anywhere, percent-decoding absent.
    for (path, want) in [
        (&b"/"[..], 200),
        (b"/index.html", 200),
        (b"/metrics", 200),
        (b"/status", 200),
        (b"/guestbook", 200),
        (b"/x", 404),
        (b"/..", 403),
        (b"/a/../b", 403),
        (b"/a..b", 403),
        (b"/a.b", 404),
        (b"/%2e%2e", 404),
        (b"//", 404),
        (b"/INDEX.HTML", 404),
        (b"", 400),
        (b"a", 400),
        (b"/a\x00..", 404),
    ] {
        match &hcp_reference(&route_case(path))[0] {
            HcpRec::Route { rc } => assert_eq!(*rc, want, "{:?}", String::from_utf8_lossy(path)),
            other => panic!("{other:?}"),
        }
        pass(&route_case(path));
    }

    // httpd_ci: prefix match with the n bound.
    for (s, n, lit, want) in [
        (&b"content-length:"[..], 15, &b"content-length:"[..], 1),
        (b"CONTENT-LENGTH: 5", 15, b"content-length:", 1),
        (b"content-length: 5", 15, b"content-length:", 1),
        (b"content", 7, b"content-length:", 0),
        (b"content-length:", 0, b"content-length:", 0),
        (b"ab", 1, b"ab", 0),
        (b"ab", 1, b"a", 1),
        (b"", 0, b"", 1),
    ] {
        match &hcp_reference(&ci_case(s, n, lit))[0] {
            HcpRec::Ci { rc } => assert_eq!(*rc, want, "{:?}", String::from_utf8_lossy(s)),
            other => panic!("{other:?}"),
        }
        pass(&ci_case(s, n, lit));
    }

    // Framing.
    let (rc, bytes) = hcp_head(200, None, 0, 128);
    assert_eq!(
        &bytes[..bytes.len() - 1],
        b"HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 0\r\n\
          Connection: close\r\n\r\n"
    );
    assert_eq!(*bytes.last().unwrap(), 0, "the visible bytes end in the terminator");
    assert_eq!(rc as usize, bytes.len() - 1);
    pass(&head_case(200, None, 0, 128));
    let (_, bytes) = hcp_head(404, Some(b"text/html"), 1234, 512);
    assert!(bytes.starts_with(b"HTTP/1.0 404 Not Found\r\nContent-Type: text/html\r\n"));
    assert!(contains(&bytes, b"Content-Length: 123"), "{}", String::from_utf8_lossy(&bytes));
    pass(&head_case(404, Some(b"text/html"), 1234, 512));
    let (_, bytes) = hcp_head(418, None, 0, 256);
    assert!(bytes.starts_with(b"HTTP/1.0 418 Error\r\n"));
    pass(&head_case(418, None, 0, 256));
    let (_, bytes) = hcp_head(200, None, -1, 256);
    assert!(contains(&bytes, b"Content-Length: 18446744073709551615"));
    pass(&head_case(200, None, -1, 256));
    // Bounds: a truncated head keeps cap bytes, the last one the NUL.
    let (rc, bytes) = hcp_head(200, None, 0, 1);
    assert!(rc > 1);
    assert_eq!(bytes, vec![0u8]);
    pass(&head_case(200, None, 0, 1));
    let (rc, bytes) = hcp_head(200, None, 0, 0);
    assert!(rc > 1);
    assert!(bytes.is_empty());
    pass(&head_case(200, None, 0, 0));
    let (rc, bytes) = hcp_head(200, None, 0, 40);
    assert!(rc as usize > bytes.len());
    assert_eq!(bytes.len(), 40);
    pass(&head_case(200, None, 0, 40));

    let (rc, bytes) = hcp_error(404, 256);
    let body =
        b"<html><body><h1>404 Not Found</h1><p>Served by a 1983 Apple IIe (Wozix).</p></body></html>\n";
    let (_, head) = hcp_head(404, Some(b"text/html"), body.len() as i64, 256);
    let n = head.len() - 1;
    assert_eq!(&bytes[..n], &head[..n], "the head bytes are the head's own");
    assert_eq!(&bytes[n..n + body.len()], &body[..], "the body follows the head");
    assert_eq!(rc as usize, n + body.len());
    // The function does not NUL-terminate after the body; the stale cap
    // byte is what the caller sees, exactly as the harness seeds it.
    assert_eq!(bytes.len(), n + body.len() + 1);
    assert_eq!(*bytes.last().unwrap(), 0x5A);
    pass(&error_case(404, 256));
    // A too-small cap returns 0 and leaves the head only.
    let (rc, bytes) = hcp_error(400, 64);
    assert_eq!(rc, 0);
    assert_eq!(bytes.len(), 64);
    pass(&error_case(400, 64));
    let (rc, _) = hcp_error(403, 300);
    assert!(rc > 0);
    pass(&error_case(403, 300));

    // The formatter sequences.
    for (items, want) in [
        (vec![HcpPut::U(0)], &b"0"[..]),
        (vec![HcpPut::U(57)], b"57"),
        (vec![HcpPut::U(1_000_000_000)], b"1000000000"),
        (vec![HcpPut::U(u64::MAX)], b"18446744073709551615"),
        (vec![HcpPut::U(4_294_967_296)], b"4294967296"),
        (vec![HcpPut::S(b"abc".to_vec()), HcpPut::C(b'x')], b"abcx"),
        (vec![HcpPut::S(b"a\x00b".to_vec())], b"a"),
    ] {
        let c = put_case(64, items);
        match &hcp_reference(&c)[0] {
            HcpRec::Put { rc, bytes } => {
                assert_eq!(&bytes[..bytes.len() - 1], want, "{rc}");
            }
            other => panic!("{other:?}"),
        }
        pass(&c);
    }
    let (rc, bytes) = {
        let c = put_case(3, vec![HcpPut::S(b"abcdef".to_vec())]);
        match &hcp_reference(&c)[0] {
            HcpRec::Put { rc, bytes } => (*rc, bytes.clone()),
            other => panic!("{other:?}"),
        }
    };
    assert_eq!(rc, 6);
    assert_eq!(bytes, vec![b'a', b'b', 0]);
    pass(&put_case(3, vec![HcpPut::S(b"abcdef".to_vec())]));

    // Pages: the byte-unit invariants (A2-1250) and the counters.
    let m = page_case(0, 2048, None, &[(0, 6000), (1, 8), (2, 3), (3, 7)]);
    let (rc, bytes) = match &hcp_reference(&m)[0] {
        HcpRec::Page { rc, bytes } => (*rc, bytes.clone()),
        other => panic!("{other:?}"),
    };
    assert!(rc > 0 && rc as usize == bytes.len() - 1);
    let text = String::from_utf8_lossy(&bytes);
    assert!(text.contains("apple2_uptime_seconds 100\n"), "{text}");
    assert!(text.contains("apple2_ramworks_banks_used 5\n"), "{text}");
    assert!(text.contains("apple2_syscalls_total 7\n"), "{text}");
    pass(&m);
    let mt = match &hcp_reference(&page_case(0, 64, None, &[]))[0] {
        HcpRec::Page { rc, bytes } => (*rc, bytes.len()),
        other => panic!("{other:?}"),
    };
    assert_eq!(mt, (-1, 64));
    pass(&page_case(0, 64, None, &[]));
    let idx = page_case(1, 2048, None, &[(2, 3), (14, 4096), (11, 1)]);
    let (_, bytes) = match &hcp_reference(&idx)[0] {
        HcpRec::Page { rc, bytes } => (*rc, bytes.clone()),
        other => panic!("{other:?}"),
    };
    let text = String::from_utf8_lossy(&bytes);
    assert!(text.contains("host apple2e"), "{text}");
    assert!(text.contains("1 process</p>"), "{text}");
    assert!(text.contains("4096 B</li>"), "the A2-1250 tmpfs unit: {text}");
    assert!(text.contains("192 KiB bank RAM free"), "{text}");
    pass(&idx);
    let idx2 = page_case(1, 2048, Some(b"wozix"), &[(11, 2)]);
    let (_, bytes) = match &hcp_reference(&idx2)[0] {
        HcpRec::Page { rc, bytes } => (*rc, bytes.clone()),
        other => panic!("{other:?}"),
    };
    let text = String::from_utf8_lossy(&bytes);
    assert!(text.contains("host wozix"), "{text}");
    assert!(text.contains("processes"), "{text}");
    pass(&idx2);
}

#[test]
fn hcp_mutation_negative_controls() {
    // Every mutation is a semantic failure on its witness: the build must
    // succeed (gcc -Wall -Wextra -Werror) and the differential must fail.
    expect(&parse_case(b"DELETE / HTTP/1.0\n"), HcpMut::MethodCap, "hcp:parse");
    let long_path = pad(b"GET /", b'a', 159, b" HTTP/1.0\n");
    expect(&parse_case(&long_path), HcpMut::PathCap, "hcp:parse");
    expect(&parse_case(b"GET /x?y=1 HTTP/1.0\n"), HcpMut::QueryKeep, "hcp:req");
    expect(&parse_case(b"GET / HTTP/1\n"), HcpMut::VersionNoDot, "hcp:parse");
    expect(&parse_case(b"GET / HTTP/1.0\n"), HcpMut::VersionPrefix, "hcp:parse");
    expect(&parse_case(b"GET / HTTP/1.0\n"), HcpMut::MethodCase, "hcp:parse");
    expect(
        &parse_case(b"POST / HTTP/1.0\r\nContent-Length: 32768\r\n\r\n"),
        HcpMut::CLBound,
        "hcp:req",
    );
    expect(
        &parse_case(b"POST / HTTP/1.0\r\nContent-Length: 5\r\n\r\n"),
        HcpMut::CLLen,
        "hcp:req",
    );
    expect(
        &parse_case(b"POST / HTTP/1.0\r\nContent-Type: application/x-www-form-urlencode\r\n\r\n"),
        HcpMut::FormEq,
        "hcp:req",
    );
    expect(
        &parse_case(b"POST / HTTP/1.0\r\nContent-Length: 0\r\n\r\n"),
        HcpMut::BodyOff,
        "hcp:req",
    );
    expect(&error_case(403, 256), HcpMut::ReasonForbid, "hcp:frame");
    expect(&error_case(418, 256), HcpMut::ReasonUnknown, "hcp:frame");
    expect(&head_case(200, None, 0, 128), HcpMut::HeadProto, "hcp:frame");
    expect(&head_case(200, None, 0, 128), HcpMut::TypeDefault, "hcp:frame");
    expect(
        &put_case(64, vec![HcpPut::U(57)]),
        HcpMut::PutuTen,
        "hcp:put",
    );
    expect(
        &put_case(64, vec![HcpPut::U(57)]),
        HcpMut::PutuPush,
        "hcp:put",
    );
    expect(&route_case(b"/.."), HcpMut::RouteDot, "hcp:route");
    expect(&route_case(b"/"), HcpMut::RouteRoot, "hcp:route");
    expect(&page_case(1, 1024, None, &[(2, 3)]), HcpMut::IndexUnit, "hcp:page");
    expect(&page_case(1, 1024, None, &[]), HcpMut::TmpfsUnit, "hcp:page");
    expect(&error_case(404, 256), HcpMut::WozixError, "hcp:frame");
    expect(&page_case(0, 2048, None, &[(0, 30)]), HcpMut::MetricsTick, "hcp:page");
    expect(&ci_case(b"ab", 1, b"ab"), HcpMut::CiBound, "hcp:ci");
    expect(&parse_case(b"GET x HTTP/1.0\n"), HcpMut::PathLead, "hcp:parse");
    expect(
        &parse_case(b"GET / HTTP/1.0\r\nContent-Length: 5\r\n\r\n"),
        HcpMut::HeaderPost,
        "hcp:req",
    );
}

#[test]
fn hcp_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1280)
        .tests(60)
        .budget(Duration::from_secs(180))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("hcp_shrink"),
        hcp_gen(),
        |c: &HcpCase| c.in_support(),
        |c: &HcpCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("hcp_mutate"),
        hcp_gen(),
        |c: &HcpCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn hcp_property() {
    let config = Config::default()
        .name("hcp_cases")
        .seed(0xA2_1281)
        .tests(80)
        .budget(Duration::from_secs(900))
        .timeout(Duration::from_secs(1200))
        .no_regressions();
    let report = check(&config, hcp_gen(), |case: HcpCase| {
        pass(&case);
    });
    assert!(report.passed(), "httpd_core_parse property failed:\n{report}");
}

#[test]
fn hcp_mutation_search_finds_the_witness() {
    // The primary mutation is the lower-case `GET` match; any accepted
    // GET (rc 0) must fail the parse check as 405 once mutated.
    let config = Config::default()
        .name("hcp_mutation")
        .seed(0xA2_1282)
        .tests(80)
        .budget(Duration::from_secs(900))
        .timeout(Duration::from_secs(1200))
        .failures(2)
        .no_regressions();
    let report = check(&config, hcp_gen(), |case: HcpCase| {
        let res = run_hcp_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "hcp:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("hcp:")),
        "witness signatures: {signatures:?}"
    );
    assert!(
        signatures.iter().any(|s| *s == "hcp:parse"),
        "the primary mutation must be witnessed as hcp:parse: {signatures:?}"
    );
    // The reference model itself agrees with the two page formatters it
    // was transcribed from (smoke the public entry points).
    let snap = HcpSnap::default();
    let (mrc, mbytes) = hcp_metrics(&snap, 2048);
    assert!(mrc > 0 && mrc as usize == mbytes.len() - 1);
    let (irc, ibytes) = hcp_index(&snap, 2048);
    assert!(irc > 0 && irc as usize == ibytes.len() - 1);
}
