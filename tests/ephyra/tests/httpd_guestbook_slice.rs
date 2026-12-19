//! A2-1220: ROCK Slice 28 `httpd_guestbook` — the `wozix.org` `httpd`
//! `/status` and `/guestbook` input-sanitization, framing and persistence
//! invariants, differential against an independent Rust reference
//! specification with four header mutations plus the recorded append-cap
//! mutation.

use a2_ephyra_adapter::case::{HGB_SNAP, HttpdCase, HttpdOp, httpd_gen};
use a2_ephyra_adapter::httpd_guestbook::{
    HgbMut, diff_report, run_httpd, run_httpd_clean,
};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn hreq(method: &str, target: &str, version: &str, headers: &[(&str, &str)], body: &[u8]) -> HttpdOp {
    let mut v = Vec::new();
    v.extend_from_slice(method.as_bytes());
    v.push(b' ');
    v.extend_from_slice(target.as_bytes());
    v.push(b' ');
    v.extend_from_slice(version.as_bytes());
    v.extend_from_slice(b"\r\n");
    for (k, val) in headers {
        v.extend_from_slice(k.as_bytes());
        v.extend_from_slice(b": ");
        v.extend_from_slice(val.as_bytes());
        v.extend_from_slice(b"\r\n");
    }
    v.extend_from_slice(b"\r\n");
    v.extend_from_slice(body);
    HttpdOp::Request { bytes: v }
}

fn hpost(body: &[u8]) -> HttpdOp {
    let cl = body.len().to_string();
    hreq(
        "POST",
        "/guestbook",
        "HTTP/1.0",
        &[
            ("Content-Length", &cl),
            ("Content-Type", "application/x-www-form-urlencoded"),
        ],
        body,
    )
}

fn hget(target: &str) -> HttpdOp {
    hreq("GET", target, "HTTP/1.0", &[], b"")
}

fn hcase(seed: &[u8], ops: Vec<HttpdOp>) -> HttpdCase {
    HttpdCase {
        ticks0: 120,
        snap: [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12],
        seed: seed.to_vec(),
        ops,
    }
}

fn pass(case: &HttpdCase) {
    match run_httpd(case, HgbMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!(
                    "clean case failed: {r:?}\n{}",
                    diff_report(case).unwrap_or_default()
                );
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn hgb_parity_pins() {
    // An empty book.
    pass(&hcase(&[], vec![hget("/guestbook")]));
    // Hostile entries: metacharacters, controls, high bytes.
    pass(&hcase(
        b"a<b>&\"c\nplain\nd\xff\x80\x01\tz\n",
        vec![hget("/guestbook"), hget("/guestbook")],
    ));
    // A book with no trailing newline and an entry split at the window.
    pass(&hcase(b"no newline at all", vec![hget("/guestbook")]));
    // A stored post, then a read-back.
    pass(&hcase(
        &[],
        vec![
            hpost(b"name=ab&message=cd"),
            hget("/guestbook"),
        ],
    ));
    // Encoded metacharacters survive decode and get escaped on render.
    pass(&hcase(
        &[],
        vec![
            hpost(b"name=%3c%26%22%3e&message=a+b%0Ac%7fd"),
            hget("/guestbook"),
        ],
    ));
    // Boundary lengths: name 23 ok, 24 refused; message 63 ok, 64 refused.
    let name23 = "n".repeat(23);
    let name24 = "n".repeat(24);
    let msg63 = "m".repeat(63);
    let msg64 = "m".repeat(64);
    pass(&hcase(
        &[],
        vec![hpost(format!("name={name23}&message=x").as_bytes())],
    ));
    pass(&hcase(
        &[],
        vec![hpost(format!("name={name24}&message=x").as_bytes())],
    ));
    pass(&hcase(
        &[],
        vec![hpost(format!("name=x&message={msg63}").as_bytes())],
    ));
    pass(&hcase(
        &[],
        vec![hpost(format!("name=x&message={msg64}").as_bytes())],
    ));
    // Near-full book: the append is refused with 507.
    let full = vec![b'x'; 1799];
    pass(&hcase(
        &full,
        vec![hpost(b"name=a&message=b"), hget("/guestbook")],
    ));
    // Oversized body (> 512) is refused before decoding.
    let big = "b".repeat(600);
    pass(&hcase(
        &[],
        vec![hpost(format!("name=a&message={big}").as_bytes())],
    ));
    // Decoding errors: missing fields, duplicates, bad percent escapes.
    for body in [
        &b"name=x"[..],
        b"message=x",
        b"name=&message=x",
        b"name=x&message=",
        b"name=a&message=b&name=c",
        b"name=a&message=b&message=c",
        b"name=a&message=%",
        b"name=a&message=%4",
        b"name=a&message=%ZZ",
        b"namelonger=x&message=y",
        b"x=y&name=a&message=b",
        b"name=a&message=b&",
    ] {
        pass(&hcase(&[], vec![hpost(body)]));
    }
    // Route and framing:
    for (method, target, version) in [
        ("GET", "/..", "HTTP/1.0"),
        ("GET", "/a/../b", "HTTP/1.0"),
        ("GET", "/nope", "HTTP/1.0"),
        ("PUT", "/status", "HTTP/1.0"),
        ("POST", "/status", "HTTP/1.0"),
        ("GET", "/status", "HTTP/1.1"),
        ("GET", "/", "HTTP/1.0"),
        ("GET", "/metrics", "HTTP/1.0"),
    ] {
        pass(&hcase(&[], vec![hreq(method, target, version, &[], b"")]));
    }
    // A POST without the form content type, and one without a body.
    pass(&hcase(
        &[],
        vec![hreq(
            "POST",
            "/guestbook",
            "HTTP/1.0",
            &[
                ("Content-Length", "13"),
                ("Content-Type", "text/plain"),
            ],
            b"name=a&message=b",
        )],
    ));
    pass(&hcase(
        &[],
        vec![hreq("POST", "/guestbook", "HTTP/1.0", &[], b"name=a&message=b")],
    ));
    // HEAD trims to the header terminator.
    pass(&hcase(
        b"entry\n",
        vec![hreq("HEAD", "/guestbook", "HTTP/1.0", &[], b"")],
    ));
    // Rate window: the seventh post inside a minute is 429, the next
    // minute is fresh again.
    let mut ops = Vec::new();
    for i in 0..7 {
        ops.push(hpost(format!("name=a{i}&message=b").as_bytes()));
    }
    ops.push(HttpdOp::Tick { ticks: 60 });
    ops.push(hpost(b"name=a7&message=b"));
    pass(&hcase(&[], ops));
    // A status page with edge counters (the host `unsigned long` branch).
    pass(&HttpdCase {
        ticks0: 3_600,
        snap: [64, 60, u32::MAX as u64, 77, 1, 2, 3, 4, 1, 9, 0, u64::MAX],
        seed: b"one\n".to_vec(),
        ops: vec![hget("/status"), hget("/")],
    });
}

#[test]
fn hgb_fixed_spec_pins() {
    use a2_ephyra_adapter::httpd_guestbook::{RefEvent, RefOut, ref_run};
    fn contains(hay: &[u8], needle: &[u8]) -> bool {
        hay.windows(needle.len()).any(|w| w == needle)
    }
    // A2-1227 counters: a successful POST is a post, not a reject; the
    // /status page renders the fixed triple.
    let ok_post = hcase(&[], vec![hpost(b"name=a&message=b"), hget("/status")]);
    pass(&ok_post);
    let big = "m".repeat(70);
    let err_post = hcase(
        &[],
        vec![hpost(format!("name=x&message={big}").as_bytes()), hget("/status")],
    );
    pass(&err_post);
    // A2-1227 tail-trim: 192 bytes is whole; 193 bytes trims and banners;
    // a window starting mid-entry skips exactly the partial line.
    let short_seed = vec![b'x'; 192];
    let short = hcase(&short_seed, vec![hget("/guestbook")]);
    pass(&short);
    let mut boundary_seed = vec![b'\n'];
    boundary_seed.extend(vec![b'x'; 192]);
    let boundary = hcase(&boundary_seed, vec![hget("/guestbook")]);
    pass(&boundary);
    let mut partial_seed = vec![b'y', b'\n'];
    partial_seed.extend(vec![b'x'; 191]);
    let partial = hcase(&partial_seed, vec![hget("/guestbook")]);
    pass(&partial);
    // The reference spec itself must carry the fixed decisions.
    let check = |c: &HttpdCase, want_trunc: bool, want_first: &[u8]| {
        let refs = ref_run(c).expect("ref");
        let run = refs
            .iter()
            .find_map(|e| match e {
                RefEvent::Req(r) if r.markers => Some(r),
                _ => None,
            })
            .expect("guestbook ref");
        assert_eq!(run.trunc, want_trunc, "trunc flag");
        assert_eq!(
            run.entries.first().map(|e| e.as_slice()),
            Some(want_first),
            "first entry"
        );
        assert!(matches!(run.o, RefOut::Ok(_)), "rendered");
    };
    check(&short, false, &vec![b'x'; 192]);
    check(&boundary, true, &vec![b'x'; 192]);
    check(&partial, true, &vec![b'x'; 191]);
    // Counters in the /status body: the fixed wording.
    let refs = ref_run(&ok_post).expect("ref");
    let rendered = refs.iter().any(|e| match e {
        RefEvent::Req(r) => match &r.o {
            RefOut::Ok(b) => contains(b, b"1 posts, 0 refused"),
            _ => false,
        },
        _ => false,
    });
    assert!(rendered, "the /status response must render the fixed counters");
    let refs = ref_run(&err_post).expect("ref");
    let rendered = refs.iter().any(|e| match e {
        RefEvent::Req(r) => match &r.o {
            RefOut::Ok(b) => contains(b, b"0 posts, 1 refused"),
            _ => false,
        },
        _ => false,
    });
    assert!(rendered, "a refused post must render as a reject only");
}

#[test]
fn hgb_mutation_negative_controls() {
    // Escaping dropped: raw metacharacters reach the page.
    let esc = hcase(
        b"<script>alert(1)</script>\n",
        vec![hget("/guestbook")],
    );
    pass(&esc);
    let r = run_httpd(&esc, HgbMut::DropEscape).expect("run");
    assert!(!r.passed, "DropEscape must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("hgb:safety"), "{r:?}");

    // Oversized name silently truncated instead of 413.
    let name24 = "n".repeat(24);
    let over = hcase(&[], vec![hpost(format!("name={name24}&message=x").as_bytes())]);
    pass(&over);
    let r = run_httpd(&over, HgbMut::TruncateOverlong).expect("run");
    assert!(!r.passed, "TruncateOverlong must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("hgb:decode"), "{r:?}");

    // Rate cap disabled: the seventh post is accepted.
    let mut ops = Vec::new();
    for i in 0..7 {
        ops.push(hpost(format!("name=a{i}&message=b").as_bytes()));
    }
    let rate = hcase(&[], ops);
    pass(&rate);
    let r = run_httpd(&rate, HgbMut::NoRate).expect("run");
    assert!(!r.passed, "NoRate must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("hgb:rate"), "{r:?}");

    // Traversal refusal disabled.
    let trav = hcase(&[], vec![hget("/a/../b")]);
    pass(&trav);
    let r = run_httpd(&trav, HgbMut::NoTraversal).expect("run");
    assert!(!r.passed, "NoTraversal must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("hgb:parse"), "{r:?}");

    // A2-1227 counters conflated again: a successful post is a reject.
    let post = hcase(&[], vec![hpost(b"name=a&message=b")]);
    pass(&post);
    let r = run_httpd(&post, HgbMut::CounterConflate).expect("run");
    assert!(!r.passed, "CounterConflate must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("hgb:counters"), "{r:?}");

    // A2-1227 boundary byte ignored: a boundary-start window loses its
    // first entry.
    let mut boundary_seed = vec![b'\n'];
    boundary_seed.extend(vec![b'x'; 192]);
    let boundary = hcase(&boundary_seed, vec![hget("/guestbook")]);
    pass(&boundary);
    let r = run_httpd(&boundary, HgbMut::TrimAlwaysSkip).expect("run");
    assert!(!r.passed, "TrimAlwaysSkip must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("hgb:trim"), "{r:?}");

    // Append cap dropped: the book grows past 1792.
    let full = vec![b'x'; 1799];
    let cap = hcase(&full, vec![hpost(b"name=a&message=b")]);
    pass(&cap);
    let r = run_httpd(&cap, HgbMut::AppendNoCap).expect("run");
    assert!(!r.passed, "AppendNoCap must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("hgb:persist"), "{r:?}");

    // The clean replay is byte-identical for a multi-op case.
    let multi = hcase(
        b"a<b>\n",
        vec![
            hget("/guestbook"),
            hpost(b"name=x&message=y"),
            hget("/guestbook"),
            hget("/status"),
        ],
    );
    let r = run_httpd(&multi, HgbMut::Clean).expect("run");
    assert!(r.passed && r.checks.replay_ok, "{r:?}");
}

#[test]
fn hgb_shrink_candidates_are_bounded_and_smaller() {
    let c = hcase(
        b"<x>\n",
        vec![
            hget("/guestbook"),
            hpost(b"name=a&message=<b>"),
            hget("/status"),
        ],
    );
    let cands = httpd_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn hgb_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1220)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("hgb_shrink"),
        httpd_gen(),
        |c: &HttpdCase| c.in_support(),
        |c: &HttpdCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("hgb_mutate"),
        httpd_gen(),
        |c: &HttpdCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn hgb_property() {
    let config = Config::default()
        .name("hgb_cases")
        .seed(0xA2_1221)
        .tests(80)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, httpd_gen(), |case: HttpdCase| {
        pass(&case);
    });
    assert!(report.passed(), "httpd_guestbook property failed:\n{report}");
}

#[test]
fn hgb_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("hgb_mutation")
        .seed(0xA2_1222)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, httpd_gen(), |case: HttpdCase| {
        let res = run_httpd_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "hgb:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("hgb:")),
        "expected an hgb signature in {signatures:?}"
    );
}
