//! ROCK Slice 63 `a2boot_c010_release` (A2-1347): pin the
//! A2-1335 (`0439ad9c`) + A2-1341 (`e798afdc`) `a2boot`
//! `$C010` stale-key pre-clear, stage-2 BSS ceiling, and
//! `/etc/wozix-release` + `uname` build-stamp contracts
//! HOST-side by source analysis + simulation.
//!
//! Pinned artifacts (SHA-256, `$A2_A2BOOT_C010_TREE`, sibling
//! `a2-1341` default): `os/maux/a2boot/main.c`,
//! `os/maux/a2boot/a2boot.h`, `os/maux/a2boot/stage2.ld`,
//! `os/maux/a2boot/test/sim.c`, `scripts/test-a2boot.sh`,
//! `scripts/build-direct-workstation-image.sh`, and
//! `third_party/patches/maux/0031-A2-1335-uname-release-stamp.patch`
//! (the brief's `workloads/patches/maux/...` path does not
//! exist in a2-1341; the patch lives under `third_party/`).
//!
//! Contracts: `main.c` clears the `$C010` strobe after
//! `show_menu()` and before `countdown()`, so a pre-latched
//! A2Pico2 menu key cannot trap an unattended boot while a
//! fresh press still enters `menu()`; `sim.c --stale` models
//! the latch and `test-a2boot.sh` asserts both paths; the
//! 64 B `cmdline` BSS alias into `BI_CMDLINE` keeps stage-2
//! `__bss_end <= $2F00`; the image builder stamps
//! `<40-hex-sha> <UTC>` into `/etc/wozix-release`; patch
//! 0031's `uname` reader bounds the read at 127 B, validates
//! the exact 61-byte shape and UTC ranges, renders
//! `1.0+g<sha8>+<HHMM>`, and falls back to `1.0` otherwise.
//! Mutations patch only temp copies.

use crate::case::{AcrCase, AcrInput, ACR_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::Path;
use std::sync::OnceLock;

const MAIN_C_SHA: &str = "480fcc00e15c1b09e68b51ef1685fead44a6000dd86c38e16bcac075d9ab4fac";
const SIM_C_SHA: &str = "f34af4f7b446bd5e9e0e62eba1f4a750ea6dff834063303641a38a9a24f5b940";
const TEST_A2BOOT_SH_SHA: &str = "44cb5d8b669b7b504c5b86ba51276fd8fc12a417290f94fef70a41a4cd6663fa";
const BUILDER_SH_SHA: &str = "e6045be87d6944c4f62c899336183df7f205a6b1a05a1e1f14c5eab10f70ccbc";
const PATCH0031_SHA: &str = "bd3f026b9edda95d87302581aa835d53c77c9a73461802ddc76d79cbe083f4e5";
const STAGE2_LD_SHA: &str = "91ce9fa2aa4919dc788bf30fbb25e5385db1fe3192baba058f6a7547db2ac606";
const A2BOOT_H_SHA: &str = "d33c8e8680c8b32aa1c67c458fcb2c6ee21dd9dfef1a18ff86c2e89c5fe6264b";

const REL_MAIN: &str = "os/maux/a2boot/main.c";
const REL_SIM: &str = "os/maux/a2boot/test/sim.c";
const REL_TEST: &str = "scripts/test-a2boot.sh";
const REL_BUILDER: &str = "scripts/build-direct-workstation-image.sh";
const REL_PATCH: &str = "third_party/patches/maux/0031-A2-1335-uname-release-stamp.patch";
const REL_LD: &str = "os/maux/a2boot/stage2.ld";
const REL_HDR: &str = "os/maux/a2boot/a2boot.h";

/// Resolve the pinned a2-1341 tree (`$A2_A2BOOT_C010_TREE`,
/// sibling `a2-1341`, then root) by the `main.c` pin.
pub fn acr_tree() -> Result<std::path::PathBuf, String> {
    crate::pin_tree::resolve_per_file(Some("A2_A2BOOT_C010_TREE"), &["a2-1341"], &[crate::pin_tree::PinFile { rel: "os/maux/a2boot/main.c", sha: MAIN_C_SHA }, crate::pin_tree::PinFile { rel: "os/maux/a2boot/test/sim.c", sha: SIM_C_SHA }, crate::pin_tree::PinFile { rel: "scripts/test-a2boot.sh", sha: TEST_A2BOOT_SH_SHA }, crate::pin_tree::PinFile { rel: "scripts/build-direct-workstation-image.sh", sha: BUILDER_SH_SHA }, crate::pin_tree::PinFile { rel: "third_party/patches/maux/0031-A2-1335-uname-release-stamp.patch", sha: PATCH0031_SHA }, crate::pin_tree::PinFile { rel: "os/maux/a2boot/stage2.ld", sha: STAGE2_LD_SHA }, crate::pin_tree::PinFile { rel: "os/maux/a2boot/a2boot.h", sha: A2BOOT_H_SHA }])
}

/// Fail-closed source pins against the pinned a2-1341 bytes.
pub fn acr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (mc, sc, ts, bs, pt, ld, hd) = (
        rd(REL_MAIN), rd(REL_SIM), rd(REL_TEST), rd(REL_BUILDER), rd(REL_PATCH), rd(REL_LD), rd(REL_HDR),
    );
    let m = String::from_utf8_lossy(&mc).into_owned();
    let s = String::from_utf8_lossy(&sc).into_owned();
    let t = String::from_utf8_lossy(&ts).into_owned();
    let b = String::from_utf8_lossy(&bs).into_owned();
    let p = String::from_utf8_lossy(&pt).into_owned();
    let l = String::from_utf8_lossy(&ld).into_owned();
    let h = String::from_utf8_lossy(&hd).into_owned();
    vec![
        ("main_c_sha", crate::sha256::sha256_hex(&mc) == MAIN_C_SHA),
        ("sim_c_sha", crate::sha256::sha256_hex(&sc) == SIM_C_SHA),
        ("test_a2boot_sh_sha", crate::sha256::sha256_hex(&ts) == TEST_A2BOOT_SH_SHA),
        ("builder_sh_sha", crate::sha256::sha256_hex(&bs) == BUILDER_SH_SHA),
        ("patch0031_sha", crate::sha256::sha256_hex(&pt) == PATCH0031_SHA),
        ("stage2_ld_sha", crate::sha256::sha256_hex(&ld) == STAGE2_LD_SHA),
        ("a2boot_h_sha", crate::sha256::sha256_hex(&hd) == A2BOOT_H_SHA),
        ("main_kbdstrb_c010", m.contains("#define KBDSTRB     IO(0xC010)")),
        ("main_preclear", m.contains("    KBDSTRB = 0;\n    which = countdown();")),
        ("main_cmdline_alias", m.contains("#define cmdline ((char *)(BI + BI_CMDLINE))")),
        ("hdr_cmdmax64", h.contains("#define BI_CMDMAX     64")),
        ("ld_bss_ceiling", l.contains("ASSERT(__bss_end <= 0x2F00")),
        ("sim_stale_arg", s.contains("\"--stale\"") && s.contains("stale_key | 0x80")),
        ("sim_c010_clears", s.contains("if (a == 0xC010)") && s.contains("latch &= 0x7F;")),
        ("test_stale_assert", t.contains("--stale 'memtest' x") && t.contains("a stale key trapped the boot")),
        ("test_fresh_assert", t.contains("--on 'booting 1 in 3 s' x") && t.contains("a fresh key did not open the menu")),
        ("builder_stamp_write", b.contains(">\"$W/etc/wozix-release\"")),
        ("builder_sha_regex", b.contains("'^[0-9a-f]{40}$'")),
        ("builder_utc_regex", b.contains("'^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$'")),
        ("patch_bound127", p.contains("lda   #127")),
        ("patch_shape61", p.contains("cmp   #61")),
        ("patch_uraw128", p.contains("URAW        ds    128")),
        ("patch_fallback_verstr", p.contains("lda   #<VERSTR")),
        ("patch_render_prefix", p.contains("asc   \"1.0+g\"")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| acr_tree().map(|t| acr_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation (temp copies of the pinned sources).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AcrMut {
    Clean,
    PreclearMissing,
    PreclearAfterCountdown,
    StaleFixtureDrop,
    SimC010NoStrobeClear,
    TestAssertInvert,
    BssAliasRemove,
    BuilderWriteWrongPath,
    BuilderShaRegex39,
    PatchBound255,
    PatchShape60,
    PatchBuildverDrop,
    PatchMonthRange99,
}

pub const ACR_MUTATIONS: [AcrMut; 12] = [
    AcrMut::PreclearMissing,
    AcrMut::PreclearAfterCountdown,
    AcrMut::StaleFixtureDrop,
    AcrMut::SimC010NoStrobeClear,
    AcrMut::TestAssertInvert,
    AcrMut::BssAliasRemove,
    AcrMut::BuilderWriteWrongPath,
    AcrMut::BuilderShaRegex39,
    AcrMut::PatchBound255,
    AcrMut::PatchShape60,
    AcrMut::PatchBuildverDrop,
    AcrMut::PatchMonthRange99,
];

impl AcrMut {
    fn tag(self) -> &'static str {
        match self {
            AcrMut::Clean => "clean",
            AcrMut::PreclearMissing => "preclear-missing",
            AcrMut::PreclearAfterCountdown => "preclear-after-countdown",
            AcrMut::StaleFixtureDrop => "stale-fixture-drop",
            AcrMut::SimC010NoStrobeClear => "sim-c010-no-strobe-clear",
            AcrMut::TestAssertInvert => "test-assert-invert",
            AcrMut::BssAliasRemove => "bss-alias-remove",
            AcrMut::BuilderWriteWrongPath => "builder-write-wrong-path",
            AcrMut::BuilderShaRegex39 => "builder-sha-regex39",
            AcrMut::PatchBound255 => "patch-bound255",
            AcrMut::PatchShape60 => "patch-shape60",
            AcrMut::PatchBuildverDrop => "patch-buildver-drop",
            AcrMut::PatchMonthRange99 => "patch-month-range99",
        }
    }
    fn index(self) -> usize {
        match self {
            AcrMut::Clean => 0,
            AcrMut::PreclearMissing => 1,
            AcrMut::PreclearAfterCountdown => 2,
            AcrMut::StaleFixtureDrop => 3,
            AcrMut::SimC010NoStrobeClear => 4,
            AcrMut::TestAssertInvert => 5,
            AcrMut::BssAliasRemove => 6,
            AcrMut::BuilderWriteWrongPath => 7,
            AcrMut::BuilderShaRegex39 => 8,
            AcrMut::PatchBound255 => 9,
            AcrMut::PatchShape60 => 10,
            AcrMut::PatchBuildverDrop => 11,
            AcrMut::PatchMonthRange99 => 12,
        }
    }
}

fn patch_n(text: &str, needle: &str, repl: &str, want: usize, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != want {
        return Err(format!("{what} mutation site count {hits} != {want}"));
    }
    Ok(text.replace(needle, repl))
}

struct Sources {
    main_c: String,
    sim_c: String,
    test_sh: String,
    builder: String,
    patch: String,
    ld: String,
    hdr: String,
}

fn sources(mode: AcrMut) -> Result<Sources, String> {
    let tree = acr_tree()?;
    let rd = |rel: &str| -> Result<String, String> {
        Ok(String::from_utf8_lossy(&std::fs::read(tree.join(rel)).map_err(|e| e.to_string())?).into_owned())
    };
    let (mut main_c, mut sim_c, mut test_sh, mut builder, mut patch, ld, hdr) = (
        rd(REL_MAIN)?, rd(REL_SIM)?, rd(REL_TEST)?, rd(REL_BUILDER)?, rd(REL_PATCH)?, rd(REL_LD)?, rd(REL_HDR)?,
    );
    match mode {
        AcrMut::PreclearMissing => main_c = patch_n(&main_c,
            "    KBDSTRB = 0;\n    which = countdown();",
            "    /* A2-1347 mutation: pre-clear removed */\n    which = countdown();", 1, "PreclearMissing")?,
        AcrMut::PreclearAfterCountdown => main_c = patch_n(&main_c,
            "    KBDSTRB = 0;\n    which = countdown();",
            "    which = countdown();\n    KBDSTRB = 0; /* A2-1347 mutation */", 1, "PreclearAfterCountdown")?,
        AcrMut::StaleFixtureDrop => sim_c = patch_n(&sim_c,
            "latch = (uint8_t)(stale_key | 0x80);",
            "latch = 0; /* A2-1347 mutation */", 1, "StaleFixtureDrop")?,
        AcrMut::SimC010NoStrobeClear => sim_c = patch_n(&sim_c,
            "latch &= 0x7F;\n        strobe_clear = 1;",
            "latch &= 0x7F;\n        strobe_clear = 0; /* A2-1347 mutation */", 1, "SimC010NoStrobeClear")?,
        AcrMut::TestAssertInvert => test_sh = patch_n(&test_sh,
            "! grep -q 'o options' \"$W/stale.log\"",
            "grep -q 'o options' \"$W/stale.log\" /* A2-1347 mutation */", 1, "TestAssertInvert")?,
        AcrMut::BssAliasRemove => main_c = patch_n(&main_c,
            "#define cmdline ((char *)(BI + BI_CMDLINE))",
            "static char cmdline[64]; /* A2-1347 mutation */", 1, "BssAliasRemove")?,
        AcrMut::BuilderWriteWrongPath => builder = patch_n(&builder,
            ">\"$W/etc/wozix-release\"",
            ">\"$W/etc/wozix-release.mut\" /* A2-1347 mutation */", 1, "BuilderWriteWrongPath")?,
        AcrMut::BuilderShaRegex39 => builder = patch_n(&builder,
            "'^[0-9a-f]{40}$'", "'^[0-9a-f]{39}$'", 1, "BuilderShaRegex39")?,
        AcrMut::PatchBound255 => patch = patch_n(&patch,
            "lda   #127", "lda   #255 /* A2-1347 mutation */", 1, "PatchBound255")?,
        AcrMut::PatchShape60 => patch = patch_n(&patch,
            "cmp   #61", "cmp   #60 /* A2-1347 mutation */", 1, "PatchShape60")?,
        AcrMut::PatchBuildverDrop => patch = patch_n(&patch,
            "jsr   BUILDVER", "nop             ; A2-1347 mutation", 1, "PatchBuildverDrop")?,
        AcrMut::PatchMonthRange99 => patch = patch_n(&patch,
            "dfb   6,1,12, 9,1,31,", "dfb   6,1,99, 9,1,31,", 1, "PatchMonthRange99")?,
        AcrMut::Clean => {}
    }
    Ok(Sources { main_c, sim_c, test_sh, builder, patch, ld, hdr })
}

// ---- analyzers + uname simulation (independent spec model) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn flags_out(flags: &[bool]) -> String {
    let mut b = Vec::new();
    for f in flags {
        b.push(u8::from(*f));
    }
    format!("R {} {}", flags.iter().filter(|x| **x).count(), fnv(&b))
}

fn main_flags(m: &str) -> [bool; 4] {
    let lines: Vec<&str> = m.lines().collect();
    let cd = lines.iter().position(|l| l.trim() == "which = countdown();");
    let (clear_before_cd, clear_after_show) = match cd {
        Some(cd) => {
            let pre = lines[..cd].iter().rposition(|l| l.trim() == "KBDSTRB = 0;");
            let sm = lines[..cd].iter().rposition(|l| l.trim() == "show_menu();");
            (pre.is_some(), matches!((pre, sm), (Some(p), Some(s)) if p > s))
        }
        None => (false, false),
    };
    let menu_after = match cd {
        Some(cd) => lines[cd..].iter().any(|l| l.trim() == "menu();"),
        None => false,
    };
    [
        m.contains("#define KBDSTRB     IO(0xC010)"),
        clear_before_cd,
        clear_after_show,
        menu_after,
    ]
}

fn sim_flags(s: &str) -> [bool; 4] {
    let c010_block = s.contains("if (a == 0xC010)")
        && s.contains("latch &= 0x7F;\n        strobe_clear = 1;");
    [
        s.contains("\"--stale\"") && s.contains("stale_text = argv[++i];"),
        s.contains("latch = (uint8_t)(stale_key | 0x80);") && s.contains("strobe_clear = 0;"),
        c010_block,
        s.contains("a $C010 write clears it"),
    ]
}

fn test_flags(t: &str) -> [bool; 4] {
    [
        t.contains("--stale 'memtest' x --until 'MAUX STUB RUNNING'"),
        t.contains("grep -q 'MAUX STUB RUNNING' \"$W/stale.log\" &&")
            && t.contains("! grep -q 'o options' \"$W/stale.log\""),
        t.contains("--on 'booting 1 in 3 s' x --until 'o options'"),
        t.contains("grep -q 'o options' \"$W/fresh.log\" &&")
            && t.contains("! grep -q 'MAUX STUB RUNNING' \"$W/fresh.log\""),
    ]
}

fn bss_flags(m: &str, h: &str, l: &str) -> [bool; 4] {
    let alias_ok = m.contains("#define cmdline ((char *)(BI + BI_CMDLINE))");
    let size_ok = h.contains("#define BI_CMDMAX     64") && h.contains("#define BI_CMDLINE    36");
    let ceiling_ok = l.contains("ASSERT(__bss_end <= 0x2F00");
    let no_static_cmdline = !m.contains("static char cmdline");
    [alias_ok, size_ok, ceiling_ok, no_static_cmdline]
}

fn builder_flags(b: &str) -> [bool; 5] {
    [
        b.contains("printf '%s %s\\n' \"$STAMP_SHA\" \"$STAMP_UTC\" >\"$W/etc/wozix-release\""),
        b.contains("grep -Eq '^[0-9a-f]{40}$'"),
        b.contains("grep -Eq '^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$'"),
        b.contains("SOURCE_DATE_EPOCH") && b.contains("date -u -d \"@$SOURCE_DATE_EPOCH\" +%Y-%m-%dT%H:%M:%SZ"),
        b.contains("git rev-parse --verify HEAD"),
    ]
}

fn parse_ints_after(line: &str, marker: &str) -> Option<Vec<i64>> {
    let rest = line.split(marker).nth(1)?;
    let mut out = Vec::new();
    for tok in rest.split(|c: char| c == ',' || c.is_whitespace()).filter(|t| !t.is_empty()) {
        let t = tok.trim();
        if let Some(hex) = t.strip_prefix('$') {
            out.push(i64::from_str_radix(hex, 16).ok()?);
        } else if let Ok(v) = t.parse::<i64>() {
            out.push(v);
        } else {
            break;
        }
    }
    Some(out)
}

#[derive(Clone, Debug)]
struct PatchParams {
    bound: usize,
    shape_len: usize,
    space_off: usize,
    sha_render: usize,
    hhmm_offs: [usize; 4],
    ranges: Vec<(usize, i64, i64)>, // (uraw digit-pair base offset-40, lo, hi)
    fmt: Vec<i64>,                  // 20 entries, 0 = digit, else literal byte
    buildver_called: bool,
    fallback_init: bool,
}

fn int_after_lda_near(lines: &[&str], anchor: &str, back: usize) -> Option<usize> {
    let at = lines.iter().position(|l| l.contains(anchor))?;
    for i in (at.saturating_sub(back)..=at).rev() {
        let l = lines[i];
        if let Some(pos) = l.find("#") {
            let tok: String = l[pos + 1..].chars().take_while(|c| c.is_ascii_digit()).collect();
            if !tok.is_empty() {
                return tok.parse().ok();
            }
        }
    }
    None
}

fn extract_patch_params(p: &str) -> PatchParams {
    let lines: Vec<&str> = p.lines().collect();
    let bound = int_after_lda_near(&lines, "sta   RPARM_REQ", 2).unwrap_or(0);
    let shape_at = lines.iter().position(|l| l.contains(":shape"));
    let shape_len = shape_at
        .and_then(|at| lines[at..].iter().find_map(|l| {
            l.split("cmp").nth(1).and_then(|r| r.trim().trim_start_matches('#').split_whitespace().next()).and_then(|t| t.parse().ok())
        }))
        .unwrap_or(0);
    let space_off = shape_at
        .and_then(|at| lines[at..].iter().find_map(|l| {
            l.split("URAW+").nth(1).and_then(|r| r.trim().split(|c: char| !c.is_ascii_digit()).next()).and_then(|t| t.parse().ok())
        }))
        .unwrap_or(usize::MAX);
    let sha_render = lines.iter().find(|l| l.contains("cpx   #8")).map(|_| 8).unwrap_or(0);
    let mut hhmm = [usize::MAX; 4];
    let mut n = 0;
    let mut last_uraw: Option<usize> = None;
    let brender_at = lines.iter().position(|l| l.contains(":cpsha")).unwrap_or(0);
    for l in &lines[brender_at..] {
        if l.contains("lda   URAW+") {
            if let Some(rest) = l.split("URAW+").nth(1) {
                let tok: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
                last_uraw = tok.parse().ok();
            }
        } else if l.contains("sta   VERBUF+") && n < 4 {
            if let Some(v) = last_uraw {
                hhmm[n] = v;
                n += 1;
            }
        }
    }
    let ranges = lines
        .iter()
        .find(|l| l.contains("UTRANGE") && l.contains("dfb"))
        .and_then(|l| l.split("dfb").nth(1))
        .map(|rest| {
            let nums: Vec<i64> = rest
                .split(',')
                .filter_map(|t| t.trim().parse().ok())
                .collect();
            nums.chunks(3).filter(|c| c.len() == 3).map(|c| (c[0] as usize, c[1], c[2])).collect()
        })
        .unwrap_or_default();
    let fmt = lines
        .iter()
        .find(|l| l.contains("UTCFMT") && l.contains("dfb"))
        .and_then(|l| parse_ints_after(l, "dfb"))
        .unwrap_or_default();
    PatchParams {
        bound,
        shape_len,
        space_off,
        sha_render,
        hhmm_offs: hhmm,
        ranges,
        fmt,
        buildver_called: p.contains("jsr   BUILDVER"),
        fallback_init: p.contains("lda   #<VERSTR") && p.contains("sta   VERPTR"),
    }
}

fn patch_flags(p: &str, pp: &PatchParams) -> [bool; 6] {
    [
        pp.bound == 127 && p.contains("URAW        ds    128"),
        pp.shape_len == 61 && pp.space_off == 40,
        pp.sha_render == 8 && pp.hhmm_offs == [52, 53, 55, 56],
        pp.ranges.len() == 5 && pp.fmt.len() == 20,
        pp.buildver_called && pp.fallback_init,
        p.contains("BVFAIL      rts") && p.contains("asc   \"/etc/wozix-release\""),
    ]
}

/// Mirror of patch 0031's BUILDVER render under extracted params.
/// `None` = file absent/unreadable (fallback path before read).
fn simulate_uname(pp: &PatchParams, content: Option<&[u8]>) -> String {
    let Some(raw) = content else { return "1.0".into() };
    if !pp.buildver_called || !pp.fallback_init {
        return "1.0".into();
    }
    let mut buf: Vec<u8> = raw.iter().take(pp.bound).copied().collect();
    while matches!(buf.last(), Some(b'\n' | b'\r' | 0x8A | 0x8D)) {
        buf.pop();
    }
    if buf.len() != pp.shape_len || buf.is_empty() {
        return "1.0".into();
    }
    if pp.space_off >= buf.len() || buf[pp.space_off] != b' ' {
        return "1.0".into();
    }
    if !buf[..pp.space_off].iter().all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(c)) {
        return "1.0".into();
    }
    // UTC validation: fmt at space_off+1, ranges via UTRANGE digit pairs
    if pp.fmt.len() != 20 || pp.ranges.is_empty() {
        return "1.0".into();
    }
    let utc_start = pp.space_off + 1;
    for (i, f) in pp.fmt.iter().enumerate() {
        let c = buf[utc_start + i];
        if *f == 0 {
            if !c.is_ascii_digit() {
                return "1.0".into();
            }
        } else if c != *f as u8 {
            return "1.0".into();
        }
    }
    for &(x, lo, hi) in &pp.ranges {
        let d = (buf[pp.space_off + x] - b'0') as i64 * 10 + (buf[pp.space_off + x + 1] - b'0') as i64;
        if d < lo || d > hi {
            return "1.0".into();
        }
    }
    if pp.sha_render > pp.space_off || pp.hhmm_offs.iter().any(|o| *o >= buf.len()) {
        return "1.0".into();
    }
    let sha8 = String::from_utf8_lossy(&buf[..pp.sha_render]).into_owned();
    let hhmm: String = pp.hhmm_offs.iter().map(|o| buf[*o] as char).collect();
    format!("1.0+g{sha8}+{hhmm}")
}

const SPEC_RANGES: [(usize, i64, i64); 5] = [(6, 1, 12), (9, 1, 31), (12, 0, 23), (15, 0, 59), (18, 0, 59)];

fn spec_params() -> PatchParams {
    PatchParams {
        bound: 127,
        shape_len: 61,
        space_off: 40,
        sha_render: 8,
        hhmm_offs: [52, 53, 55, 56],
        ranges: SPEC_RANGES.to_vec(),
        fmt: vec![0, 0, 0, 0, 0x2D, 0, 0, 0x2D, 0, 0, 0x54, 0, 0, 0x3A, 0, 0, 0x3A, 0, 0, 0x5A],
        buildver_called: true,
        fallback_init: true,
    }
}

fn sim_variant(idx: usize) -> Option<Vec<u8>> {
    let good = b"0123456789abcdef0123456789abcdef01234567 2026-12-16T23:07:50Z";
    match idx % 8 {
        0 => Some(good.to_vec()),
        1 => Some(Vec::new()),
        2 => None,
        3 => {
            let mut v = good.to_vec();
            v[0] = b'G';
            Some(v)
        }
        4 => {
            let mut v = good.to_vec();
            v[46] = b'1';
            v[47] = b'3';
            Some(v)
        }
        5 => {
            let mut v = good.to_vec();
            v[52] = b'2';
            v[53] = b'4';
            Some(v)
        }
        6 => {
            let mut v = good.to_vec();
            v.extend_from_slice(b"extra-bytes-make-it-longer");
            Some(v)
        }
        _ => {
            let mut v = good.to_vec();
            v.extend_from_slice(b"\r\n");
            Some(v)
        }
    }
}

fn signature_for(inp: &AcrInput, expected: &str, actual: &str) -> &'static str {
    let et: Vec<&str> = expected.split_whitespace().collect();
    let at: Vec<&str> = actual.split_whitespace().collect();
    match inp.kind {
        0 => {
            if et.get(2) != at.get(2) {
                "acr:preclear-order"
            } else {
                "acr:preclear-missing"
            }
        }
        1 => "acr:sim-stale",
        2 => "acr:test-assert",
        3 => "acr:bss-alias",
        4 => {
            if et.get(1) != at.get(1) {
                "acr:builder-write"
            } else {
                "acr:builder-sha"
            }
        }
        5 => {
            if et.get(1) != at.get(1) {
                "acr:patch-bound"
            } else {
                "acr:patch-fallback"
            }
        }
        _ => match inp.a {
            3 => "acr:patch-shape",
            4 | 5 => "acr:patch-range",
            6 => "acr:patch-truncation",
            _ => "acr:uname-render",
        },
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct AcrRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &AcrCase, mode: AcrMut) -> Result<AcrRun, String> {
    if !pins_ok() {
        return Ok(AcrRun { passed: false, failure_signature: Some("acr:pin".into()), transcript_sha: String::new() });
    }
    let src = sources(mode)?;
    let pp = extract_patch_params(&src.patch);
    let sp = spec_params();
    let mut expected: Vec<String> = Vec::new();
    let mut actual: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                expected.push(flags_out(&[true; 4]));
                actual.push(flags_out(&main_flags(&src.main_c)));
            }
            1 => {
                expected.push(flags_out(&[true; 4]));
                actual.push(flags_out(&sim_flags(&src.sim_c)));
            }
            2 => {
                expected.push(flags_out(&[true; 4]));
                actual.push(flags_out(&test_flags(&src.test_sh)));
            }
            3 => {
                expected.push(flags_out(&[true; 4]));
                actual.push(flags_out(&bss_flags(&src.main_c, &src.hdr, &src.ld)));
            }
            4 => {
                expected.push(flags_out(&[true; 5]));
                actual.push(flags_out(&builder_flags(&src.builder)));
            }
            5 => {
                expected.push(flags_out(&[true; 6]));
                actual.push(flags_out(&patch_flags(&src.patch, &pp)));
            }
            _ => {
                let v = sim_variant(inp.a as usize);
                expected.push(format!("R {}", simulate_uname(&sp, v.as_deref())));
                actual.push(format!("R {}", simulate_uname(&pp, v.as_deref())));
            }
        }
    }
    let mut failure: Option<String> = None;
    for i in 0..expected.len() {
        if expected[i] != actual[i] {
            if std::env::var_os("A2_ACR_DEBUG").is_some() {
                eprintln!("ACR MISMATCH line {i}: expected {:?} actual {:?}", expected[i], actual[i]);
            }
            failure = Some(signature_for(&case.inputs[i.min(case.inputs.len() - 1)], &expected[i], &actual[i]).to_string());
            break;
        }
    }
    Ok(AcrRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:x}", fnv(actual.join("\n").as_bytes())),
    })
}

pub fn run_acr(case: &AcrCase, mode: AcrMut) -> Result<AcrRun, String> {
    run_case(case, mode)
}

pub fn run_acr_clean(case: &AcrCase, _mutate: bool) -> Result<AcrRun, String> {
    run_case(case, AcrMut::Clean)
}

pub fn acr_witness_case() -> AcrCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 0, 0, 0, 0),
        (6, 0, 0, 0, 0),
        (6, 3, 0, 0, 0),
        (6, 4, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (3, 0, 0, 0, 0),
        (4, 0, 0, 0, 0),
        (5, 0, 0, 0, 0),
        (6, 6, 0, 0, 0),
    ];
    AcrCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| AcrInput { kind, a, b, c, d }).collect(),
    }
}

pub const ACR_MAX: usize = ACR_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = acr_witness_case();
        assert!(case.in_support());
        let r = run_acr(&case, AcrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = acr_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in ACR_MUTATIONS {
            let r = run_acr(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}
