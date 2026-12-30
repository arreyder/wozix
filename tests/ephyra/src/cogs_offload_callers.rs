//! ROCK Slice 75 `cogs_offload_callers` (A2-1401, ROCK-75): pin the
//! A2-1397 (`60a12461`) Step B CoGS offload callers HOST-side by compiling
//! the pinned framing/parsing sources verbatim (`cogs_async.c` RESOLVE/
//! RANDOM sections, `cogsfetch_core.h`, `lanfmt.h`) against a scripted
//! host driver and comparing every transcript line with independent Rust
//! models:
//!   - `httpget https://` dispatch: scheme selection mirrors
//!     `apps/maux/httpget.c` (`strncmp https://` -> card path with
//!     STREAM|HDRS, plain `http://` -> `lan_parse_url`), host/port/path
//!     boundaries (colon-in-path, port 0/65535/65536/non-digit/empty),
//!     and clean failure (never a silent downgrade) when the card or
//!     parse fails;
//!   - `maux_resolve` RESOLVE `$0B`: build bounds (1..255, cap), reply
//!     result mapping (1 NOT_JOINED -> EHOSTUNREACH, else ENOENT), the
//!     naddr/length/max gates, and the worthwhile decision;
//!   - `maux_random_*` RANDOM `$31`: count bounds (1..255), short-reply
//!     rejection, the worthwhile rule, and the 255-byte chunking a caller
//!     applies above one frame (the software-mixer fallback itself lives
//!     in LLVM-MOS-only `random.c`, pinned by source SHA below).
//!
//! Twenty-three targeted mutations of temp copies of the pinned sources
//! must all be killed. `httpget.c`, `random.c`, `resolve_cogs.c`, and
//! `cogs_open.c` are LLVM-MOS-only, so their dispatch/fallback contracts
//! are pinned by SHA-256 plus verbatim source-string pins.

use crate::case::{
    CoCase, CoInput, CO_CAPS, CO_CHUNK_LENS, CO_COUNTS,
    CO_HOST_LENS, CO_HDRS, CO_MAXES, CO_NADDRS, CO_NAME_LENS, CO_PATH_LENS, CO_PORT_SEGS,
    CO_RCAPS, CO_REPLY_LENS, CO_RESULTS, CO_SCHEMES, CO_WANTS,
};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

pub const CO_ASYNC_SHA: &str = "91b213a6476259d52a784061946313b98fd8bc63660636d33ba0a7f7e50050d9";
pub const CO_COGS_H_SHA: &str = "df522f5601dc1cba05cbe04eb797008489a088c477f74bcc57bb255aba380926";
pub const CO_CORE_SHA: &str = "0e57867ed4d41f3c8c87a6536712d8b9b55bec11f5152b673db8fdc1aaf0fc66";
pub const CO_LANFMT_SHA: &str = "9c5d189b3ba6e2d7bc0eea8a7234bf644213a84bc72d6229374ed1709c9f5636";
pub const CO_HTTPGET_SHA: &str = "0230718ae5e15ec3a99ed91cfff05e1a26a0adc4347814b0360207740814bfe3";
pub const CO_RANDOM_SHA: &str = "698f385b648e15d4fd836b968e3546ad8bacbbe58b0cbd7965634ab3584c0992";
pub const CO_RESOLVE_SHA: &str = "3e20f267999f1c22041d86e383d20a9ea52927e4ff027c8bbe6aa4f35b024e98";
pub const CO_OPEN_SHA: &str = "4fe27a49d1bd699505963426ac84d1ef97a2ec2375fae01a2b723cef84915f9c";

const REL_ASYNC: &str = "sdk/maux/common/cogs_async.c";
const REL_COGS_H: &str = "sdk/maux/include/cogs.h";
const REL_CORE: &str = "apps/maux/cogsfetch_core.h";
const REL_LANFMT: &str = "apps/maux/lanfmt.h";
const REL_HTTPGET: &str = "apps/maux/httpget.c";
const REL_RANDOM: &str = "sdk/maux/common/random.c";
const REL_RESOLVE: &str = "sdk/maux/common/resolve_cogs.c";
const REL_OPEN: &str = "sdk/maux/common/cogs_open.c";

/// Resolve the pinned A2-1397 tree (`$A2_COGS_OFFLOAD_TREE`, sibling
/// `a2-1397`, then root) by the `cogs_async.c` pin.
pub fn co_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve(
        "A2_COGS_OFFLOAD_TREE",
        &["a2-1397"],
        &[
            crate::pin_tree::PinFile { rel: REL_ASYNC, sha: CO_ASYNC_SHA },
            crate::pin_tree::PinFile { rel: REL_COGS_H, sha: CO_COGS_H_SHA },
            crate::pin_tree::PinFile { rel: REL_CORE, sha: CO_CORE_SHA },
            crate::pin_tree::PinFile { rel: REL_LANFMT, sha: CO_LANFMT_SHA },
            crate::pin_tree::PinFile { rel: REL_HTTPGET, sha: CO_HTTPGET_SHA },
            crate::pin_tree::PinFile { rel: REL_RANDOM, sha: CO_RANDOM_SHA },
            crate::pin_tree::PinFile { rel: REL_RESOLVE, sha: CO_RESOLVE_SHA },
            crate::pin_tree::PinFile { rel: REL_OPEN, sha: CO_OPEN_SHA },
        ],
    )
}

/// Fail-closed source pins against the pinned A2-1397 bytes.
pub fn co_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let a = String::from_utf8_lossy(&rd(REL_ASYNC)).into_owned();
    let h = String::from_utf8_lossy(&rd(REL_COGS_H)).into_owned();
    let g = String::from_utf8_lossy(&rd(REL_HTTPGET)).into_owned();
    let r = String::from_utf8_lossy(&rd(REL_RANDOM)).into_owned();
    let v = String::from_utf8_lossy(&rd(REL_RESOLVE)).into_owned();
    let o = String::from_utf8_lossy(&rd(REL_OPEN)).into_owned();
    vec![
        ("cogs_async.c sha", crate::sha256::sha256_hex(&rd(REL_ASYNC)) == CO_ASYNC_SHA),
        ("cogs.h sha", crate::sha256::sha256_hex(&rd(REL_COGS_H)) == CO_COGS_H_SHA),
        ("cogsfetch_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == CO_CORE_SHA),
        ("lanfmt.h sha", crate::sha256::sha256_hex(&rd(REL_LANFMT)) == CO_LANFMT_SHA),
        ("httpget.c sha", crate::sha256::sha256_hex(&rd(REL_HTTPGET)) == CO_HTTPGET_SHA),
        ("random.c sha", crate::sha256::sha256_hex(&rd(REL_RANDOM)) == CO_RANDOM_SHA),
        ("resolve_cogs.c sha", crate::sha256::sha256_hex(&rd(REL_RESOLVE)) == CO_RESOLVE_SHA),
        ("cogs_open.c sha", crate::sha256::sha256_hex(&rd(REL_OPEN)) == CO_OPEN_SHA),
        ("resolve opcodes", h.contains("#define COGS_RESOLVE_OP        0x0B")
            && h.contains("#define COGS_RESOLVE_REPLY     0x8B")
            && h.contains("#define COGS_RESOLVE_NAME_MAX  255")),
        ("random opcodes", h.contains("#define COGS_RANDOM_OP        0x31")
            && h.contains("#define COGS_RANDOM_REPLY     0xB1")
            && h.contains("#define COGS_RANDOM_MAX        255")),
        ("httpget https dispatch", g.contains("strncmp(url, \"https://\", 8) == 0")
            && g.contains("return https_get(url, outfile, headers_only);")),
        ("httpget https flags", g.contains("COGSFETCH_HTTP_STREAM | COGSFETCH_HTTP_HDRS")),
        ("httpget no-card error", g.contains("httpget: no A2CoGS card (errno %d)")),
        ("httpget status window", g.contains("if (status < 200 || status > 299)")),
        ("random chunking gate", r.contains("len - done > COGS_RANDOM_MAX ? COGS_RANDOM_MAX")
            && r.contains("card_random(p, len) == 0")),
        ("random fallback mixer", r.contains("sw_next() >> 24") && r.contains("maux_random_seed")),
        ("resolve backend timeout", v.contains("COGS_RESOLVE_OP, COGS_RESOLVE_REPLY")
            && v.contains("8000")),
        ("resolve error mapping", v.contains("errno = EHOSTUNREACH") && v.contains("errno = ETIMEDOUT")),
        ("open scan order", o.contains("static const unsigned char scan[7] = { 6, 3, 1, 2, 4, 5, 7 };")),
        ("open enosys fallback", o.contains("errno == ENOSYS") && o.contains("errno = ENODEV;")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match co_tree() {
        Ok(t) => co_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

const DRIVER_C: &str = r##"/* Host driver: pinned A2-1397 framing (cogs_async.c RESOLVE/RANDOM,
 * cogsfetch_core.h, lanfmt.h) with httpget dispatch mirrored from
 * apps/maux/httpget.c main/https_get. One scenario per stdin line. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cogs.h"
#include "cogsfetch_core.h"
#include "lanfmt.h"

static uint32_t fnv(const unsigned char *p, unsigned n) {
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < n; i++) { h ^= p[i]; h *= 0x01000193u; }
    return h;
}
static uint32_t fnv2(const unsigned char *a, unsigned na, const unsigned char *b, unsigned nb) {
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < na; i++) { h ^= a[i]; h *= 0x01000193u; }
    for (unsigned i = 0; i < nb; i++) { h ^= b[i]; h *= 0x01000193u; }
    return h;
}
static unsigned char pat(unsigned i) { return (unsigned char)(i * 31u + 7u); }

static const unsigned TAB_NAMELEN[] = {0,1,3,255,256};
static const unsigned TAB_CAPS[] = {0,1,3,255,256};
static const unsigned TAB_RES[] = {0,1,2,3};
static const unsigned TAB_NADDR[] = {0,1,4,5};
static const int TAB_MAX[] = {0,1,5};
static const unsigned TAB_COUNT[] = {0,1,255,256,300};
static const unsigned TAB_RCAP[] = {0,1,2};
static const unsigned TAB_REPLYLEN[] = {0,1,254,255,256};
static const unsigned TAB_WANT[] = {0,1,255};
static const char *TAB_SCHEME[] = {"http://", "https://", "ftp://"};
static const unsigned TAB_HOSTLEN[] = {0,1,5,63,64,65};
static const char *TAB_PORTSEG[] = {"", ":80", ":0", ":65535", ":65536", ":12a3", ":", ""};
static const unsigned TAB_PATHLEN[] = {0,1,2,95,96};
static const unsigned TAB_CHUNK[] = {0,1,255,256,510,511};
static const char *TAB_HDR[] = {
    "HTTP/1.1 200 OK\r\n\r\n",
    "HTTP/1.0 404 Not Found\r\n\r\n",
    "HTTP/1.1 99 X\r\n\r\n",
    "HTTP/1.1 2000 X\r\n\r\n",
    "HTTP/1.1 abc\r\n\r\n",
    "ICY 200\r\n\r\n",
    "HTTP/1.1 301 Moved\r\nLocation: https://x/\r\n\r\n"
};

static void line_a(unsigned p0,unsigned p1,unsigned p2,unsigned p3,unsigned p4,unsigned p5,unsigned p6) {
    static char name[300];
    static unsigned char req[300], pay[64];
    unsigned nl = TAB_NAMELEN[p0];
    for (unsigned i = 0; i < nl; i++) name[i] = (char)('a' + i % 26);
    name[nl] = 0;
    memset(req, 0, sizeof req);
    errno = 0;
    int brc = cogs_aq_resolve_build(name, req, TAB_CAPS[p1]);
    int be = errno;
    uint32_t bf = brc >= 0 ? fnv(req, (unsigned)brc) : 0;
    for (unsigned i = 0; i < sizeof pay; i++) pay[i] = pat(i);
    pay[0] = (unsigned char)TAB_RES[p2];
    pay[1] = (unsigned char)TAB_NADDR[p3];
    unsigned exact = 2u + TAB_NADDR[p3] * 4u;
    unsigned rlen = p4 == 0 ? exact : (p4 == 1 ? (exact ? exact - 1 : 0) : exact + 3);
    static unsigned char addrs[8][4];
    memset(addrs, 0, sizeof addrs);
    errno = 0;
    int prc = cogs_aq_resolve_parse(pay, rlen, addrs, TAB_MAX[p5]);
    int pe = errno;
    uint32_t af = prc > 0 ? fnv(addrs[0], 4) : 0;
    printf("R A %d %d %u %d %d %d %u %d\n", brc, be, bf, prc, pe,
        prc >= 0 ? prc : -1, af, cogs_aq_resolve_worthwhile((int)p6));
}

static void line_b(unsigned p0,unsigned p1,unsigned p2,unsigned p3,unsigned p4) {
    static unsigned char req[2], pay[300], out[300];
    req[0] = 0xEE; req[1] = 0xEE;
    unsigned count = TAB_COUNT[p0];
    errno = 0;
    int brc = cogs_aq_random_build(count, req, TAB_RCAP[p1]);
    int be = errno;
    for (unsigned i = 0; i < sizeof pay; i++) pay[i] = pat(i);
    memset(out, 0, sizeof out);
    unsigned want = TAB_WANT[p3];
    errno = 0;
    int prc = cogs_aq_random_parse(pay, TAB_REPLYLEN[p2], out, want);
    int pe = errno;
    uint32_t of = prc == 0 ? fnv(out, want) : 0;
    printf("R B %d %d %d %d %d %u %d\n", brc, be, brc >= 0 ? req[0] : -1, prc, pe, of,
        cogs_aq_random_worthwhile((int)p4, count));
}

static void line_d(unsigned p0,unsigned p1,unsigned p2,unsigned p3) {
    static char url[512];
    static unsigned char req[300];
    static char host[64], path[96];
    url[0] = 0;
    strcat(url, TAB_SCHEME[p0]);
    unsigned hl = TAB_HOSTLEN[p1];
    for (unsigned i = 0; i < hl; i++) {
        char one[2] = {(char)('a' + i % 26), 0};
        strcat(url, one);
    }
    strcat(url, TAB_PORTSEG[p2]);
    if (p2 == 7) {
        strcat(url, "/x:y");
    } else if (TAB_PATHLEN[p3] > 0) {
        strcat(url, "/");
        for (unsigned i = 1; i < TAB_PATHLEN[p3]; i++) strcat(url, "p");
    }
    if (strncmp(url, "https://", 8) == 0) {
        memset(req, 0, sizeof req);
        int brc = cogsfetch_http_build(url, COGSFETCH_HTTP_STREAM | COGSFETCH_HTTP_HDRS, req, 288);
        uint32_t f = brc >= 0 ? fnv(req, (unsigned)brc) : 0;
        printf("R D 1 %d %d 0 0 %u\n", cogsfetch_url_ok(url), brc, f);
        return;
    }
    memset(host, 0, sizeof host);
    memset(path, 0, sizeof path);
    unsigned port = 777;
    int rc = lan_parse_url(url, host, sizeof host, &port, path, sizeof path);
    unsigned hlen = (unsigned)strlen(host), plen = (unsigned)strlen(path);
    printf("R D 0 %d %d %u %u %u\n", rc, (int)port, hlen, plen,
        fnv2((unsigned char *)host, hlen, (unsigned char *)path, plen));
}

static void line_s(unsigned p0) {
    static char loc[128];
    memset(loc, 0, sizeof loc);
    const char *hdr = TAB_HDR[p0];
    unsigned n = (unsigned)strlen(hdr);
    int redir = lan_http_redirect_https(hdr, n, loc, sizeof loc);
    printf("R S %d %d %u %ld\n", lan_http_status(hdr), redir,
        (unsigned)strlen(loc), lan_head_end(hdr, n));
}

static void line_c(unsigned p0,unsigned p1) {
    unsigned rem = TAB_CHUNK[p0], nch = 0, first = 0, last = 0;
    while (rem > 0) {
        unsigned want = rem > COGS_RANDOM_MAX ? COGS_RANDOM_MAX : rem;
        if (nch == 0) first = want;
        last = want;
        nch++;
        rem -= want;
    }
    printf("R C %u %u %u %d %d %d\n", nch, first, last,
        cogs_aq_resolve_worthwhile((int)p1),
        cogs_aq_random_worthwhile((int)p1, TAB_CHUNK[p0]),
        (int)COGS_RESOLVE_OP + (int)COGS_RESOLVE_REPLY + (int)COGS_RANDOM_OP +
            (int)COGS_RANDOM_REPLY + (int)COGSFETCH_OP_HTTP);
}

int main(void) {
    char ln[256];
    while (fgets(ln, sizeof ln, stdin)) {
        unsigned a,b,c,d,e,f,g;
        if (sscanf(ln, "A %u %u %u %u %u %u %u", &a,&b,&c,&d,&e,&f,&g) == 7) line_a(a,b,c,d,e,f,g);
        else if (sscanf(ln, "B %u %u %u %u %u", &a,&b,&c,&d,&e) == 5) line_b(a,b,c,d,e);
        else if (sscanf(ln, "D %u %u %u %u", &a,&b,&c,&d) == 4) line_d(a,b,c,d);
        else if (sscanf(ln, "S %u", &a) == 1) line_s(a);
        else if (sscanf(ln, "C %u %u", &a,&b) == 2) line_c(a,b);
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
pub enum CoMut {
    Clean,
    ResolveCapEq,
    ResolveMaxGe,
    ResolveResultSwap,
    ResolveNaddrBound,
    ResolveLenBound,
    ResolveMaxGate,
    ResolveWorth,
    RandomCount0,
    RandomMaxGe,
    RandomByte,
    RandomParseShort,
    RandomWorth,
    UrlSchemeLen,
    PortDefault,
    PortBound,
    ColonSlash,
    HostCap,
    StatusStrict,
    HeadEndOff,
    HttpMethodLen,
    UrlSlash,
    RandomMaxConst,
    ResolveOpcode,
}

pub const CO_MUTATIONS: [CoMut; 23] = [
    CoMut::ResolveCapEq,
    CoMut::ResolveMaxGe,
    CoMut::ResolveResultSwap,
    CoMut::ResolveNaddrBound,
    CoMut::ResolveLenBound,
    CoMut::ResolveMaxGate,
    CoMut::ResolveWorth,
    CoMut::RandomCount0,
    CoMut::RandomMaxGe,
    CoMut::RandomByte,
    CoMut::RandomParseShort,
    CoMut::RandomWorth,
    CoMut::UrlSchemeLen,
    CoMut::PortDefault,
    CoMut::PortBound,
    CoMut::ColonSlash,
    CoMut::HostCap,
    CoMut::StatusStrict,
    CoMut::HeadEndOff,
    CoMut::HttpMethodLen,
    CoMut::UrlSlash,
    CoMut::RandomMaxConst,
    CoMut::ResolveOpcode,
];

impl CoMut {
    fn tag(self) -> &'static str {
        match self {
            CoMut::Clean => "clean",
            CoMut::ResolveCapEq => "resolve-cap-eq",
            CoMut::ResolveMaxGe => "resolve-max-ge",
            CoMut::ResolveResultSwap => "resolve-result-swap",
            CoMut::ResolveNaddrBound => "resolve-naddr-bound",
            CoMut::ResolveLenBound => "resolve-len-bound",
            CoMut::ResolveMaxGate => "resolve-max-gate",
            CoMut::ResolveWorth => "resolve-worth",
            CoMut::RandomCount0 => "random-count0",
            CoMut::RandomMaxGe => "random-max-ge",
            CoMut::RandomByte => "random-byte",
            CoMut::RandomParseShort => "random-parse-short",
            CoMut::RandomWorth => "random-worth",
            CoMut::UrlSchemeLen => "url-scheme-len",
            CoMut::PortDefault => "port-default",
            CoMut::PortBound => "port-bound",
            CoMut::ColonSlash => "colon-slash",
            CoMut::HostCap => "host-cap",
            CoMut::StatusStrict => "status-strict",
            CoMut::HeadEndOff => "head-end-off",
            CoMut::HttpMethodLen => "http-method-len",
            CoMut::UrlSlash => "url-slash",
            CoMut::RandomMaxConst => "random-max-const",
            CoMut::ResolveOpcode => "resolve-opcode",
        }
    }
    fn index(self) -> usize {
        match self {
            CoMut::Clean => 0,
            CoMut::ResolveCapEq => 1,
            CoMut::ResolveMaxGe => 2,
            CoMut::ResolveResultSwap => 3,
            CoMut::ResolveNaddrBound => 4,
            CoMut::ResolveLenBound => 5,
            CoMut::ResolveMaxGate => 6,
            CoMut::ResolveWorth => 7,
            CoMut::RandomCount0 => 8,
            CoMut::RandomMaxGe => 9,
            CoMut::RandomByte => 10,
            CoMut::RandomParseShort => 11,
            CoMut::RandomWorth => 12,
            CoMut::UrlSchemeLen => 13,
            CoMut::PortDefault => 14,
            CoMut::PortBound => 15,
            CoMut::ColonSlash => 16,
            CoMut::HostCap => 17,
            CoMut::StatusStrict => 18,
            CoMut::HeadEndOff => 19,
            CoMut::HttpMethodLen => 20,
            CoMut::UrlSlash => 21,
            CoMut::RandomMaxConst => 22,
            CoMut::ResolveOpcode => 23,
        }
    }
    fn file(self) -> u8 {
        match self {
            // files vec order: 0 = cogs_async.c, 1 = cogs.h, 2 = cogsfetch_core.h, 3 = lanfmt.h
            CoMut::UrlSchemeLen | CoMut::PortDefault | CoMut::PortBound | CoMut::ColonSlash
            | CoMut::HostCap | CoMut::StatusStrict | CoMut::HeadEndOff => 3,
            CoMut::HttpMethodLen | CoMut::UrlSlash => 2,
            CoMut::RandomMaxConst | CoMut::ResolveOpcode => 1,
            _ => 0,
        }
    }
}

const MUT_SLOTS: usize = 24;

fn patched(src: &str, mode: CoMut) -> Result<String, String> {
    Ok(match mode {
        CoMut::ResolveCapEq => patch1(src,
            "if (n == 0 || n > COGS_RESOLVE_NAME_MAX || cap < n)",
            "if (n == 0 || n > COGS_RESOLVE_NAME_MAX || cap <= n) /* A2-1401 mutation */", "ResolveCapEq")?,
        CoMut::ResolveMaxGe => patch1(src,
            "if (n == 0 || n > COGS_RESOLVE_NAME_MAX || cap < n)",
            "if (n == 0 || n >= COGS_RESOLVE_NAME_MAX || cap < n) /* A2-1401 mutation */", "ResolveMaxGe")?,
        CoMut::ResolveResultSwap => patch1(src,
            "errno = p[0] == 1 ? EHOSTUNREACH : ENOENT;",
            "errno = p[0] == 1 ? ENOENT : EHOSTUNREACH; /* A2-1401 mutation */", "ResolveResultSwap")?,
        CoMut::ResolveNaddrBound => patch1(src,
            "if (naddr > 4 || 2u + naddr * 4u > len || (int)naddr > max)",
            "if (naddr > 5 || 2u + naddr * 4u > len || (int)naddr > max) /* A2-1401 mutation */", "ResolveNaddrBound")?,
        CoMut::ResolveLenBound => patch1(src,
            "2u + naddr * 4u > len",
            "2u + naddr * 4u >= len /* A2-1401 mutation */", "ResolveLenBound")?,
        CoMut::ResolveMaxGate => patch1(src,
            "if (naddr > 4 || 2u + naddr * 4u > len || (int)naddr > max)",
            "if (naddr > 4 || 2u + naddr * 4u > len) /* A2-1401 mutation */", "ResolveMaxGate")?,
        CoMut::ResolveWorth => patch1(src,
            "    return hw_has_cogs != 0;",
            "    return hw_has_cogs == 0; /* A2-1401 mutation */", "ResolveWorth")?,
        CoMut::RandomCount0 => patch1(src,
            "if (!buf || cap < 1 || count == 0 || count > COGS_RANDOM_MAX)",
            "if (!buf || cap < 1 || count > COGS_RANDOM_MAX) /* A2-1401 mutation */", "RandomCount0")?,
        CoMut::RandomMaxGe => patch1(src,
            "if (!buf || cap < 1 || count == 0 || count > COGS_RANDOM_MAX)",
            "if (!buf || cap < 1 || count == 0 || count >= COGS_RANDOM_MAX) /* A2-1401 mutation */", "RandomMaxGe")?,
        CoMut::RandomByte => patch1(src,
            "    buf[0] = (unsigned char)count;",
            "    buf[0] = (unsigned char)(count + 1); /* A2-1401 mutation */", "RandomByte")?,
        CoMut::RandomParseShort => patch1(src,
            "    if (!out || len < want || (want && !p))",
            "    if (!out || len <= want || (want && !p)) /* A2-1401 mutation */", "RandomParseShort")?,
        CoMut::RandomWorth => patch1(src,
            "    return hw_has_cogs && len != 0;",
            "    return hw_has_cogs && len == 0; /* A2-1401 mutation */", "RandomWorth")?,
        CoMut::UrlSchemeLen => patch1(src,
            "if (!url || strncmp(url, \"http://\", 7) != 0)",
            "if (!url || strncmp(url, \"http://\", 8) != 0) /* A2-1401 mutation */", "UrlSchemeLen")?,
        CoMut::PortDefault => patch1(src,
            "    *port = 80;",
            "    *port = 8080; /* A2-1401 mutation */", "PortDefault")?,
        CoMut::PortBound => patch1(src,
            "            if (v > 65535)",
            "            if (v > 65536) /* A2-1401 mutation */", "PortBound")?,
        CoMut::ColonSlash => patch1(src,
            "    if (colon && slash && colon > slash)",
            "    if (colon && slash && colon < slash) /* A2-1401 mutation */", "ColonSlash")?,
        CoMut::HostCap => patch1(src,
            "    if (n == 0 || n >= hostcap)",
            "    if (n == 0 || n > hostcap) /* A2-1401 mutation */", "HostCap")?,
        CoMut::StatusStrict => patch1(src,
            "    return i == 3 ? code : -1;",
            "    return i >= 2 ? code : -1; /* A2-1401 mutation */", "StatusStrict")?,
        CoMut::HeadEndOff => patch1(src,
            "        return (long)i + 4;",
            "        return (long)i + 3; /* A2-1401 mutation */", "HeadEndOff")?,
        CoMut::HttpMethodLen => patch1(src,
            "    buf[2] = 3;",
            "    buf[2] = 4; /* A2-1401 mutation */", "HttpMethodLen")?,
        CoMut::UrlSlash => patch1(src,
            "return url[8] != '\\0' && url[8] != '/' && url[8] != ' ';",
            "return url[8] != '\\0' && url[8] != ' '; /* A2-1401 mutation */", "UrlSlash")?,
        CoMut::RandomMaxConst => patch1(src,
            "#define COGS_RANDOM_MAX        255",
            "#define COGS_RANDOM_MAX        254 /* A2-1401 mutation */", "RandomMaxConst")?,
        CoMut::ResolveOpcode => patch1(src,
            "#define COGS_RESOLVE_OP        0x0B",
            "#define COGS_RESOLVE_OP        0x0C /* A2-1401 mutation */", "ResolveOpcode")?,
        CoMut::Clean => src.to_string(),
    })
}

fn build_exe(mode: CoMut) -> Result<PathBuf, String> {
    let tree = co_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-co-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let rd = |rel: &str| -> Result<String, String> {
        Ok(String::from_utf8_lossy(&std::fs::read(tree.join(rel)).map_err(|e| e.to_string())?).into_owned())
    };
    let mut files: Vec<(&str, String)> = vec![
        ("cogs_async.c", rd(REL_ASYNC)?),
        ("cogs.h", rd(REL_COGS_H)?),
        ("cogsfetch_core.h", rd(REL_CORE)?),
        ("lanfmt.h", rd(REL_LANFMT)?),
    ];
    if mode != CoMut::Clean {
        let idx = mode.file() as usize;
        let src = files[idx].1.clone();
        files[idx].1 = patched(&src, mode)?;
    }
    for (name, content) in &files {
        std::fs::write(dir.join(name), content).map_err(|e| e.to_string())?;
    }
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("co_driver");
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
            "gcc cogs_offload_callers ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: CoMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; MUT_SLOTS] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}


// ---- independent Rust models ----------------------------------------------

const EINVAL: i32 = 22;
const EIO: i32 = 5;
const ENOENT: i32 = 2;
const EHOSTUNREACH: i32 = 113;

fn fnv32(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn fnv2(a: &[u8], b: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &x in a.iter().chain(b.iter()) {
        h ^= x as u32;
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

fn alpha_bytes(n: usize) -> Vec<u8> {
    (0..n).map(|i| b'a' + (i % 26) as u8).collect()
}

fn m_a(i: &CoInput) -> String {
    let nl = CO_NAME_LENS[i.p0 as usize] as usize;
    let cap = CO_CAPS[i.p1 as usize] as usize;
    let name = alpha_bytes(nl);
    let (brc, be, bf): (i32, i32, u32) = if nl == 0 || nl > 255 || cap < nl {
        (-1, EINVAL, 0)
    } else {
        (nl as i32, 0, fnv32(&name))
    };
    let result = CO_RESULTS[i.p2 as usize];
    let naddr = CO_NADDRS[i.p3 as usize];
    let exact = 2 + 4 * naddr;
    let rlen = match i.p4 {
        0 => exact,
        1 => {
            if exact > 0 {
                exact - 1
            } else {
                0
            }
        }
        _ => exact + 3,
    };
    let max = CO_MAXES[i.p5 as usize] as i32;
    let (prc, pe, af): (i32, i32, u32) = if rlen < 2 {
        (-1, EIO, 0)
    } else if result != 0 {
        (-1, if result == 1 { EHOSTUNREACH } else { ENOENT }, 0)
    } else if naddr > 4 || 2 + 4 * naddr > rlen || (naddr as i32) > max {
        (-1, EIO, 0)
    } else {
        let a0: Vec<u8> = (0..4).map(|k| pat(2 + k)).collect();
        (naddr as i32, 0, if naddr > 0 { fnv32(&a0) } else { 0 })
    };
    let worth = u8::from(i.p6 != 0);
    format!(
        "R A {} {} {} {} {} {} {} {}",
        brc,
        be,
        bf,
        prc,
        pe,
        if prc >= 0 { prc } else { -1 },
        af,
        worth
    )
}

fn m_b(i: &CoInput) -> String {
    let count = CO_COUNTS[i.p0 as usize];
    let cap = CO_RCAPS[i.p1 as usize];
    let (brc, be, b0): (i32, i32, i32) = if cap < 1 || count == 0 || count > 255 {
        (-1, EINVAL, -1)
    } else {
        (1, 0, count as i32)
    };
    let rlen = CO_REPLY_LENS[i.p2 as usize];
    let want = CO_WANTS[i.p3 as usize];
    let (prc, pe, of): (i32, i32, u32) = if rlen < want {
        (-1, EIO, 0)
    } else {
        (0, 0, fnv32(&pat_bytes(want as usize)))
    };
    let worth = u8::from(i.p4 != 0 && count != 0);
    format!("R B {} {} {} {} {} {} {}", brc, be, b0, prc, pe, of, worth)
}

fn build_url(i: &CoInput) -> Vec<u8> {
    let mut url = CO_SCHEMES[i.p0 as usize].as_bytes().to_vec();
    url.extend(alpha_bytes(CO_HOST_LENS[i.p1 as usize] as usize));
    url.extend(CO_PORT_SEGS[i.p2 as usize].as_bytes());
    if i.p2 == 7 {
        url.extend(b"/x:y");
    } else if CO_PATH_LENS[i.p3 as usize] > 0 {
        url.push(b'/');
        for _ in 1..CO_PATH_LENS[i.p3 as usize] {
            url.push(b'p');
        }
    }
    url
}

fn url_ok(url: &[u8]) -> bool {
    url.len() >= 9 && &url[..8] == b"https://" && url[8] != 0 && url[8] != b'/' && url[8] != b' '
}

fn m_d(i: &CoInput) -> String {
    let url = build_url(i);
    if url.starts_with(b"https://") {
        let ulen = url.len();
        let need = 11 + ulen;
        let ok = url_ok(&url);
        if ulen == 0 || ulen > 255 || 288 < need {
            return format!("R D 1 {} -1 0 0 0", u8::from(ok));
        }
        let mut buf = vec![0u8, 0x03, 3, b'G', b'E', b'T', ulen as u8];
        buf.extend_from_slice(&url);
        buf.extend_from_slice(&[0, 0, 0, 0]);
        return format!(
            "R D 1 {} {} 0 0 {}",
            u8::from(ok),
            need as i32,
            fnv32(&buf)
        );
    }
    // lan_parse_url model (http:// only), mirroring partial-copy state.
    let fail = |port: i32, host: &[u8], path: &[u8]| {
        format!(
            "R D 0 -1 {} {} {} {}",
            port,
            host.len(),
            path.len(),
            fnv2(host, path)
        )
    };
    if !url.starts_with(b"http://") {
        return fail(777, &[], &[]);
    }
    let rest = &url[7..];
    let slash = rest.iter().position(|&c| c == b'/');
    let mut colon = rest.iter().position(|&c| c == b':');
    if let (Some(c), Some(s)) = (colon, slash) {
        if c > s {
            colon = None;
        }
    }
    let host_end_rel = colon.or(slash).unwrap_or(rest.len());
    let n = host_end_rel;
    if n == 0 || n >= 64 {
        return fail(777, &[], &[]);
    }
    let host = &rest[..n];
    let mut port: i32 = 80;
    if let Some(c) = colon {
        let q = &rest[c + 1..];
        if q.is_empty() {
            return fail(port, host, &[]);
        }
        let mut v: i64 = 0;
        let mut bad = false;
        for &ch in q {
            if ch == b'/' {
                break;
            }
            if !(b'0'..=b'9').contains(&ch) {
                bad = true;
                break;
            }
            v = v * 10 + (ch - b'0') as i64;
            if v > 65535 {
                bad = true;
                break;
            }
        }
        if bad {
            return fail(port, host, &[]);
        }
        port = v as i32;
    }
    let path: Vec<u8> = if let Some(s) = slash {
        let p = &rest[s..];
        if p.len() >= 96 {
            return fail(port, host, &[]);
        }
        p.to_vec()
    } else {
        vec![b'/']
    };
    format!(
        "R D 0 0 {} {} {} {}",
        port,
        host.len(),
        path.len(),
        fnv2(host, &path)
    )
}

fn lan_status(h: &[u8]) -> i32 {
    if !h.starts_with(b"HTTP/") {
        return -1;
    }
    let Some(sp) = h.iter().position(|&c| c == b' ') else {
        return -1;
    };
    let p = &h[sp + 1..];
    let mut code: i32 = 0;
    let mut i = 0;
    while i < 3 && i < p.len() && p[i].is_ascii_digit() {
        code = code * 10 + (p[i] - b'0') as i32;
        i += 1;
    }
    if i == 3 {
        code
    } else {
        -1
    }
}

fn lan_head_end(h: &[u8]) -> i32 {
    if h.len() < 4 {
        return -1;
    }
    for i in 0..h.len() - 3 {
        if &h[i..i + 4] == b"\r\n\r\n" {
            return (i + 4) as i32;
        }
    }
    -1
}

fn lan_location(h: &[u8]) -> Option<Vec<u8>> {
    let name = b"location:";
    let fold = |c: u8| -> u8 {
        if c.is_ascii_uppercase() {
            c + 32
        } else {
            c
        }
    };
    let mut i = 0;
    while i + 9 <= h.len() {
        if i != 0 && h[i - 1] != b'\n' {
            i += 1;
            continue;
        }
        if (0..9).all(|k| fold(h[i + k]) == name[k]) {
            let mut j = i + 9;
            while j < h.len() && (h[j] == b' ' || h[j] == b'\t') {
                j += 1;
            }
            let mut k = j;
            while k < h.len() && h[k] != b'\r' && h[k] != b'\n' {
                k += 1;
            }
            while k > j && (h[k - 1] == b' ' || h[k - 1] == b'\t') {
                k -= 1;
            }
            if k - j + 1 > 128 {
                return None;
            }
            return Some(h[j..k].to_vec());
        }
        i += 1;
    }
    None
}

fn m_s(i: &CoInput) -> String {
    let h = CO_HDRS[i.p0 as usize].as_bytes();
    let st = lan_status(h);
    let mut loc: Vec<u8> = Vec::new();
    let mut redir = 0;
    if [301, 302, 303, 307, 308].contains(&st) {
        if let Some(v) = lan_location(h) {
            loc = v;
            if loc.len() >= 8
                && loc[..8]
                    .iter()
                    .zip(b"https://".iter())
                    .all(|(&a, &b)| {
                        let fa = if a.is_ascii_uppercase() { a + 32 } else { a };
                        fa == b
                    })
            {
                redir = 1;
            }
        }
    }
    format!("R S {} {} {} {}", st, redir, loc.len(), lan_head_end(h))
}

fn m_c(i: &CoInput) -> String {
    let len = CO_CHUNK_LENS[i.p0 as usize];
    let mut rem = len;
    let (mut nch, mut first, mut last) = (0u32, 0u32, 0u32);
    while rem > 0 {
        let want = rem.min(255);
        if nch == 0 {
            first = want;
        }
        last = want;
        nch += 1;
        rem -= want;
    }
    let opcodes = 0x0B + 0x8B + 0x31 + 0xB1 + 0x20;
    format!(
        "R C {} {} {} {} {} {}",
        nch,
        first,
        last,
        u8::from(i.p1 != 0),
        u8::from(i.p1 != 0 && len != 0),
        opcodes
    )
}

fn co_expected(inp: &CoInput) -> String {
    match inp.kind {
        0 => m_a(inp),
        1 => m_b(inp),
        2 => m_d(inp),
        3 => m_s(inp),
        _ => m_c(inp),
    }
}

fn co_input_line(inp: &CoInput) -> String {
    match inp.kind {
        0 => format!("A {} {} {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6),
        1 => format!("B {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4),
        2 => format!("D {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3),
        3 => format!("S {}", inp.p0),
        _ => format!("C {} {}", inp.p0, inp.p1),
    }
}

fn signature_for(inp: &CoInput) -> &'static str {
    match inp.kind {
        0 => "co:resolve",
        1 => "co:random",
        2 => {
            if inp.p0 == 1 {
                "co:https"
            } else {
                "co:dispatch"
            }
        }
        3 => "co:status",
        _ => "co:chunk",
    }
}

// ---- per-case run ----

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CoRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &CoCase, mode: CoMut) -> Result<CoRun, String> {
    if !pins_ok() {
        return Ok(CoRun {
            passed: false,
            failure_signature: Some("co:pin".into()),
            transcript_sha: String::new(),
        });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        input.push_str(&co_input_line(inp));
        input.push('\n');
        expected.push(co_expected(inp));
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-co-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(CoRun {
            passed: false,
            failure_signature: Some("co:driver_crash".into()),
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
            if std::env::var_os("A2_CO_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("CO MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp).to_string());
            break;
        }
    }
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("co:frame".into());
    }
    Ok(CoRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:08x}", fnv32(stdout.as_bytes())),
    })
}

pub fn run_co(case: &CoCase, mode: CoMut) -> Result<CoRun, String> {
    run_case(case, mode)
}

pub fn run_co_clean(case: &CoCase, _mutate: bool) -> Result<CoRun, String> {
    run_case(case, CoMut::Clean)
}

/// One tripwire per mutation family in `CO_MUTATIONS`.
pub fn co_witness_case() -> CoCase {
    CoCase {
        inputs: crate::case::co_witness_inputs(),
    }
}

pub const CO_MAX: usize = crate::case::CO_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = co_witness_case();
        assert!(case.in_support());
        let r = run_co(&case, CoMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = co_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in CO_MUTATIONS {
            let r = run_co(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}
