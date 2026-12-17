//! ROCK Slice 67 `cogs_timesync_rtc` (A2-1367, ROCK-74): pin the pure-C
//! clock core of the A2-1361 A2CoGS `timesync` backend
//! (`apps/maux/cogs_time.h` @ `a58964cf`, `8851a9a5…`) by compiling the
//! real header on host from a temp copy and driving it with
//! parameterized probe ops, checked against independent Rust
//! transcriptions of every core routine:
//!   - `cogs_le32`: little-endian 32-bit read over the whole byte range;
//!   - `cogs_frame_at`: `[op][len_lo][len_hi][payload]` framing, the
//!     impossible-length (`> 2048`) rejection, the short-header and
//!     truncated-payload "read more" results and the advanced cursor;
//!   - `cogs_time_payload` (`TIME` `$85`): four LE Unix seconds, the
//!     zero and `> 2100-01-01` validity gates and the length gate;
//!   - `cogs_prefs_tz` (`PREFS` `$86`): result byte, signed LE minutes
//!     and the ±960-minute (16 h) range rejection;
//!   - `cogs_localtime_payload` (`LOCALTIME` `$8F`): valid:1/auto:1,
//!     the 1904→1970 epoch conversion and timezone subtraction, with
//!     the boundary/underflow/overflow rejections;
//!   - `cogs_choose_time`: `TIME`-first precedence, then
//!     `LOCALTIME`+`PREFS`, else the clean no-clock rejection, including
//!     the absent (NULL) source cases.
//! Twenty-four targeted header mutations (one family per behaviour)
//! must all be killed by the witness bundle; the campaign slice probes
//! the same control against stored cases.

use crate::case::{CtCase, CT_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// `apps/maux/cogs_time.h` at the pinned A2-1361 tree.
pub const CT_TIME_H_SHA: &str =
    "8851a9a56039fefe8543874cb2b4c96995bd2929a2be44f9ef28ca35e5313cd8";
/// `apps/maux/timesync.c` (the guest consumer of the header).
pub const CT_TIMESYNC_SHA: &str =
    "68cff684811f910d49307e71ff1dd9901ee29d2db1fd3169fa25b3f715913cc2";
/// `apps/maux/lan_utils_host_test.c` (the A2-1361 host unit test).
pub const CT_HOST_TEST_SHA: &str =
    "fd5e43cd2ddd015e60b96418fbcd15eeb568475c5fa831215055f9a6d4a74609";

/// Resolve the pinned A2-1361 tree (`$A2_COGS_TIME_TREE`, sibling
/// `a2-1361`, then root) by the `cogs_time.h` pin.
pub fn ct_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_TIME_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1361"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        let bytes = std::fs::read(p.join("apps/maux/cogs_time.h")).unwrap_or_default();
        if crate::sha256::sha256_hex(&bytes) == CT_TIME_H_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no pinned cogs_time tree ({}); set A2_COGS_TIME_TREE",
        tried.join(", ")
    ))
}

/// Fail-closed source pins against the pinned A2-1361 bytes.
pub fn ct_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let core = String::from_utf8_lossy(&rd("apps/maux/cogs_time.h")).into_owned();
    vec![
        (
            "cogs_time.h",
            crate::sha256::sha256_hex(&rd("apps/maux/cogs_time.h")) == CT_TIME_H_SHA,
        ),
        (
            "timesync.c",
            crate::sha256::sha256_hex(&rd("apps/maux/timesync.c")) == CT_TIMESYNC_SHA,
        ),
        (
            "lan_utils_host_test.c",
            crate::sha256::sha256_hex(&rd("apps/maux/lan_utils_host_test.c"))
                == CT_HOST_TEST_SHA,
        ),
        ("COGS_OP_TIME 0x05", core.contains("#define COGS_OP_TIME          0x05")),
        (
            "COGS_REPLY_TIME 0x85",
            core.contains("#define COGS_REPLY_TIME       0x85"),
        ),
        (
            "COGS_OP_LOCALTIME 0x0F",
            core.contains("#define COGS_OP_LOCALTIME     0x0F"),
        ),
        (
            "COGS_REPLY_LOCALTIME 0x8F",
            core.contains("#define COGS_REPLY_LOCALTIME  0x8F"),
        ),
        (
            "COGS_OP_PREFS 0x06",
            core.contains("#define COGS_OP_PREFS         0x06"),
        ),
        (
            "COGS_EPOCH_1904 2082844800",
            core.contains("#define COGS_EPOCH_1904       2082844800UL"),
        ),
        (
            "COGS_UNIX_MAX 4102444800",
            core.contains("#define COGS_UNIX_MAX         4102444800UL"),
        ),
        (
            "COGS_PAYLOAD_MAX 2048",
            core.contains("#define COGS_PAYLOAD_MAX      2048u"),
        ),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match ct_tree() {
        Ok(t) => ct_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

const SENTINEL_OUT: u64 = 0xDEAD_BEEF;
const SENTINEL_TZ: i32 = 0x5A5A_5A5A;

// ---- mutations ----

/// Targeted header mutations; every one must be killed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CtMut {
    Clean,
    Le32HiShift,
    FrameHdrGuard,
    FrameTruncOff,
    FramePosOff,
    FrameMaxAccept,
    FrameHiLoSwap,
    TimeLenShort,
    TimeZeroAccept,
    TimeMaxAccept,
    PrefsLenShort,
    PrefsResultSkip,
    PrefsSignOff,
    PrefsRangeLo,
    PrefsRangeHi,
    LocalValidSkip,
    LocalLenShort,
    LocalEpochOff,
    LocalEpochBump,
    LocalOffSignSwap,
    LocalNegOffSign,
    ChooseTimeInvert,
    ChooseLocalInvert,
    ChooseTzZero,
    ChooseNoClockAccept,
    ChooseOrderSwap,
}

pub const CT_MUTATIONS: [CtMut; 25] = [
    CtMut::Le32HiShift,
    CtMut::FrameHdrGuard,
    CtMut::FrameTruncOff,
    CtMut::FramePosOff,
    CtMut::FrameMaxAccept,
    CtMut::FrameHiLoSwap,
    CtMut::TimeLenShort,
    CtMut::TimeZeroAccept,
    CtMut::TimeMaxAccept,
    CtMut::PrefsLenShort,
    CtMut::PrefsResultSkip,
    CtMut::PrefsSignOff,
    CtMut::PrefsRangeLo,
    CtMut::PrefsRangeHi,
    CtMut::LocalValidSkip,
    CtMut::LocalLenShort,
    CtMut::LocalEpochOff,
    CtMut::LocalEpochBump,
    CtMut::LocalOffSignSwap,
    CtMut::LocalNegOffSign,
    CtMut::ChooseTimeInvert,
    CtMut::ChooseLocalInvert,
    CtMut::ChooseTzZero,
    CtMut::ChooseNoClockAccept,
    CtMut::ChooseOrderSwap,
];

impl CtMut {
    fn tag(self) -> &'static str {
        match self {
            CtMut::Clean => "clean",
            CtMut::Le32HiShift => "le32-hi",
            CtMut::FrameHdrGuard => "frame-hdr",
            CtMut::FrameTruncOff => "frame-trunc",
            CtMut::FramePosOff => "frame-pos",
            CtMut::FrameMaxAccept => "frame-max",
            CtMut::FrameHiLoSwap => "frame-hilo",
            CtMut::TimeLenShort => "time-len",
            CtMut::TimeZeroAccept => "time-zero",
            CtMut::TimeMaxAccept => "time-max",
            CtMut::PrefsLenShort => "prefs-len",
            CtMut::PrefsResultSkip => "prefs-result",
            CtMut::PrefsSignOff => "prefs-sign",
            CtMut::PrefsRangeLo => "prefs-lo",
            CtMut::PrefsRangeHi => "prefs-hi",
            CtMut::LocalValidSkip => "local-valid",
            CtMut::LocalLenShort => "local-len",
            CtMut::LocalEpochOff => "local-epoch",
            CtMut::LocalEpochBump => "local-bump",
            CtMut::LocalOffSignSwap => "local-pos",
            CtMut::LocalNegOffSign => "local-neg",
            CtMut::ChooseTimeInvert => "choose-time",
            CtMut::ChooseLocalInvert => "choose-local",
            CtMut::ChooseTzZero => "choose-tz",
            CtMut::ChooseNoClockAccept => "choose-noclock",
            CtMut::ChooseOrderSwap => "choose-order",
        }
    }

    fn index(self) -> usize {
        match self {
            CtMut::Clean => 0,
            CtMut::Le32HiShift => 1,
            CtMut::FrameHdrGuard => 2,
            CtMut::FrameTruncOff => 3,
            CtMut::FramePosOff => 4,
            CtMut::FrameMaxAccept => 5,
            CtMut::FrameHiLoSwap => 6,
            CtMut::TimeLenShort => 7,
            CtMut::TimeZeroAccept => 8,
            CtMut::TimeMaxAccept => 9,
            CtMut::PrefsLenShort => 10,
            CtMut::PrefsResultSkip => 11,
            CtMut::PrefsSignOff => 12,
            CtMut::PrefsRangeLo => 13,
            CtMut::PrefsRangeHi => 14,
            CtMut::LocalValidSkip => 15,
            CtMut::LocalLenShort => 16,
            CtMut::LocalEpochOff => 17,
            CtMut::LocalEpochBump => 18,
            CtMut::LocalOffSignSwap => 19,
            CtMut::LocalNegOffSign => 20,
            CtMut::ChooseTimeInvert => 21,
            CtMut::ChooseLocalInvert => 22,
            CtMut::ChooseTzZero => 23,
            CtMut::ChooseNoClockAccept => 24,
            CtMut::ChooseOrderSwap => 25,
        }
    }
}

const MUT_SLOTS: usize = 26;

fn patch1(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn patched_header(mode: CtMut) -> Result<String, String> {
    let tree = ct_tree()?;
    let mut hdr = String::from_utf8_lossy(
        &std::fs::read(tree.join("apps/maux/cogs_time.h")).map_err(|e| e.to_string())?,
    )
    .into_owned();
    match mode {
        CtMut::Clean => {}
        CtMut::Le32HiShift => {
            hdr = patch1(
                &hdr,
                "((unsigned long)p[3] << 24)",
                "((unsigned long)p[3] << 16) /* A2-1367 mutation */",
                "Le32HiShift",
            )?
        }
        CtMut::FrameHdrGuard => {
            hdr = patch1(
                &hdr,
                "    if (p > n || n - p < 3u)\n        return 1;",
                "    if (p > n || n - p < 4u) /* A2-1367 mutation */\n        return 1;",
                "FrameHdrGuard",
            )?
        }
        CtMut::FrameTruncOff => {
            hdr = patch1(
                &hdr,
                "    if (n - p < 3u + len)\n        return 1;",
                "    if (n - p <= 3u + len) /* A2-1367 mutation */\n        return 1;",
                "FrameTruncOff",
            )?
        }
        CtMut::FramePosOff => {
            hdr = patch1(
                &hdr,
                "    *pos = p + 3u + len;",
                "    *pos = p + 3u + len - 1u; /* A2-1367 mutation */",
                "FramePosOff",
            )?
        }
        CtMut::FrameMaxAccept => {
            hdr = patch1(
                &hdr,
                "    if (len > COGS_PAYLOAD_MAX)\n        return -1;",
                "    if (len > COGS_PAYLOAD_MAX + 1u) /* A2-1367 mutation */\n        return -1;",
                "FrameMaxAccept",
            )?
        }
        CtMut::FrameHiLoSwap => {
            hdr = patch1(
                &hdr,
                "    len = (unsigned)buf[p + 1] | ((unsigned)buf[p + 2] << 8);",
                "    len = (unsigned)buf[p + 2] | ((unsigned)buf[p + 1] << 8); /* A2-1367 mutation */",
                "FrameHiLoSwap",
            )?
        }
        CtMut::TimeLenShort => {
            hdr = patch1(
                &hdr,
                "    if (n < 4u)\n        return -1;",
                "    if (n < 3u) /* A2-1367 mutation */\n        return -1;",
                "TimeLenShort",
            )?
        }
        CtMut::TimeZeroAccept => {
            hdr = patch1(
                &hdr,
                "    if (u == 0 || u > COGS_UNIX_MAX)\n        return -1;",
                "    if (u > COGS_UNIX_MAX) /* A2-1367 mutation */\n        return -1;",
                "TimeZeroAccept",
            )?
        }
        CtMut::TimeMaxAccept => {
            hdr = patch1(
                &hdr,
                "    if (u == 0 || u > COGS_UNIX_MAX)\n        return -1;",
                "    if (u == 0 || u > COGS_UNIX_MAX + 1u) /* A2-1367 mutation */\n        return -1;",
                "TimeMaxAccept",
            )?
        }
        CtMut::PrefsLenShort => {
            hdr = patch1(
                &hdr,
                "    if (n < 5u || p[0] != 0)\n        return -1;",
                "    if (n < 4u || p[0] != 0) /* A2-1367 mutation */\n        return -1;",
                "PrefsLenShort",
            )?
        }
        CtMut::PrefsResultSkip => {
            hdr = patch1(
                &hdr,
                "    if (n < 5u || p[0] != 0)\n        return -1;",
                "    if (n < 5u) /* A2-1367 mutation */\n        return -1;",
                "PrefsResultSkip",
            )?
        }
        CtMut::PrefsSignOff => {
            hdr = patch1(
                &hdr,
                "    if (v & 0x8000)\n        v -= 0x10000;",
                "    if (0) /* A2-1367 mutation */\n        v -= 0x10000;",
                "PrefsSignOff",
            )?
        }
        CtMut::PrefsRangeLo => {
            hdr = patch1(
                &hdr,
                "    if (v < -16 * 60 || v > 16 * 60)",
                "    if (v < -17 * 60 || v > 16 * 60) /* A2-1367 mutation */",
                "PrefsRangeLo",
            )?
        }
        CtMut::PrefsRangeHi => {
            hdr = patch1(
                &hdr,
                "    if (v < -16 * 60 || v > 16 * 60)",
                "    if (v < -16 * 60 || v > 17 * 60) /* A2-1367 mutation */",
                "PrefsRangeHi",
            )?
        }
        CtMut::LocalValidSkip => {
            hdr = patch1(
                &hdr,
                "    if (n < 6u || p[0] == 0)\n        return -1;",
                "    if (n < 6u) /* A2-1367 mutation */\n        return -1;",
                "LocalValidSkip",
            )?
        }
        CtMut::LocalLenShort => {
            hdr = patch1(
                &hdr,
                "    if (n < 6u || p[0] == 0)\n        return -1;",
                "    if (n < 7u || p[0] == 0) /* A2-1367 mutation */\n        return -1;",
                "LocalLenShort",
            )?
        }
        CtMut::LocalEpochOff => {
            hdr = patch1(
                &hdr,
                "    if (secs < COGS_EPOCH_1904)\n        return -1;",
                "    if (secs <= COGS_EPOCH_1904) /* A2-1367 mutation */\n        return -1;",
                "LocalEpochOff",
            )?
        }
        CtMut::LocalEpochBump => {
            hdr = patch1(
                &hdr,
                "    base = secs - COGS_EPOCH_1904;",
                "    base = secs - COGS_EPOCH_1904 + 1u; /* A2-1367 mutation */",
                "LocalEpochBump",
            )?
        }
        CtMut::LocalOffSignSwap => {
            hdr = patch1(
                &hdr,
                "        u = base - (unsigned long)off;",
                "        u = base + (unsigned long)off; /* A2-1367 mutation */",
                "LocalOffSignSwap",
            )?
        }
        CtMut::LocalNegOffSign => {
            hdr = patch1(
                &hdr,
                "        u = base + (unsigned long)(-off);",
                "        u = base - (unsigned long)(-off); /* A2-1367 mutation */",
                "LocalNegOffSign",
            )?
        }
        CtMut::ChooseTimeInvert => {
            hdr = patch1(
                &hdr,
                "if (time_p && cogs_time_payload(time_p, time_n, out) == 0)",
                "if (time_p && cogs_time_payload(time_p, time_n, out) != 0) /* A2-1367 mutation */",
                "ChooseTimeInvert",
            )?
        }
        CtMut::ChooseLocalInvert => {
            hdr = patch1(
                &hdr,
                "if (local_p && cogs_localtime_payload(local_p, local_n, tz_minutes, out) == 0)",
                "if (local_p && cogs_localtime_payload(local_p, local_n, tz_minutes, out) != 0) /* A2-1367 mutation */",
                "ChooseLocalInvert",
            )?
        }
        CtMut::ChooseTzZero => {
            hdr = patch1(
                &hdr,
                "cogs_localtime_payload(local_p, local_n, tz_minutes, out)",
                "cogs_localtime_payload(local_p, local_n, 0, out) /* A2-1367 mutation */",
                "ChooseTzZero",
            )?
        }
        CtMut::ChooseNoClockAccept => {
            hdr = patch1(
                &hdr,
                "    if (local_p && cogs_localtime_payload(local_p, local_n, tz_minutes, out) == 0)\n        return 0;\n    return -1;",
                "    if (local_p && cogs_localtime_payload(local_p, local_n, tz_minutes, out) == 0)\n        return 0;\n    return 0; /* A2-1367 mutation */",
                "ChooseNoClockAccept",
            )?
        }
        CtMut::ChooseOrderSwap => {
            hdr = patch1(
                &hdr,
                "    if (time_p && cogs_time_payload(time_p, time_n, out) == 0)\n        return 0;\n    if (local_p && cogs_localtime_payload(local_p, local_n, tz_minutes, out) == 0)\n        return 0;",
                "    if (local_p && cogs_localtime_payload(local_p, local_n, tz_minutes, out) == 0)\n        return 0; /* A2-1367 mutation */\n    if (time_p && cogs_time_payload(time_p, time_n, out) == 0)\n        return 0;",
                "ChooseOrderSwap",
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

#include "cogs_time.h"

static unsigned char buf[128];
static unsigned char lbuf[128];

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

static int field(const char *s, unsigned char *out, int max)
{
    if (!s || !strcmp(s, "-")) return 0;
    return unhex(s, out, max);
}

int main(void)
{
    static char line[8192];
    while (fgets(line, sizeof line, stdin)) {
        char *t = strtok(line, " \t\r\n");
        if (!t) continue;
        if (!strcmp(t, "L")) {
            char *ns = strtok(NULL, " \t\r\n");
            int n;
            memset(buf, 0, sizeof buf);
            n = field(ns, buf, (int)sizeof buf);
            if (n < 0) { printf("R L bad\n"); fflush(stdout); continue; }
            printf("R L %lu\n", cogs_le32(buf));
        } else if (!strcmp(t, "F")) {
            char *np = strtok(NULL, " \t\r\n");
            char *ns = strtok(NULL, " \t\r\n");
            unsigned p, plen = 0x5A5A5A5Au, poff = 0x5A5A5A5Au;
            unsigned char op = 0x5A;
            int n, rc;
            memset(buf, 0, sizeof buf);
            n = field(ns, buf, (int)sizeof buf);
            if (!np || n < 0) { printf("R F bad\n"); fflush(stdout); continue; }
            p = (unsigned)strtoul(np, NULL, 10);
            rc = cogs_frame_at(buf, (unsigned)n, &p, &op, &plen, &poff);
            if (rc == 0)
                printf("R F %d %u %u %u %u\n", rc, p, (unsigned)op, plen, poff);
            else
                printf("R F %d %u\n", rc, p);
        } else if (!strcmp(t, "T")) {
            char *ns = strtok(NULL, " \t\r\n");
            unsigned long out = 0xDEADBEEFUL;
            int n, rc;
            memset(buf, 0, sizeof buf);
            n = field(ns, buf, (int)sizeof buf);
            if (n < 0) { printf("R T bad\n"); fflush(stdout); continue; }
            rc = cogs_time_payload(buf, (unsigned)n, &out);
            printf("R T %d %lu\n", rc, out);
        } else if (!strcmp(t, "P")) {
            char *ns = strtok(NULL, " \t\r\n");
            int tz = 0x5A5A5A5A;
            int n, rc;
            memset(buf, 0, sizeof buf);
            n = field(ns, buf, (int)sizeof buf);
            if (n < 0) { printf("R P bad\n"); fflush(stdout); continue; }
            rc = cogs_prefs_tz(buf, (unsigned)n, &tz);
            printf("R P %d %d\n", rc, tz);
        } else if (!strcmp(t, "C")) {
            char *nt = strtok(NULL, " \t\r\n");
            char *ns = strtok(NULL, " \t\r\n");
            unsigned long out = 0xDEADBEEFUL;
            int n, rc;
            memset(buf, 0, sizeof buf);
            n = field(ns, buf, (int)sizeof buf);
            if (!nt || n < 0) { printf("R C bad\n"); fflush(stdout); continue; }
            rc = cogs_localtime_payload(buf, (unsigned)n, (int)strtol(nt, NULL, 10), &out);
            printf("R C %d %lu\n", rc, out);
        } else if (!strcmp(t, "W")) {
            char *nt = strtok(NULL, " \t\r\n");
            char *ntf = strtok(NULL, " \t\r\n");
            char *nth = strtok(NULL, " \t\r\n");
            char *nlf = strtok(NULL, " \t\r\n");
            char *nlh = strtok(NULL, " \t\r\n");
            unsigned long out = 0xDEADBEEFUL;
            int tn, ln, rc, tz;
            const unsigned char *tp = NULL;
            const unsigned char *lp = NULL;
            if (!nt || !ntf || !nth || !nlf || !nlh) { printf("R W bad\n"); fflush(stdout); continue; }
            memset(buf, 0, sizeof buf);
            memset(lbuf, 0, sizeof lbuf);
            tn = field(nth, buf, (int)sizeof buf);
            ln = field(nlh, lbuf, (int)sizeof lbuf);
            if (tn < 0 || ln < 0) { printf("R W bad\n"); fflush(stdout); continue; }
            tz = (int)strtol(nt, NULL, 10);
            if (atoi(ntf)) tp = buf;
            if (atoi(nlf)) lp = lbuf;
            rc = cogs_choose_time(tp, (unsigned)tn, lp, (unsigned)ln, tz, &out);
            printf("R W %d %lu\n", rc, out);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: CtMut) -> Result<PathBuf, String> {
    let dir = std::env::temp_dir().join(format!(
        "a2-ephyra-ct-build-{}-{}",
        std::process::id(),
        mode.tag()
    ));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("cogs_time.h"), patched_header(mode)?).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("ct_driver");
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
            "gcc cogs_timesync_rtc ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: CtMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; MUT_SLOTS] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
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

const COGS_EPOCH_1904: u64 = 2_082_844_800;
const COGS_UNIX_MAX: u64 = 4_102_444_800;
const COGS_PAYLOAD_MAX: u64 = 2048;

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

/// `cogs_le32`: zero-padded little-endian read of the first four bytes.
fn m_le32(b: &[u8]) -> u64 {
    let mut x = [0u8; 4];
    for i in 0..4 {
        x[i] = *b.get(i).unwrap_or(&0);
    }
    u32::from_le_bytes(x) as u64
}

#[derive(Debug, PartialEq)]
enum Frame {
    Ok { pos: usize, op: u8, plen: u64, poff: usize },
    Truncated { pos: usize },
    Malformed { pos: usize },
}

fn m_frame(buf: &[u8], pos: usize) -> Frame {
    let n = buf.len();
    let p = pos;
    if p > n || n - p < 3 {
        return Frame::Truncated { pos: p };
    }
    let len = buf[p + 1] as u64 | ((buf[p + 2] as u64) << 8);
    if len > COGS_PAYLOAD_MAX {
        return Frame::Malformed { pos: p };
    }
    if (n - p) < 3 + len as usize {
        return Frame::Truncated { pos: p };
    }
    Frame::Ok {
        pos: p + 3 + len as usize,
        op: buf[p],
        plen: len,
        poff: p + 3,
    }
}

fn m_time(buf: &[u8]) -> Option<u64> {
    if buf.len() < 4 {
        return None;
    }
    let u = m_le32(buf);
    if u == 0 || u > COGS_UNIX_MAX {
        return None;
    }
    Some(u)
}

fn m_prefs(buf: &[u8]) -> Option<i32> {
    if buf.len() < 5 || buf[0] != 0 {
        return None;
    }
    let raw = (buf[3] as i32) | ((buf[4] as i32) << 8);
    let v = if raw & 0x8000 != 0 { raw - 0x10000 } else { raw };
    if v < -16 * 60 || v > 16 * 60 {
        return None;
    }
    Some(v)
}

fn m_local(buf: &[u8], tz_minutes: i64) -> Option<u64> {
    if buf.len() < 6 || buf[0] == 0 {
        return None;
    }
    let secs = m_le32(&buf[2..]);
    if secs < COGS_EPOCH_1904 {
        return None;
    }
    let base = secs - COGS_EPOCH_1904;
    let off = tz_minutes * 60;
    let u = if off >= 0 {
        if base < off as u64 {
            return None;
        }
        base - off as u64
    } else {
        base + (-off) as u64
    };
    if u > COGS_UNIX_MAX {
        return None;
    }
    Some(u)
}

fn m_choose(time: Option<&[u8]>, local: Option<&[u8]>, tz_minutes: i64) -> Option<u64> {
    if let Some(t) = time {
        if let Some(u) = m_time(t) {
            return Some(u);
        }
    }
    if let Some(l) = local {
        if let Some(u) = m_local(l, tz_minutes) {
            return Some(u);
        }
    }
    None
}

// ---- per-case run ----

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CtRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn signature_for(kind: u8) -> &'static str {
    match kind {
        0 => "ct:le32",
        1 => "ct:frame",
        2 => "ct:time",
        3 => "ct:prefs",
        4 => "ct:local",
        _ => "ct:choose",
    }
}

fn run_case(case: &CtCase, mode: CtMut) -> Result<CtRun, String> {
    if !pins_ok() {
        return Ok(CtRun {
            passed: false,
            failure_signature: Some("ct:pin".into()),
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
                input.push_str(&format!("L {}\n", hexstr(&inp.bytes)));
                expected.push(format!("R L {}", m_le32(&inp.bytes)));
            }
            1 => {
                input.push_str(&format!("F {} {}\n", inp.pos, hexstr(&inp.bytes)));
                match m_frame(&inp.bytes, inp.pos as usize) {
                    Frame::Ok { pos, op, plen, poff } => {
                        expected.push(format!("R F 0 {} {} {} {}", pos, op, plen, poff))
                    }
                    Frame::Truncated { pos } => expected.push(format!("R F 1 {}", pos)),
                    Frame::Malformed { pos } => expected.push(format!("R F -1 {}", pos)),
                }
            }
            2 => {
                input.push_str(&format!("T {}\n", hexstr(&inp.bytes)));
                match m_time(&inp.bytes) {
                    Some(u) => expected.push(format!("R T 0 {u}")),
                    None => expected.push(format!("R T -1 {SENTINEL_OUT}")),
                }
            }
            3 => {
                input.push_str(&format!("P {}\n", hexstr(&inp.bytes)));
                match m_prefs(&inp.bytes) {
                    Some(v) => expected.push(format!("R P 0 {v}")),
                    None => expected.push(format!("R P -1 {SENTINEL_TZ}")),
                }
            }
            4 => {
                input.push_str(&format!("C {} {}\n", inp.tz, hexstr(&inp.bytes)));
                match m_local(&inp.bytes, inp.tz) {
                    Some(u) => expected.push(format!("R C 0 {u}")),
                    None => expected.push(format!("R C -1 {SENTINEL_OUT}")),
                }
            }
            _ => {
                let tflag = if inp.tflag != 0 { 1 } else { 0 };
                let lflag = if inp.lflag != 0 { 1 } else { 0 };
                input.push_str(&format!(
                    "W {} {} {} {} {}\n",
                    inp.tz,
                    tflag,
                    hexstr(&inp.bytes),
                    lflag,
                    hexstr(&inp.local)
                ));
                let time = if tflag != 0 { Some(inp.bytes.as_slice()) } else { None };
                let local = if lflag != 0 { Some(inp.local.as_slice()) } else { None };
                match m_choose(time, local, inp.tz) {
                    Some(u) => expected.push(format!("R W 0 {u}")),
                    None => expected.push(format!("R W -1 {SENTINEL_OUT}")),
                }
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = std::env::temp_dir().join(format!("a2-ephyra-ct-{sp}.in"));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path)
        .stdin(Stdio::from(fin))
        .output()
        .map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(CtRun {
            passed: false,
            failure_signature: Some("ct:driver_crash".into()),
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
            if std::env::var_os("A2_CT_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("CT MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let kind = kinds.get(i.min(kinds.len().saturating_sub(1))).copied().unwrap_or(0);
            failure = Some(signature_for(kind).to_string());
            break;
        }
    }
    let sha = format!("{:08x}", fnv32(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("ct:choose".into());
    }
    Ok(CtRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: sha,
    })
}

pub fn run_ct(case: &CtCase, mode: CtMut) -> Result<CtRun, String> {
    run_case(case, mode)
}

pub fn run_ct_clean(case: &CtCase, _mutate: bool) -> Result<CtRun, String> {
    run_case(case, CtMut::Clean)
}

/// One tripwire per mutation family: the LE read, the frame header
/// guard/truncation/cursor/impossible-length/byte order, the TIME
/// length/zero/max gates, the PREFS length/result/sign/range gates, the
/// LOCALTIME valid/length/epoch/offset conversions and the choose
/// precedence/inversion/timezone/no-clock cases.
pub fn ct_witness_case() -> CtCase {
    CtCase {
        inputs: crate::case::ct_witness_inputs(),
    }
}

pub const CT_MAX: usize = CT_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = ct_witness_case();
        assert!(case.in_support());
        let r = run_ct(&case, CtMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = ct_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in CT_MUTATIONS {
            let r = run_ct(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 5, "distinct signatures: {sigs:?}");
    }
}
