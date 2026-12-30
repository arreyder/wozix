//! ROCK Slice 66 `cogsbench_math_framing` (A2-1364, ROCK-73): pin the
//! pure-C core of the A2-1362 A2CoGS throughput benchmark
//! (`apps/maux/cogsbench_core.h` @ `10da67b4`, `c35341e7…`) by
//! compiling the real header on host from a temp copy and driving it
//! with parameterized probe ops, checked against independent Rust
//! transcriptions of every core routine:
//!   - CLI parsing (`cb_parse`/`cb_dec`): commands, host/port first,
//!     `-n`/`-b`/`-r`, per-command defaults and rejections;
//!   - frame header encode/decode round-trip (`cb_frame_header`/
//!     `cb_frame_parse`) over the full 16-bit length space;
//!   - `TCP_PING` reply decode (`cb_tcpping_decode`), truncated and
//!     endian probes;
//!   - min/avg/max aggregation (`cb_stats_*`) including the empty
//!     average and host-`unsigned long` sum wrap;
//!   - tick->ms and byte/tick->KB/s math (`cb_ticks_to_ms`/
//!     `cb_kbps`) with the zero-tick division guard and the
//!     16-/32-bit overflow clamps;
//!   - decimal formatting and KEY=VALUE emission (`cb_utoa`/`cb_kv`/
//!     `cb_kvs`) over the full 64-bit argument space, the 12-digit
//!     accumulator and exact-cap boundaries.
//! Twenty-one targeted header mutations (one family per routine) must
//! all be killed by the witness bundle; the campaign slice probes the
//! same control against stored cases.

use crate::case::{
    CbmCase, CbmInput, CBM_ARGV_N, CBM_KEYS_N, CBM_STAT_N, CBM_TCP_N, CBM_VALS_N,
};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// `apps/maux/cogsbench_core.h` at the pinned A2-1362 tree.
pub const CBM_CORE_H_SHA: &str =
    "c35341e7fa75859b384a816be08a55e79832c2c5dce7b779b87b9c09e1e55d9c";
/// `apps/maux/cogsbench_host_test.c` (the guest build's host unit test).
pub const CBM_HOST_TEST_SHA: &str =
    "9843a560babfde4f86d27ad4826773f89dcfae6e12cb362b8009e17f4dd3d4e5";
/// `apps/maux/cogsbench.c` (the guest tool for cross-checking scope).
pub const CBM_TOOL_SHA: &str =
    "4c0b54b8b2daf538847006b98c259ad5fd9ba4d8aa9874b21fea11f7bfdbc8ae";

/// Resolve the pinned A2-1362 tree (`$A2_COGSBENCH_TREE`, sibling
/// `a2-1362`, then root) by the full pin list, with git-object
/// fallback at the pinned rev so a pruned sibling worktree cannot
/// fail the slice closed (A2-1830).
pub fn cbm_tree() -> Result<PathBuf, String> {
    use crate::pin_tree::PinFile;
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGSBENCH_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1362"));
    }
    cands.push(root);
    let files = [
        PinFile { rel: "apps/maux/cogsbench_core.h", sha: CBM_CORE_H_SHA },
        PinFile { rel: "apps/maux/cogsbench_host_test.c", sha: CBM_HOST_TEST_SHA },
        PinFile { rel: "apps/maux/cogsbench.c", sha: CBM_TOOL_SHA },
    ];
    crate::pin_tree::resolve_pinned_tree(&cands, "07ee0ad7993af012c2002258deb974bcc11e4ebe", &files)
}

/// Fail-closed source pins against the pinned A2-1362 bytes.
pub fn cbm_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let core = String::from_utf8_lossy(&rd("apps/maux/cogsbench_core.h")).into_owned();
    vec![
        (
            "cogsbench_core.h",
            crate::sha256::sha256_hex(&rd("apps/maux/cogsbench_core.h")) == CBM_CORE_H_SHA,
        ),
        (
            "cogsbench_host_test.c",
            crate::sha256::sha256_hex(&rd("apps/maux/cogsbench_host_test.c"))
                == CBM_HOST_TEST_SHA,
        ),
        (
            "cogsbench.c",
            crate::sha256::sha256_hex(&rd("apps/maux/cogsbench.c")) == CBM_TOOL_SHA,
        ),
        ("CB_OP_TCP_PING 0x0C", core.contains("#define CB_OP_TCP_PING  0x0C")),
        ("CB_FRAME_HDR 3", core.contains("#define CB_FRAME_HDR    3")),
        ("CB_MAX_PAYLOAD 2048", core.contains("#define CB_MAX_PAYLOAD  2048")),
        (
            "CB_MAX_BYTES 0x00FFFFFF",
            core.contains("#define CB_MAX_BYTES     (0x00FFFFFFUL)"),
        ),
        (
            "CB_MAX_TICKS 0x000FFFFF",
            core.contains("#define CB_MAX_TICKS     (0x000FFFFFUL)"),
        ),
        ("CB_REPLY set bit 7", core.contains("#define CB_REPLY(op)    ((unsigned char)((op) | 0x80))")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match cbm_tree() {
        Ok(t) => cbm_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- test vectors ----

/// Curated argv vectors (`argv[0]` is the subcommand). The parse model
/// and the driver transcript both use these exact bytes.
pub const ARGV_VARIANTS: [&[&str]; 35] = [
    &["ping"],
    &["ping", "-n", "7"],
    &["fifo"],
    &["fifo", "-b", "1024", "-n", "3"],
    &["tcpping", "10.42.0.1", "6504"],
    &["tcpping", "10.42.0.1", "6504", "-n", "5"],
    &["stream", "10.42.0.1", "6504"],
    &["stream", "10.42.0.1", "6504", "-b", "4096", "-r"],
    &["all", "10.42.0.1", "6504"],
    &["all", "10.42.0.1", "6504", "-n", "2"],
    &["stream", "h", "70000"],
    &["stream", "h", "65536"],
    &["ping", "-n", "4294967295"],
    &["ping", "-n", "4294967289"],
    &["ping", "-n", "99999999999999999999"],
    &["ping", "-n", "12x"],
    &["ping", "-n", "0"],
    &["ping", "-n", "100001"],
    &["tcpping", "h", "80", "-b", "10"],
    &["tcpping", "h", "80", "-r"],
    &["tcpping", "h", "80", "-b", "10", "-r"],
    &["stream", "h", "80", "-n", "3"],
    &["stream", "host"],
    &["", "80"],
    &["nope"],
    &["ping", "-x"],
    &["stream", "", "80"],
    &["all", "h", "80", "-r"],
    &["tcpping", "h", "0"],
    &["ping", "-n", "007"],
    &["fifo", "-b", "0"],
    &["ping", "-n"],
    &["stream", "h", "80", "-b", "16777215"],
    &["stream", "h", "80", "-b", "16777216"],
    &["tcpping", "h", "65535"],
];

/// Curated TCP_PING payloads (hex bytes).
pub const TCP_PAYLOADS: [&[u8]; 8] = [
    &[0x00, 0x34, 0x12, 0x0a, 0x2a, 0x00, 0x01],
    &[0x00, 0x00, 0x00, 0x00, 0x00, 0x00],
    &[],
    &[0x00, 0x34, 0x12, 0x0a, 0x2a, 0x00, 0x01, 0xff],
    &[0x01, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff],
    &[0x04, 0x01, 0x02, 0xaa, 0xbb, 0xcc, 0xdd],
    &[0x00],
    &[0x03, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00],
];

/// Curated stats value sequences.
pub const STAT_VARIANTS: [&[u64]; 8] = [
    &[5, 1, 9],
    &[],
    &[5, 3, 9],
    &[65535, 0],
    &[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16],
    &[0xFFFF_FFFF_FFFF_FFFF, 1],
    &[7],
    &[3, 3, 3],
];

/// Curated KEY=VALUE keys.
pub const KEYS: [&str; 7] = ["PING_OK", "k", "ab", "STATUS_LINK", "", "key", "VERY_LONG_KEY_NAME"];
/// Curated fixed string values for `cb_kvs`.
pub const VALS: [&str; 5] = ["up", "xy", "", "x", "longvalue"];

const _: () = {
    assert!(ARGV_VARIANTS.len() == CBM_ARGV_N);
    assert!(TCP_PAYLOADS.len() == CBM_TCP_N);
    assert!(STAT_VARIANTS.len() == CBM_STAT_N);
    assert!(KEYS.len() == CBM_KEYS_N);
    assert!(VALS.len() == CBM_VALS_N);
};

// ---- mutations ----

/// Targeted header mutations; every one must be killed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CbmMut {
    Clean,
    DecWrapSkip,
    DecNonDigit,
    PortUpperSkip,
    FifoDefault255,
    TcpDefault2,
    StreamDefaultDen,
    AllCountSkip,
    FrameHiLoSwap,
    TcppingLen6,
    TcppingRttEndian,
    StatsMinSwap,
    StatsAvgZero,
    Ticks1024,
    KbpsZeroOne,
    KbpsBytesClampLo,
    UtoaTruncOff,
    UtoaMsdOrder,
    KvFitOff,
    KvDigitOrder,
    KvsFitOff,
    KvsValOrder,
}

pub const CBM_MUTATIONS: [CbmMut; 21] = [
    CbmMut::DecWrapSkip,
    CbmMut::DecNonDigit,
    CbmMut::PortUpperSkip,
    CbmMut::FifoDefault255,
    CbmMut::TcpDefault2,
    CbmMut::StreamDefaultDen,
    CbmMut::AllCountSkip,
    CbmMut::FrameHiLoSwap,
    CbmMut::TcppingLen6,
    CbmMut::TcppingRttEndian,
    CbmMut::StatsMinSwap,
    CbmMut::StatsAvgZero,
    CbmMut::Ticks1024,
    CbmMut::KbpsZeroOne,
    CbmMut::KbpsBytesClampLo,
    CbmMut::UtoaTruncOff,
    CbmMut::UtoaMsdOrder,
    CbmMut::KvFitOff,
    CbmMut::KvDigitOrder,
    CbmMut::KvsFitOff,
    CbmMut::KvsValOrder,
];

impl CbmMut {
    fn tag(self) -> &'static str {
        match self {
            CbmMut::Clean => "clean",
            CbmMut::DecWrapSkip => "dec-wrap",
            CbmMut::DecNonDigit => "dec-non-digit",
            CbmMut::PortUpperSkip => "port-upper",
            CbmMut::FifoDefault255 => "fifo-255",
            CbmMut::TcpDefault2 => "tcp-2",
            CbmMut::StreamDefaultDen => "stream-den",
            CbmMut::AllCountSkip => "all-count",
            CbmMut::FrameHiLoSwap => "frame-swap",
            CbmMut::TcppingLen6 => "tcp-len6",
            CbmMut::TcppingRttEndian => "tcp-rtt",
            CbmMut::StatsMinSwap => "stats-min",
            CbmMut::StatsAvgZero => "stats-avg",
            CbmMut::Ticks1024 => "ticks",
            CbmMut::KbpsZeroOne => "kbps-zero",
            CbmMut::KbpsBytesClampLo => "kbps-clamp",
            CbmMut::UtoaTruncOff => "utoa-trunc",
            CbmMut::UtoaMsdOrder => "utoa-order",
            CbmMut::KvFitOff => "kv-fit",
            CbmMut::KvDigitOrder => "kv-order",
            CbmMut::KvsFitOff => "kvs-fit",
            CbmMut::KvsValOrder => "kvs-order",
        }
    }

    fn index(self) -> usize {
        match self {
            CbmMut::Clean => 0,
            CbmMut::DecWrapSkip => 1,
            CbmMut::DecNonDigit => 2,
            CbmMut::PortUpperSkip => 3,
            CbmMut::FifoDefault255 => 4,
            CbmMut::TcpDefault2 => 5,
            CbmMut::StreamDefaultDen => 6,
            CbmMut::AllCountSkip => 7,
            CbmMut::FrameHiLoSwap => 8,
            CbmMut::TcppingLen6 => 9,
            CbmMut::TcppingRttEndian => 10,
            CbmMut::StatsMinSwap => 11,
            CbmMut::StatsAvgZero => 12,
            CbmMut::Ticks1024 => 13,
            CbmMut::KbpsZeroOne => 14,
            CbmMut::KbpsBytesClampLo => 15,
            CbmMut::UtoaTruncOff => 16,
            CbmMut::UtoaMsdOrder => 17,
            CbmMut::KvFitOff => 18,
            CbmMut::KvDigitOrder => 19,
            CbmMut::KvsFitOff => 20,
            CbmMut::KvsValOrder => 21,
        }
    }
}

const MUT_SLOTS: usize = 22;

fn patch1(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn patched_header(mode: CbmMut) -> Result<String, String> {
    let tree = cbm_tree()?;
    let mut hdr = String::from_utf8_lossy(
        &std::fs::read(tree.join("apps/maux/cogsbench_core.h")).map_err(|e| e.to_string())?,
    )
    .into_owned();
    match mode {
        CbmMut::Clean => {}
        CbmMut::DecWrapSkip => {
            hdr = patch1(
                &hdr,
                "if (v > (0xFFFFFFFFUL - 9UL) / 10UL)",
                "if (0) /* A2-1364 mutation */",
                "DecWrapSkip",
            )?
        }
        CbmMut::DecNonDigit => {
            hdr = patch1(
                &hdr,
                "if (*s < '0' || *s > '9')",
                "if (0) /* A2-1364 mutation */",
                "DecNonDigit",
            )?
        }
        CbmMut::PortUpperSkip => {
            hdr = patch1(
                &hdr,
                "if (!cb_dec(argv[i++], &p) || p < 1 || p > 65535) {",
                "if (!cb_dec(argv[i++], &p) || p < 1) { /* A2-1364 mutation */",
                "PortUpperSkip",
            )?
        }
        CbmMut::FifoDefault255 => {
            hdr = patch1(
                &hdr,
                "a->bytes = CB_DEF_FIFO_B;",
                "a->bytes = 255; /* A2-1364 mutation */",
                "FifoDefault255",
            )?
        }
        CbmMut::TcpDefault2 => {
            hdr = patch1(
                &hdr,
                "            a->count = CB_DEF_TCP_N;",
                "            a->count = 2; /* A2-1364 mutation */",
                "TcpDefault2",
            )?
        }
        CbmMut::StreamDefaultDen => {
            hdr = patch1(
                &hdr,
                "a->bytes = CB_DEF_STREAM_B;",
                "a->bytes = CB_DEF_STREAM_B - 1; /* A2-1364 mutation */",
                "StreamDefaultDen",
            )?
        }
        CbmMut::AllCountSkip => {
            hdr = patch1(
                &hdr,
                "if (a->count || a->bytes || a->recv)",
                "if (a->bytes || a->recv) /* A2-1364 mutation */",
                "AllCountSkip",
            )?
        }
        CbmMut::FrameHiLoSwap => {
            hdr = patch1(
                &hdr,
                "    out[1] = (unsigned char)(len & 0xFFu);\n    out[2] = (unsigned char)((len >> 8) & 0xFFu);",
                "    out[1] = (unsigned char)((len >> 8) & 0xFFu);\n    out[2] = (unsigned char)(len & 0xFFu); /* A2-1364 mutation */",
                "FrameHiLoSwap",
            )?
        }
        CbmMut::TcppingLen6 => {
            hdr = patch1(
                &hdr,
                "    if (len < 7)\n        return 0;",
                "    if (len < 6) /* A2-1364 mutation */\n        return 0;",
                "TcppingLen6",
            )?
        }
        CbmMut::TcppingRttEndian => {
            hdr = patch1(
                &hdr,
                "t->rtt_ms = (unsigned)(p[1] | ((unsigned)p[2] << 8));",
                "t->rtt_ms = (unsigned)(p[2] | ((unsigned)p[1] << 8)); /* A2-1364 mutation */",
                "TcppingRttEndian",
            )?
        }
        CbmMut::StatsMinSwap => {
            hdr = patch1(
                &hdr,
                "if (s->n == 0 || v < s->min)",
                "if (s->n == 0 || v > s->min) /* A2-1364 mutation */",
                "StatsMinSwap",
            )?
        }
        CbmMut::StatsAvgZero => {
            hdr = patch1(
                &hdr,
                "return s->n ? s->sum / s->n : 0;",
                "return s->n ? s->sum / s->n : 1; /* A2-1364 mutation */",
                "StatsAvgZero",
            )?
        }
        CbmMut::Ticks1024 => {
            hdr = patch1(
                &hdr,
                "return ticks * 1000UL / 60UL;",
                "return ticks * 1024UL / 60UL; /* A2-1364 mutation */",
                "Ticks1024",
            )?
        }
        CbmMut::KbpsZeroOne => {
            hdr = patch1(
                &hdr,
                "    if (ticks == 0)\n        return 0;",
                "    if (ticks == 0)\n        return 1; /* A2-1364 mutation */",
                "KbpsZeroOne",
            )?
        }
        CbmMut::KbpsBytesClampLo => {
            hdr = patch1(
                &hdr,
                "    if (bytes > CB_MAX_BYTES)\n        bytes = CB_MAX_BYTES;",
                "    if (bytes > CB_MAX_BYTES)\n        bytes = CB_MAX_BYTES + 1; /* A2-1364 mutation */",
                "KbpsBytesClampLo",
            )?
        }
        CbmMut::UtoaTruncOff => {
            hdr = patch1(
                &hdr,
                "        keep = cap - 1;         /* keep the most-significant digits */",
                "        keep = cap; /* A2-1364 mutation */",
                "UtoaTruncOff",
            )?
        }
        CbmMut::UtoaMsdOrder => {
            hdr = patch1(
                &hdr,
                "buf[i] = tmp[n - 1 - i];",
                "buf[i] = tmp[i]; /* A2-1364 mutation */",
                "UtoaMsdOrder",
            )?
        }
        CbmMut::KvFitOff => {
            hdr = patch1(
                &hdr,
                "if (o + k + 1 + n + 1 + 1 > cap)   /* content, newline and NUL */",
                "if (o + k + 1 + n + 1 + 1 >= cap) /* A2-1364 mutation */",
                "KvFitOff",
            )?
        }
        CbmMut::KvDigitOrder => {
            hdr = patch1(
                &hdr,
                "    for (i = 0; i < n; i++)\n        buf[o++] = num[i];",
                "    for (i = 0; i < n; i++)\n        buf[o++] = num[n - 1 - i]; /* A2-1364 mutation */",
                "KvDigitOrder",
            )?
        }
        CbmMut::KvsFitOff => {
            hdr = patch1(
                &hdr,
                "if (o + k + 1 + v + 1 + 1 > cap)   /* content, newline and NUL */",
                "if (o + k + 1 + v + 1 + 1 >= cap) /* A2-1364 mutation */",
                "KvsFitOff",
            )?
        }
        CbmMut::KvsValOrder => {
            hdr = patch1(
                &hdr,
                "    for (i = 0; i < v; i++)\n        buf[o++] = val[i];",
                "    for (i = 0; i < v; i++)\n        buf[o++] = val[v - 1 - i]; /* A2-1364 mutation */",
                "KvsValOrder",
            )?
        }
    }
    Ok(hdr)
}

// ---- host driver ----

const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cogsbench_core.h"

static unsigned char buf[512];

static int hv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int unhex(const char *s, unsigned char *out, int max)
{
    int n = 0;
    while (s[0] && s[1]) {
        int hi = hv(s[0]);
        int lo = hv(s[1]);
        if (n >= max || hi < 0 || lo < 0) return -1;
        out[n++] = (unsigned char)((hi << 4) | lo);
        s += 2;
    }
    if (s[0]) return -1;
    return n;
}

static void put_hex(const unsigned char *p, int n)
{
    int i;
    if (n <= 0) { fputs("-", stdout); return; }
    for (i = 0; i < n; i++) printf("%02x", (unsigned)p[i]);
}

static unsigned fnv32(const unsigned char *p, int n)
{
    unsigned h = 2166136261u;
    int i;
    for (i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

int main(void)
{
    static char line[8192];
    while (fgets(line, sizeof line, stdin)) {
        char *t = strtok(line, " \t\r\n");
        if (!t) continue;
        if (!strcmp(t, "P")) {
            char *na = strtok(NULL, " \t\r\n");
            char storage[32][80];
            char *argv[32];
            int argc, k, bad = 0;
            struct cb_args a;
            if (!na) continue;
            argc = atoi(na);
            if (argc < 0 || argc > 32) { printf("R P bad\n"); fflush(stdout); continue; }
            for (k = 0; k < argc; k++) {
                char *s = strtok(NULL, " \t\r\n");
                if (!s) { bad = 1; break; }
                if (!strcmp(s, "-")) {
                    storage[k][0] = '\0';
                } else {
                    int n = unhex(s, (unsigned char *)storage[k], 79);
                    if (n < 0) { bad = 1; break; }
                    storage[k][n] = '\0';
                }
                argv[k] = storage[k];
            }
            if (bad) { printf("R P bad\n"); fflush(stdout); continue; }
            cb_parse(argc, argv, &a);
            printf("R P %d %d ", a.ok ? 1 : 0, a.cmd);
            if (a.host) put_hex((const unsigned char *)a.host, (int)strlen(a.host));
            else fputs("-", stdout);
            fputs(" ", stdout);
            if (a.err) put_hex((const unsigned char *)a.err, (int)strlen(a.err));
            else fputs("-", stdout);
            printf(" %u %lu %lu %d\n", a.port, a.count, a.bytes, a.recv ? 1 : 0);
        } else if (!strcmp(t, "H")) {
            char *ns = strtok(NULL, " \t\r\n");
            char *nl = strtok(NULL, " \t\r\n");
            unsigned char h[3], op;
            unsigned len, pop;
            if (!ns || !nl) continue;
            op = (unsigned char)strtoul(ns, NULL, 10);
            len = (unsigned)strtoul(nl, NULL, 10);
            cb_frame_header(h, op, len);
            cb_frame_parse(h, &op, &pop);
            printf("R H ");
            put_hex(h, 3);
            printf(" %u %u\n", (unsigned)op, pop);
        } else if (!strcmp(t, "T")) {
            char *s = strtok(NULL, " \t\r\n");
            struct cb_tcpping q;
            int n;
            if (!s) continue;
            n = !strcmp(s, "-") ? 0 : unhex(s, buf, (int)sizeof buf);
            if (n < 0) { printf("R T bad\n"); fflush(stdout); continue; }
            if (!cb_tcpping_decode(buf, (unsigned)n, &q)) {
                printf("R T 0\n");
            } else {
                printf("R T 1 %u %u %u %u %u %u\n", q.result, q.rtt_ms,
                       q.ip[0], q.ip[1], q.ip[2], q.ip[3]);
            }
        } else if (!strcmp(t, "A")) {
            char *ns = strtok(NULL, " \t\r\n");
            unsigned long long vals[24];
            int n = 0, k;
            struct cb_stats st;
            if (!ns) continue;
            n = atoi(ns);
            if (n < 0 || n > 24) { printf("R A bad\n"); fflush(stdout); continue; }
            for (k = 0; k < n; k++) {
                char *s = strtok(NULL, " \t\r\n");
                if (!s) { n = k; break; }
                vals[k] = strtoull(s, NULL, 10);
            }
            cb_stats_init(&st);
            for (k = 0; k < n; k++) cb_stats_add(&st, (unsigned long)vals[k]);
            printf("R A %lu %lu %lu %lu\n", st.n, st.min, st.max, cb_stats_avg(&st));
        } else if (!strcmp(t, "K")) {
            char *nb = strtok(NULL, " \t\r\n");
            char *nt = strtok(NULL, " \t\r\n");
            unsigned long long b, tk;
            if (!nb || !nt) continue;
            b = strtoull(nb, NULL, 10);
            tk = strtoull(nt, NULL, 10);
            printf("R K %lu\n", cb_kbps((unsigned long)b, (unsigned long)tk));
        } else if (!strcmp(t, "M")) {
            char *nt = strtok(NULL, " \t\r\n");
            if (!nt) continue;
            printf("R M %lu\n", cb_ticks_to_ms((unsigned long)strtoull(nt, NULL, 10)));
        } else if (!strcmp(t, "U")) {
            char *nv = strtok(NULL, " \t\r\n");
            char *nc = strtok(NULL, " \t\r\n");
            unsigned long long v;
            unsigned cap, ret;
            if (!nv || !nc) continue;
            v = strtoull(nv, NULL, 10);
            cap = (unsigned)strtoul(nc, NULL, 10);
            if (cap > sizeof buf) { printf("R U bad\n"); fflush(stdout); continue; }
            memset(buf, 0xAA, sizeof buf);
            ret = cb_utoa((unsigned long)v, (char *)buf, cap);
            printf("R U %u ", ret);
            put_hex(buf, (int)cap);
            fputc('\n', stdout);
        } else if (!strcmp(t, "V") || !strcmp(t, "S")) {
            int isstr = !strcmp(t, "S");
            char *nk = strtok(NULL, " \t\r\n");
            char *nv = strtok(NULL, " \t\r\n");
            char *nc = strtok(NULL, " \t\r\n");
            char *no = strtok(NULL, " \t\r\n");
            char key[80], val[80];
            unsigned cap, off = 0, rc;
            int kn, vn = 0;
            if (!nk || !nv || !nc || !no) continue;
            kn = !strcmp(nk, "-") ? 0 : unhex(nk, (unsigned char *)key, 79);
            if (isstr) vn = !strcmp(nv, "-") ? 0 : unhex(nv, (unsigned char *)val, 79);
            if (kn < 0 || (isstr && vn < 0)) { printf("R V bad\n"); fflush(stdout); continue; }
            key[kn] = '\0';
            cap = (unsigned)strtoul(nc, NULL, 10);
            off = (unsigned)strtoul(no, NULL, 10);
            if (cap > sizeof buf) { printf("R V bad\n"); fflush(stdout); continue; }
            memset(buf, 0xAA, sizeof buf);
            if (isstr) {
                val[vn] = '\0';
                rc = (unsigned)cb_kvs((char *)buf, cap, &off, key, val);
            } else {
                rc = (unsigned)cb_kv((char *)buf, cap, &off, key,
                                     (unsigned long)strtoull(nv, NULL, 10));
            }
            printf("R %c %u %u %08x\n", isstr ? 'S' : 'V', rc, off, fnv32(buf, (int)cap));
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: CbmMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-cbm-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("cogsbench_core.h"), patched_header(mode)?).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("cbm_driver");
    let st = Command::new(&gcc)
        .args([
            "-std=gnu99",
            "-O1",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wno-unused-parameter",
            "-Wno-unused-function",
            "-Wno-unused-variable",
            "-no-pie",
        ])
        .arg(format!("-I{}", dir.display()))
        .arg(dir.join("driver.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc cogsbench_math_framing ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: CbmMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; MUT_SLOTS] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    if mode.index() >= MUT_SLOTS {
        return Err("mutation slot out of range".into());
    }
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust models ----

fn fnv32(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn hexstr(b: &[u8]) -> String {
    if b.is_empty() {
        return "-".into();
    }
    let mut s = String::with_capacity(b.len() * 2);
    for &x in b {
        s.push_str(&format!("{x:02x}"));
    }
    s
}

fn hex_or_dash(b: Option<&[u8]>) -> String {
    match b {
        Some(x) => hexstr(x),
        None => "-".into(),
    }
}

/// `cb_dec`: non-empty all-digit, conservatively bounded so `v*10+d`
/// can never wrap the 65C02's `unsigned long`.
fn m_dec(s: &[u8]) -> Option<u64> {
    if s.is_empty() {
        return None;
    }
    let mut v: u64 = 0;
    for &c in s {
        if !c.is_ascii_digit() {
            return None;
        }
        if v > (0xFFFF_FFFFu64 - 9) / 10 {
            return None;
        }
        v = v * 10 + (c - b'0') as u64;
    }
    Some(v)
}

#[derive(Debug, PartialEq)]
struct Parsed {
    ok: bool,
    cmd: u32,
    host: Option<Vec<u8>>,
    port: u32,
    count: u64,
    bytes: u64,
    recv: bool,
    err: Option<&'static str>,
}

const E_HOST_PORT: &str = "host and port required";
const E_PORT: &str = "port must be 1..65535";
const E_EMPTY_HOST: &str = "empty host";
const E_N: &str = "-n needs 1..100000";
const E_B: &str = "-b needs 1..16777215";
const E_UNEXPECTED: &str = "unexpected argument";
const E_MISSING: &str = "missing command";
const E_UNKNOWN: &str = "unknown command";
const E_TCP_B: &str = "-b is not valid for tcpping";
const E_TCP_R: &str = "-r is not valid for tcpping";
const E_STREAM_N: &str = "-n is not valid for stream";
const E_ALL: &str = "all takes only <host> <port>";

/// Exact `cb_parse` transcription (host `unsigned long` = u64).
fn m_parse(argv: &[Vec<u8>]) -> Parsed {
    let mut p = Parsed {
        ok: false,
        cmd: 0,
        host: None,
        port: 0,
        count: 0,
        bytes: 0,
        recv: false,
        err: None,
    };
    if argv.is_empty() {
        p.err = Some(E_MISSING);
        return p;
    }
    p.cmd = match argv[0].as_slice() {
        b"ping" => 1,
        b"fifo" => 2,
        b"tcpping" => 3,
        b"stream" => 4,
        b"all" => 5,
        _ => {
            p.err = Some(E_UNKNOWN);
            return p;
        }
    };
    let mut i = 1usize;
    if matches!(p.cmd, 3 | 4 | 5) {
        if i + 1 >= argv.len() {
            p.err = Some(E_HOST_PORT);
            return p;
        }
        p.host = Some(argv[i].clone());
        i += 1;
        match m_dec(&argv[i]) {
            Some(v) if (1..=65535).contains(&v) => p.port = v as u32,
            _ => {
                p.err = Some(E_PORT);
                return p;
            }
        }
        i += 1;
        if p.host.as_ref().is_some_and(|h| h.is_empty()) {
            p.err = Some(E_EMPTY_HOST);
            return p;
        }
    }
    while i < argv.len() {
        let s = argv[i].as_slice();
        if s == b"-n" {
            i += 1;
            if i >= argv.len() {
                p.err = Some(E_N);
                return p;
            }
            match m_dec(&argv[i]) {
                Some(v) => {
                    p.count = v;
                    if !(1..=100_000).contains(&v) {
                        p.err = Some(E_N);
                        return p;
                    }
                }
                None => {
                    p.err = Some(E_N);
                    return p;
                }
            }
        } else if s == b"-b" {
            i += 1;
            if i >= argv.len() {
                p.err = Some(E_B);
                return p;
            }
            match m_dec(&argv[i]) {
                Some(v) => {
                    p.bytes = v;
                    if !(1..=0x00FF_FFFF).contains(&v) {
                        p.err = Some(E_B);
                        return p;
                    }
                }
                None => {
                    p.err = Some(E_B);
                    return p;
                }
            }
        } else if s == b"-r" {
            p.recv = true;
        } else {
            p.err = Some(E_UNEXPECTED);
            return p;
        }
        i += 1;
    }
    match p.cmd {
        1 => {
            if p.count == 0 {
                p.count = 4;
            }
        }
        2 => {
            if p.count == 0 {
                p.count = 1;
            }
            if p.bytes == 0 {
                p.bytes = 256;
            }
        }
        3 => {
            if p.count == 0 {
                p.count = 1;
            }
            if p.bytes != 0 {
                p.err = Some(E_TCP_B);
            }
            if p.recv {
                p.err = Some(E_TCP_R);
            }
        }
        4 => {
            if p.bytes == 0 {
                p.bytes = 65_536;
            }
            if p.count != 0 {
                p.err = Some(E_STREAM_N);
            }
        }
        5 => {
            if p.count != 0 || p.bytes != 0 || p.recv {
                p.err = Some(E_ALL);
            }
        }
        _ => {}
    }
    if p.err.is_some() {
        return p;
    }
    p.ok = true;
    p
}

fn m_frame(op: u64, len: u64) -> (Vec<u8>, u32, u32) {
    let hdr = vec![
        op as u8,
        (len & 0xFF) as u8,
        ((len >> 8) & 0xFF) as u8,
    ];
    let pop = hdr[0] as u32;
    let plen = (hdr[1] as u32) | ((hdr[2] as u32) << 8);
    (hdr, pop, plen)
}

fn m_tcpping(p: &[u8]) -> Option<(u8, u32, [u8; 4])> {
    if p.len() < 7 {
        return None;
    }
    let rtt = p[1] as u32 | ((p[2] as u32) << 8);
    Some((p[0], rtt, [p[3], p[4], p[5], p[6]]))
}

fn m_stats(vals: &[u64]) -> (u64, u64, u64, u64) {
    let mut n: u64 = 0;
    let mut min: u64 = 0;
    let mut max: u64 = 0;
    let mut sum: u64 = 0;
    for &v in vals {
        if n == 0 || v < min {
            min = v;
        }
        if n == 0 || v > max {
            max = v;
        }
        sum = sum.wrapping_add(v);
        n += 1;
    }
    let avg = if n > 0 { sum / n } else { 0 };
    (n, min, max, avg)
}

fn m_ticks(ticks: u64) -> u64 {
    ticks.wrapping_mul(1000) / 60
}

fn m_kbps(bytes: u64, ticks: u64) -> u64 {
    if ticks == 0 {
        return 0;
    }
    let bytes = if bytes > 0x00FF_FFFF { 0x00FF_FFFF } else { bytes };
    let ticks = if ticks > 0x000F_FFFF { 0x000F_FFFF } else { ticks };
    (bytes * 60) / (ticks * 1024)
}

/// `cb_utoa` with the buffer model (0xAA fill); returns (ret, cap bytes).
fn m_utoa(v: u64, cap: usize) -> (usize, Vec<u8>) {
    let mut buf = vec![0xAAu8; cap];
    if cap == 0 {
        return (0, buf);
    }
    let mut tmp = [0u8; 12];
    let mut n = 0usize;
    let mut x = v;
    loop {
        tmp[n] = b'0' + (x % 10) as u8;
        x /= 10;
        n += 1;
        if x == 0 || n >= 12 {
            break;
        }
    }
    let mut keep = n;
    if keep >= cap {
        keep = cap - 1;
    }
    for i in 0..keep {
        buf[i] = tmp[n - 1 - i];
    }
    buf[keep] = 0;
    (keep, buf)
}

fn m_kv(key: &[u8], value: u64, cap: usize, off: usize) -> (u8, usize, Vec<u8>) {
    let mut b = vec![0xAAu8; cap];
    let (n, num) = m_utoa(value, 12);
    let k = key.len();
    if off + k + 1 + n + 1 + 1 > cap {
        return (0, off, b);
    }
    let mut o = off;
    b[o..o + k].copy_from_slice(key);
    o += k;
    b[o] = b'=';
    o += 1;
    b[o..o + n].copy_from_slice(&num[..n]);
    o += n;
    b[o] = b'\n';
    o += 1;
    b[o] = 0;
    (1, o, b)
}

fn m_kvs(key: &[u8], val: &[u8], cap: usize, off: usize) -> (u8, usize, Vec<u8>) {
    let mut b = vec![0xAAu8; cap];
    let k = key.len();
    let v = val.len();
    if off + k + 1 + v + 1 + 1 > cap {
        return (0, off, b);
    }
    let mut o = off;
    b[o..o + k].copy_from_slice(key);
    o += k;
    b[o] = b'=';
    o += 1;
    b[o..o + v].copy_from_slice(val);
    o += v;
    b[o] = b'\n';
    o += 1;
    b[o] = 0;
    (1, o, b)
}

// ---- per-case run ----

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CbmRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn signature_for(kind: u8) -> &'static str {
    match kind {
        0 => "cb:parse",
        1 => "cb:frame",
        2 => "cb:tcpping",
        3 => "cb:stats",
        4 => "cb:kbps",
        5 => "cb:ticks",
        6 => "cb:utoa",
        7 => "cb:kv",
        _ => "cb:kvs",
    }
}

fn run_case(case: &CbmCase, mode: CbmMut) -> Result<CbmRun, String> {
    if !pins_ok() {
        return Ok(CbmRun {
            passed: false,
            failure_signature: Some("cb:pin".into()),
            transcript_sha: String::new(),
        });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    let mut kinds: Vec<u8> = Vec::new();
    for inp in &case.inputs {
        kinds.push(inp.kind);
        match inp.kind {
            0 => {
                let v = &ARGV_VARIANTS[inp.a as usize];
                input.push_str(&format!("P {}", v.len()));
                for s in v.iter() {
                    input.push(' ');
                    input.push_str(&hexstr(s.as_bytes()));
                }
                input.push('\n');
                let argv: Vec<Vec<u8>> = v.iter().map(|s| s.as_bytes().to_vec()).collect();
                let p = m_parse(&argv);
                expected.push(format!(
                    "R P {} {} {} {} {} {} {} {}",
                    p.ok as u8,
                    p.cmd,
                    hex_or_dash(p.host.as_deref()),
                    hex_or_dash(p.err.map(|e| e.as_bytes())),
                    p.port,
                    p.count,
                    p.bytes,
                    p.recv as u8,
                ));
            }
            1 => {
                input.push_str(&format!("H {} {}\n", inp.a, inp.b));
                let (hdr, pop, plen) = m_frame(inp.a, inp.b);
                expected.push(format!("R H {} {} {}", hexstr(&hdr), pop, plen));
            }
            2 => {
                let p = TCP_PAYLOADS[inp.a as usize];
                input.push_str(&format!("T {}\n", hexstr(p)));
                match m_tcpping(p) {
                    None => expected.push("R T 0".into()),
                    Some((r, rtt, ip)) => expected.push(format!(
                        "R T 1 {} {} {} {} {} {}",
                        r, rtt, ip[0], ip[1], ip[2], ip[3]
                    )),
                }
            }
            3 => {
                let vals = STAT_VARIANTS[inp.a as usize];
                input.push_str(&format!("A {}", vals.len()));
                for v in vals {
                    input.push_str(&format!(" {v}"));
                }
                input.push('\n');
                let (n, min, max, avg) = m_stats(vals);
                expected.push(format!("R A {} {} {} {}", n, min, max, avg));
            }
            4 => {
                input.push_str(&format!("K {} {}\n", inp.a, inp.b));
                expected.push(format!("R K {}", m_kbps(inp.a, inp.b)));
            }
            5 => {
                input.push_str(&format!("M {}\n", inp.a));
                expected.push(format!("R M {}", m_ticks(inp.a)));
            }
            6 => {
                let cap = inp.b as usize;
                input.push_str(&format!("U {} {}\n", inp.a, inp.b));
                let (ret, buf) = m_utoa(inp.a, cap);
                expected.push(format!("R U {} {}", ret, hexstr(&buf)));
            }
            _ if inp.kind == 7 => {
                let key = KEYS[inp.a as usize];
                let cap = inp.c as usize;
                let off = inp.d as usize;
                input.push_str(&format!("V {} {} {} {}\n", hexstr(key.as_bytes()), inp.b, inp.c, inp.d));
                let (rc, o, buf) = m_kv(key.as_bytes(), inp.b, cap, off);
                expected.push(format!("R V {} {} {:08x}", rc, o, fnv32(&buf)));
            }
            _ => {
                let key = KEYS[inp.a as usize];
                let val = VALS[inp.b as usize];
                let cap = inp.c as usize;
                let off = inp.d as usize;
                input.push_str(&format!(
                    "S {} {} {} {}\n",
                    hexstr(key.as_bytes()),
                    hexstr(val.as_bytes()),
                    inp.c,
                    inp.d
                ));
                let (rc, o, buf) = m_kvs(key.as_bytes(), val.as_bytes(), cap, off);
                expected.push(format!("R S {} {} {:08x}", rc, o, fnv32(&buf)));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-cbm-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(CbmRun {
            passed: false,
            failure_signature: Some("cb:driver_crash".into()),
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
            if std::env::var_os("A2_CBM_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("CBM MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let kind = kinds.get(i.min(kinds.len().saturating_sub(1))).copied().unwrap_or(0);
            failure = Some(signature_for(kind).to_string());
            break;
        }
    }
    let sha = format!("{:08x}", fnv32(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("cb:parse".into());
    }
    Ok(CbmRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: sha,
    })
}

pub fn run_cbm(case: &CbmCase, mode: CbmMut) -> Result<CbmRun, String> {
    run_case(case, mode)
}

pub fn run_cbm_clean(case: &CbmCase, _mutate: bool) -> Result<CbmRun, String> {
    run_case(case, CbmMut::Clean)
}

/// One tripwire per mutation family: parse defaults/bounds, frame
/// byte order, TCP_PING length and endianness, stats min/empty-avg,
/// tick math, the zero-tick guard and byte clamp, and the formatter
/// truncation/order and exact-cap boundaries.
pub fn cbm_witness_case() -> CbmCase {
    CbmCase {
        inputs: crate::case::cbm_witness_inputs(),
    }
}

pub const CBM_MAX: usize = crate::case::CBM_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = cbm_witness_case();
        assert!(case.in_support());
        let r = run_cbm(&case, CbmMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = cbm_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in CBM_MUTATIONS {
            let r = run_cbm(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}
