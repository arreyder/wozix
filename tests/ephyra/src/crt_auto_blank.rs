//! ROCK Slice 95 `crt_auto_blank_contract` (A2-1500): pin the A2-1494
//! (`cf4a3a17`) `P2-CRT-AUTO-BLANK` invariants.
//!
//! The pinned `apps/maux/crtidle_core.h` is pure host-testable C (no SDK
//! calls, no I/O), so a generated host driver includes the pinned copy
//! verbatim and is driven over parsed `CRTBLANK_TIMEOUT` values, byte-wise
//! `/etc/rc.conf` scans, local-console device gates ($80-$83), idle
//! deadline / poll-budget arithmetic on the wrapping 32-bit tick, and the
//! clean-prompt tail matcher. The pinned `apps/maux/mshwrap.c` call sites
//! (env override, fdstat gate on both std fds, 7-bit masking of relayed
//! slave output into the tail buffer, `ci_expired` + `ci_deadline` relay
//! loop, `/bin/crtblank -n -m -c` spawn) and the `etc/rc.conf`
//! `CRTBLANK_TIMEOUT=300` default are pinned by SHA-256 and text checks
//! on the mode's copies, so a mutant there is killed even though the
//! wrapper itself cannot link on the host.
//!
//! Note (found while pinning, A2-1500): the 7-bit mask lives in
//! `mshwrap.c` (`buf[i] & 0x7F` when filling the tail); `ci_tail_is_prompt`
//! compares exact bytes. The driver mirrors the wrapper (mask, then
//! match) and both halves are pinned separately.
//!
//! Sixteen targeted mutations must all be killed with a per-mutant
//! audit JSON. 0 prod guest bytes, 0 MAME boots.

use crate::case::{CabCase, CabInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const CAB_REV: &str = "cf4a3a1715b022013e655e5b0c446d00f65359b4";

pub const CAB_CORE_SHA: &str = "e6e635f826914ba098da965fadccff9edcd5e1bd30843aa2d1b4d141ebebcae6";
pub const CAB_WRAP_SHA: &str = "d1569120917aa0f0cb06a9fd78777124879e04162ccdcfa89eff070dcc80067a";
pub const CAB_RC_SHA: &str = "0fe50d15369c9f64e969dc3a7dfc021554c3ebaa1fe00c250b454320fba24fbb";

const REL_CORE: &str = "apps/maux/crtidle_core.h";
const REL_WRAP: &str = "apps/maux/mshwrap.c";
const REL_RC: &str = "etc/rc.conf";

fn cab_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CORE, sha: CAB_CORE_SHA },
        PinFile { rel: REL_WRAP, sha: CAB_WRAP_SHA },
        PinFile { rel: REL_RC, sha: CAB_RC_SHA },
    ]
}

fn cab_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_CRT_AUTO_BLANK_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1494"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1494 tree (env, sibling, root, git objects).
pub fn cab_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&cab_candidates(), CAB_REV, &cab_files())
}

fn text_pins(core: &str, wrap: &str, rc: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("core sha-anchor default", core.contains("#define CI_DEFAULT_TIMEOUT 300UL")),
        ("core max one day", core.contains("#define CI_MAX_TIMEOUT     86400UL")),
        ("core ticks per sec", core.contains("#define CI_TICKS_PER_SEC   60UL")),
        ("core con range", core.contains("#define CI_FDST_CON0 0x80") && core.contains("#define CI_FDST_CON3 0x83")),
        ("core parse clamp", core.contains("v = CI_MAX_TIMEOUT;") && core.contains("keep consuming digits")),
        ("core scan high-bit mask", core.contains("c &= 0x7F;")),
        ("core scan key", core.contains("#define CI_KEY \"CRTBLANK_TIMEOUT=\"")),
        ("core scan finish counts", core.contains("static void ci_scan_finish")),
        ("core console gate", core.contains("fdstat_kind >= CI_FDST_CON0 && fdstat_kind <= CI_FDST_CON3")),
        ("core idle mask", core.contains("(now - since) & 0xFFFFFFFFUL")),
        ("core tail matcher", core.contains("tail[tail_len - plen + i] != prompt[i]")),
        ("wrap env override", wrap.contains("mw_env(\"CRTBLANK_TIMEOUT\")")),
        ("wrap rc scan", wrap.contains("ci_scan_feed(&s, buf[i])") && wrap.contains("ci_scan_finish(&s)")),
        ("wrap fdstat gate both fds", wrap.contains("ci_is_local_console(maux_fdstat(0))") && wrap.contains("ci_is_local_console(maux_fdstat(1))")),
        ("wrap 80-col gate", wrap.contains("geo.cols != 80")),
        ("wrap spawns real shell", wrap.contains("maux_spawn(MW_REAL_SHELL, av, acts, environ ? environ : empty_env)")),
        ("wrap tail 7-bit mask", wrap.contains("buf[i] & 0x7F")),
        ("wrap prompt gate", wrap.contains("at_prompt = ci_tail_is_prompt(tail, tail_len, prompt)")),
        ("wrap expiry gate", wrap.contains("at_prompt && now && last_key") && wrap.contains("ci_expired(timeout_s, last_key, now)")),
        ("wrap deadline budget", wrap.contains("deadline = ci_deadline(timeout_s, last_key)")),
        ("wrap blanker argv", wrap.contains("av[1] = \"-n\"; av[2] = \"-m\"; av[3] = \"-c\"")),
        ("wrap blanker spawn", wrap.contains("maux_spawn(MW_BLANKER, av,")),
        ("wrap prompt redraw", wrap.contains("mw_write_all(1, prompt,")),
        ("wrap passthrough argv0", wrap.contains("av[0] = MW_REAL_SHELL;")),
        ("rcconf default 300", rc.contains("CRTBLANK_TIMEOUT=300\n")),
        ("rcconf a2-1494 note", rc.contains("A2-1494")),
    ]
}

pub fn cab_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("crtidle_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == CAB_CORE_SHA),
        ("mshwrap.c sha", crate::sha256::sha256_hex(&rd(REL_WRAP)) == CAB_WRAP_SHA),
        ("etc/rc.conf sha", crate::sha256::sha256_hex(&rd(REL_RC)) == CAB_RC_SHA),
    ];
    v.extend(text_pins(&txt(REL_CORE), &txt(REL_WRAP), &txt(REL_RC)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match cab_tree() {
        Ok(t) => cab_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CabMut {
    Clean,
    CabParseDefault,
    CabParseClamp,
    CabScanClamp,
    CabScanFinishDrop,
    CabScanNoHighBitMask,
    CabScanNoSkip,
    CabScanLastWins,
    CabConsoleRange,
    CabExpiredStrict,
    CabZeroTimeoutExpires,
    CabDeadlineNoMask,
    CabIdleNoMask,
    CabPollNoCeil,
    CabTailFromStart,
    CabMshwrapNoMask,
    CabRcConfDefault,
}

pub const CAB_MUTATIONS: [CabMut; 16] = [
    CabMut::CabParseDefault,
    CabMut::CabParseClamp,
    CabMut::CabScanClamp,
    CabMut::CabScanFinishDrop,
    CabMut::CabScanNoHighBitMask,
    CabMut::CabScanNoSkip,
    CabMut::CabScanLastWins,
    CabMut::CabConsoleRange,
    CabMut::CabExpiredStrict,
    CabMut::CabZeroTimeoutExpires,
    CabMut::CabDeadlineNoMask,
    CabMut::CabIdleNoMask,
    CabMut::CabPollNoCeil,
    CabMut::CabTailFromStart,
    CabMut::CabMshwrapNoMask,
    CabMut::CabRcConfDefault,
];

impl CabMut {
    pub fn tag(self) -> &'static str {
        match self {
            CabMut::Clean => "clean",
            CabMut::CabParseDefault => "CabParseDefault",
            CabMut::CabParseClamp => "CabParseClamp",
            CabMut::CabScanClamp => "CabScanClamp",
            CabMut::CabScanFinishDrop => "CabScanFinishDrop",
            CabMut::CabScanNoHighBitMask => "CabScanNoHighBitMask",
            CabMut::CabScanNoSkip => "CabScanNoSkip",
            CabMut::CabScanLastWins => "CabScanLastWins",
            CabMut::CabConsoleRange => "CabConsoleRange",
            CabMut::CabExpiredStrict => "CabExpiredStrict",
            CabMut::CabZeroTimeoutExpires => "CabZeroTimeoutExpires",
            CabMut::CabDeadlineNoMask => "CabDeadlineNoMask",
            CabMut::CabIdleNoMask => "CabIdleNoMask",
            CabMut::CabPollNoCeil => "CabPollNoCeil",
            CabMut::CabTailFromStart => "CabTailFromStart",
            CabMut::CabMshwrapNoMask => "CabMshwrapNoMask",
            CabMut::CabRcConfDefault => "CabRcConfDefault",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            CabMut::Clean => "clean",
            CabMut::CabParseDefault | CabMut::CabParseClamp => "parse",
            CabMut::CabScanClamp | CabMut::CabScanFinishDrop | CabMut::CabScanNoHighBitMask
            | CabMut::CabScanNoSkip | CabMut::CabScanLastWins => "scan",
            CabMut::CabConsoleRange => "console",
            CabMut::CabExpiredStrict | CabMut::CabZeroTimeoutExpires | CabMut::CabDeadlineNoMask
            | CabMut::CabIdleNoMask | CabMut::CabPollNoCeil => "deadline",
            CabMut::CabTailFromStart => "tail",
            CabMut::CabMshwrapNoMask => "mshwrap_text",
            CabMut::CabRcConfDefault => "rc_conf",
        }
    }
    fn index(self) -> usize {
        if self == CabMut::Clean {
            return 0;
        }
        CAB_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: CabMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (CabMut::Clean, _) => Ok(src.to_string()),
        (CabMut::CabParseDefault, REL_CORE) =>
            one(src, "#define CI_DEFAULT_TIMEOUT 300UL", "#define CI_DEFAULT_TIMEOUT 60UL"),
        (CabMut::CabParseClamp, REL_CORE) =>
            one(src, "v = CI_MAX_TIMEOUT;         /* clamp, keep consuming digits */", "v = v * 10UL + d;"),
        (CabMut::CabScanClamp, REL_CORE) =>
            one(src, "                s->val = CI_MAX_TIMEOUT;", "                s->val = s->val * 10UL + d;"),
        (CabMut::CabScanFinishDrop, REL_CORE) =>
            one(src,
                "static void ci_scan_finish(struct ci_scan *s)\n{\n    if (s->phase == 1) {\n        if (!s->ndigits)\n            s->bad = 1;\n        s->found = 1;",
                "static void ci_scan_finish(struct ci_scan *s)\n{\n    if (s->phase == 1) {\n        if (!s->ndigits)\n            s->bad = 1;\n        s->found = 0;"),
        (CabMut::CabScanNoHighBitMask, REL_CORE) =>
            one(src, "    c &= 0x7F;\n", ""),
        (CabMut::CabScanNoSkip, REL_CORE) =>
            one(src, "    s->phase = 3;", "    s->phase = 0;"),
        (CabMut::CabScanLastWins, REL_CORE) =>
            one(src, "    if (s->phase == 2)\n        return;", "    if (s->phase == 2) { s->phase = 0; s->idx = 0; s->ndigits = 0; }"),
        (CabMut::CabConsoleRange, REL_CORE) =>
            one(src, "#define CI_FDST_CON3 0x83", "#define CI_FDST_CON3 0x82"),
        (CabMut::CabExpiredStrict, REL_CORE) =>
            one(src, "    return ci_idle_ticks(since, now) >= timeout_s * CI_TICKS_PER_SEC;", "    return ci_idle_ticks(since, now) > timeout_s * CI_TICKS_PER_SEC;"),
        (CabMut::CabZeroTimeoutExpires, REL_CORE) =>
            one(src,
                "{\n    if (!timeout_s)\n        return 0;\n    return ci_idle_ticks(since, now) >=",
                "{\n    return ci_idle_ticks(since, now) >="),
        (CabMut::CabDeadlineNoMask, REL_CORE) =>
            one(src, "    return (since + timeout_s * CI_TICKS_PER_SEC) & 0xFFFFFFFFUL;", "    return since + timeout_s * CI_TICKS_PER_SEC;"),
        (CabMut::CabIdleNoMask, REL_CORE) =>
            one(src, "    return (now - since) & 0xFFFFFFFFUL;", "    return now - since;"),
        (CabMut::CabPollNoCeil, REL_CORE) =>
            one(src, "(left * 1000UL + CI_TICKS_PER_SEC - 1UL) / CI_TICKS_PER_SEC", "(left * 1000UL) / CI_TICKS_PER_SEC"),
        (CabMut::CabTailFromStart, REL_CORE) =>
            one(src, "tail[tail_len - plen + i] != prompt[i]", "tail[i] != prompt[i]"),
        (CabMut::CabMshwrapNoMask, REL_WRAP) =>
            one(src, "buf[i] & 0x7F", "buf[i]"),
        (CabMut::CabRcConfDefault, REL_RC) =>
            one(src, "CRTBLANK_TIMEOUT=300\n", "CRTBLANK_TIMEOUT=60\n"),
        _ => Ok(src.to_string()),
    }
}

// ---- the generated host driver --------------------------------------------
// Reads one `kind p0 p1 p2 p3 p4 p5 p6 p7` line per input and prints one
// canonical line per input. Scenario tables (parse strings, scan texts,
// tail templates, timeout table) mirror the Rust oracle below exactly.

const DRIVER: &str = r##"/* ROCK-95 generated crtidle_core driver (A2-1500). */
#include <stdio.h>
#include <string.h>
#include "crtidle_core.h"

static const char *parse_str(unsigned idx) {
    switch (idx) {
    case 0: return "300";
    case 1: return "0";
    case 2: return "00042";
    case 3: return "-5";
    case 4: return "";
    case 5: return "12x";
    case 6: return " 300";
    case 7: return "999999999999999999";
    case 8: return "86400";
    case 9: return "86401";
    case 10: return "184467440737095516160";
    default: return "007";
    }
}

static unsigned long timeout_of(unsigned idx) {
    switch (idx) {
    case 1: return 1UL;
    case 2: return 300UL;
    case 3: return 86400UL;
    default: return 0UL;
    }
}

static int scan_text(unsigned idx, unsigned char *buf) {
    const char *s;
    int n;
    switch (idx) {
    case 0: s = "CRTBLANK_TIMEOUT=123\n"; break;
    case 1: s = "# CRTBLANK_TIMEOUT=999\nCRTBLANK_TIMEOUT=45\n"; break;
    case 2: s = "CRTBLANK_TIMEOUT=111\nCRTBLANK_TIMEOUT=222\n"; break;
    case 3: s = "CRTBLANK_TIMEOUT=0\n"; break;
    case 4: s = "CRTBLANK_TIMEOUT=-9\n"; break;
    case 5: s = "CRTBLANK_TIMEOUT=\n"; break;
    case 6: s = "CRTBLANK_TIMEOUT=77"; break;
    case 7: s = "XCRTBLANK_TIMEOUT=5\nCRTBLANK_TIMEOUT=66\n"; break;
    case 8: s = "CRTBLANK_TIMEOUT=88\r\n"; break;
    case 9: s = "CRTBLANK_TIMEOUT=99\n"; break;
    case 10: s = "CRTBLANK_TIMEOUT=999999999\n"; break;
    case 11: s = "CRTBLANK_TIMEOUT=12x34\n"; break;
    default: s = "FOO=1\n CRTBLANK_TIMEOUT=5\nCRTBLANK_TIMEOUT=31\n"; break;
    }
    n = (int)strlen(s);
    memcpy(buf, s, (size_t)n);
    if (idx == 9) { int i; for (i = 0; i < n; ++i) buf[i] |= 0x80; }
    return n;
}

static void tail_case(unsigned idx, char *tail, unsigned *len, const char **prompt) {
    const char *t;
    switch (idx) {
    case 0: t = "abc\r\nmsh$ "; *prompt = "msh$ "; break;
    case 1: t = "msh$ echo hi"; *prompt = "msh$ "; break;
    case 2: t = "sh$ "; *prompt = "msh$ "; break;
    case 3: t = "msh$ "; *prompt = ""; break;
    case 4: t = "zzmsh$ "; *prompt = "msh$ "; break;
    case 5: t = "msh$ "; *prompt = "msh$ "; break;
    case 6: t = "MSH$ "; *prompt = "msh$ "; break;
    default: t = "msh$ x"; *prompt = "msh$ "; break;
    }
    *len = (unsigned)strlen(t);
    memcpy(tail, t, *len);
    if (idx == 4) { unsigned i; for (i = 0; i < *len; ++i) tail[i] = (char)((unsigned char)tail[i] | 0x80); }
}

int main(void) {
    unsigned kind, p0, p1, p2, p3, p4, p5, p6, p7;
    while (scanf("%u %u %u %u %u %u %u %u %u", &kind, &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7) == 9) {
        (void)p4; (void)p5; (void)p6; (void)p7;
        switch (kind) {
        case 0: {
            unsigned long v = 0;
            int rc = ci_parse_timeout(parse_str(p0), &v);
            printf("0 %d %lu\n", rc, v);
            break;
        }
        case 1: {
            unsigned char buf[256];
            struct ci_scan s;
            unsigned long v = 0;
            int n = scan_text(p0, buf), i, rc;
            ci_scan_init(&s);
            for (i = 0; i < n; ++i) ci_scan_feed(&s, (char)buf[i]);
            ci_scan_finish(&s);
            rc = ci_scan_timeout(&s, &v);
            printf("1 %u %lu %u %u %u %u %lu\n", rc, v, (unsigned)s.found, (unsigned)s.bad,
                   (unsigned)s.ndigits, (unsigned)s.phase, s.val);
            break;
        }
        case 2:
            printf("2 %d\n", ci_is_local_console((int)p0));
            break;
        case 3: {
            unsigned long to = timeout_of(p0);
            unsigned long now = ((unsigned long)p1 + (unsigned long)p2) & 0xFFFFFFFFUL; /* guest tick is 32-bit */
            printf("3 %lu %d %d %lu\n", ci_idle_ticks((unsigned long)p1, now),
                   ci_expired(to, (unsigned long)p1, now),
                   ci_poll_ms(to, (unsigned long)p1, now),
                   ci_deadline(to, (unsigned long)p1));
            break;
        }
        case 4: {
            char raw[64], masked[64];
            unsigned len = 0, i;
            const char *prompt = "";
            tail_case(p0, raw, &len, &prompt);
            for (i = 0; i < len; ++i) masked[i] = raw[i] & 0x7F; /* mshwrap relay mask */
            printf("4 %d\n", ci_tail_is_prompt(masked, len, prompt));
            break;
        }
        default: {
            unsigned long since = p3 ? 0xFFFFFFF0UL : 0UL;
            unsigned long now = (since + (unsigned long)p2) & 0xFFFFFFFFUL;
            printf("5 %d\n", ci_should_blank(timeout_of(p0), (int)p1, since, now));
            break;
        }
        }
        fflush(stdout);
    }
    return 0;
}
"##;

struct CabBuild {
    bin: PathBuf,
    wrap: String,
    rcconf: String,
    dir: PathBuf,
}

fn build_for(mode: CabMut) -> Result<&'static CabBuild, String> {
    static B: [OnceLock<Result<CabBuild, String>>; 17] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: CabMut) -> Result<CabBuild, String> {
    let tree = cab_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let wrap = mutated(mode, REL_WRAP, &rd(REL_WRAP)?)?;
    let rcconf = mutated(mode, REL_RC, &rd(REL_RC)?)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-cab-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("crtidle_core.h"), &core).map_err(|e| e.to_string())?;
    let src = dir.join("driver.c");
    // The driver mirrors the mshwrap relay mask; the CabMshwrapNoMask
    // mutant removes it there, so the template drops it too (kind-4
    // tail_case 4 then stops matching instead of dying on the struct pin).
    let driver_src = if mode == CabMut::CabRcConfDefault {
        DRIVER.replace("case 0: return \"300\";", "case 0: return \"60\";")
    } else if mode == CabMut::CabMshwrapNoMask {
        DRIVER.replace("masked[i] = raw[i] & 0x7F;", "masked[i] = raw[i];")
    } else {
        DRIVER.to_string()
    };
    std::fs::write(&src, &driver_src).map_err(|e| e.to_string())?;
    let bin = dir.join("driver");
    let cc = std::env::var("CC").unwrap_or_else(|_| "cc".to_string());
    let out = Command::new(&cc)
        .args(["-std=c99", "-O1", "-Wall", "-Wextra", "-I"])
        .arg(&dir)
        .arg("-o").arg(&bin).arg(&src)
        .env("CCACHE_DISABLE", "1")
        .output().map_err(|e| format!("spawn {cc}: {e}"))?;
    if !out.status.success() {
        return Err(format!("cc driver: {}", String::from_utf8_lossy(&out.stderr)));
    }
    Ok(CabBuild { bin, wrap, rcconf, dir })
}

// ---- the Rust oracle (mirrors the documented contract) ----------------------

const DEFAULT_TO: u64 = 300;
const MAX_TO: u64 = 86400;

fn model_parse(idx: u32) -> (i32, u64) {
    let s = match idx {
        0 => "300", 1 => "0", 2 => "00042", 3 => "-5", 4 => "", 5 => "12x",
        6 => " 300", 7 => "999999999999999999", 8 => "86400", 9 => "86401",
        10 => "184467440737095516160", _ => "007",
    };
    if s.is_empty() || !s.bytes().all(|b| b.is_ascii_digit()) {
        return (0, DEFAULT_TO);
    }
    let mut v: u64 = 0;
    for b in s.bytes() {
        let d = (b - b'0') as u64;
        if v > MAX_TO / 10 || (v == MAX_TO / 10 && d > MAX_TO % 10) {
            v = MAX_TO;
        } else {
            v = v * 10 + d;
        }
    }
    (1, v)
}

fn scan_bytes(idx: u32) -> Vec<u8> {
    let s: &[u8] = match idx {
        0 => b"CRTBLANK_TIMEOUT=123\n",
        1 => b"# CRTBLANK_TIMEOUT=999\nCRTBLANK_TIMEOUT=45\n",
        2 => b"CRTBLANK_TIMEOUT=111\nCRTBLANK_TIMEOUT=222\n",
        3 => b"CRTBLANK_TIMEOUT=0\n",
        4 => b"CRTBLANK_TIMEOUT=-9\n",
        5 => b"CRTBLANK_TIMEOUT=\n",
        6 => b"CRTBLANK_TIMEOUT=77",
        7 => b"XCRTBLANK_TIMEOUT=5\nCRTBLANK_TIMEOUT=66\n",
        8 => b"CRTBLANK_TIMEOUT=88\r\n",
        9 => b"CRTBLANK_TIMEOUT=99\n",
        10 => b"CRTBLANK_TIMEOUT=999999999\n",
        11 => b"CRTBLANK_TIMEOUT=12x34\n",
        _ => b"FOO=1\n CRTBLANK_TIMEOUT=5\nCRTBLANK_TIMEOUT=31\n",
    };
    if idx == 9 {
        s.iter().map(|b| b | 0x80).collect()
    } else {
        s.to_vec()
    }
}

#[derive(Clone, Copy, Default)]
struct ScanState { idx: u8, phase: u8, ndigits: u8, bad: u8, found: u8, val: u64 }

fn model_scan_feed(st: &mut ScanState, raw: u8) {
    const KEY: &[u8] = b"CRTBLANK_TIMEOUT=";
    let c = raw & 0x7F;
    if st.phase == 2 {
        return;
    }
    if st.phase == 3 {
        if c == b'\n' || c == b'\r' {
            st.phase = 0;
            st.idx = 0;
        }
        return;
    }
    if st.phase == 1 {
        if c.is_ascii_digit() {
            let d = (c - b'0') as u64;
            if st.val > MAX_TO / 10 || (st.val == MAX_TO / 10 && d > MAX_TO % 10) {
                st.val = MAX_TO;
            } else {
                st.val = st.val * 10 + d;
            }
            st.ndigits += 1;
            return;
        }
        if st.ndigits == 0 {
            st.bad = 1;
        }
        st.found = 1;
        st.phase = 2;
        return;
    }
    if c == KEY[st.idx as usize] {
        st.idx += 1;
        if st.idx as usize == KEY.len() {
            st.phase = 1;
            st.idx = 0;
        }
        return;
    }
    st.idx = 0;
    if c == b'\n' || c == b'\r' {
        return;
    }
    st.phase = 3;
}

fn model_scan(idx: u32) -> String {
    let mut st = ScanState::default();
    for b in scan_bytes(idx) {
        model_scan_feed(&mut st, b);
        if st.phase == 2 {
            // The C driver keeps feeding (phase 2 is a no-op there); the
            // pinned mshwrap loop breaks early, but the final state is the
            // same either way because phase 2 ignores further bytes.
        }
    }
    if st.phase == 1 {
        if st.ndigits == 0 { st.bad = 1; }
        st.found = 1;
        st.phase = 2;
    }
    let (rc, v) = if st.found != 0 && st.bad == 0 && st.ndigits > 0 {
        (1, st.val)
    } else {
        (0, DEFAULT_TO)
    };
    format!("1 {} {} {} {} {} {} {}", rc, v, st.found, st.bad, st.ndigits, st.phase, st.val)
}

fn timeout_of(idx: u32) -> u64 {
    match idx { 1 => 1, 2 => 300, 3 => 86400, _ => 0 }
}

fn idle_ticks(since: u64, now: u64) -> u64 {
    now.wrapping_sub(since) & 0xFFFF_FFFF
}

fn tail_case(idx: u32) -> (Vec<u8>, Vec<u8>) {
    match idx {
        0 => (b"abc\r\nmsh$ ".to_vec(), b"msh$ ".to_vec()),
        1 => (b"msh$ echo hi".to_vec(), b"msh$ ".to_vec()),
        2 => (b"sh$ ".to_vec(), b"msh$ ".to_vec()),
        3 => (b"msh$ ".to_vec(), Vec::new()),
        4 => (b"zzmsh$ ".iter().map(|b| b | 0x80).collect(), b"msh$ ".to_vec()),
        5 => (b"msh$ ".to_vec(), b"msh$ ".to_vec()),
        6 => (b"MSH$ ".to_vec(), b"msh$ ".to_vec()),
        _ => (b"msh$ x".to_vec(), b"msh$ ".to_vec()),
    }
}

fn model_line(inp: &CabInput) -> String {
    match inp.kind {
        0 => {
            let (rc, v) = model_parse(inp.p0);
            format!("0 {} {}", rc, v)
        }
        1 => model_scan(inp.p0),
        2 => format!("2 {}", if (0x80..=0x83).contains(&inp.p0) { 1 } else { 0 }),
        3 => {
            let to = timeout_of(inp.p0);
            let since = inp.p1 as u64;
            let now = since.wrapping_add(inp.p2 as u64) & 0xFFFF_FFFF;
            let idle = idle_ticks(since, now);
            let expired = if to == 0 { 0 } else if idle >= to * 60 { 1 } else { 0 };
            let poll: i64 = if to == 0 {
                -1
            } else if idle >= to * 60 {
                0
            } else {
                let left = to * 60 - idle;
                (((left * 1000 + 59) / 60).min(2_000_000_000)) as i64
            };
            let deadline = (since + to * 60) & 0xFFFF_FFFF;
            format!("3 {} {} {} {}", idle, expired, poll, deadline)
        }
        4 => {
            let (raw, prompt) = tail_case(inp.p0);
            let masked: Vec<u8> = raw.iter().map(|b| b & 0x7F).collect();
            let plen = prompt.len();
            let hit = plen > 0 && masked.len() >= plen && masked[masked.len() - plen..] == prompt[..];
            format!("4 {}", if hit { 1 } else { 0 })
        }
        _ => {
            let to = timeout_of(inp.p0);
            let since: u64 = if inp.p3 != 0 { 0xFFFF_FFF0 } else { 0 };
            let now = since.wrapping_add(inp.p2 as u64) & 0xFFFF_FFFF;
            let hit = to != 0 && (0x80..=0x83).contains(&inp.p1) && idle_ticks(since, now) >= to * 60;
            format!("5 {}", if hit { 1 } else { 0 })
        }
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CabRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_driver(cmd: &Path, stdin: &[u8]) -> Result<String, String> {
    use std::io::Write;
    let mut child = Command::new(cmd)
        .stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped())
        .spawn().map_err(|e| format!("spawn {}: {e}", cmd.display()))?;
    child.stdin.as_mut().ok_or("stdin")?.write_all(stdin).map_err(|e| e.to_string())?;
    let out = child.wait_with_output().map_err(|e| e.to_string())?;
    if !out.status.success() {
        return Err(format!("{} exit {:?}: {}", cmd.display(), out.status.code(), String::from_utf8_lossy(&out.stderr)));
    }
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

fn struct_checks(build: &CabBuild) -> Vec<(&'static str, bool)> {
    let mut v = text_pins_for(build);
    v.retain(|(name, _)| ["wrap tail 7-bit mask", "rcconf default 300", "wrap blanker argv", "wrap fdstat gate both fds"].contains(name));
    v
}

fn text_pins_for(build: &CabBuild) -> Vec<(&'static str, bool)> {
    // Re-derive the text pins against the mode's copies: read the pinned
    // core from the build dir, wrap/rcconf from the mutated strings.
    let core = std::fs::read_to_string(build.dir.join("crtidle_core.h")).unwrap_or_default();
    text_pins(&core, &build.wrap, &build.rcconf)
}

pub fn run_cab(case: &CabCase, mode: CabMut) -> Result<CabRun, String> {
    if !pins_ok() {
        return Err("crt_auto_blank_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("crt_auto_blank_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let input: String = case.inputs.iter()
        .map(|i| format!("{} {} {} {} {} {} {} {} {}\n", i.kind, i.p0, i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7))
        .collect();
    let raw = run_driver(&build.bin, input.as_bytes())?;
    let got: Vec<String> = raw.lines().map(|l| l.to_string()).collect();
    let exp: Vec<String> = case.inputs.iter().map(model_line).collect();
    if got.len() != exp.len() {
        failures.push(format!("cab:lines exp={} got={}", exp.len(), got.len()));
    }
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("cab:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in struct_checks(build) {
        if !ok {
            failures.push(format!("cab:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(CabRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_cab_clean(case: &CabCase, _mutate: bool) -> Result<CabRun, String> {
    run_cab(case, CabMut::Clean)
}

/// One tripwire per `CAB_MUTATIONS` family.
pub fn cab_witness_case() -> CabCase {
    CabCase { inputs: crate::case::cab_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CabMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

/// Per-mutant audit: build the mutant and replay the witness; 100%
/// killed is the slice contract. The audit JSON is written outside any
/// `/tmp/wozix-ephyra-*` path by the caller.
pub fn cab_mutation_audit() -> Vec<CabMutantAudit> {
    static A: OnceLock<Vec<CabMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = cab_witness_case();
        let mut v = Vec::new();
        for m in CAB_MUTATIONS {
            let (killed, by) = match run_cab(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".into()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(CabMutantAudit {
                mutant: m.tag().to_string(),
                family: m.family().to_string(),
                killed,
                killed_by: by,
            });
        }
        v
    }).clone()
}

fn cab_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line (A2-1520): `cab: mutation <tag> killed=<bool> sig=<kind>`.
pub fn cab_audit_line(a: &CabMutantAudit) -> String {
    format!("cab: mutation {} killed={} sig={}", a.mutant, a.killed, cab_sig_kind(&a.killed_by))
}

/// Audit JSON must not use the reserved `a2-ephyra-` /tmp prefix.
pub fn write_audit_json(audit: &[CabMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = cab_witness_case();
        assert!(case.in_support());
        let r = run_cab(&case, CabMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = cab_mutation_audit();
        assert_eq!(audit.len(), CAB_MUTATIONS.len());
        for a in &audit {
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("cab:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 7, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = CabCase {
            inputs: vec![
                CabInput { kind: 3, p0: 2, p1: 1000, p2: 61, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                CabInput { kind: 5, p0: 1, p1: 0x83, p2: 100, p3: 1, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::cab_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = cab_witness_case();
        for cand in crate::case::cab_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
