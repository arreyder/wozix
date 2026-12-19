//! ROCK Slice 74 `cogs_async_fetch` (A2-1394, ROCK-74): pin the A2-1390
//! (`edcca58b`) owned async CoGS FIFO service (`sdk/maux/common/cogs_async.c`
//! + `sdk/maux/include/cogs.h`) and `cogsfetch --json` framing
//! (`apps/maux/cogsfetch_core.h`, CLI invariants in `apps/maux/cogsfetch.c`)
//! HOST-side by compiling the pinned sources verbatim against a scripted
//! transport and comparing every transcript line against independent Rust
//! models of the state machine, the frame gate, the event routing and the
//! payload builders/parsers:
//!   - `COGS_AQ_FRAME_MAX=1040` submit gate and poll clamp, len LE16 order;
//!   - single-owner semantics: second open, second submit and raw write
//!     while busy are all `EBUSY`;
//!   - async routing: `DATA $91` streams without ending, `HTTP_DONE $95`
//!     (== `want_op`) ends DONE exactly once, other events are counted
//!     skipped, `ERROR $93` ends FAILED with the card code from payload[1],
//!     and the deadline fires first at equality as `COGS_AQ_TIMEOUT $FE`;
//!   - `cogsfetch`: `https://` URL rule, HTTP build layout (sock, flags,
//!     `"GET"`, ulen<=255), JSON_GET build/accumulator consistency, the
//!     DATA/HTTP_DONE/ERROR/$B2 chunk parsers, and the HASH one-shot
//!     helpers (`COGS_HASH_MAX=2045`, 32-byte digest, worthwhile rule).
//!
//! Twenty-four targeted mutations patch only temp copies of the pinned
//! sources; all must be killed by the witness bundle.

use crate::case::{
    CafCase, CafInput, CAF_ADVS, CAF_CLENS, CAF_DATA_NS, CAF_DIGEST_LENS, CAF_DONE_NS,
    CAF_ERR_NS, CAF_EVENT_LENS, CAF_EVENT_OPS, CAF_HASH_CAPS, CAF_HASH_LENS, CAF_HTTP_CAPS,
    CAF_JSON_CAPS, CAF_PLENS, CAF_RESULTS, CAF_SUBMIT_LENS, CAF_TIMEOUTS, CAF_TOTALS,
    CAF_ULENS, CAF_URL_VARIANTS, CAF_VLENS,
};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

pub const CAF_ASYNC_SHA: &str = "192876a3993c37519d32363c20303380454011b9bd93ba8666d56f2e1605c67b";
pub const CAF_COGS_H_SHA: &str = "8aa5df4e2df0eee9dac019cafbbc7ccf050fd4c7b8cd7dabc04460869e48cda3";
pub const CAF_CORE_SHA: &str = "0e57867ed4d41f3c8c87a6536712d8b9b55bec11f5152b673db8fdc1aaf0fc66";
pub const CAF_FETCH_SHA: &str = "3f6aae298a7a0936e735d78d21255e855d5af119b6ef5e3a67c59ececb40fd7b";

const REL_ASYNC: &str = "sdk/maux/common/cogs_async.c";
const REL_COGS_H: &str = "sdk/maux/include/cogs.h";
const REL_CORE: &str = "apps/maux/cogsfetch_core.h";
const REL_FETCH: &str = "apps/maux/cogsfetch.c";

/// Resolve the pinned A2-1390 tree (`$A2_COGS_ASYNC_TREE`, sibling
/// `a2-1390`, then root) by the `cogs_async.c` pin.
pub fn caf_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_ASYNC_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1390"));
    }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(
        &cands,
        "edcca58b6ab52bddd972c4b6a651b5861822474b",
        &[
            crate::pin_tree::PinFile { rel: REL_ASYNC, sha: CAF_ASYNC_SHA },
            crate::pin_tree::PinFile { rel: REL_COGS_H, sha: CAF_COGS_H_SHA },
            crate::pin_tree::PinFile { rel: REL_CORE, sha: CAF_CORE_SHA },
            crate::pin_tree::PinFile { rel: REL_FETCH, sha: CAF_FETCH_SHA },
        ],
    )
}

/// Fail-closed source pins against the pinned A2-1390 bytes.
pub fn caf_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let a = String::from_utf8_lossy(&rd(REL_ASYNC)).into_owned();
    let h = String::from_utf8_lossy(&rd(REL_COGS_H)).into_owned();
    let c = String::from_utf8_lossy(&rd(REL_CORE)).into_owned();
    let f = String::from_utf8_lossy(&rd(REL_FETCH)).into_owned();
    vec![
        ("cogs_async.c sha", crate::sha256::sha256_hex(&rd(REL_ASYNC)) == CAF_ASYNC_SHA),
        ("cogs.h sha", crate::sha256::sha256_hex(&rd(REL_COGS_H)) == CAF_COGS_H_SHA),
        ("cogsfetch_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == CAF_CORE_SHA),
        ("cogsfetch.c sha", crate::sha256::sha256_hex(&rd(REL_FETCH)) == CAF_FETCH_SHA),
        ("frame max 1040", h.contains("#define COGS_AQ_FRAME_MAX 1040")),
        ("opcodes", h.contains("COGS_AQ_DATA      0x91") && h.contains("COGS_AQ_ERROR     0x93")
            && h.contains("COGS_AQ_HTTP_DONE 0x95") && h.contains("COGS_AQ_TIMEOUT   0xFE")),
        ("hash bounds", h.contains("COGS_HASH_MAX       2045u") && h.contains("COGS_HASH_DIGEST    32")),
        ("busy submit", a.contains("one transaction at a time") && a.contains("errno = EBUSY;")),
        ("owner raw write", a.contains("the single-FIFO owner rule")),
        ("data streams", a.contains("if (op == COGS_AQ_DATA)") && a.contains("the stream, not the end of it")),
        ("fetch json path", f.contains("\"--json\"") && f.contains("COGSFETCH_HTTP_RETAIN")
            && f.contains("COGSFETCH_HTTP_STREAM")),
        ("fetch status window", f.contains("if (status < 200 || status > 299)")),
        ("fetch slot range", f.contains("if (s < 1 || s > 7)")),
        ("fetch post-retain json_get", f.contains("COGSFETCH_OP_JSON_GET") && f.contains("status, &total, 1")),
        ("core https only", c.contains("https://") && c.contains("url[8] != '/'")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match caf_tree() {
        Ok(t) => caf_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

const DRIVER_C: &str = r##"/* Host driver: pinned A2-1390 cogs_async.c + cogsfetch_core.h driven
 * over a scripted transport; one scenario per stdin line. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cogs.h"
#include "cogsfetch_core.h"

static uint32_t fnv(const unsigned char *p, unsigned n) {
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < n; i++) { h ^= p[i]; h *= 0x01000193u; }
    return h;
}
static unsigned char pat(unsigned i) { return (unsigned char)(i * 31u + 7u); }

struct T {
    int acq_mode; unsigned acq_calls, releases;
    int send_fail;
    unsigned sent_len; unsigned char sent[3000];
    int has_ev; unsigned ev_op, ev_len; int ev_used;
    unsigned long nowv;
};
static int t_acquire(void *ctx) {
    struct T *t = ctx; t->acq_calls++;
    if (t->acq_mode == 1) { errno = EBUSY; return -1; }
    if (t->acq_mode == 2) { errno = ENODEV; return -1; }
    return 0;
}
static void t_release(void *ctx) { ((struct T *)ctx)->releases++; }
static int t_send(void *ctx, const unsigned char *fr, unsigned len) {
    struct T *t = ctx;
    if (t->send_fail) { errno = EIO; return -1; }
    t->sent_len = len;
    if (len <= sizeof t->sent) memcpy(t->sent, fr, len);
    return 0;
}
static int t_recv(void *ctx, unsigned char *pl, unsigned cap, unsigned *len, unsigned char *op) {
    struct T *t = ctx;
    if (!t->has_ev || t->ev_used) return 0;
    t->ev_used = 1;
    unsigned n = t->ev_len < cap ? t->ev_len : cap;
    for (unsigned i = 0; i < n; i++) pl[i] = pat(i);
    *len = t->ev_len; *op = (unsigned char)t->ev_op;
    return 1;
}
static unsigned long t_now(void *ctx) { return ((struct T *)ctx)->nowv; }

static const unsigned TAB_SUBMIT[] = {0,1,3,255,1040,1041};
static const unsigned TAB_TO[] = {0,1,100};
static const unsigned TAB_ADV[] = {0,1,100,101};
static const unsigned TAB_EOP[] = {0,0x91,0x95,0x93,0x94};
static const unsigned TAB_ELEN[] = {0,1,2,7,1040,1041,1500};
static const unsigned TAB_ULEN[] = {0,1,8,9,20,255,256};
static const unsigned TAB_HCAP[] = {0,10,11,266,267,512};
static const unsigned TAB_PLEN[] = {0,1,3,255,256};
static const unsigned TAB_JCAP[] = {0,1,2,4,257,258};
static const unsigned TAB_RES[] = {0,13,14};
static const unsigned TAB_VLEN[] = {0,1,4,300};
static const unsigned TAB_CLEN[] = {0,1,2,4,300};
static const unsigned TAB_DN[] = {0,1,2,5};
static const unsigned TAB_ON[] = {0,6,7,8};
static const unsigned TAB_TOT[] = {0,1,300,70000};
static const unsigned TAB_EN[] = {0,1,2,5};
static const unsigned TAB_HLEN[] = {0,1,32,2045,2046};
static const unsigned TAB_HCAP2[] = {0,2,3,34,2048,2049};
static const unsigned TAB_DIG[] = {0,31,32,33};
static const unsigned char TAB_FLAGS[] = {0x01,0x04,0x05};
static const char *TAB_URL[] = {"https://a","https://","https:///","http://a","","https:// a","https:/a","https://a/b"};

static unsigned char PAY[2100];
static unsigned char BUF[700];
static unsigned char BUF2[700];

static void line_a(unsigned p0,unsigned p1,unsigned p2,unsigned p3,unsigned p4,unsigned p5,unsigned p6) {
    struct T t; memset(&t, 0, sizeof t);
    t.acq_mode = (int)p0; t.send_fail = (p6 & 4) != 0;
    t.has_ev = TAB_EOP[p4] != 0; t.ev_op = TAB_EOP[p4]; t.ev_len = TAB_ELEN[p5];
    t.nowv = 1000;
    struct cogs_aq_xport x = {t_acquire, t_release, t_send, t_recv, t_now};
    static struct cogs_aq aq; memset(&aq, 0, sizeof aq);
    struct cogs_aq_event ev; memset(&ev, 0, sizeof ev);
    int orc, oe, sorc = 0, soe = 0, src_, se, dsrc = 0, dse = 0, rwrc = 0, rwe = 0;
    errno = 0; orc = cogs_aq_open(&aq, &x, &t); oe = errno;
    unsigned st1 = aq.state, acq1 = t.acq_calls;
    if (p6 & 8) { errno = 0; sorc = cogs_aq_open(&aq, &x, &t); soe = errno; }
    unsigned len = TAB_SUBMIT[p1];
    for (unsigned i = 0; i < sizeof PAY; i++) PAY[i] = pat(i);
    errno = 0; src_ = cogs_aq_submit(&aq, 0x20, 0x95, PAY, len, TAB_TO[p2]); se = errno;
    unsigned st2 = aq.state, slen = t.sent_len;
    uint32_t sf = slen && slen <= sizeof t.sent ? fnv(t.sent, slen) : 0x811c9dc5u;
    if (p6 & 1) { errno = 0; dsrc = cogs_aq_submit(&aq, 0x20, 0x95, PAY, len, TAB_TO[p2]); dse = errno; }
    if (p6 & 2) {
        static const unsigned char fr[3] = {0x20, 0, 0};
        errno = 0; rwrc = cogs_aq_write(&aq, fr, 3); rwe = errno;
    }
    t.nowv = 1000 + TAB_ADV[p3];
    errno = 0; int prc = cogs_aq_poll(&aq, &ev);
    uint32_t pf = fnv(aq.buf, ev.len);
    unsigned st3 = aq.state, matches = aq.matches, skipped = aq.skipped, lastop = aq.last_op;
    cogs_aq_close(&aq);
    printf("R A %d %d %u %u %d %d %d %d %u %u %u %d %d %d %d %d %u %u %u %u %u %u %u %u %u %u\n",
        orc, oe, st1, acq1, sorc, soe, src_, se, st2, slen, sf,
        dsrc, dse, rwrc, rwe, prc, ev.kind, ev.len, ev.card_err,
        st3, matches, skipped, lastop, pf, t.releases, aq.state);
}

static void make_url(unsigned n, char *dst) {
    static const char pre[8] = {'h','t','t','p','s',':','/','/'};
    for (unsigned i = 0; i < n; i++) dst[i] = i < 8 ? pre[i] : (char)('a' + (i - 8) % 26);
    dst[n] = 0;
}

static void line_h(unsigned p0, unsigned p1, unsigned p2) {
    static char url[300]; make_url(TAB_ULEN[p0], url);
    memset(BUF, 0, sizeof BUF);
    int rc = cogsfetch_http_build(url, TAB_FLAGS[p1], BUF, TAB_HCAP[p2]);
    uint32_t f = rc >= 0 ? fnv(BUF, (unsigned)rc) : 0;
    printf("R H %d %d %u %d %d %d\n", cogsfetch_url_ok(url), rc, f,
        rc >= 0 ? BUF[0] : -1, rc >= 0 ? BUF[1] : -1, rc >= 0 ? BUF[2] : -1);
}

static int feed_chunk(struct cogsfetch_json_acc *a, unsigned res, unsigned vlen, unsigned clen) {
    unsigned char pl[400];
    pl[0] = (unsigned char)res; pl[1] = (unsigned char)vlen; pl[2] = (unsigned char)(vlen >> 8);
    for (unsigned i = 0; i < clen && i < sizeof pl - 3; i++) pl[3 + i] = pat(i);
    int result = -99; unsigned vl = 999999, cl = 999999; const unsigned char *ch = 0;
    if (cogsfetch_json_chunk(pl, 3 + clen, &result, &vl, &ch, &cl) != 0) return -99;
    (void)ch;
    return cogsfetch_json_acc_feed(a, result, vl, cl);
}

static void line_j(unsigned p0, unsigned p1, unsigned p2, unsigned p3, unsigned p4, unsigned p5, unsigned p6) {
    static char path[300];
    unsigned plen = TAB_PLEN[p0];
    for (unsigned i = 0; i < plen; i++) path[i] = (char)('a' + i % 26);
    path[plen] = 0;
    memset(BUF, 0, sizeof BUF);
    int brc = cogsfetch_jsonget_build(path, BUF, TAB_JCAP[p1]);
    uint32_t bf = brc >= 0 ? fnv(BUF, (unsigned)brc) : 0;
    struct cogsfetch_json_acc acc; cogsfetch_json_acc_init(&acc);
    unsigned res = TAB_RES[p2], vlen = TAB_VLEN[p3];
    int f1 = feed_chunk(&acc, res, vlen, TAB_CLEN[p4]);
    unsigned res2 = res + (p6 == 1 ? 1 : 0), vlen2 = vlen + (p6 == 2 ? 1 : 0);
    int f2 = feed_chunk(&acc, res2, vlen2, TAB_CLEN[p5]);
    printf("R J %d %u %d %d %d %d %d %u %d %u\n", brc, bf, 0, f1, f2,
        cogsfetch_json_acc_done(&acc), acc.bad, acc.have, acc.result, acc.value_len);
}

static void line_p(unsigned p0,unsigned p1,unsigned p2,unsigned p3,unsigned p4,unsigned p5,unsigned p6,unsigned p7) {
    unsigned dn = TAB_DN[p0], on = TAB_ON[p2], en = TAB_EN[p5];
    unsigned char dp[16], op[16], ep[16];
    for (unsigned i = 0; i < sizeof dp; i++) dp[i] = pat(i);
    dp[0] = p1 ? 3 : 0;
    unsigned tot = TAB_TOT[p4];
    op[0] = 0; op[1] = (unsigned char)p3; op[2] = (unsigned char)(p3 >> 8);
    op[3] = (unsigned char)tot; op[4] = (unsigned char)(tot >> 8);
    op[5] = (unsigned char)(tot >> 16); op[6] = (unsigned char)(tot >> 24);
    for (unsigned i = 7; i < sizeof op; i++) op[i] = pat(i);
    for (unsigned i = 0; i < sizeof ep; i++) ep[i] = pat(i);
    ep[0] = p6 ? 0xFF : 0; ep[1] = (unsigned char)p7;
    unsigned char dsock = 0xEE, osock = 0xEE, esock = 0xEE, ecode = 0xEE;
    const unsigned char *body = 0; unsigned blen = 424242, status = 424242;
    unsigned long total = 424242;
    int drc = cogsfetch_data_parse(dp, dn, &dsock, &body, &blen);
    int orc = cogsfetch_httpdone_parse(op, on, &osock, &status, &total);
    int erc = cogsfetch_error_parse(ep, en, &esock, &ecode);
    printf("R P %d %d %d %d %d %d %lu %d %d %d\n", drc,
        drc == 0 || dn >= 1 ? dsock : -1, drc == 0 ? (int)blen : -1,
        orc, orc == 0 ? osock : -1, orc == 0 ? (int)status : -1, orc == 0 ? total : 0UL,
        erc, erc == 0 ? esock : -1, erc == 0 ? ecode : -1);
    (void)body;
}

static void line_s(unsigned p0, unsigned p1, unsigned p2, unsigned p3) {
    static unsigned char data[2100], hb[2100], dig_in[64], out[32];
    unsigned len = TAB_HLEN[p0];
    for (unsigned i = 0; i < sizeof data; i++) data[i] = pat(i);
    memset(hb, 0, sizeof hb);
    int brc = cogs_aq_hash_build(data, len, hb, TAB_HCAP2[p1]);
    uint32_t bf = brc >= 0 ? fnv(hb, (unsigned)brc) : 0;
    for (unsigned i = 0; i < sizeof dig_in; i++) dig_in[i] = pat(i);
    memset(out, 0, sizeof out);
    int drc = cogs_aq_hash_digest(dig_in, TAB_DIG[p3], out);
    uint32_t of = drc == 0 ? fnv(out, 32) : 0;
    printf("R S %d %u %d %u %d\n", brc, bf, drc, of, cogs_aq_hash_worthwhile((int)p2, len));
}

static void line_u(unsigned p0) {
    memset(BUF, 0, sizeof BUF);
    int brc = cogsfetch_http_build(TAB_URL[p0], COGSFETCH_HTTP_RETAIN, BUF, sizeof BUF);
    printf("R U %d %d\n", cogsfetch_url_ok(TAB_URL[p0]), brc);
}

int main(void) {
    char ln[256];
    while (fgets(ln, sizeof ln, stdin)) {
        unsigned a,b,c,d,e,f,g,h;
        if (sscanf(ln, "A %u %u %u %u %u %u %u", &a,&b,&c,&d,&e,&f,&g) == 7) line_a(a,b,c,d,e,f,g);
        else if (sscanf(ln, "H %u %u %u", &a,&b,&c) == 3) line_h(a,b,c);
        else if (sscanf(ln, "J %u %u %u %u %u %u %u", &a,&b,&c,&d,&e,&f,&g) == 7) line_j(a,b,c,d,e,f,g);
        else if (sscanf(ln, "P %u %u %u %u %u %u %u %u", &a,&b,&c,&d,&e,&f,&g,&h) == 8) line_p(a,b,c,d,e,f,g,h);
        else if (sscanf(ln, "S %u %u %u %u", &a,&b,&c,&d) == 4) line_s(a,b,c,d);
        else if (sscanf(ln, "U %u", &a) == 1) line_u(a);
    }
    return 0;
}
"##;

fn patch1(src: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = src.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(src.replace(needle, repl))
}

/// Targeted mutations of temp copies of the pinned sources.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CafMut {
    Clean,
    FrameGateGe,
    LenOrderSwap,
    BusySubmit,
    DataEnds,
    ErrorNotFailed,
    CardErrByte,
    MatchCount,
    SkipCount,
    TimeoutGt,
    ClampRemove,
    RawWriteBusy,
    SecondOpen,
    HashAlgo,
    HashDigestLe,
    HashWorthLt,
    UrlSlash,
    HttpUlenGe,
    HttpMethodLen,
    DataSock,
    DoneStatusSwap,
    DoneMin6,
    AccBad,
    AccDoneResult,
    JsonCapOff,
}

pub const CAF_MUTATIONS: [CafMut; 24] = [
    CafMut::FrameGateGe,
    CafMut::LenOrderSwap,
    CafMut::BusySubmit,
    CafMut::DataEnds,
    CafMut::ErrorNotFailed,
    CafMut::CardErrByte,
    CafMut::MatchCount,
    CafMut::SkipCount,
    CafMut::TimeoutGt,
    CafMut::ClampRemove,
    CafMut::RawWriteBusy,
    CafMut::SecondOpen,
    CafMut::HashAlgo,
    CafMut::HashDigestLe,
    CafMut::HashWorthLt,
    CafMut::UrlSlash,
    CafMut::HttpUlenGe,
    CafMut::HttpMethodLen,
    CafMut::DataSock,
    CafMut::DoneStatusSwap,
    CafMut::DoneMin6,
    CafMut::AccBad,
    CafMut::AccDoneResult,
    CafMut::JsonCapOff,
];

impl CafMut {
    fn tag(self) -> &'static str {
        match self {
            CafMut::Clean => "clean",
            CafMut::FrameGateGe => "frame-gate",
            CafMut::LenOrderSwap => "len-order",
            CafMut::BusySubmit => "busy-submit",
            CafMut::DataEnds => "data-ends",
            CafMut::ErrorNotFailed => "error-not-failed",
            CafMut::CardErrByte => "card-err-byte",
            CafMut::MatchCount => "match-count",
            CafMut::SkipCount => "skip-count",
            CafMut::TimeoutGt => "timeout-gt",
            CafMut::ClampRemove => "clamp-remove",
            CafMut::RawWriteBusy => "raw-write-busy",
            CafMut::SecondOpen => "second-open",
            CafMut::HashAlgo => "hash-algo",
            CafMut::HashDigestLe => "hash-digest-le",
            CafMut::HashWorthLt => "hash-worth-lt",
            CafMut::UrlSlash => "url-slash",
            CafMut::HttpUlenGe => "http-ulen-ge",
            CafMut::HttpMethodLen => "http-method-len",
            CafMut::DataSock => "data-sock",
            CafMut::DoneStatusSwap => "done-status-swap",
            CafMut::DoneMin6 => "done-min6",
            CafMut::AccBad => "acc-bad",
            CafMut::AccDoneResult => "acc-done-result",
            CafMut::JsonCapOff => "json-cap-off",
        }
    }
    fn index(self) -> usize {
        match self {
            CafMut::Clean => 0,
            CafMut::FrameGateGe => 1,
            CafMut::LenOrderSwap => 2,
            CafMut::BusySubmit => 3,
            CafMut::DataEnds => 4,
            CafMut::ErrorNotFailed => 5,
            CafMut::CardErrByte => 6,
            CafMut::MatchCount => 7,
            CafMut::SkipCount => 8,
            CafMut::TimeoutGt => 9,
            CafMut::ClampRemove => 10,
            CafMut::RawWriteBusy => 11,
            CafMut::SecondOpen => 12,
            CafMut::HashAlgo => 13,
            CafMut::HashDigestLe => 14,
            CafMut::HashWorthLt => 15,
            CafMut::UrlSlash => 16,
            CafMut::HttpUlenGe => 17,
            CafMut::HttpMethodLen => 18,
            CafMut::DataSock => 19,
            CafMut::DoneStatusSwap => 20,
            CafMut::DoneMin6 => 21,
            CafMut::AccBad => 22,
            CafMut::AccDoneResult => 23,
            CafMut::JsonCapOff => 24,
        }
    }
    fn is_core(self) -> bool {
        matches!(
            self,
            CafMut::UrlSlash
                | CafMut::HttpUlenGe
                | CafMut::HttpMethodLen
                | CafMut::DataSock
                | CafMut::DoneStatusSwap
                | CafMut::DoneMin6
                | CafMut::AccBad
                | CafMut::AccDoneResult
                | CafMut::JsonCapOff
        )
    }
}

const MUT_SLOTS: usize = 25;

fn patched_async(src: &str, mode: CafMut) -> Result<String, String> {
    Ok(match mode {
        CafMut::Clean | CafMut::UrlSlash | CafMut::HttpUlenGe | CafMut::HttpMethodLen
        | CafMut::DataSock | CafMut::DoneStatusSwap | CafMut::DoneMin6 | CafMut::AccBad
        | CafMut::AccDoneResult | CafMut::JsonCapOff => src.to_string(),
        CafMut::FrameGateGe => patch1(src,
            "if (len > COGS_AQ_FRAME_MAX || (len && !payload))",
            "if (len >= COGS_AQ_FRAME_MAX || (len && !payload)) /* A2-1394 mutation */", "FrameGateGe")?,
        CafMut::LenOrderSwap => patch1(src,
            "    aq->buf[1] = (unsigned char)len;\n    aq->buf[2] = (unsigned char)(len >> 8);",
            "    aq->buf[2] = (unsigned char)len; /* A2-1394 mutation */\n    aq->buf[1] = (unsigned char)(len >> 8);", "LenOrderSwap")?,
        CafMut::BusySubmit => patch1(src,
            "    if (aq->state == COGS_AQ_BUSY) {     /* one transaction at a time */\n        errno = EBUSY;\n        return -1;\n    }",
            "    /* A2-1394 mutation: busy check removed */", "BusySubmit")?,
        CafMut::DataEnds => patch1(src,
            "    if (op == COGS_AQ_DATA)\n        return 1;                       /* the stream, not the end of it */",
            "    /* A2-1394 mutation: DATA falls through */", "DataEnds")?,
        CafMut::ErrorNotFailed => patch1(src,
            "        aq->card_err = ev->card_err;\n        aq->state = COGS_AQ_FAILED;",
            "        aq->card_err = ev->card_err; /* A2-1394 mutation */", "ErrorNotFailed")?,
        CafMut::CardErrByte => patch1(src,
            "ev->card_err = (unsigned char)(len >= 2 ? aq->buf[1]",
            "ev->card_err = (unsigned char)(len >= 2 ? aq->buf[0] /* A2-1394 mutation */", "CardErrByte")?,
        CafMut::MatchCount => patch1(src, "        ++aq->matches;", "        /* A2-1394 mutation */", "MatchCount")?,
        CafMut::SkipCount => patch1(src, "        ++aq->skipped;", "        /* A2-1394 mutation */", "SkipCount")?,
        CafMut::TimeoutGt => patch1(src,
            "(long)(aq->x->now(aq->ctx) - aq->deadline) >= 0",
            "(long)(aq->x->now(aq->ctx) - aq->deadline) > 0 /* A2-1394 mutation */", "TimeoutGt")?,
        CafMut::ClampRemove => patch1(src,
            "    if (len > COGS_AQ_FRAME_MAX)\n        len = COGS_AQ_FRAME_MAX;",
            "    /* A2-1394 mutation: clamp removed */", "ClampRemove")?,
        CafMut::RawWriteBusy => patch1(src,
            "    if (aq->state == COGS_AQ_BUSY) {    /* the single-FIFO owner rule */\n        errno = EBUSY;\n        return -1;\n    }",
            "    /* A2-1394 mutation: owner rule removed */", "RawWriteBusy")?,
        CafMut::SecondOpen => patch1(src,
            "    if (aq->state != COGS_AQ_CLOSED) {  /* this struct already owns a session */",
            "    if (0) { /* A2-1394 mutation */", "SecondOpen")?,
        CafMut::HashAlgo => patch1(src,
            "    buf[0] = 0;                                 /* 0: SHA-256 */",
            "    buf[0] = 1; /* A2-1394 mutation */", "HashAlgo")?,
        CafMut::HashDigestLe => patch1(src,
            "if (!p || !out || len < COGS_HASH_DIGEST)",
            "if (!p || !out || len <= COGS_HASH_DIGEST) /* A2-1394 mutation */", "HashDigestLe")?,
        CafMut::HashWorthLt => patch1(src,
            "return hw_has_cogs && len <= COGS_HASH_MAX;",
            "return hw_has_cogs && len < COGS_HASH_MAX; /* A2-1394 mutation */", "HashWorthLt")?,
    })
}

fn patched_core(src: &str, mode: CafMut) -> Result<String, String> {
    Ok(match mode {
        CafMut::UrlSlash => patch1(src,
            "return url[8] != '\\0' && url[8] != '/' && url[8] != ' ';",
            "return url[8] != '\\0' && url[8] != ' '; /* A2-1394 mutation */", "UrlSlash")?,
        CafMut::HttpUlenGe => patch1(src,
            "    if (ulen == 0 || ulen > 255)",
            "    if (ulen == 0 || ulen >= 255) /* A2-1394 mutation */", "HttpUlenGe")?,
        CafMut::HttpMethodLen => patch1(src,
            "    buf[2] = 3;", "    buf[2] = 4; /* A2-1394 mutation */", "HttpMethodLen")?,
        CafMut::DataSock => patch1(src,
            "    if (p[0] != COGSFETCH_SOCK)\n        return -1;",
            "    /* A2-1394 mutation: sock check removed */", "DataSock")?,
        CafMut::DoneStatusSwap => patch1(src,
            "*status = (unsigned)p[1] | ((unsigned)p[2] << 8);",
            "*status = (unsigned)p[2] | ((unsigned)p[1] << 8); /* A2-1394 mutation */", "DoneStatusSwap")?,
        CafMut::DoneMin6 => patch1(src,
            "    if (n < 7)\n        return -1;\n    if (sock)\n        *sock = p[0];\n    if (status)",
            "    if (n < 6) /* A2-1394 mutation */\n        return -1;\n    if (sock)\n        *sock = p[0];\n    if (status)", "DoneMin6")?,
        CafMut::AccBad => patch1(src,
            "        a->bad = 1;", "        /* A2-1394 mutation */", "AccBad")?,
        CafMut::AccDoneResult => patch1(src,
            "return !a->bad && a->result == 0 && a->have >= a->value_len;",
            "return !a->bad && a->have >= a->value_len; /* A2-1394 mutation */", "AccDoneResult")?,
        CafMut::JsonCapOff => patch1(src,
            "if (plen > 255 || cap < 2 + plen)",
            "if (plen > 255 || cap < 1 + plen) /* A2-1394 mutation */", "JsonCapOff")?,
        _ => src.to_string(),
    })
}

fn build_exe(mode: CafMut) -> Result<PathBuf, String> {
    let tree = caf_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-caf-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let rd = |rel: &str| -> Result<String, String> {
        Ok(String::from_utf8_lossy(&std::fs::read(tree.join(rel)).map_err(|e| e.to_string())?).into_owned())
    };
    let async_src = patched_async(&rd(REL_ASYNC)?, mode)?;
    let core_src = if mode.is_core() { patched_core(&rd(REL_CORE)?, mode)? } else { rd(REL_CORE)? };
    std::fs::write(dir.join("cogs_async.c"), &async_src).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("cogsfetch_core.h"), &core_src).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("cogs.h"), rd(REL_COGS_H)?).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("caf_driver");
    let inc = format!("-I{}", dir.display());
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(&inc)
        .arg(dir.join("driver.c"))
        .arg(dir.join("cogs_async.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc cogs_async_fetch ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: CafMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; MUT_SLOTS] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust models ----------------------------------------------

const EBUSY: i32 = 16;
const EINVAL: i32 = 22;
const EBADF: i32 = 9;
const ENODEV: i32 = 19;
#[allow(dead_code)]
const ETIMEDOUT: i32 = 110;
const EIO: i32 = 5;
const FRAME_MAX: u32 = 1040;

fn fnv32(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn pat(i: usize) -> u8 {
    (i as u32 * 31 + 7) as u8
}

fn pat_bytes(n: usize) -> Vec<u8> {
    (0..n).map(pat).collect()
}

fn make_url(n: usize) -> Vec<u8> {
    let pre = b"https://";
    (0..n).map(|i| if i < 8 { pre[i] } else { b'a' + ((i - 8) % 26) as u8 }).collect()
}

fn url_ok(url: &[u8]) -> bool {
    url.len() >= 9 && &url[..8] == b"https://" && url[8] != 0 && url[8] != b'/' && url[8] != b' '
}

struct AqSim {
    state: u8,
    acq_calls: u32,
    releases: u32,
    matches: u32,
    skipped: u32,
    last_op: u8,
    deadline: u64,
}

impl AqSim {
    fn new() -> AqSim {
        AqSim { state: 0, acq_calls: 0, releases: 0, matches: 0, skipped: 0, last_op: 0, deadline: 0 }
    }
    fn open(&mut self, acq_mode: u32) -> (i32, i32) {
        if self.state != 0 {
            return (-1, EBUSY);
        }
        self.acq_calls += 1;
        match acq_mode {
            1 => (-1, EBUSY),
            2 => (-1, ENODEV),
            _ => {
                self.state = 1;
                self.matches = 0;
                self.skipped = 0;
                self.last_op = 0;
                self.deadline = 0;
                (0, 0)
            }
        }
    }
    fn submit(&mut self, len: u32, timeout: u32, send_fail: bool) -> (i32, i32, Vec<u8>) {
        if self.state == 0 {
            return (-1, EBADF, Vec::new());
        }
        if self.state == 2 {
            return (-1, EBUSY, Vec::new());
        }
        if len > FRAME_MAX {
            return (-1, EINVAL, Vec::new());
        }
        if send_fail {
            self.state = 4;
            return (-1, EIO, Vec::new());
        }
        let mut frame = vec![0x20u8, (len & 0xFF) as u8, (len >> 8) as u8];
        frame.extend(pat_bytes(len as usize));
        self.state = 2;
        self.deadline = if timeout != 0 { 1000 + timeout as u64 } else { 0 };
        (0, 0, frame)
    }
    fn write(&mut self, send_fail: bool) -> (i32, i32) {
        if self.state == 0 {
            return (-1, EBADF);
        }
        if self.state == 2 {
            return (-1, EBUSY);
        }
        if send_fail {
            return (-1, EIO);
        }
        (0, 0)
    }
    fn poll(&mut self, now: u64, ev_op: u32, ev_len: u32) -> (i32, u8, u32, u8, Vec<u8>) {
        if self.state == 0 {
            return (-1, 0, 0, 0, Vec::new());
        }
        if self.state == 2 && self.deadline != 0 && now >= self.deadline {
            self.state = 4;
            self.last_op = 0xFE;
            self.deadline = 0;
            return (1, 0xFE, 0, 0, Vec::new());
        }
        if ev_op == 0 {
            return (0, 0, 0, 0, Vec::new());
        }
        let clen = ev_len.min(FRAME_MAX);
        let payload = pat_bytes(clen as usize);
        self.last_op = ev_op as u8;
        if ev_op == 0x93 {
            let cerr = if clen >= 2 { pat(1) } else if clen == 1 { pat(0) } else { 0 };
            self.state = 4;
            self.deadline = 0;
            return (1, 0x93, clen, cerr, payload);
        }
        if ev_op == 0x91 {
            return (1, 0x91, clen, 0, payload);
        }
        if self.state == 2 && ev_op == 0x95 {
            self.state = 3;
            self.deadline = 0;
            self.matches += 1;
        } else {
            self.skipped += 1;
        }
        (1, ev_op as u8, clen, 0, payload)
    }
    fn close(&mut self) {
        if self.state != 0 {
            self.releases += 1;
            self.state = 0;
        }
    }
}

fn m_a(i: &CafInput) -> String {
    let mut aq = AqSim::new();
    let send_fail = (i.p6 & 4) != 0;
    let (orc, oe) = aq.open(i.p0);
    let st1 = aq.state as u32;
    let acq1 = aq.acq_calls;
    let (sorc, soe) = if (i.p6 & 8) != 0 { aq.open(i.p0) } else { (0, 0) };
    let len = CAF_SUBMIT_LENS[i.p1 as usize];
    let timeout = CAF_TIMEOUTS[i.p2 as usize];
    let (src_, se, sent) = aq.submit(len, timeout, send_fail);
    let st2 = aq.state as u32;
    let slen = sent.len() as u32;
    let sf = fnv32(&sent);
    let (dsrc, dse) = if (i.p6 & 1) != 0 {
        let (r, e, _) = aq.submit(len, timeout, send_fail);
        (r, e)
    } else {
        (0, 0)
    };
    let (rwrc, rwe) = if (i.p6 & 2) != 0 { aq.write(send_fail) } else { (0, 0) };
    let now = 1000 + CAF_ADVS[i.p3 as usize] as u64;
    let (prc, kind, elen, cerr, payload) = aq.poll(now, CAF_EVENT_OPS[i.p4 as usize], CAF_EVENT_LENS[i.p5 as usize]);
    let pf = fnv32(&payload);
    let (st3, matches, skipped, lastop) = (aq.state as u32, aq.matches, aq.skipped, aq.last_op as u32);
    aq.close();
    format!(
        "R A {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}",
        orc, oe, st1, acq1, sorc, soe, src_, se, st2, slen, sf, dsrc, dse, rwrc, rwe, prc, kind,
        elen, cerr, st3, matches, skipped, lastop, pf, aq.releases, aq.state
    )
}

fn m_h(i: &CafInput) -> String {
    let ulen = CAF_ULENS[i.p0 as usize] as usize;
    let url = make_url(ulen);
    let flags = [0x01u8, 0x04, 0x05][i.p1 as usize];
    let cap = CAF_HTTP_CAPS[i.p2 as usize] as usize;
    let need = 11 + ulen;
    let ok = cogsfetch_url_ok_model(&url);
    if ulen == 0 || ulen > 255 || cap < need {
        return format!("R H {} -1 0 -1 -1 -1", u8::from(ok));
    }
    let mut buf = vec![0u8, flags, 3, b'G', b'E', b'T', ulen as u8];
    buf.extend_from_slice(&url);
    buf.extend_from_slice(&[0, 0, 0, 0]);
    format!(
        "R H {} {} {} {} {} {}",
        u8::from(ok),
        need as i32,
        fnv32(&buf),
        buf[0],
        buf[1],
        buf[2]
    )
}

fn cogsfetch_url_ok_model(url: &[u8]) -> bool {
    url_ok(url)
}

fn m_j(i: &CafInput) -> String {
    let plen = CAF_PLENS[i.p0 as usize] as usize;
    let cap = CAF_JSON_CAPS[i.p1 as usize] as usize;
    let path: Vec<u8> = (0..plen).map(|k| b'a' + (k % 26) as u8).collect();
    let (brc, bf) = if plen > 255 || cap < 2 + plen {
        (-1, 0)
    } else {
        let mut buf = vec![0u8, plen as u8];
        buf.extend_from_slice(&path);
        (buf.len() as i32, fnv32(&buf))
    };
    let res = CAF_RESULTS[i.p2 as usize] as i32;
    let vlen = CAF_VLENS[i.p3 as usize];
    let mut have: u32 = 0;
    let mut result: i32 = -1;
    let mut value_len: u32 = 0;
    let mut bad = false;
    let mut feeds = [0i32; 2];
    let chunks = [
        (res, vlen, CAF_CLENS[i.p4 as usize]),
        (
            res + if i.p6 == 1 { 1 } else { 0 },
            vlen + if i.p6 == 2 { 1 } else { 0 },
            CAF_CLENS[i.p5 as usize],
        ),
    ];
    for (k, (r, v, cl)) in chunks.iter().enumerate() {
        if result < 0 {
            result = *r;
            value_len = *v;
        }
        if *r != result || *v != value_len {
            bad = true;
        }
        if bad {
            feeds[k] = -1;
            continue;
        }
        if have + cl > value_len {
            feeds[k] = -1;
            continue;
        }
        have += cl;
        feeds[k] = 0;
    }
    let done = !bad && result == 0 && have >= value_len;
    format!(
        "R J {} {} 0 {} {} {} {} {} {} {}",
        brc, bf, feeds[0], feeds[1], u8::from(done), u8::from(bad), have, result, value_len
    )
}

fn m_p(i: &CafInput) -> String {
    let dn = CAF_DATA_NS[i.p0 as usize];
    let dsock: u8 = if i.p1 != 0 { 3 } else { 0 };
    let (drc, dsock_out, dblen): (i32, i32, i32) = if dn < 1 {
        (-1, -1, -1)
    } else if dsock != 0 {
        (-1, dsock as i32, -1)
    } else {
        (0, dsock as i32, (dn - 1) as i32)
    };
    let on = CAF_DONE_NS[i.p2 as usize];
    let tot = CAF_TOTALS[i.p4 as usize];
    let (orc, osock, status, total): (i32, i32, i32, u64) = if on < 7 {
        (-1, -1, -1, 0)
    } else {
        (0, 0, i.p3 as i32, tot as u64)
    };
    let en = CAF_ERR_NS[i.p5 as usize];
    let esock: u8 = if i.p6 != 0 { 0xFF } else { 0 };
    let (erc, esock_out, ecode): (i32, i32, i32) = if en < 2 {
        (-1, -1, -1)
    } else {
        (0, esock as i32, i.p7 as i32)
    };
    format!(
        "R P {} {} {} {} {} {} {} {} {} {}",
        drc, dsock_out, dblen, orc, osock, status, total, erc, esock_out, ecode
    )
}

fn m_s(i: &CafInput) -> String {
    let len = CAF_HASH_LENS[i.p0 as usize];
    let cap = CAF_HASH_CAPS[i.p1 as usize];
    let (brc, bf) = if len > 2045 || cap < 3 + len {
        (-1, 0)
    } else {
        let mut buf = vec![0u8, (len & 0xFF) as u8, (len >> 8) as u8];
        buf.extend(pat_bytes(len as usize));
        (buf.len() as i32, fnv32(&buf))
    };
    let dig_len = CAF_DIGEST_LENS[i.p3 as usize];
    let (drc, of) = if dig_len < 32 {
        (-1, 0)
    } else {
        (0, fnv32(&pat_bytes(32)))
    };
    let worth = u8::from(i.p2 != 0 && len <= 2045);
    format!("R S {} {} {} {} {}", brc, bf, drc, of, worth)
}

fn m_u(i: &CafInput) -> String {
    let s = CAF_URL_VARIANTS[i.p0 as usize];
    let url = s.as_bytes();
    let ok = url_ok(url);
    let ulen = url.len();
    let brc = if ulen == 0 || ulen > 255 { -1 } else { (11 + ulen) as i32 };
    format!("R U {} {}", u8::from(ok), brc)
}

fn caf_expected(inp: &CafInput) -> String {
    match inp.kind {
        0 => m_a(inp),
        1 => m_h(inp),
        2 => m_j(inp),
        3 => m_p(inp),
        4 => m_s(inp),
        _ => m_u(inp),
    }
}

fn caf_input_line(inp: &CafInput) -> String {
    match inp.kind {
        0 => format!("A {} {} {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6),
        1 => format!("H {} {} {}", inp.p0, inp.p1, inp.p2),
        2 => format!("J {} {} {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6),
        3 => format!("P {} {} {} {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7),
        4 => format!("S {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3),
        _ => format!("U {}", inp.p0),
    }
}

fn signature_for(inp: &CafInput) -> &'static str {
    match inp.kind {
        0 => {
            if inp.p1 >= 4 {
                "caf:len"
            } else if inp.p6 & 8 != 0 {
                "caf:open"
            } else if inp.p6 & 1 != 0 {
                "caf:ds"
            } else if inp.p6 & 2 != 0 {
                "caf:rw"
            } else if inp.p4 == 1 {
                "caf:data"
            } else if inp.p4 == 3 {
                "caf:error"
            } else if inp.p4 == 2 {
                "caf:done"
            } else if inp.p4 == 4 {
                "caf:skip"
            } else {
                "caf:aq"
            }
        }
        1 => "caf:http",
        2 => "caf:json",
        3 => "caf:parse",
        4 => "caf:hash",
        _ => "caf:url",
    }
}

// ---- per-case run ----

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CafRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &CafCase, mode: CafMut) -> Result<CafRun, String> {
    if !pins_ok() {
        return Ok(CafRun {
            passed: false,
            failure_signature: Some("caf:pin".into()),
            transcript_sha: String::new(),
        });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        input.push_str(&caf_input_line(inp));
        input.push('\n');
        expected.push(caf_expected(inp));
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-caf-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(CafRun {
            passed: false,
            failure_signature: Some("caf:driver_crash".into()),
            transcript_sha: String::new(),
        });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_CAF_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("CAF MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp).to_string());
            break;
        }
    }
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("caf:frame".into());
    }
    Ok(CafRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:08x}", fnv32(stdout.as_bytes())),
    })
}

pub fn run_caf(case: &CafCase, mode: CafMut) -> Result<CafRun, String> {
    run_case(case, mode)
}

pub fn run_caf_clean(case: &CafCase, _mutate: bool) -> Result<CafRun, String> {
    run_case(case, CafMut::Clean)
}

/// One tripwire per mutation family in `CAF_MUTATIONS`.
pub fn caf_witness_case() -> CafCase {
    CafCase {
        inputs: crate::case::caf_witness_inputs(),
    }
}

pub const CAF_MAX: usize = crate::case::CAF_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = caf_witness_case();
        assert!(case.in_support());
        let r = run_caf(&case, CafMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = caf_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in CAF_MUTATIONS {
            let r = run_caf(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
    }
}


