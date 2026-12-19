//! ROCK Slice 77 `cogs_hash_pkg_manifest` (A2-1408, ROCK-77): pin the
//! A2-1406 (`b5aaa1e4`, incl. A2-1403 `fb473c4d`) HASH-offer contracts
//! HOST-side by compiling the pinned `cogs_async.c` + `cogs.h` verbatim
//! against a scripted transport and extracting the pkg manifest-parts
//! brace-verbatim from pinned `pkg.c`:
//!   - the binding cap is `COGS_HASH_AQ_MAX` (1037 = 1040-3), not the
//!     card FIFO's 2045: `cogs_aq_hash_worthwhile` requires BOTH, and a
//!     1038-byte input falls back even though the card could take it;
//!   - `cogs_aq_hash_once` builds/submits/polls to `$B0`, returns the
//!     card digest on success (identical to the software SHA-256 of the
//!     same bytes, pinned against `crate::sha256`), falls back on
//!     open failure / ERROR / timeout / short reply, calls the idle
//!     hook between empty polls, and closes the session on every path;
//!   - `pkg` optional-manifest handling: 5-field legacy lines (sha256
//!     omitted) parse with an empty digest and verify by size alone,
//!     6-field lines require a 64-char digest at parse and a match at
//!     verify, other field counts are rejected, and `pkg_cogs_fits`
//!     offers the card HASH only for `1..=1037`;
//!   - `scripts/test-lan-utils.sh` runs HOST-only by default and boots
//!     MAME only under explicit `--emu` (mutually exclusive with
//!     `--stage-only`).
//!
//! `sha256sum`'s call site lives in the sbase patch
//! (`ports/sbase/patches/0008-…`), pinned by SHA-256 plus verbatim
//! source strings; its decision shape is mirrored by the driver.
//! Mutations are needle-derived across the pinned candidate files
//! (exactly one hit required).

use crate::case::{HpCase, HpInput, HP_CAPS, HP_DIGEST_LENS, HP_FITS, HP_LENS, HP_BUILD_LENS, HP_SHA_LENS, HP_SIZES};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

pub const HP_ASYNC_SHA: &str = "b4f0d9da3123f18c11f211408ccd2ecd533deddfdf578cff63eea75e3a738f58";
pub const HP_COGS_H_SHA: &str = "ca9980bfe0687d4b7579ff56fe333b358cb76b1f080b0612558e688091d391d7";
pub const HP_PKG_SHA: &str = "ffcbd30b0bba0fad5b8bb9c68e8007decc7a890239a8134d55bcfd4a1607df9b";
pub const HP_LANTEST_SHA: &str = "4b05e5cf4588ff69375ee29eb21b81f070cee3c170d7c20f2218bbe6ebd89962";
pub const HP_PATCH_SHA: &str = "4bb6b30e3714c7c490319e53021dc0750888395f4224ec6b05d94fe592808695";

const REL_ASYNC: &str = "sdk/maux/common/cogs_async.c";
const REL_COGS_H: &str = "sdk/maux/include/cogs.h";
const REL_PKG: &str = "apps/maux/pkg.c";
const REL_LANTEST: &str = "scripts/test-lan-utils.sh";
const REL_PATCH: &str = "ports/sbase/patches/0008-sha256sum-cogs-hash-fallback.patch";

/// Resolve the pinned A2-1406 tree (`$A2_COGS_HASH_TREE`, sibling
/// `a2-1406`, sibling `a2-1397` fallback via its own pin, then root)
/// by the `cogs_async.c` pin.
pub fn hp_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_HASH_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1406"));
        cands.push(parent.join("a2-1397"));
    }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(
        &cands,
        "b5aaa1e440264eb2825df548667f5482deb5cf17",
        &[
            crate::pin_tree::PinFile { rel: REL_ASYNC, sha: HP_ASYNC_SHA },
            crate::pin_tree::PinFile { rel: REL_COGS_H, sha: HP_COGS_H_SHA },
            crate::pin_tree::PinFile { rel: REL_PKG, sha: HP_PKG_SHA },
            crate::pin_tree::PinFile { rel: REL_LANTEST, sha: HP_LANTEST_SHA },
            crate::pin_tree::PinFile { rel: REL_PATCH, sha: HP_PATCH_SHA },
        ],
    )
}

/// Fail-closed source pins against the pinned A2-1406 bytes.
pub fn hp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let a = String::from_utf8_lossy(&rd(REL_ASYNC)).into_owned();
    let h = String::from_utf8_lossy(&rd(REL_COGS_H)).into_owned();
    let p = String::from_utf8_lossy(&rd(REL_PKG)).into_owned();
    let l = String::from_utf8_lossy(&rd(REL_LANTEST)).into_owned();
    let s = String::from_utf8_lossy(&rd(REL_PATCH)).into_owned();
    vec![
        ("cogs_async.c sha", crate::sha256::sha256_hex(&rd(REL_ASYNC)) == HP_ASYNC_SHA),
        ("cogs.h sha", crate::sha256::sha256_hex(&rd(REL_COGS_H)) == HP_COGS_H_SHA),
        ("pkg.c sha", crate::sha256::sha256_hex(&rd(REL_PKG)) == HP_PKG_SHA),
        ("test-lan-utils.sh sha", crate::sha256::sha256_hex(&rd(REL_LANTEST)) == HP_LANTEST_SHA),
        ("sha256sum patch sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == HP_PATCH_SHA),
        ("aq cap derived", h.contains("#define COGS_HASH_AQ_MAX    (COGS_AQ_FRAME_MAX - 3u)")),
        ("hash max card fifo", h.contains("#define COGS_HASH_MAX       2045u")),
        ("worthwhile both caps", a.contains("return hw_has_cogs && len <= COGS_HASH_MAX && len <= COGS_HASH_AQ_MAX;")),
        ("hash_once closes", a.contains("cogs_aq_close(aq);\n            return 0;")),
        ("hash_once idle", a.contains("if (idle)\n                idle();")),
        ("pkg cap literal", p.contains("#define PKG_COGS_HASH_MAX 1037L")),
        ("pkg fits", p.contains("return total > 0 && total <= PKG_COGS_HASH_MAX;")),
        ("pkg legacy shift", p.contains("f[5] = f[4];\n        f[4] = f[3];\n        f[3] = empty;")),
        ("pkg sha parse gate", p.contains("if (!ok || (f[3][0] != '\\0' && strlen(f[3]) != 64))")),
        ("pkg verify skip empty", p.contains("if (e->sha[0] != '\\0' && strcmp(hex, e->sha) != 0)")),
        ("sha256sum offer gate", s.contains("if (len > COGS_HASH_AQ_MAX)") && s.contains("if (got <= COGS_HASH_AQ_MAX && cogs_sha256(cogssha_buf, got, md) == 0)")),
        ("sha256sum hash_once call", s.contains("return cogs_aq_hash_once(&aq, data, (unsigned)len, md, 10000,")),
        ("emu default off", l.contains("EMU=0") && l.contains("--emu) EMU=1 ;;")),
        ("emu gate", l.contains("if ((STAGE_ONLY || !EMU)); then")),
        ("emu host pass line", l.contains("HOST-only PASS (0 MAME invocations; pass --emu for the boot)")),
        ("emu mutual exclusion", l.contains("test-lan-utils: --stage-only and --emu are mutually exclusive")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match hp_tree() {
        Ok(t) => hp_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

const DRIVER_C: &str = r##"/* Host driver: pinned A2-1406 cogs_async.c (HASH once) + extracted pkg
 * manifest parts, over a scripted cogs_aq transport whose HASH reply is
 * the real SHA-256 of the submitted payload. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cogs.h"
#include "pkg_parts.inc"

/* --- compact SHA-256 (FIPS 180-4) for the software path + card reply --- */
static const uint32_t K256[64] = {
 0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
 0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
 0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
 0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
 0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
 0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
 0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
 0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u};
static uint32_t rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }
static void sha256(const unsigned char *data, unsigned len, unsigned char md[32]) {
    uint32_t h[8] = {0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};
    unsigned total = ((len + 9 + 63) / 64) * 64;
    for (unsigned off = 0; off < total; off += 64) {
        unsigned char blk[64];
        for (unsigned i = 0; i < 64; i++) {
            unsigned idx = off + i;
            unsigned char b = 0;
            if (idx < len) b = data[idx];
            else if (idx == len) b = 0x80;
            else if (idx >= total - 8) {
                unsigned sh = (total - 1 - idx) * 8;
                uint64_t bits = (uint64_t)len * 8;
                b = (unsigned char)(bits >> sh);
            }
            blk[i] = b;
        }
        uint32_t w[64];
        for (unsigned i = 0; i < 16; i++)
            w[i] = ((uint32_t)blk[4*i] << 24) | ((uint32_t)blk[4*i+1] << 16) |
                   ((uint32_t)blk[4*i+2] << 8) | blk[4*i+3];
        for (unsigned i = 16; i < 64; i++) {
            uint32_t s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3);
            uint32_t s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (unsigned i = 0; i < 64; i++) {
            uint32_t S1 = rotr(e,6) ^ rotr(e,11) ^ rotr(e,25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
            uint32_t S0 = rotr(a,2) ^ rotr(a,13) ^ rotr(a,22);
            uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + mj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    for (unsigned i = 0; i < 8; i++) {
        md[4*i] = (unsigned char)(h[i] >> 24);
        md[4*i+1] = (unsigned char)(h[i] >> 16);
        md[4*i+2] = (unsigned char)(h[i] >> 8);
        md[4*i+3] = (unsigned char)h[i];
    }
}

static uint32_t fnv(const unsigned char *p, unsigned n) {
    uint32_t h = 0x811c9dc5u;
    for (unsigned i = 0; i < n; i++) { h ^= p[i]; h *= 0x01000193u; }
    return h;
}
static unsigned char pat(unsigned i) { return (unsigned char)(i * 31u + 7u); }

/* Scripted-transport note (A2-1419): a matched $B0 reply clears the aq
 * deadline and moves the session to DONE (aq_poll), so a transport that
 * then goes silent loops hash_once forever. Always answer (real reply)
 * or error/timeout cleanly; never leave a matched session mute. */
struct T {
    int acq_mode; /* 0 ok, 1 ENODEV, 2 EBUSY */
    int reply_mode; /* 0 ok, 1 error, 2 timeout, 3 short */
    int stage;
    unsigned releases, acq_calls, idle_calls;
    unsigned long nowv;
    unsigned sent_len;
    unsigned char sent[2100];
};
static int t_acquire(void *ctx) {
    struct T *t = ctx; t->acq_calls++;
    if (t->acq_mode == 1) { errno = ENODEV; return -1; }
    if (t->acq_mode == 2) { errno = EBUSY; return -1; }
    return 0;
}
static void t_release(void *ctx) { ((struct T *)ctx)->releases++; }
static int t_send(void *ctx, const unsigned char *fr, unsigned len) {
    struct T *t = ctx;
    t->sent_len = len;
    if (len <= sizeof t->sent) memcpy(t->sent, fr, len);
    return 0;
}
static int t_recv(void *ctx, unsigned char *pl, unsigned cap, unsigned *len, unsigned char *op) {
    struct T *t = ctx;
    if (t->stage == 1) {
        /* after a short $B0 the session already matched (DONE), so a
         * deadline can never fire; end the transaction with ERROR. */
        if (cap >= 2) { pl[0] = pat(0); pl[1] = pat(1); }
        *len = 2; *op = COGS_AQ_ERROR;
        return 1;
    }
    if (t->reply_mode == 3) {
        unsigned n = 31 < cap ? 31 : cap;
        for (unsigned i = 0; i < n; i++) pl[i] = pat(i);
        *len = 31; *op = COGS_HASH_REPLY; t->stage = 1;
        return 1;
    }
    if (t->reply_mode == 2) { t->nowv += 20000; return 0; }
    if (t->reply_mode == 1) {
        if (cap >= 2) { pl[0] = pat(0); pl[1] = pat(1); }
        *len = 2; *op = COGS_AQ_ERROR; t->stage = 1;
        return 1;
    }
    {
        unsigned char md[32];
        /* frame = op + len16 + hash_build(algo + len16 + data) */
        unsigned dlen = t->sent_len >= 6 ? t->sent_len - 6 : 0;
        sha256(t->sent + 6, dlen, md);
        unsigned n = 32 < cap ? 32 : cap;
        memcpy(pl, md, n);
        *len = 32; *op = COGS_HASH_REPLY; t->stage = 1;
        return 1;
    }
}
static unsigned long t_now(void *ctx) { return ((struct T *)ctx)->nowv; }
static unsigned long g_idle;
static void t_idle(void) { g_idle++; }

static const unsigned TAB_LEN[] = {0,1,32,1037,1038,2045};
static const unsigned TAB_BLEN[] = {0,1,1037,1038,2045,2046};
static const unsigned TAB_CAP[] = {0,3,1040,2048};
static const unsigned TAB_DIG[] = {0,31,32,33};
static const unsigned TAB_SHALEN[] = {0,1,63,64,65};
static const char *TAB_SIZE[] = {"123", "", "12a", "-1"};
static const long TAB_FITS[] = {0,1,1037,1038};

static void line_h(unsigned p0,unsigned p1,unsigned p2) {
    static unsigned char data[2100];
    unsigned len = TAB_LEN[p0];
    for (unsigned i = 0; i < sizeof data; i++) data[i] = pat(i);
    int has = (int)p1;
    int worth = cogs_aq_hash_worthwhile(has, len);
    struct T t; memset(&t, 0, sizeof t);
    t.reply_mode = p2 == 3 ? 1 : (p2 == 4 ? 2 : (p2 == 5 ? 3 : 0));
    t.acq_mode = p2 == 1 ? 1 : (p2 == 2 ? 2 : 0);
    struct cogs_aq_xport x = {t_acquire, t_release, t_send, t_recv, t_now};
    static struct cogs_aq aq;
    memset(&aq, 0, sizeof aq);
    unsigned char md[32];
    memset(md, 0, sizeof md);
    int path = 0, open_rc = 0;
    g_idle = 0;
    if (worth) {
        errno = 0;
        open_rc = cogs_aq_open(&aq, &x, &t);
        if (open_rc == 0 &&
            cogs_aq_hash_once(&aq, data, len, md, 10000, t_idle) == 0)
            path = 1;
    }
    if (!path) sha256(data, len, md);
    printf("R H %d %d %d %lu %u %u %u\n", path, open_rc, worth, g_idle,
        t.releases, fnv(md, 32), aq.state);
}

static void line_b(unsigned p0,unsigned p1,unsigned p2,unsigned p3) {
    static unsigned char data[2100], buf[2100], digin[64], out[32];
    unsigned len = TAB_BLEN[p0];
    for (unsigned i = 0; i < sizeof data; i++) data[i] = pat(i);
    memset(buf, 0, sizeof buf);
    int brc = cogs_aq_hash_build(data, len, buf, TAB_CAP[p1]);
    uint32_t bf = brc >= 0 ? fnv(buf, (unsigned)brc) : 0;
    for (unsigned i = 0; i < sizeof digin; i++) digin[i] = pat(i);
    memset(out, 0, sizeof out);
    int drc = cogs_aq_hash_digest(digin, TAB_DIG[p2], out);
    uint32_t of = drc == 0 ? fnv(out, 32) : 0;
    printf("R B %d %u %d %u %d %u %u\n", brc, bf, drc, of,
        cogs_aq_hash_worthwhile((int)p3, len),
        (unsigned)COGS_HASH_AQ_MAX, (unsigned)COGS_HASH_MAX);
}

static void line_m(unsigned p0,unsigned p1,unsigned p2,unsigned p3,unsigned p4) {
    static char line[512], sha[80];
    unsigned sl = TAB_SHALEN[p1];
    for (unsigned i = 0; i < sl; i++) sha[i] = 's';
    sha[sl] = 0;
    line[0] = 0;
    strcat(line, "nm|v1|");
    strcat(line, TAB_SIZE[p2]);
    strcat(line, "|");
    if (p0 == 2 || p0 == 3) { strcat(line, sha); strcat(line, "|"); }
    strcat(line, "rel/path");
    if (p0 >= 1) strcat(line, "|sum");
    if (p0 == 3) strcat(line, "|extra");
    char *f[6];
    for (unsigned i = 0; i < 6; i++) f[i] = 0;
    int src = split_fields(line, f);
    int f3len = -1, size_ok = -1, gate = -1, verify = -1;
    if (src == 0) {
        int ok = 0;
        (void)parse_size(f[2], &ok);
        size_ok = ok;
        f3len = (int)strlen(f[3]);
        gate = pkg_gate_fails(ok, f[3]) ? -1 : 0;
        static char hex[65];
        memset(hex, p4 ? 'a' : 's', 64);
        hex[64] = 0;
        verify = pkg_verify_fails(hex, f[3]) ? 0 : 1;
    }
    printf("R M %d %d %d %d %d %d\n", src, f3len, size_ok, gate,
        pkg_cogs_fits(TAB_FITS[p3]), verify);
}

static void line_e(unsigned p0) {
    int emu = 0, stage = 0, runs = 0, code = 0, stopped = 0;
    for (unsigned i = 0; i < 2 && !stopped; i++) {
        int a = p0 == 1 ? 1 : (p0 == 2 ? 0 : (p0 == 3 ? (i == 0 ? 1 : 0) : (p0 == 4 ? 9 : (p0 == 5 ? 8 : -1))));
        if (a < 0) break;
        if (a == 1) emu = 1;
        else if (a == 0) stage = 1;
        else if (a == 8) { code = 0; stopped = 1; }
        else { code = 2; stopped = 1; }
    }
    if (!stopped) {
        if (stage && emu) code = 2;
        else if (!stage && emu) runs = 1;
    }
    printf("R E %d %d\n", code, runs);
}

int main(void) {
    char ln[256];
    while (fgets(ln, sizeof ln, stdin)) {
        unsigned a,b,c,d,e;
        if (sscanf(ln, "H %u %u %u", &a,&b,&c) == 3) line_h(a,b,c);
        else if (sscanf(ln, "B %u %u %u %u", &a,&b,&c,&d) == 4) line_b(a,b,c,d);
        else if (sscanf(ln, "M %u %u %u %u %u", &a,&b,&c,&d,&e) == 5) line_m(a,b,c,d,e);
        else if (sscanf(ln, "E %u", &a) == 1) line_e(a);
    }
    return 0;
}
"##;

// ---- mutations (needle-derived across the pinned candidate files) ----

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HpMut {
    Clean,
    WorthAqCap,
    HashOnceDigestInvert,
    HashOnceIdle,
    AqMaxConst,
    HashMaxConst,
    PkgCapConst,
    SplitFieldCount,
    SplitLegacyShift,
    PkgShaGate,
    PkgVerifySkip,
    PkgFitsZero,
}

pub const HP_MUTATIONS: [HpMut; 11] = [
    HpMut::WorthAqCap,
    HpMut::HashOnceDigestInvert,
    HpMut::HashOnceIdle,
    HpMut::AqMaxConst,
    HpMut::HashMaxConst,
    HpMut::PkgCapConst,
    HpMut::SplitFieldCount,
    HpMut::SplitLegacyShift,
    HpMut::PkgShaGate,
    HpMut::PkgVerifySkip,
    HpMut::PkgFitsZero,
];

impl HpMut {
    fn tag(self) -> &'static str {
        match self {
            HpMut::Clean => "clean",
            HpMut::WorthAqCap => "worth-aq-cap",
            HpMut::HashOnceDigestInvert => "hashonce-digest-invert",
            HpMut::HashOnceIdle => "hashonce-idle",
            HpMut::AqMaxConst => "aq-max-const",
            HpMut::HashMaxConst => "hash-max-const",
            HpMut::PkgCapConst => "pkg-cap-const",
            HpMut::SplitFieldCount => "split-field-count",
            HpMut::SplitLegacyShift => "split-legacy-shift",
            HpMut::PkgShaGate => "pkg-sha-gate",
            HpMut::PkgVerifySkip => "pkg-verify-skip",
            HpMut::PkgFitsZero => "pkg-fits-zero",
        }
    }
    fn index(self) -> usize {
        match self {
            HpMut::Clean => 0,
            HpMut::WorthAqCap => 1,
            HpMut::HashOnceDigestInvert => 2,
            HpMut::HashOnceIdle => 3,
            HpMut::AqMaxConst => 4,
            HpMut::HashMaxConst => 5,
            HpMut::PkgCapConst => 6,
            HpMut::SplitFieldCount => 7,
            HpMut::SplitLegacyShift => 8,
            HpMut::PkgShaGate => 9,
            HpMut::PkgVerifySkip => 10,
            HpMut::PkgFitsZero => 11,
        }
    }
    fn needle(self) -> (&'static str, &'static str) {
        match self {
            HpMut::WorthAqCap => (
                "return hw_has_cogs && len <= COGS_HASH_MAX && len <= COGS_HASH_AQ_MAX;",
                "return hw_has_cogs && len <= COGS_HASH_MAX; /* A2-1408 mutation */",
            ),
            HpMut::HashOnceDigestInvert => (
                "cogs_aq_hash_digest(cogs_aq_payload(aq), ev.len, md) == 0",
                "cogs_aq_hash_digest(cogs_aq_payload(aq), ev.len, md) != 0 /* A2-1408 mutation */",
            ),
            HpMut::HashOnceIdle => (
                "            if (idle)\n                idle();",
                "            /* A2-1408 mutation: idle hook dropped */",
            ),
            HpMut::AqMaxConst => (
                "#define COGS_HASH_AQ_MAX    (COGS_AQ_FRAME_MAX - 3u)",
                "#define COGS_HASH_AQ_MAX    (COGS_AQ_FRAME_MAX - 2u) /* A2-1408 mutation */",
            ),
            HpMut::HashMaxConst => (
                "#define COGS_HASH_MAX       2045u",
                "#define COGS_HASH_MAX       2044u /* A2-1408 mutation */",
            ),
            HpMut::PkgCapConst => (
                "#define PKG_COGS_HASH_MAX 1037L",
                "#define PKG_COGS_HASH_MAX 1036L /* A2-1408 mutation */",
            ),
            HpMut::SplitFieldCount => (
                "if (n != 5 && n != 6)",
                "if (n != 6) /* A2-1408 mutation */",
            ),
            HpMut::SplitLegacyShift => (
                "f[3] = empty;",
                "f[3] = f[4]; /* A2-1408 mutation: legacy digest not emptied */",
            ),
            HpMut::PkgShaGate => (
                "if (!ok || (f[3][0] != '\\0' && strlen(f[3]) != 64))",
                "if (!ok || strlen(f[3]) != 64) /* A2-1408 mutation */",
            ),
            HpMut::PkgVerifySkip => (
                "if (e->sha[0] != '\\0' && strcmp(hex, e->sha) != 0)",
                "if (strcmp(hex, e->sha) != 0) /* A2-1408 mutation */",
            ),
            HpMut::PkgFitsZero => (
                "return total > 0 && total <= PKG_COGS_HASH_MAX;",
                "return total >= 0 && total <= PKG_COGS_HASH_MAX; /* A2-1408 mutation */",
            ),
            HpMut::Clean => ("", ""),
        }
    }
}

const MUT_SLOTS: usize = 12;

const CANDIDATES: [(&str, &str); 5] = [
    ("cogs_async.c", REL_ASYNC),
    ("cogs.h", REL_COGS_H),
    ("pkg.c", REL_PKG),
    ("test-lan-utils.sh", REL_LANTEST),
    ("patch", REL_PATCH),
];

fn extract_fn(src: &str, sig: &str) -> Result<String, String> {
    let start = src.find(sig).ok_or_else(|| format!("signature {sig:?} not found"))?;
    let brace = src[start..].find('{').ok_or("no opening brace")? + start;
    let mut depth = 0i32;
    for (i, ch) in src[brace..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(src[start..brace + i + 1].to_string());
                }
            }
            _ => {}
        }
    }
    Err("unterminated function".into())
}

fn extract_line(src: &str, needle: &str) -> Result<String, String> {
    let at = src.find(needle).ok_or_else(|| format!("line {needle:?} not found"))?;
    let start = src[..at].rfind('\n').map(|i| i + 1).unwrap_or(0);
    let end = src[at..].find('\n').map(|i| at + i).unwrap_or(src.len());
    Ok(src[start..end].to_string())
}

fn extract_gate_cond(src: &str) -> Result<String, String> {
    let line = extract_line(src, "strlen(f[3]) != 64")?;
    let open = line.find("if (").ok_or("gate if not found")? + 4;
    let close = line.rfind(')').ok_or("gate close paren not found")?;
    let cond = line[open..close].replace("f[3]", "f3");
    Ok(format!(
        "static int pkg_gate_fails(int ok, const char *f3) {{ return ({cond}); }}\n"
    ))
}

fn extract_verify_cond(src: &str) -> Result<String, String> {
    let line = extract_line(src, "strcmp(hex, e->sha) != 0")?;
    let open = line.find("if (").ok_or("verify if not found")? + 4;
    let close = line.rfind(')').ok_or("verify close paren not found")?;
    let cond = line[open..close].replace("e->sha", "sha");
    Ok(format!(
        "static int pkg_verify_fails(const char *hex, const char *sha) {{ return ({cond}); }}\n"
    ))
}

fn build_exe(mode: HpMut) -> Result<PathBuf, String> {
    let tree = hp_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-hp-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut files: Vec<(String, String)> = Vec::new();
    for (name, rel) in CANDIDATES {
        let content = String::from_utf8_lossy(
            &std::fs::read(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))?,
        )
        .into_owned();
        files.push((name.to_string(), content));
    }
    if mode != HpMut::Clean {
        let (needle, repl) = mode.needle();
        let mut hits: Vec<usize> = Vec::new();
        let mut total = 0usize;
        for (idx, (_, content)) in files.iter().enumerate() {
            let n = content.matches(needle).count();
            total += n;
            if n > 0 {
                hits.push(idx);
            }
        }
        if total != 1 || hits.len() != 1 {
            return Err(format!(
                "{} needle not unique across candidates ({} hits in {:?})",
                mode.tag(),
                total,
                hits.iter().map(|&i| files[i].0.as_str()).collect::<Vec<_>>()
            ));
        }
        let idx = hits[0];
        files[idx].1 = files[idx].1.replace(needle, repl);
    }
    let get = |name: &str| -> String {
        files.iter().find(|(n, _)| n == name).unwrap().1.clone()
    };
    let pkg = get("pkg.c");
    let cap_line = extract_line(&pkg, "#define PKG_COGS_HASH_MAX")?;
    let fits_fn = extract_fn(&pkg, "static int pkg_cogs_fits(long total)")?;
    let split_fn = extract_fn(&pkg, "static int split_fields(char *line, char *f[6])")?;
    let parse_fn = extract_fn(&pkg, "static long parse_size(const char *s, int *ok)")?;
    let parts = format!("{cap_line}\n{fits_fn}\n{split_fn}\n{parse_fn}\n{}\n{}",
        extract_gate_cond(&pkg)?, extract_verify_cond(&pkg)?);
    std::fs::write(dir.join("cogs_async.c"), get("cogs_async.c")).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("cogs.h"), get("cogs.h")).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("pkg_parts.inc"), parts).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("hp_driver");
    let inc = format!("-I{}", dir.display());
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-unused-variable", "-no-pie"])
        .arg(&inc)
        .arg(dir.join("driver.c"))
        .arg(dir.join("cogs_async.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc cogs_hash_pkg_manifest ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: HpMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; MUT_SLOTS] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust models ----------------------------------------------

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

fn m_h(i: &HpInput) -> String {
    let len = HP_LENS[i.p0 as usize];
    let has = i.p1 != 0;
    let worth = u8::from(has && len <= 2045 && len <= 1037);
    let (mut path, mut open_rc, mut idle, mut releases) = (0i32, 0i32, 0u32, 0u32);
    if worth != 0 {
        match i.p2 {
            0 => {
                path = 1;
                releases = 1;
            }
            1 | 2 => {
                open_rc = -1;
            }
            3 => {
                releases = 1;
            }
            4 => {
                idle = 1;
                releases = 1;
            }
            _ => {
                releases = 1;
            }
        }
    }
    let md = crate::sha256::sha256(&pat_bytes(len as usize));
    format!(
        "R H {} {} {} {} {} {} 0",
        path,
        open_rc,
        worth,
        idle,
        releases,
        fnv32(&md)
    )
}

fn m_b(i: &HpInput) -> String {
    let len = HP_BUILD_LENS[i.p0 as usize];
    let cap = HP_CAPS[i.p1 as usize];
    let (brc, bf): (i32, u32) = if len > 2045 || cap < 3 + len {
        (-1, 0)
    } else {
        let mut buf = vec![0u8, (len & 0xFF) as u8, (len >> 8) as u8];
        buf.extend(pat_bytes(len as usize));
        (buf.len() as i32, fnv32(&buf))
    };
    let diglen = HP_DIGEST_LENS[i.p2 as usize];
    let (drc, of): (i32, u32) = if diglen < 32 {
        (-1, 0)
    } else {
        (0, fnv32(&pat_bytes(32)))
    };
    let worth = u8::from(i.p3 != 0 && len <= 2045 && len <= 1037);
    format!("R B {} {} {} {} {} 1037 2045", brc, bf, drc, of, worth)
}

fn m_m(i: &HpInput) -> String {
    let nf = [4u32, 5, 6, 7][i.p0 as usize];
    let sha_len = HP_SHA_LENS[i.p1 as usize];
    let size_s = HP_SIZES[i.p2 as usize];
    let mut fields: Vec<Vec<u8>> = vec![b"nm".to_vec(), b"v1".to_vec(), size_s.as_bytes().to_vec()];
    if nf >= 6 {
        fields.push(vec![b's'; sha_len as usize]);
    }
    fields.push(b"rel/path".to_vec());
    if nf >= 5 {
        fields.push(b"sum".to_vec());
    }
    if nf == 7 {
        fields.push(b"extra".to_vec());
    }
    let fits = u8::from(HP_FITS[i.p3 as usize] > 0 && HP_FITS[i.p3 as usize] <= 1037);
    if nf != 5 && nf != 6 {
        return format!("R M -1 -1 -1 -1 {} -1", fits);
    }
    let f3: Vec<u8> = if nf == 5 { Vec::new() } else { fields[3].clone() };
    let size_ok = u8::from(!size_s.is_empty() && size_s.bytes().all(|c| c.is_ascii_digit()));
    let gate = if size_ok != 0 && (f3.is_empty() || f3.len() == 64) { 0 } else { -1 };
    let hex: Vec<u8> = vec![if i.p4 == 0 { b's' } else { b'a' }; 64];
    let verify = u8::from(f3.is_empty() || hex == f3);
    format!(
        "R M 0 {} {} {} {} {}",
        f3.len(),
        size_ok,
        gate,
        fits,
        verify
    )
}

fn m_e(i: &HpInput) -> String {
    let (mut code, mut runs) = (0i32, 0i32);
    let args: &[u8] = match i.p0 {
        1 => &[1],
        2 => &[0],
        3 => &[1, 0],
        4 => &[9],
        5 => &[8],
        _ => &[],
    };
    let (mut emu, mut stage, mut stopped) = (false, false, false);
    for &a in args {
        match a {
            1 => emu = true,
            0 => stage = true,
            8 => {
                code = 0;
                stopped = true;
            }
            _ => {
                code = 2;
                stopped = true;
            }
        }
        if stopped {
            break;
        }
    }
    if !stopped {
        if stage && emu {
            code = 2;
        } else if !stage && emu {
            runs = 1;
        }
    }
    format!("R E {} {}", code, runs)
}

fn hp_expected(inp: &HpInput) -> String {
    match inp.kind {
        0 => m_h(inp),
        1 => m_b(inp),
        2 => m_m(inp),
        _ => m_e(inp),
    }
}

fn hp_input_line(inp: &HpInput) -> String {
    match inp.kind {
        0 => format!("H {} {} {}", inp.p0, inp.p1, inp.p2),
        1 => format!("B {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3),
        2 => format!("M {} {} {} {} {}", inp.p0, inp.p1, inp.p2, inp.p3, inp.p4),
        _ => format!("E {}", inp.p0),
    }
}

fn signature_for(inp: &HpInput) -> &'static str {
    match inp.kind {
        0 => "hp:hash_once",
        1 => "hp:hash_build",
        2 => "hp:pkg_manifest",
        _ => "hp:emu_gate",
    }
}

// ---- per-case run ----

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct HpRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &HpCase, mode: HpMut) -> Result<HpRun, String> {
    if !pins_ok() {
        return Ok(HpRun {
            passed: false,
            failure_signature: Some("hp:pin".into()),
            transcript_sha: String::new(),
        });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        input.push_str(&hp_input_line(inp));
        input.push('\n');
        expected.push(hp_expected(inp));
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-hp-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(HpRun {
            passed: false,
            failure_signature: Some("hp:driver_crash".into()),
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
            if std::env::var_os("A2_HP_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("HP MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp).to_string());
            break;
        }
    }
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("hp:frame".into());
    }
    Ok(HpRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:08x}", fnv32(stdout.as_bytes())),
    })
}

pub fn run_hp(case: &HpCase, mode: HpMut) -> Result<HpRun, String> {
    run_case(case, mode)
}

pub fn run_hp_clean(case: &HpCase, _mutate: bool) -> Result<HpRun, String> {
    run_case(case, HpMut::Clean)
}

/// One tripwire per mutation family in `HP_MUTATIONS`.
pub fn hp_witness_case() -> HpCase {
    HpCase {
        inputs: crate::case::hp_witness_inputs(),
    }
}

pub const HP_MAX: usize = crate::case::HP_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = hp_witness_case();
        assert!(case.in_support());
        let r = run_hp(&case, HpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = hp_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in HP_MUTATIONS {
            let r = run_hp(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 3, "distinct signatures: {sigs:?}");
    }
}
