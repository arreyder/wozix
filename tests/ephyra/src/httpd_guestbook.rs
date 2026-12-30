//! ROCK-P2 Slice 28 `httpd_guestbook` (A2-1220): the `wozix.org` `httpd`
//! request parser, form decoder, guestbook persistence and HTML renderer
//! (`apps/maux/httpd_core.h` + `apps/maux/httpd.c` from the read-only
//! A2-1234 worktree, re-pinned by A2-1244 to the A2-1227/A2-1234 fixed
//! counters and reachable tail-trim; `$A2_HTTPD_H`/`$A2_HTTPD_C`
//! override), differential against an independent Rust reference
//! specification.
//!
//! The host harness compiles the pinned header with a deterministic mock
//! guestbook file and a transcription of `respond()`'s guestbook path
//! (parse -> body checks -> route -> form decode -> rate window ->
//! bounded append -> render), then prints one record per operation: the
//! parse fields, the decoder result, the whole response bytes, the file
//! state (length + FNV-1a + tail), the request counters and the rate
//! state. The Rust reference replays the same script and every one of
//! those records must match.
//!
//! Independent invariants on top of parity: rendered entry text is
//! strictly HTML-escaped (`<li>` spans contain no raw `<`, `>`, `"`,
//! `&`, control or high-bit bytes), the stored line and the book are
//! bounded (name 23 chars, message 63, line 96, append target 1792), an
//! oversized body is refused with 413 and leaves the book untouched, and
//! a refused append never changes the file.
//!
//! Named mutations: `DropEscape` (no `&`/`<`/`>`/`"` entities),
//! `TruncateOverlong` (silently truncates a 413 instead of refusing),
//! `NoRate` (the six-per-minute cap), `NoTraversal` (the route's `..`
//! refusal), plus `AppendNoCap` on the recorded mock (`httpd.c`'s
//! `n + len > cap` guard).

use crate::case::{HGB_SNAP, HttpdCase, HttpdOp};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// Every pinned constant the reference and the checks depend on.
pub const HTTPD_OK: i64 = 200;
pub const HTTPD_BADREQ: i64 = 400;
pub const HTTPD_FORBID: i64 = 403;
pub const HTTPD_NOTFOUND: i64 = 404;
pub const HTTPD_METHOD: i64 = 405;
pub const HTTPD_TOOBIG: i64 = 413;
pub const HTTPD_CTYPE: i64 = 415;
pub const HTTPD_TOOMANY: i64 = 429;
pub const HTTPD_ERROR: i64 = 500;
pub const HTTPD_FULL: i64 = 507;
pub const POST_MAX: i64 = 512;
pub const NAME_MAX: usize = 24;
pub const MSG_MAX: usize = 64;
pub const LINE_MAX: usize = 96;
pub const GUEST_MAX: usize = 2048;
pub const GUEST_TAIL: usize = 192;
pub const RATE_LIMIT: u64 = 6;
pub const REQ_MAX: i64 = 1792;
pub const OUT_MAX: i64 = 1792;
pub const BODY_CAP: i64 = OUT_MAX - 128; // 1664
/// The append call in `respond()` passes `HTTPD_OUT_MAX`, so the
/// effective book capacity is 1792, not 2048.
pub const APPEND_CAP: i64 = OUT_MAX;
const FORMCT: &[u8] = b"application/x-www-form-urlencoded";

/// `apps/maux/httpd_core.h` from the read-only A2-1234 worktree.
pub const HTTPDH_REV: &str = "14ee7b0866b64c477ab506ad6a154a0cb40515c2";
fn httpdh_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/httpd_core.h", sha: "f750f5bdeb2b9d1323e9fbbeac6b7a4e246794fb4122c2ee29c8c93220be65f8" },
    ]
}
pub fn httpdh_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_HTTPDH_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1234")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, HTTPDH_REV, &httpdh_files())
}
pub fn httpdh_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/httpd_core.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/httpd_core.h")).unwrap_or_default()) == "f750f5bdeb2b9d1323e9fbbeac6b7a4e246794fb4122c2ee29c8c93220be65f8"),
    ]
}
pub fn httpd_core_h_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_HTTPD_H") {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("A2_HTTPD_H={} does not exist", p.display()));
    }
    Ok(httpdh_tree()?.join("apps/maux/httpd_core.h"))
}

// ---- the reference specification ----

/// The response-building accumulator, byte for byte `struct httpd_out`:
/// `len` counts everything asked for, only the first `cap - 1` bytes are
/// kept, and `end` writes the NUL.
#[derive(Clone, Debug)]
struct Out {
    buf: Vec<u8>,
    cap: i64,
    len: i64,
}

impl Out {
    fn new(cap: i64) -> Self {
        Out { buf: Vec::new(), cap, len: 0 }
    }
    fn put(&mut self, s: &[u8]) {
        let room = self.cap - 1;
        for &b in s {
            if self.len < room {
                self.buf.push(b);
            }
            self.len += 1;
        }
    }
    fn putc(&mut self, c: u8) {
        if self.len < self.cap - 1 {
            self.buf.push(c);
        }
        self.len += 1;
    }
    fn putu(&mut self, v: u64) {
        if v > 0xFFFF_FFFF {
            self.putu(v / 10);
            self.put(&[b'0' + (v % 10) as u8]);
        } else {
            const TEN: [u64; 9] = [
                1_000_000_000,
                100_000_000,
                10_000_000,
                1_000_000,
                100_000,
                10_000,
                1000,
                100,
                10,
            ];
            let mut v = v;
            let mut digits: Vec<u8> = Vec::new();
            for t in TEN {
                let mut d = b'0';
                while v >= t {
                    v -= t;
                    d += 1;
                }
                if d != b'0' || !digits.is_empty() {
                    digits.push(d);
                }
            }
            digits.push(b'0' + v as u8);
            self.put(&digits);
        }
    }
    /// `httpd_end`: the NUL lands at `min(len, cap-1)`; the response bytes
    /// are the `min(len, cap-1)` stored bytes before it (the NUL is never
    /// part of what `memcpy`/`memmove` sends).
    fn end(&mut self) -> i64 {
        self.len
    }
}

fn reason(code: i64) -> &'static [u8] {
    match code {
        200 => b"OK",
        400 => b"Bad Request",
        403 => b"Forbidden",
        404 => b"Not Found",
        405 => b"Method Not Allowed",
        413 => b"Payload Too Large",
        415 => b"Unsupported Media Type",
        429 => b"Too Many Requests",
        500 => b"Internal Server Error",
        503 => b"Service Unavailable",
        507 => b"Insufficient Storage",
        _ => b"Error",
    }
}

/// `httpd_head`: the status line and headers. Returns `(logical, bytes)`.
fn head(code: i64, ctype: &[u8], bodylen: i64, cap: i64) -> (i64, Vec<u8>) {
    let mut o = Out::new(cap);
    o.put(b"HTTP/1.0 ");
    o.putu(code as u64);
    o.put(b" ");
    o.put(reason(code));
    o.put(b"\r\nContent-Type: ");
    o.put(ctype);
    o.put(b"\r\nContent-Length: ");
    o.putu(bodylen as u64);
    o.put(b"\r\nConnection: close\r\n\r\n");
    let n = o.end();
    (n, o.buf)
}

/// `httpd_error`: the small error page. `None` is the C `return 0`.
fn error(code: i64, cap: i64) -> Option<Vec<u8>> {
    let mut b = Out::new(160);
    b.put(b"<html><body><h1>");
    b.putu(code as u64);
    b.put(b" ");
    b.put(reason(code));
    b.put(b"</h1><p>Served by a 1983 Apple IIe (maux).</p></body></html>\n");
    let bl = b.end();
    let body = b.buf;
    let (n, mut out) = head(code, b"text/html", bl, cap);
    if n + bl > cap {
        return None;
    }
    out.extend_from_slice(&body);
    Some(out)
}

/// The `struct httpd_snap` fields the renderers read.
#[derive(Clone, Debug, Default)]
struct Snap {
    hostname: Vec<u8>,
    ticks: u64,
    banks_total: u64,
    banks_free: u64,
    syscalls: u64,
    switches: u64,
    mli_reads: u64,
    mli_writes: u64,
    pipe_reads: u64,
    pipe_writes: u64,
    procs: u64,
    serial_overruns: u64,
    tmpfs_dirs: u64,
    tmpfs_bytes: u64,
    requests: u64,
    posts: u64,
    rejects: u64,
    guest_files: u64,
    guest_bytes: u64,
}

/// `httpd_metrics` (Prometheus text format). `None` is the C `-1`.
fn metrics(s: &Snap) -> Option<Vec<u8>> {
    const NAME: [(&[u8], &[u8], &[u8]); 12] = [
        (b"apple2_uptime_seconds", b"Seconds since boot", b"gauge"),
        (b"apple2_ramworks_banks_total", b"RamWorks banks present", b"gauge"),
        (b"apple2_ramworks_banks_used", b"RamWorks banks in use", b"gauge"),
        (b"apple2_ramworks_banks_free", b"RamWorks banks free", b"gauge"),
        (b"apple2_syscalls_total", b"Syscall entries", b"counter"),
        (b"apple2_context_switches_total", b"Scheduler switches", b"counter"),
        (b"apple2_disk_reads_total", b"ProDOS MLI READ calls", b"counter"),
        (b"apple2_disk_writes_total", b"ProDOS MLI WRITE calls", b"counter"),
        (b"apple2_pipe_reads_total", b"Pipe reads", b"counter"),
        (b"apple2_pipe_writes_total", b"Pipe writes", b"counter"),
        (b"apple2_procs_active", b"Processes not unused", b"gauge"),
        (b"apple2_serial_overruns_total", b"Gateway serial overruns", b"counter"),
    ];
    let v: [u64; 12] = [
        s.ticks / 60,
        s.banks_total,
        s.banks_total.wrapping_sub(s.banks_free),
        s.banks_free,
        s.syscalls,
        s.switches,
        s.mli_reads,
        s.mli_writes,
        s.pipe_reads,
        s.pipe_writes,
        s.procs,
        s.serial_overruns,
    ];
    let cap = BODY_CAP;
    let mut o = Out::new(cap);
    for i in 0..12 {
        o.put(b"# HELP ");
        o.put(NAME[i].0);
        o.put(b" ");
        o.put(NAME[i].1);
        o.put(b"\n# TYPE ");
        o.put(NAME[i].0);
        o.put(b" ");
        o.put(NAME[i].2);
        o.put(b"\n");
        o.put(NAME[i].0);
        o.put(b" ");
        o.putu(v[i]);
        o.put(b"\n");
    }
    let n = o.end();
    if n < cap {
        Some(o.buf)
    } else {
        None
    }
}

/// `httpd_index` (`/` and `/status`). The C has no cap check here: the
/// caller drops the response when the logical length is at/over 1664.
fn index(s: &Snap) -> (i64, Vec<u8>) {
    let cap = BODY_CAP;
    let mut o = Out::new(cap);
    o.put(
        b"<html><head><title>maux on an Apple IIe</title></head><body>\n\
          <h1>Served by a 1983 Apple IIe (maux)</h1>\n\
          <p>host ",
    );
    o.put(&s.hostname);
    o.put(b" &middot; uptime ");
    o.putu(s.ticks / 60);
    o.put(b" s &middot; ");
    o.putu(s.procs);
    o.put(b" process");
    o.put(if s.procs == 1 { b"" } else { b"es" });
    o.put(b"</p>\n<ul>\n<li>RamWorks banks: ");
    o.putu(s.banks_total.wrapping_sub(s.banks_free));
    o.put(b" used, ");
    o.putu(s.banks_free);
    o.put(b" free of ");
    o.putu(s.banks_total);
    o.put(b"</li>\n<li>syscalls ");
    o.putu(s.syscalls);
    o.put(b" &middot; context switches ");
    o.putu(s.switches);
    o.put(b"</li>\n<li>disk reads ");
    o.putu(s.mli_reads);
    o.put(b" &middot; disk writes ");
    o.putu(s.mli_writes);
    o.put(b"</li>\n<li>pipe reads ");
    o.putu(s.pipe_reads);
    o.put(b" &middot; pipe writes ");
    o.putu(s.pipe_writes);
    o.put(b"</li>\n<li>serial overruns ");
    o.putu(s.serial_overruns);
    o.put(b"</li>\n<li>tmpfs ");
    o.putu(s.tmpfs_dirs);
    o.put(b" dirs, ");
    o.putu(s.tmpfs_bytes);
    o.put(b"</li>\n<li>httpd ");
    o.putu(s.requests);
    o.put(b" requests, ");
    o.putu(s.posts);
    o.put(b" posts, ");
    o.putu(s.rejects);
    o.put(b" refused</li>\n<li>guestbook ");
    o.putu(s.guest_files);
    o.put(b" entries, ");
    o.putu(s.guest_bytes);
    o.put(b" bytes</li>\n<li>");
    o.putu(s.banks_free.wrapping_mul(64));
    o.put(b" KiB bank RAM free</li>\n</ul>\n");
    o.put(
        b"<p><a href=/status>/status</a> \
          <a href=/guestbook>/guestbook</a> \
          <a href=/metrics>/metrics</a></p>\n\
          </body></html>\n",
    );
    let n = o.end();
    (n, o.buf)
}

/// `httpd_put_esc`: one guest string, HTML-safe and Apple-safe.
fn escape_into(o: &mut Out, s: &[u8]) {
    for &b in s {
        let c = b & 0x7F;
        let c = if c == b'\r' || c == b'\n' || c == b'\t' {
            b' '
        } else if c < 0x20 || c == 0x7F {
            b'?'
        } else {
            c
        };
        match c {
            b'&' => o.put(b"&amp;"),
            b'<' => o.put(b"&lt;"),
            b'>' => o.put(b"&gt;"),
            b'"' => o.put(b"&quot;"),
            _ => o.putc(c),
        }
    }
}

fn escape(s: &[u8]) -> Vec<u8> {
    let mut o = Out::new(1 << 30);
    escape_into(&mut o, s);
    o.buf
}

/// `httpd_guest_render`. `None` is the C `-1`.
fn guest_render(raw: &[u8], entries: u64, bytes: u64, trunc: bool) -> Option<Vec<u8>> {
    let cap = BODY_CAP;
    let mut o = Out::new(cap);
    o.put(b"<html><body><h1>Guestbook</h1>");
    o.putu(entries);
    o.put(b" entries, ");
    o.putu(bytes);
    o.put(b" B. ");
    if trunc {
        o.put(b"older entries not shown ");
    }
    o.put(
        b"<a href=/>home</a> <a href=/status>status</a></p>\n\
          <form method=post action=/guestbook>\n\
          <input name=name maxlength=24> \
          <input name=message maxlength=64> \
          <input type=submit value=Sign></form>\n<ul>\n",
    );
    let mut i = 0usize;
    while i < raw.len() {
        let mut end = i;
        while end < raw.len() && raw[end] != b'\n' {
            end += 1;
        }
        if end > i {
            o.put(b"<li>");
            escape_into(&mut o, &raw[i..end]);
            o.put(b"</li>\n");
        }
        i = end + 1;
    }
    o.put(b"</ul>\n</body></html>\n");
    let n = o.end();
    if n < cap {
        Some(o.buf)
    } else {
        None
    }
}

fn guest_thanks() -> Option<Vec<u8>> {
    let cap = BODY_CAP;
    let mut o = Out::new(cap);
    o.put(b"<html><body>Signed. <a href=/guestbook>guestbook</a></body></html>\n");
    let n = o.end();
    if n < cap {
        Some(o.buf)
    } else {
        None
    }
}

/// `httpd_ci`: case-insensitive prefix match.
fn ci_prefix(s: &[u8], lit: &[u8]) -> bool {
    for (i, &l) in lit.iter().enumerate() {
        if i >= s.len() {
            return false;
        }
        let mut c = s[i];
        if c.is_ascii_uppercase() {
            c = c - b'A' + b'a';
        }
        if c != l {
            return false;
        }
    }
    true
}

/// `apps/maux/httpd.c` — the revision the harness transcription mirrors.
pub const HTTPDC_REV: &str = "f1acf2beb2ad386d3716656b9040064f3aee42c2";
fn httpdc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/httpd.c", sha: "bea990e1b58d21ba49e23fbc49e1e15f4e03c57cb7aeb2f162df1028a41de348" },
    ]
}
pub fn httpdc_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_HTTPDC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1234")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, HTTPDC_REV, &httpdc_files())
}
pub fn httpdc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/httpd.c sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/httpd.c")).unwrap_or_default()) == "bea990e1b58d21ba49e23fbc49e1e15f4e03c57cb7aeb2f162df1028a41de348"),
    ]
}
pub fn httpd_c_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_HTTPD_C") {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("A2_HTTPD_C={} does not exist", p.display()));
    }
    Ok(httpdc_tree()?.join("apps/maux/httpd.c"))
}

/// The A2-1227/A2-1234 fixed `httpd.c` the harness transcription mirrors
/// (sha256). A re-pinned tree fails the slice build until the
/// transcription (and this hash) are updated together.
pub const HTTPD_C_SHA256: &str =
    "bea990e1b58d21ba49e23fbc49e1e15f4e03c57cb7aeb2f162df1028a41de348";

/// The `struct httpd_req` fields the pipeline uses. `method`/`path` are
/// the raw copied bytes; C-string views stop at the first NUL.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct RefParse {
    pub rc: i64,
    pub method: Vec<u8>,
    pub path: Vec<u8>,
    pub body_off: i64,
    pub body_len: i64,
    pub form_type: i64,
    pub route: i64,
}

fn cstr(raw: &[u8]) -> &[u8] {
    match raw.iter().position(|&b| b == 0) {
        Some(i) => &raw[..i],
        None => raw,
    }
}

fn headers(buf: &[u8], len: i64, from: i64, r: &mut RefParse) {
    r.body_off = 0;
    if cstr(&r.method).first() != Some(&b'P') {
        return;
    }
    let mut p = from;
    while p < len && buf[p as usize] != b'\n' {
        p += 1;
    }
    p += 1;
    while p <= len {
        let mut e = p;
        while e < len && buf[e as usize] != b'\n' {
            e += 1;
        }
        if e == p || (e == p + 1 && buf[p as usize] == b'\r') {
            if e < len {
                r.body_off = e + 1;
            }
            return;
        }
        let line = &buf[p as usize..e as usize];
        if ci_prefix(line, b"content-length:") {
            let mut q = p + 15;
            while q < e && buf[q as usize] == b' ' {
                q += 1;
            }
            let mut v: u32 = 0;
            while q < e && buf[q as usize].is_ascii_digit() {
                v = v
                    .wrapping_mul(10)
                    .wrapping_add((buf[q as usize] - b'0') as u32);
                q += 1;
            }
            if (q < e && buf[q as usize] != b'\r') || v > 0x7FFF {
                r.body_len = -1;
            } else {
                r.body_len = v as i64;
            }
        } else if ci_prefix(line, b"content-type:") {
            let mut q = p + 13;
            while q < e && (buf[q as usize] == b' ' || buf[q as usize] == b'\t') {
                q += 1;
            }
            let mut k = 0usize;
            while k < 33 && q + (k as i64) < e && buf[(q + k as i64) as usize] == FORMCT[k] {
                k += 1;
            }
            if k == 33 {
                r.form_type = 1;
            }
        }
        if e >= len {
            return;
        }
        p = e + 1;
    }
}

/// `httpd_parse`, quirks included.
fn finish(mut r: RefParse) -> RefParse {
    let m = cstr(&r.method).to_vec();
    let p = cstr(&r.path).to_vec();
    r.method = m;
    r.path = p;
    r
}

pub fn parse(buf: &[u8]) -> RefParse {
    let len = buf.len() as i64;
    let mut r = RefParse::default();
    if len <= 0 {
        r.rc = HTTPD_BADREQ;
        r.route = route(b"");
        return finish(r);
    }
    let mut method = vec![0u8; 8];
    let mut path = vec![0u8; 160];
    let mut i = 0i64;
    let mut n = 0usize;
    while i < len
        && buf[i as usize] != b' '
        && buf[i as usize] != b'\r'
        && buf[i as usize] != b'\n'
        && n < 7
    {
        method[n] = buf[i as usize];
        n += 1;
        i += 1;
    }
    r.method = method;
    if i >= len || buf[i as usize] != b' ' {
        r.rc = HTTPD_BADREQ;
        r.route = route(cstr(&r.path));
        return finish(r);
    }
    i += 1;
    n = 0;
    while i < len
        && buf[i as usize] != b' '
        && buf[i as usize] != b'\r'
        && buf[i as usize] != b'\n'
    {
        if buf[i as usize] == b'?' {
            break;
        }
        if n >= 159 {
            r.path = path;
            r.rc = 414;
            r.route = route(cstr(&r.path));
            return finish(r);
        }
        path[n] = buf[i as usize];
        n += 1;
        i += 1;
    }
    r.path = path;
    while i < len && buf[i as usize] != b' ' {
        i += 1;
    }
    if i < len && buf[i as usize] == b' ' {
        i += 1;
        if i + 6 <= len && &buf[i as usize..(i + 5) as usize] == b"HTTP/" {
            i += 5;
            while i < len && buf[i as usize].is_ascii_digit() {
                i += 1;
            }
            if i < len && buf[i as usize] == b'.' {
                i += 1;
                while i < len && buf[i as usize].is_ascii_digit() {
                    i += 1;
                }
            } else {
                r.rc = HTTPD_BADREQ;
                r.route = route(cstr(&r.path));
                return finish(r);
            }
        } else {
            r.rc = HTTPD_BADREQ;
            r.route = route(cstr(&r.path));
            return finish(r);
        }
    }
    headers(buf, len, i, &mut r);
    if cstr(&r.method).is_empty() || r.path[0] != b'/' {
        r.rc = HTTPD_BADREQ;
        r.route = route(cstr(&r.path));
        return finish(r);
    }
    let m = cstr(&r.method);
    if m != b"GET" && m != b"HEAD" && m != b"POST" {
        r.rc = HTTPD_METHOD;
        r.route = route(cstr(&r.path));
        return finish(r);
    }
    r.rc = 0;
    r.route = route(cstr(&r.path));
    finish(r)
}

/// `httpd_route`.
pub fn route(path: &[u8]) -> i64 {
    if path.first() != Some(&b'/') {
        return HTTPD_BADREQ;
    }
    let mut i = 0;
    while i < path.len() && path[i] != 0 {
        if path[i] == b'.' && path.get(i + 1) == Some(&b'.') {
            return HTTPD_FORBID;
        }
        i += 1;
    }
    let p = cstr(path);
    if p == b"/" || p == b"/index.html" || p == b"/metrics" || p == b"/status" || p == b"/guestbook"
    {
        HTTPD_OK
    } else {
        HTTPD_NOTFOUND
    }
}

fn hexval(c: u8) -> i32 {
    match c {
        b'0'..=b'9' => (c - b'0') as i32,
        b'a'..=b'f' => (c - b'a' + 10) as i32,
        b'A'..=b'F' => (c - b'A' + 10) as i32,
        _ => -1,
    }
}

/// `httpd_form_decode`: the stored line on success, else a C code.
pub fn form_decode(body: &[u8], namesz: i64, msgsz: i64, linesz: i64) -> (i64, Vec<u8>) {
    let len = body.len() as i64;
    let mut name: Vec<u8> = Vec::new();
    let mut msg: Vec<u8> = Vec::new();
    let mut got_name = false;
    let mut got_msg = false;
    if len <= 0 {
        return (HTTPD_BADREQ, Vec::new());
    }
    let mut i = 0i64;
    while i < len {
        let mut end = i;
        while end < len && body[end as usize] != b'&' {
            end += 1;
        }
        let mut eq = -1i64;
        let mut j = i;
        while j < end {
            if body[j as usize] == b'=' {
                eq = j;
                break;
            }
            j += 1;
        }
        if eq < 0 || eq - i > 7 {
            return (HTTPD_BADREQ, Vec::new());
        }
        let mut key = vec![0u8; 8];
        for k in 0..(eq - i) as usize {
            key[k] = body[(i + k as i64) as usize];
        }
        let mut which = -1i32;
        if key[0] == b'n' && key[1] == b'a' && key[2] == b'm' && key[3] == b'e' && key[4] == 0 {
            if got_name {
                return (HTTPD_BADREQ, Vec::new());
            }
            got_name = true;
            which = 0;
        } else if key[0] == b'm'
            && key[1] == b'e'
            && key[2] == b's'
            && key[3] == b's'
            && key[4] == b'a'
            && key[5] == b'g'
            && key[6] == b'e'
            && key[7] == 0
        {
            if got_msg {
                return (HTTPD_BADREQ, Vec::new());
            }
            got_msg = true;
            which = 1;
        }
        if which >= 0 {
            let cap = if which == 0 { namesz } else { msgsz };
            let mut w = 0usize;
            let dst = if which == 0 { &mut name } else { &mut msg };
            dst.clear();
            let mut j = eq + 1;
            while j < end {
                let mut c = body[j as usize];
                if c == b'+' {
                    c = b' ';
                } else if c == b'%' {
                    if j + 2 >= end {
                        return (HTTPD_BADREQ, Vec::new());
                    }
                    let hi = hexval(body[(j + 1) as usize]);
                    let lo = hexval(body[(j + 2) as usize]);
                    if hi < 0 || lo < 0 {
                        return (HTTPD_BADREQ, Vec::new());
                    }
                    c = ((hi << 4) | lo) as u8;
                    j += 2;
                }
                c &= 0x7F;
                if c == b'\r' || c == b'\n' || c == b'\t' {
                    c = b' ';
                } else if c < 0x20 || c == 0x7F {
                    c = b'?';
                }
                if (w as i64) >= cap - 1 {
                    return (HTTPD_TOOBIG, Vec::new());
                }
                dst.push(c);
                w += 1;
                j += 1;
            }
            let _ = w;
        }
        i = end + 1;
    }
    if !got_name || !got_msg || name.is_empty() || msg.is_empty() {
        return (HTTPD_BADREQ, Vec::new());
    }
    let n2 = name.len() as i64;
    let m2 = msg.len() as i64;
    if n2 + 2 + m2 + 1 > linesz || n2 + 2 + m2 + 1 > GUEST_MAX as i64 {
        return (-1, Vec::new());
    }
    let mut line = Vec::new();
    line.extend_from_slice(&name);
    line.push(b':');
    line.push(b' ');
    line.extend_from_slice(&msg);
    line.push(b'\n');
    (0, line)
}

// ---- the reference pipeline ----

/// The mock book, clock, rate window and counters.
#[derive(Clone, Debug, Default)]
pub struct RefState {
    pub file: Vec<u8>,
    pub ticks: u32,
    pub window: u64,
    pub count: u64,
    pub requests: u64,
    pub posts: u64,
    pub rejects: u64,
}

fn append_ref(st: &mut RefState, line: &[u8], cap: i64) -> i64 {
    let len = line.len() as i64;
    if len <= 0 || len > LINE_MAX as i64 || len > cap {
        return -1;
    }
    let cap = cap.min(GUEST_MAX as i64);
    let n = (st.file.len() as i64).min(cap);
    if n + len > cap {
        return -2;
    }
    let mut f = st.file[..n as usize].to_vec();
    f.extend_from_slice(line);
    st.file = f;
    0
}

/// `httpd_guest_load`: returns (window length, whole bytes, entries, window).
fn load_ref(file: &[u8], cap: i64) -> (i64, u64, u64, Vec<u8>) {
    let entries = file.iter().filter(|&&b| b == b'\n').count() as u64;
    let keep = (cap - 1).max(0) as usize;
    let start = if file.len() > keep { file.len() - keep } else { 0 };
    let window = file[start..].to_vec();
    (window.len() as i64, file.len() as u64, entries, window)
}

fn rate_allow(st: &mut RefState, ticks: u32) -> bool {
    let w = (ticks / 60) as u64;
    if w != st.window {
        st.window = w;
        st.count = 0;
    }
    if st.count >= RATE_LIMIT {
        return false;
    }
    st.count += 1;
    true
}

fn snapshot_ref(st: &RefState, case: &HttpdCase, with_tmpfs: bool) -> Snap {
    let mut s = Snap {
        hostname: b"apple2e".to_vec(),
        ticks: st.ticks as u64,
        requests: st.requests,
        posts: st.posts,
        rejects: st.rejects,
        ..Default::default()
    };
    s.banks_total = case.snap[0];
    s.banks_free = case.snap[1];
    s.syscalls = case.snap[2];
    s.switches = case.snap[3];
    s.mli_reads = case.snap[4];
    s.mli_writes = case.snap[5];
    s.pipe_reads = case.snap[6];
    s.pipe_writes = case.snap[7];
    s.procs = case.snap[8];
    s.serial_overruns = case.snap[9];
    if with_tmpfs {
        s.tmpfs_dirs = case.snap[10];
        s.tmpfs_bytes = case.snap[11];
        let (_bl, bytes, entries, _w) = load_ref(&st.file, 2);
        s.guest_bytes = bytes;
        s.guest_files = entries;
    }
    s
}

fn fnv1a(bytes: &[u8]) -> u64 {
    let mut h: u64 = 1469598103934665603;
    for &b in bytes {
        h ^= b as u64;
        h = h.wrapping_mul(1099511628211);
    }
    h
}

fn file_digest(file: &[u8]) -> (i64, u64, Vec<u8>) {
    let tail = if file.len() > 256 { &file[file.len() - 256..] } else { file };
    (file.len() as i64, fnv1a(file), tail.to_vec())
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum RefOut {
    Ok(Vec<u8>),
    Need,
    Drop,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RefRec {
    pub p: RefParse,
    pub f: Option<(i64, Vec<u8>)>,
    pub o: RefOut,
    /// (length, FNV-1a, tail) of the book after the request.
    pub g: (i64, u64, Vec<u8>),
    pub s: (u64, u64, u64),
    pub t: (u64, u64),
    /// The reference's rendered entry lines (guestbook GET only).
    pub entries: Vec<Vec<u8>>,
    /// Whether the checks scan this response body.
    pub scan_body: bool,
    /// Whether the guestbook marker/entry checks apply (a rendered
    /// guestbook listing, not an index page that also emits `<li>`).
    pub markers: bool,
    /// The A2-1227 window was trimmed (the `older entries not shown`
    /// banner must be present iff this is true).
    pub trunc: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum RefEvent {
    Seed((i64, u64, Vec<u8>)),
    Req(RefRec),
}

fn find_subslice(hay: &[u8], needle: &[u8]) -> Option<usize> {
    if needle.is_empty() || hay.len() < needle.len() {
        return None;
    }
    (0..=hay.len() - needle.len()).find(|&i| &hay[i..i + needle.len()] == needle)
}

fn ref_request(st: &mut RefState, case: &HttpdCase, req: &[u8]) -> RefRec {
    let mut r = parse(req);
    let mut code = r.rc;
    let mut post = false;
    let mut f: Option<(i64, Vec<u8>)> = None;
    let mut entries: Vec<Vec<u8>> = Vec::new();
    let mut markers = false;
    let mut trunc = false;
    let mut need = false;
    if code == 0 && r.body_len < 0 {
        code = HTTPD_BADREQ;
    }
    if code == 0 && cstr(&r.method) == b"POST" {
        if r.body_off == 0 {
            need = true;
        } else if r.body_len > POST_MAX || r.body_off + r.body_len > REQ_MAX {
            code = HTTPD_TOOBIG;
        } else if (req.len() as i64) < r.body_off + r.body_len {
            need = true;
        }
    }
    if !need && code == 0 {
        code = r.route;
    }
    if !need && code == HTTPD_OK && cstr(&r.method) == b"POST" {
        let path = cstr(&r.path);
        if path != b"/guestbook" {
            code = HTTPD_METHOD;
        } else if r.form_type == 0 {
            code = HTTPD_CTYPE;
        } else if r.body_len == 0 {
            code = HTTPD_BADREQ;
        } else {
            post = true;
            let bo = r.body_off as usize;
            let boref = &req[bo..bo + r.body_len as usize];
            let (err0, line) = form_decode(boref, NAME_MAX as i64, MSG_MAX as i64, LINE_MAX as i64);
            f = Some((err0, line.clone()));
            let mut err = err0;
            if err == 0 && !rate_allow(st, st.ticks) {
                err = HTTPD_TOOMANY;
            }
            if err == 0 {
                let rc = append_ref(st, &line, APPEND_CAP);
                if rc == -2 {
                    err = HTTPD_FULL;
                } else if rc < 0 {
                    err = HTTPD_ERROR;
                }
            }
            if err != 0 {
                code = err;
            }
        }
    }
    if !need {
        st.requests += 1;
        // A2-1227: a successful (200) POST counts as a post; only a
        // non-200 response counts as a reject (the old conflation is gone).
        if post && code == HTTPD_OK {
            st.posts += 1;
        }
        if code != HTTPD_OK {
            st.rejects += 1;
        }
    }
    let mut o = RefOut::Drop;
    let mut scan_body = false;
    if !need {
        let path = cstr(&r.path).to_vec();
        if code != HTTPD_OK {
            o = match error(code, OUT_MAX) {
                Some(b) => RefOut::Ok(b),
                None => RefOut::Drop,
            };
        } else {
            let body: Option<Vec<u8>> = if post {
                guest_thanks()
            } else if path == b"/metrics" {
                metrics(&snapshot_ref(st, case, false))
            } else if path == b"/guestbook" {
                let (bl, bytes, en, w) = load_ref(&st.file, (GUEST_TAIL + 2) as i64);
                let tn = bl.min(GUEST_TAIL as i64);
                let mut start = (bl - tn) as usize;
                let mut len = tn as usize;
                // A2-1227: the window keeps one context byte before the
                // 192-byte tail, so a tail that starts on a line boundary
                // is not mistaken for a partial leading entry.
                if bl > GUEST_TAIL as i64 && w[0] != b'\n' {
                    let end = start + len;
                    while start < end && w[start] != b'\n' {
                        start += 1;
                    }
                    if start < end {
                        start += 1;
                    }
                    len = end - start;
                }
                let raw = &w[start..start + len];
                entries = raw
                    .split(|&b| b == b'\n')
                    .filter(|s| !s.is_empty())
                    .map(|s| s.to_vec())
                    .collect();
                markers = cstr(&r.method) != b"HEAD";
                trunc = bl > GUEST_TAIL as i64;
                guest_render(raw, en, bytes, trunc)
            } else {
                let s = snapshot_ref(st, case, path == b"/status");
                let (n, b) = index(&s);
                if n >= BODY_CAP {
                    None
                } else {
                    Some(b)
                }
            };
            match body {
                None => o = RefOut::Drop,
                Some(body) => {
                    let ctype: &[u8] = if path == b"/metrics" {
                        b"text/plain; version=0.0.4"
                    } else {
                        b"text/html"
                    };
                    let (h, mut hb) = head(HTTPD_OK, ctype, body.len() as i64, 128);
                    if h <= 0 || h >= 128 {
                        o = RefOut::Drop;
                    } else {
                        hb.extend_from_slice(&body);
                        o = RefOut::Ok(hb);
                    }
                }
            }
        }
        if let RefOut::Ok(_) = &o {
            if cstr(&r.method) != b"HEAD" {
                scan_body = true;
            }
        }
        if let RefOut::Ok(mut b) = o {
            if cstr(&r.method) == b"HEAD" {
                // strstr stops at the first NUL, but the header terminator
                // precedes any body byte.
                if let Some(i) = find_subslice(&b, b"\r\n\r\n") {
                    b.truncate(i + 4);
                }
            }
            o = RefOut::Ok(b);
        }
    } else {
        o = RefOut::Need;
    }
    RefRec {
        p: r,
        f,
        o,
        g: file_digest(&st.file),
        s: (st.requests, st.posts, st.rejects),
        t: (st.window, st.count),
        entries,
        scan_body,
        markers,
        trunc,
    }
}

/// Replay the script through the reference specification.
pub fn ref_run(case: &HttpdCase) -> Result<Vec<RefEvent>, String> {
    let mut st = RefState { ticks: case.ticks0, ..Default::default() };
    st.file = case.seed.clone();
    let mut ev = vec![RefEvent::Seed(file_digest(&st.file))];
    for op in &case.ops {
        match op {
            HttpdOp::Seed { bytes } => {
                st.file = bytes.clone();
                ev.push(RefEvent::Seed(file_digest(&st.file)));
            }
            HttpdOp::Tick { ticks } => {
                st.ticks = st.ticks.wrapping_add(*ticks);
            }
            HttpdOp::Request { bytes } => {
                let rec = ref_request(&mut st, case, bytes);
                ev.push(RefEvent::Req(rec));
            }
        }
    }
    Ok(ev)
}

// ---- the harness ----

const HARNESS_C: &str = r#"/* A2-1220 httpd_guestbook harness: one scripted HTTP session against the
 * pinned apps/maux/httpd_core.h, with a deterministic mock guestbook file
 * (the same read-rewrite semantics httpd.c gives /var/www/guestbook.txt)
 * and a transcription of respond()'s guestbook path. Records:
 *   P  parse rc, method, path, body_off, body_len, form_type, route
 *   F  form decode rc and stored line (only when the pipeline decodes)
 *   O  response: ok <n> <bytes> | need | drop
 *   G  book state: length, FNV-1a, tail (<=256 B)
 *   S  httpd_stats requests/posts/rejects
 *   T  rate window/count
 * One process per case; stdin: H/SD/TK/RQ/DONE. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* httpd.c's buffer constants (the header-only harness re-declares them). */
#define HTTPD_REQ_MAX 1792
#define HTTPD_OUT_MAX 1792

#include "httpd_core.h"

static unsigned char gbook[8192];
static int gbook_len;
static unsigned long g_ticks;
static unsigned long g_snap[12];

static int read_prefix(char *buf, int cap)
{
    int n = gbook_len < cap ? gbook_len : cap;
    memcpy(buf, gbook, (size_t)n);
    return n;
}

int httpd_guest_append(const char *line, int len, char *buf, int cap)
{
    int n;

    if (len <= 0 || len > HTTPD_LINE_MAX || len > cap)
        return -1;
    if (cap > HTTPD_GUEST_MAX)
        cap = HTTPD_GUEST_MAX;
    n = read_prefix(buf, cap);
    if (n + len > cap)
        return -2;
    /* Harness storage guard: the mock file is 8 KiB; the production
     * buffer overflow the removed check would cause cannot happen here. */
    if (n + len > (int)sizeof gbook - 256)
        return -1;
    memcpy(gbook + n, line, (size_t)len);
    gbook_len = n + len;
    return 0;
}

int httpd_guest_load(char *buf, int cap, unsigned long *bytes, int *entries)
{
    int i, e = 0, start, have;

    *bytes = 0;
    *entries = 0;
    for (i = 0; i < gbook_len; i++)
        if (gbook[i] == '\n')
            e++;
    *entries = e;
    *bytes = (unsigned long)gbook_len;
    start = gbook_len > cap - 1 ? gbook_len - (cap - 1) : 0;
    have = gbook_len - start;
    memcpy(buf, gbook + start, (size_t)have);
    buf[have] = '\0';
    return have;
}

static void snapshot(struct httpd_snap *s, int with_tmpfs)
{
    memset(s, 0, sizeof *s);
    s->hostname = "apple2e";
    s->ticks = g_ticks;
    s->banks_total = g_snap[0];
    s->banks_free = g_snap[1];
    s->syscalls = g_snap[2];
    s->switches = g_snap[3];
    s->mli_reads = g_snap[4];
    s->mli_writes = g_snap[5];
    s->pipe_reads = g_snap[6];
    s->pipe_writes = g_snap[7];
    s->procs = g_snap[8];
    s->serial_overruns = g_snap[9];
    s->requests = httpd_stats.requests;
    s->posts = httpd_stats.posts;
    s->rejects = httpd_stats.rejects;
    if (with_tmpfs) {
        char tiny[2];
        int entries;
        s->tmpfs_dirs = g_snap[10];
        s->tmpfs_bytes = g_snap[11];
        httpd_guest_load(tiny, sizeof tiny, &s->guest_bytes, &entries);
        s->guest_files = (unsigned long)entries;
    }
}

static void phex(const char *s, int n)
{
    int i;
    if (n == 0) {
        printf("-");
        return;
    }
    for (i = 0; i < n; i++)
        printf("%02x", (unsigned char)s[i]);
}

static unsigned long long fnv1a(const unsigned char *p, int n)
{
    unsigned long long h = 1469598103934665603ULL;
    int i;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void emit_g(void)
{
    int tail = gbook_len > 256 ? 256 : gbook_len;
    printf("G %d %016llx ", gbook_len, fnv1a(gbook, gbook_len));
    phex((const char *)gbook + gbook_len - tail, tail);
    printf("\n");
}

static int pipeline(char *buf, int len, unsigned long now, int *out_n)
{
    struct httpd_req r;
    struct httpd_snap s;
    char name[HTTPD_NAME_MAX] = {0}, msg[HTTPD_MSG_MAX] = {0},
         line[HTTPD_LINE_MAX] = {0};
    char *body;
    const char *type = "text/html";
    int n, h, post = 0, code, c_file = -1;

    (void)s;
    (void)c_file;
    memset(&r, 0, sizeof r);
    code = httpd_parse(buf, len, &r);
    printf("P %d ", code);
    phex(r.method, (int)strlen(r.method));
    printf(" ");
    phex(r.path, (int)strlen(r.path));
    printf(" %d %d %d %d\n", r.body_off, r.body_len, r.form_type, httpd_route(r.path));

    if (!code && r.body_len < 0)
        code = HTTPD_BADREQ;
    if (!code && !strcmp(r.method, "POST")) {
        if (!r.body_off)
            return 0;
        if (r.body_len > HTTPD_POST_MAX || r.body_off + r.body_len > HTTPD_REQ_MAX)
            code = HTTPD_TOOBIG;
        else if (len < r.body_off + r.body_len)
            return 0;
    }
    if (!code)
        code = httpd_route(r.path);
    if (code == HTTPD_OK && !strcmp(r.method, "POST")) {
        if (strcmp(r.path, "/guestbook")) {
            code = HTTPD_METHOD;
        } else if (!r.form_type) {
            code = HTTPD_CTYPE;
        } else if (!r.body_len) {
            code = HTTPD_BADREQ;
        } else {
            int ln = 0, err;
            post = 1;
            err = httpd_form_decode(buf + r.body_off, r.body_len, name, sizeof name,
                                    msg, sizeof msg, line, sizeof line, &ln);
            printf("F %d %d ", err, ln);
            phex(line, ln);
            printf("\n");
            if (!err && !httpd_rate_allow(&httpd_stats.rate, now))
                err = HTTPD_TOOMANY;
            if (!err) {
                int rc = httpd_guest_append(line, ln, buf, HTTPD_OUT_MAX);
                if (rc == -2)
                    err = HTTPD_FULL;
                else if (rc < 0)
                    err = HTTPD_ERROR;
            }
            if (err)
                code = err;
        }
    }
    if (c_file >= 0)
        code = HTTPD_OK;                /* a served file answers 200 */
    httpd_stats.requests++;
    if (post && code == HTTPD_OK)
        httpd_stats.posts++;
    if (code != HTTPD_OK)
        httpd_stats.rejects++;
    if (code != HTTPD_OK) {
        n = httpd_error(code, buf, HTTPD_OUT_MAX);
    } else {
        body = buf + 128;
        if (post) {
            n = httpd_guest_thanks(body, HTTPD_OUT_MAX - 128);
        } else if (!strcmp(r.path, "/metrics")) {
            snapshot(&s, 0);
            type = "text/plain; version=0.0.4";
            n = httpd_metrics(&s, body, HTTPD_OUT_MAX - 128);
        } else if (!strcmp(r.path, "/guestbook")) {
            const char *tail;
            char tailbuf[HTTPD_GUEST_TAIL + 2];
            int bl, be = 0, tn;
            unsigned long bytes = 0;
            bl = httpd_guest_load(tailbuf, sizeof tailbuf, &bytes, &be);
            tn = bl > HTTPD_GUEST_TAIL ? HTTPD_GUEST_TAIL : bl;
            tail = tailbuf + bl - tn;
            if (bl > HTTPD_GUEST_TAIL && tail[-1] != '\n') {
                while (tn > 0 && *tail != '\n') {
                    tail++;
                    tn--;
                }
                if (tn) {
                    tail++;
                    tn--;
                }
            }
            n = httpd_guest_render(tail, tn, (unsigned long)be, bytes,
                                   bl > HTTPD_GUEST_TAIL, body, HTTPD_OUT_MAX - 128);
        } else {
            snapshot(&s, !strcmp(r.path, "/status"));
            n = httpd_index(&s, body, HTTPD_OUT_MAX - 128);
        }
        if (n <= 0 || n >= HTTPD_OUT_MAX - 128)
            return -1;
        h = httpd_head(code, type, n, buf, 128);
        if (h <= 0 || h >= 128)
            return -1;
        memmove(buf + h, buf + 128, (size_t)n);
        n += h;
    }
    if (n <= 0 || n >= HTTPD_OUT_MAX)
        return -1;
    if (!strcmp(r.method, "HEAD")) {
        char *end;
        buf[n] = '\0';
        end = strstr(buf, "\r\n\r\n");
        if (end)
            n = (int)(end + 4 - buf);
    }
    *out_n = n;
    return 1;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_to_bytes(const char *s, char *out, int cap)
{
    int n = 0;
    while (s[0] && s[1]) {
        int hi = hexval((unsigned char)s[0]), lo = hexval((unsigned char)s[1]);
        if (hi < 0 || lo < 0 || n >= cap)
            return -1;
        out[n++] = (char)((hi << 4) | lo);
        s += 2;
    }
    return s[0] ? -1 : n;
}

int main(void)
{
    static char line[16384];
    static char req[HTTPD_OUT_MAX];

    while (fgets(line, (int)sizeof line, stdin)) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = '\0';
        if (line[0] == 'H' && line[1] == ' ') {
            char *p = line + 2;
            int i;
            g_ticks = strtoul(p, &p, 10);
            for (i = 0; i < 12; i++)
                g_snap[i] = strtoul(p, &p, 10);
        } else if (line[0] == 'S' && line[1] == 'D') {
            int n = hex_to_bytes(line + 3, (char *)gbook, (int)sizeof gbook);
            if (n < 0) {
                printf("E proto\n");
                return 2;
            }
            gbook_len = n;
            emit_g();
        } else if (line[0] == 'T' && line[1] == 'K') {
            g_ticks += strtoul(line + 3, NULL, 10);
        } else if (line[0] == 'R' && line[1] == 'Q') {
            int n = hex_to_bytes(line + 3, req, (int)sizeof req);
            int on = 0, kind;
            if (n < 0) {
                printf("E proto\n");
                return 2;
            }
            kind = pipeline(req, n, g_ticks, &on);
            if (kind == 1) {
                printf("O ok %d ", on);
                phex(req, on);
                printf("\n");
            } else if (kind == 0) {
                printf("O need\n");
            } else {
                printf("O drop\n");
            }
            emit_g();
            printf("S %lu %lu %lu\n", httpd_stats.requests, httpd_stats.posts,
                   httpd_stats.rejects);
            printf("T %lu %lu\n", httpd_stats.rate.window, httpd_stats.rate.count);
        } else if (!strcmp(line, "DONE")) {
            break;
        } else {
            printf("E proto\n");
            return 2;
        }
        fflush(stdout);
    }
    return 0;
}
"#;

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum HgbMut {
    Clean,
    /// `httpd_put_esc` drops the four entity arms: raw `<`, `>`, `&`, `"`
    /// reach the page (the XSS class the escaping exists to stop).
    DropEscape,
    /// The decoder's `w >= cap - 1` guard silently truncates instead of
    /// returning 413.
    TruncateOverlong,
    /// The six-per-minute rate cap is disabled.
    NoRate,
    /// The route's `..` refusal is disabled.
    NoTraversal,
    /// The mock append drops `n + len > cap` (httpd.c's 507 guard); the
    /// book grows past its capacity.
    AppendNoCap,
    /// The A2-1227 counter fix reverted: a successful POST is counted as
    /// a reject and never as a post.
    CounterConflate,
    /// The A2-1227 boundary byte ignored: a window that starts on a line
    /// boundary still has its first entry skipped.
    TrimAlwaysSkip,
}

const DROP_ESCAPE_NEEDLE: &str = "\
        switch (c) {
        case '&': httpd_put(o, L_AMP); break;
        case '<': httpd_put(o, L_LT); break;
        case '>': httpd_put(o, L_GT); break;
        case '\"': httpd_put(o, L_QUOT); break;
        default: httpd_putc(o, (char)c); break;
        }";
const DROP_ESCAPE_REPL: &str = "\
        switch (c) {
        default: httpd_putc(o, (char)c); break;
        }";

const TRUNC_NEEDLE: &str = "\
                if (w >= cap - 1)
                    return HTTPD_TOOBIG;";
const TRUNC_REPL: &str = "\
                if (w >= cap - 1)
                    break; /* A2-1220 mutation: truncate instead of 413 */";

const RATE_NEEDLE: &str = "\
    if (r->count >= HTTPD_RATE_LIMIT)
        return 0;";
const RATE_REPL: &str = "\
    /* A2-1220 mutation: the rate cap is disabled */";

const TRAVERSAL_NEEDLE: &str = "\
    for (p = path; *p; p++) {
        if (p[0] == '.' && p[1] == '.')
            return HTTPD_FORBID;        /* \"..\", \"./..\" and \"/a/../b\" alike */
    }";
const TRAVERSAL_REPL: &str = "\
    p = path;
    (void)p;    /* A2-1220 mutation: the traversal check is disabled */";

const APPEND_NEEDLE: &str = "\
    if (n + len > cap)
        return -2;";
const APPEND_REPL: &str = "\
    if (0)
        return -2;";

const COUNTER_NEEDLE: &str = "\
    if (post && code == HTTPD_OK)
        httpd_stats.posts++;
    if (code != HTTPD_OK)
        httpd_stats.rejects++;";
const COUNTER_REPL: &str = "\
    if (post && !code)
        httpd_stats.posts++;
    if (code)
        httpd_stats.rejects++; /* A2-1244 mutation: the old conflation */";

const TRIM_NEEDLE: &str = "\
            if (bl > HTTPD_GUEST_TAIL && tail[-1] != '\\n') {";
const TRIM_REPL: &str = "\
            if (bl > HTTPD_GUEST_TAIL) { /* A2-1244 mutation */";

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn build_dir(mode: HgbMut) -> PathBuf {
    let tag = match mode {
        HgbMut::Clean => "clean",
        HgbMut::DropEscape => "drop-escape",
        HgbMut::TruncateOverlong => "truncate-overlong",
        HgbMut::NoRate => "no-rate",
        HgbMut::NoTraversal => "no-traversal",
        HgbMut::AppendNoCap => "append-no-cap",
        HgbMut::CounterConflate => "counter-conflate",
        HgbMut::TrimAlwaysSkip => "trim-always-skip",
    };
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-hgb-{}-{tag}", std::process::id())))
}

fn build_exe(mode: HgbMut) -> Result<PathBuf, String> {
    // The harness's respond() transcription mirrors the pinned fixed
    // httpd.c; a re-pinned tree must update the transcription and hash.
    let cpath = httpd_c_path()?;
    let ctext =
        std::fs::read(&cpath).map_err(|e| format!("read {}: {e}", cpath.display()))?;
    let got = crate::sha256::sha256_hex(&ctext);
    if got != HTTPD_C_SHA256 {
        return Err(format!(
            "httpd.c is {got} (expected {HTTPD_C_SHA256}); re-pin the transcription and hash"
        ));
    }
    let source = httpd_core_h_path()?;
    let text = std::fs::read_to_string(&source)
        .map_err(|e| format!("read {}: {e}", source.display()))?;
    let header = match mode {
        HgbMut::Clean | HgbMut::AppendNoCap | HgbMut::CounterConflate | HgbMut::TrimAlwaysSkip => text,
        HgbMut::DropEscape => patch(&text, DROP_ESCAPE_NEEDLE, DROP_ESCAPE_REPL, "DropEscape")?,
        HgbMut::TruncateOverlong => {
            patch(&text, TRUNC_NEEDLE, TRUNC_REPL, "TruncateOverlong")?
        }
        HgbMut::NoRate => patch(&text, RATE_NEEDLE, RATE_REPL, "NoRate")?,
        HgbMut::NoTraversal => {
            patch(&text, TRAVERSAL_NEEDLE, TRAVERSAL_REPL, "NoTraversal")?
        }
    };
    let harness = match mode {
        HgbMut::AppendNoCap => patch(HARNESS_C, APPEND_NEEDLE, APPEND_REPL, "AppendNoCap")?,
        HgbMut::CounterConflate => {
            patch(HARNESS_C, COUNTER_NEEDLE, COUNTER_REPL, "CounterConflate")?
        }
        HgbMut::TrimAlwaysSkip => {
            patch(HARNESS_C, TRIM_NEEDLE, TRIM_REPL, "TrimAlwaysSkip")?
        }
        _ => HARNESS_C.to_string(),
    };
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("httpd_core.h"), header).map_err(|e| format!("write header: {e}"))?;
    std::fs::write(dir.join("hgb_harness.c"), harness).map_err(|e| format!("write harness: {e}"))?;
    let exe = dir.join("hgb");
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-O2"])
        .arg("-I")
        .arg(&dir)
        .arg(dir.join("hgb_harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc hgb failed: {}",
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: HgbMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 8] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    let i = match mode {
        HgbMut::Clean => 0,
        HgbMut::DropEscape => 1,
        HgbMut::TruncateOverlong => 2,
        HgbMut::NoRate => 3,
        HgbMut::NoTraversal => 4,
        HgbMut::AppendNoCap => 5,
        HgbMut::CounterConflate => 6,
        HgbMut::TrimAlwaysSkip => 7,
    };
    S[i].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

fn hexs(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn render_script(case: &HttpdCase) -> String {
    let mut s = format!("H {}", case.ticks0);
    for v in case.snap {
        s.push_str(&format!(" {v}"));
    }
    s.push('\n');
    s.push_str(&format!("SD {}\n", hexs(&case.seed)));
    for op in &case.ops {
        match op {
            HttpdOp::Seed { bytes } => s.push_str(&format!("SD {}\n", hexs(bytes))),
            HttpdOp::Tick { ticks } => s.push_str(&format!("TK {ticks}\n")),
            HttpdOp::Request { bytes } => s.push_str(&format!("RQ {}\n", hexs(bytes))),
        }
    }
    s.push_str("DONE\n");
    s
}

fn run_script(exe: &Path, script: &str) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn hgb harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write hgb harness: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("wait hgb harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "hgb harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(out.stdout)
}

fn num<T: std::str::FromStr>(s: &str) -> Result<T, String> {
    s.parse::<T>().map_err(|_| format!("bad number {s:?}"))
}

fn unhex(s: &str) -> Result<Vec<u8>, String> {
    if s == "-" {
        return Ok(Vec::new());
    }
    if s.len() % 2 != 0 {
        return Err(format!("odd hex {s:?}"));
    }
    (0..s.len() / 2)
        .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).map_err(|_| format!("bad hex {s:?}")))
        .collect()
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CRec {
    pub p: RefParse,
    pub f: Option<(i64, Vec<u8>)>,
    pub o: RefOut,
    pub g: (i64, u64, Vec<u8>),
    pub s: (u64, u64, u64),
    pub t: (u64, u64),
}

type CDigest = (i64, u64, Vec<u8>);

fn parse_g(f: &[&str]) -> Result<CDigest, String> {
    if f.len() != 4 {
        return Err("bad G record".into());
    }
    Ok((num(f[1])?, u64::from_str_radix(f[2], 16).map_err(|_| "bad fnv")?, unhex(f[3])?))
}

pub fn parse_output(text: &str) -> Result<(Vec<CDigest>, Vec<CRec>), String> {
    let mut seeds = Vec::new();
    let mut reqs = Vec::new();
    let mut it = text.lines().enumerate().filter(|(_, l)| !l.trim().is_empty());
    while let Some((ln, line)) = it.next() {
        let f: Vec<&str> = line.split_whitespace().collect();
        match f.first().copied() {
            Some("G") => seeds.push(parse_g(&f)?),
            Some("P") => {
                if f.len() != 8 {
                    return Err(format!("line {}: bad P record {line:?}", ln + 1));
                }
                let p = RefParse {
                    rc: num(f[1])?,
                    method: unhex(f[2])?,
                    path: unhex(f[3])?,
                    body_off: num(f[4])?,
                    body_len: num(f[5])?,
                    form_type: num(f[6])?,
                    route: num(f[7])?,
                };
                let mut f_rec = None;
                if let Some((_, l)) = it.clone().next() {
                    if l.starts_with("F ") {
                        let (_, l) = it.next().unwrap();
                        let g: Vec<&str> = l.split_whitespace().collect();
                        if g.len() != 4 || g[0] != "F" {
                            return Err(format!("bad F record {l:?}"));
                        }
                        f_rec = Some((num(g[1])?, unhex(g[3])?));
                    }
                }
                let (ln2, l) = it.next().ok_or("truncated O record")?;
                let g: Vec<&str> = l.split_whitespace().collect();
                let o = match (g.first().copied(), g.get(1).copied()) {
                    (Some("O"), Some("ok")) if g.len() == 4 => RefOut::Ok(unhex(g[3])?),
                    (Some("O"), Some("need")) if g.len() == 2 => RefOut::Need,
                    (Some("O"), Some("drop")) if g.len() == 2 => RefOut::Drop,
                    _ => return Err(format!("line {}: bad O record {l:?}", ln2 + 1)),
                };
                let (_, l) = it.next().ok_or("truncated G record")?;
                let g: Vec<&str> = l.split_whitespace().collect();
                if g.first() != Some(&"G") {
                    return Err(format!("bad G record {l:?}"));
                }
                let gv = parse_g(&g)?;
                let (_, l) = it.next().ok_or("truncated S record")?;
                let g: Vec<&str> = l.split_whitespace().collect();
                if g.len() != 4 || g[0] != "S" {
                    return Err(format!("bad S record {l:?}"));
                }
                let sv = (num(g[1])?, num(g[2])?, num(g[3])?);
                let (_, l) = it.next().ok_or("truncated T record")?;
                let g: Vec<&str> = l.split_whitespace().collect();
                if g.len() != 3 || g[0] != "T" {
                    return Err(format!("bad T record {l:?}"));
                }
                let tv = (num(g[1])?, num(g[2])?);
                reqs.push(CRec { p, f: f_rec, o, g: gv, s: sv, t: tv });
            }
            _ => return Err(format!("line {}: harness protocol error {line:?}", ln + 1)),
        }
    }
    Ok((seeds, reqs))
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct HgbChecks {
    pub parse_ok: bool,
    pub decode_ok: bool,
    pub rate_ok: bool,
    pub persist_ok: bool,
    pub safety_ok: bool,
    pub counters_ok: bool,
    pub trim_ok: bool,
    pub render_ok: bool,
    pub replay_ok: bool,
}

/// The A2-1227 tail-trim invariant on a DUT guestbook body: the banner
/// appears exactly when the reference says the window was trimmed, and
/// the rendered entry count is the reference's trimmed entry count (a
/// wrong boundary skip renders the partial line or drops a whole one).
/// Escaping itself is the `safety` family's job.
fn trim_ok_body(body: &[u8], r: &RefRec) -> bool {
    let banner = find_subslice(body, b"older entries not shown").is_some();
    if banner != r.trunc {
        return false;
    }
    let lis = body.windows(4).filter(|w| *w == b"<li>").count();
    let ends = body.windows(5).filter(|w| *w == b"</li>").count();
    lis == r.entries.len() && ends == r.entries.len()
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct HgbResult {
    pub checks: HgbChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub requests: usize,
    pub responses: usize,
    pub records: usize,
}

/// The strict HTML safety of one response body (checked independently of
/// the reference bytes): no CR, no controls but `\n`, and each expected
/// rendered entry appears entity-escaped with the marker structure the
/// reference predicts.
fn body_safe(resp: &[u8], entries: &[Vec<u8>], markers: bool) -> bool {
    let body = match find_subslice(resp, b"\r\n\r\n") {
        Some(i) => &resp[i + 4..],
        None => resp,
    };
    if body.contains(&b'\r') {
        return false;
    }
    if body.iter().any(|&b| b < 0x20 && b != b'\n') {
        return false;
    }
    if markers {
        for e in entries {
            let esc = escape(e);
            if esc != *e && find_subslice(body, &esc).is_none() {
                return false;
            }
        }
        let lis = body.windows(4).filter(|w| *w == b"<li>").count();
        let ends = body.windows(5).filter(|w| *w == b"</li>").count();
        if lis != entries.len() || ends != entries.len() {
            return false;
        }
    }
    true
}

/// Differential run: the pinned header's pipeline vs the reference spec,
/// with the replay check and the independent safety scan.
pub fn run_httpd(case: &HttpdCase, mode: HgbMut) -> Result<HgbResult, String> {
    if !case.in_support() {
        return Err("httpd_guestbook case out of support".into());
    }
    let exe = exe(mode)?;
    let script = render_script(case);
    let out1 = run_script(exe, &script)?;
    let out2 = run_script(exe, &script)?;
    let replay_ok = out1 == out2;
    let text = String::from_utf8_lossy(&out1);
    if text.contains("E proto") {
        return Err("hgb harness protocol error".into());
    }
    let (cseeds, creqs) = parse_output(&text)?;
    let refs = ref_run(case)?;
    let rseeds: Vec<CDigest> = refs
        .iter()
        .filter_map(|e| match e {
            RefEvent::Seed(g) => Some(g.clone()),
            _ => None,
        })
        .collect();
    let rreqs: Vec<&RefRec> = refs
        .iter()
        .filter_map(|e| match e {
            RefEvent::Req(r) => Some(r),
            _ => None,
        })
        .collect();
    let mut parse_ok = cseeds.len() == rseeds.len() && creqs.len() == rreqs.len();
    let mut decode_ok = parse_ok;
    let mut rate_ok = parse_ok;
    let mut persist_ok = cseeds == rseeds;
    let mut safety_ok = true;
    let mut counters_ok = parse_ok;
    let mut trim_ok = true;
    let mut render_ok = parse_ok;
    let mut responses = 0usize;
    if parse_ok {
        for (c, r) in creqs.iter().zip(rreqs.iter()) {
            if c.p != r.p {
                parse_ok = false;
            }
            if c.f != r.f {
                decode_ok = false;
            }
            if c.t != r.t {
                rate_ok = false;
            }
            if c.g != r.g {
                persist_ok = false;
            }
            if c.s != r.s {
                counters_ok = false;
            }
            if r.markers {
                match &c.o {
                    RefOut::Ok(body) => {
                        if !trim_ok_body(body, r) {
                            trim_ok = false;
                        }
                    }
                    _ => trim_ok = false,
                }
            }
            if c.o != r.o {
                render_ok = false;
            }
            if let RefOut::Ok(_) = c.o {
                responses += 1;
            }
            if r.scan_body {
                if let RefOut::Ok(body) = &c.o {
                    if !body_safe(body, &r.entries, r.markers) {
                        safety_ok = false;
                    }
                } else {
                    safety_ok = false;
                }
            }
        }
    } else {
        decode_ok = false;
        rate_ok = false;
        counters_ok = false;
        trim_ok = false;
        render_ok = false;
        safety_ok = false;
    }
    let checks = HgbChecks {
        parse_ok,
        decode_ok,
        rate_ok,
        persist_ok,
        safety_ok,
        counters_ok,
        trim_ok,
        render_ok,
        replay_ok,
    };
    let order: [(&str, bool); 9] = [
        ("parse", parse_ok),
        ("decode", decode_ok),
        ("rate", rate_ok),
        ("persist", persist_ok),
        ("counters", counters_ok),
        ("trim", trim_ok),
        ("safety", safety_ok),
        ("render", render_ok),
        ("replay", replay_ok),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("hgb:{n}"));
    Ok(HgbResult {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        requests: creqs.len(),
        responses,
        records: creqs.len() + cseeds.len(),
    })
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (raw HTML metacharacters reaching the page).
pub fn run_httpd_clean(case: &HttpdCase, mutate: bool) -> Result<HgbResult, String> {
    run_httpd(
        case,
        if mutate {
            HgbMut::DropEscape
        } else {
            HgbMut::Clean
        },
    )
}

/// A field-by-field report of the first mismatches between the pinned
/// header's records and the reference (used in test failures and as
/// evidence).
pub fn diff_report(case: &HttpdCase) -> Result<String, String> {
    let exe = exe(HgbMut::Clean)?;
    let script = render_script(case);
    let out = run_script(exe, &script)?;
    let text = String::from_utf8_lossy(&out);
    let (cseeds, creqs) = parse_output(&text)?;
    let refs = ref_run(case)?;
    let rseeds: Vec<CDigest> = refs
        .iter()
        .filter_map(|e| match e {
            RefEvent::Seed(g) => Some(g.clone()),
            _ => None,
        })
        .collect();
    let rreqs: Vec<&RefRec> = refs
        .iter()
        .filter_map(|e| match e {
            RefEvent::Req(r) => Some(r),
            _ => None,
        })
        .collect();
    let mut rep = String::new();
    for (i, (c, r)) in cseeds.iter().zip(rseeds.iter()).enumerate() {
        if c != r {
            rep.push_str(&format!("seed[{i}]: C={c:?}\n  ref={r:?}\n"));
        }
    }
    if cseeds.len() != rseeds.len() {
        rep.push_str(&format!(
            "seed count: C={} ref={}\n",
            cseeds.len(),
            rseeds.len()
        ));
    }
    for (i, (c, r)) in creqs.iter().zip(rreqs.iter()).enumerate() {
        if c.p != r.p {
            rep.push_str(&format!("req[{i}] parse: C={:?}\n  ref={:?}\n", c.p, r.p));
        }
        if c.f != r.f {
            rep.push_str(&format!(
                "req[{i}] decode: C={:?}\n  ref={:?}   (case f={:?})\n",
                c.f, r.f, c.f
            ));
        }
        if c.t != r.t {
            rep.push_str(&format!("req[{i}] rate: C={:?} ref={:?}\n", c.t, r.t));
        }
        if c.g != r.g {
            rep.push_str(&format!("req[{i}] persist: C=({}, {:016x}, {}B) ref=({}, {:016x}, {}B)\n",
                c.g.0, c.g.1, c.g.2.len(), r.g.0, r.g.1, r.g.2.len()));
        }
        if c.o != r.o {
            match (&c.o, &r.o) {
                (RefOut::Ok(cb), RefOut::Ok(rb)) => {
                    let n = cb.iter().zip(rb.iter()).position(|(a, b)| a != b);
                    rep.push_str(&format!(
                        "req[{i}] response: C {}B ref {}B first diff {:?}\n",
                        cb.len(),
                        rb.len(),
                        n.map(|k| (k, cb.get(k), rb.get(k)))
                    ));
                    if cb.len() < 900 && rb.len() < 900 {
                        rep.push_str(&format!(
                            "  C   {:?}\n  ref {:?}\n",
                            String::from_utf8_lossy(cb),
                            String::from_utf8_lossy(rb)
                        ));
                    } else {
                        let k = n.unwrap_or(cb.len().min(rb.len()));
                        let lo = k.saturating_sub(24);
                        rep.push_str(&format!(
                            "  C   ..{}..\n  ref ..{}..\n",
                            String::from_utf8_lossy(&cb[lo..(k + 24).min(cb.len())]),
                            String::from_utf8_lossy(&rb[lo..(k + 24).min(rb.len())])
                        ));
                    }
                }
                _ => rep.push_str(&format!("req[{i}] response: C={:?} ref={:?}\n", c.o, r.o)),
            }
        }
        if rep.len() > 12000 {
            rep.push_str("... (truncated)\n");
            break;
        }
    }
    if creqs.len() != rreqs.len() {
        rep.push_str(&format!(
            "request count: C={} ref={}\n",
            creqs.len(),
            rreqs.len()
        ));
    }
    if rep.is_empty() {
        rep.push_str("no differences\n");
    }
    Ok(rep)
}
