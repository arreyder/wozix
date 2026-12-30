//! ROCK-62 `a2boot_c010_uname` (A2-1331): pin the
//! P0-A2BOOT-C010-AND-UNAME contract.
//!
//! Status at pin time (A2-1331, 2026-12-16): the production P0 change
//! had NOT landed in MAME-qualified `a2-1314` @ `317ed85b` — `a2boot`
//! `main.c` still lacks an explicit `$C010` pre-clear between
//! `show_menu()` and `countdown()`, and no `/etc/wozix-release` reader
//! exists in the tree (checked main.c, `uname.s`, and every sibling
//! worktree). This slice therefore pins the *specified* contract as an
//! independent reference model plus the byte-pinned integration points
//! the contract will land in:
//!
//! * `os/maux/a2boot/main.c` (`$C010` = `KBDSTRB`, `key()`'s high-bit
//!   read + strobe clear, `countdown()` polling `key()`, and the
//!   `show_menu(); which = countdown();` call site) — SHA-256 pinned;
//! * `third_party/src/maux-patched/src/bin/uname.s` (the XCU field
//!   contract: `snrvma`, fixed field order, `maux`/`apple2e`/`1.0`/
//!   `65c02` placeholders) — SHA-256 pinned.
//!
//! The modeled rules, each with a compiling `acu:*` mutation below:
//!
//! 1. **Stale `$C000` latch:** a stale high-bit keypress left by a boot
//!    menu must be cleared through `$C010` before `countdown()` polls
//!    the keyboard, so an unattended boot (stale key, no fresh press)
//!    returns 0 and boots, never diverting into `menu()` or Disk II.
//! 2. **Fresh presses stay deterministic:** post-clear presses during
//!    the 3x60-frame window still map `'1'`/CR -> 0, `'2'` -> 1,
//!    `'6'` -> 3, anything else -> 2 (menu), and the pre-clear must
//!    not swallow a fresh press.
//! 3. **Release stamp:** `/etc/wozix-release` carries `<40 lower
//!    hex sha> <YYYY-MM-DDTHH:MM:SSZ>`; the reader is bounded
//!    (<= 127 bytes) and strict (shape/charset/range/separator); a
//!    valid stamp renders `1.0+g<sha8>+<HHMM>` (never longer than
//!    `ACU_VER_MAX`, no spaces), while an absent or malformed file
//!    falls back to the exact `1.0` placeholder.
//! 4. **`uname` output:** `-v` is the version token, `-a` is the
//!    fixed-order `maux apple2e 1.0 <version> 65c02` (five fields,
//!    bounded), and two builds (Drive 1 vs Drive 4) stay
//!    distinguishable because a different sha or UTC yields a
//!    different token.

use crate::case::{AcuCase, AcuInput, ACU_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// `os/maux/a2boot/main.c` at the pinned a2-1314 @ `317ed85b` bytes
/// (identical in a2-1321; both are the read-only reference).
const MAIN_C_SHA: &str = "ad30b98eb60627fd0c5f417ffaab754913cdca977da8e519dd7e3da2ec459fdf";
/// `third_party/src/maux-patched/src/bin/uname.s` in the same tree.
const UNAME_S_SHA: &str = "08bbc14843de14683d4b8af428df0892f09ed8350af64ba1e3e4482272dfa372";

/// Resolve the read-only A2-1314 tree (`$A2_ACU_TREE`, sibling
/// `a2-1314`, then the worktree root with seeded third-party sources)
/// by the pinned `main.c` bytes.
pub fn acu_tree() -> Result<PathBuf, String> {
    // `uname.s` lives in the untracked seeded maux-patched tree and
    // in no git commit (A2-2898): a standalone clone cannot git-show
    // it. Prefer a real checkout whose main.c AND uname.s both
    // verify; otherwise materialize main.c per-file from git and
    // publish the byte-exact pinned uname.s fixture (hash-verified
    // against UNAME_S_SHA below, anchors checked by acu_pins).
    let root = crate::driver::root();
    let uname_rel = "third_party/src/maux-patched/src/bin/uname.s";
    let sha_ok = |p: &Path, rel: &str, want: &str| {
        crate::sha256::sha256_hex(&std::fs::read(p.join(rel)).unwrap_or_default()) == want
    };
    if !crate::pin_tree::force_git_fallback() {
        let mut cands: Vec<PathBuf> = Vec::new();
        if let Ok(env_tree) = std::env::var("A2_ACU_TREE") {
            cands.push(PathBuf::from(env_tree));
        }
        if let Some(parent) = root.parent() {
            cands.push(parent.join("a2-1314"));
        }
        cands.push(root.clone());
        for cand in &cands {
            if sha_ok(cand, "os/maux/a2boot/main.c", MAIN_C_SHA) && sha_ok(cand, uname_rel, UNAME_S_SHA) {
                return Ok(cand.clone());
            }
        }
    }
    let tree = crate::pin_tree::materialize_per_file(
        &root,
        &[crate::pin_tree::PinFile { rel: "os/maux/a2boot/main.c", sha: MAIN_C_SHA }],
    )?;
    let fixture = include_str!("a2boot_c010_uname/uname.s");
    if crate::sha256::sha256_hex(fixture.as_bytes()) != UNAME_S_SHA {
        return Err("pinned uname.s fixture does not match UNAME_S_SHA".to_string());
    }
    let dst = tree.join(uname_rel);
    if let Some(parent) = dst.parent() {
        std::fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    if std::fs::read(&dst).unwrap_or_default() != fixture.as_bytes() {
        static ACU_TMPN: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        let tmp = dst.with_extension(format!("tmp{}-{}", std::process::id(), ACU_TMPN.fetch_add(1, std::sync::atomic::Ordering::Relaxed)));
        std::fs::write(&tmp, fixture).map_err(|e| e.to_string())?;
        std::fs::rename(&tmp, &dst).map_err(|e| e.to_string())?;
    }
    Ok(tree)
}

/// Fail-closed source pins against the pinned bytes.
pub fn acu_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mc = rd("os/maux/a2boot/main.c");
    let us = rd("third_party/src/maux-patched/src/bin/uname.s");
    let mcs = String::from_utf8_lossy(&mc).into_owned();
    let uss = String::from_utf8_lossy(&us).into_owned();
    vec![
        ("main_c_sha", crate::sha256::sha256_hex(&mc) == MAIN_C_SHA),
        ("main_c_kbdstrb", mcs.contains("#define KBDSTRB     IO(0xC010)")),
        ("main_c_key_high_bit", mcs.contains("if (!(k & 0x80))") && mcs.contains("KBDSTRB = 0;")),
        ("main_c_countdown_key", mcs.contains("k = key();")),
        ("main_c_call_site", mcs.contains("show_menu();\n    which = countdown();")),
        ("uname_s_sha", crate::sha256::sha256_hex(&us) == UNAME_S_SHA),
        ("uname_s_optlist", uss.contains("OPTLIST     asc   \"snrvma\"")),
        ("uname_s_sysname", uss.contains("SYSNAME     asc   \"maux\"")),
        ("uname_s_nodename", uss.contains("NODENAME    asc   \"apple2e\"")),
        ("uname_s_machine", uss.contains("MACHSTR     asc   \"65c02\"")),
        ("uname_s_placeholders", uss.contains("RELSTR      asc   \"1.0\"") && uss.contains("VERSTR      asc   \"1.0\"")),
        ("uname_s_fixed_order", uss.contains("fixed order")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| acu_tree().map(|t| acu_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// Diagnostic: does the pinned tree already carry the P0 `$C010`
/// pre-clear between `show_menu()` and `countdown()`? Informational
/// only (the model is the contract); when true, re-point the pins to
/// the landed bytes as the follow-up requires.
pub fn acu_p0_preclear_landed(tree: &Path) -> bool {
    let mcs = std::fs::read_to_string(tree.join("os/maux/a2boot/main.c")).unwrap_or_default();
    let menu = mcs.find("show_menu();").map(|i| i + "show_menu();".len());
    let cd = mcs.find("which = countdown();");
    match (menu, cd) {
        (Some(m), Some(c)) if m <= c => mcs[m..c].contains("KBDSTRB"),
        _ => false,
    }
}

// ---- shared scenario tables (must match the C driver) ----

/// Key classes: 0 none, 1 `'1'`, 2 `'2'`, 3 `'6'`, 4 `'o'`, 5 CR, 6 `$FF`.
pub const ACU_CODES: [u8; 7] = [0x00, 0x31, 0x32, 0x36, 0x6F, 0x0D, 0xFF];
/// Frame selectors: 0 none, then frames inside the 3x60 countdown window.
pub const ACU_FRAMES: [u16; 8] = [0, 1, 30, 61, 121, 179, 180, 255];
/// Build shas: 0 Drive 1, 1 Drive 4, 2 Drive 1 rebuilt (same sha), 3 edge.
pub const ACU_SHA: [&str; 4] = [
    "0a1b2c3d4e5f60718293a4b5c6d7e8f901234567",
    "fedcba9876543210fedcba9876543210fedcba98",
    "0a1b2c3d4e5f60718293a4b5c6d7e8f901234567",
    "0011223344556677889900112233445566778899",
];
/// UTC stamps paired with the build shas.
pub const ACU_UTC: [&str; 4] = [
    "2026-12-16T20:50:07Z",
    "2026-12-16T21:10:42Z",
    "2026-12-17T09:00:00Z",
    "2026-01-01T00:00:00Z",
];

pub const ACU_ST_ABSENT: u8 = 0;
pub const ACU_ST_VALID: u8 = 1;
pub const ACU_ST_MALFORMED: u8 = 2;

pub const ACU_VERSION_FALLBACK: &str = "1.0";
pub const ACU_VERSION_MAX: usize = 24;
pub const ACU_UNAME_LINE_MAX: usize = 72;
pub const ACU_RELEASE_READ_MAX: usize = 127;

/// One mutation of the driver transcription (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AcuMut {
    Clean,
    StaleNoClear,
    ClearLate,
    ClearSwallowsFresh,
    UnknownToBoot,
    KeySixAsMenu,
    NoShapeCheck,
    OverlongAccept,
    ShaUpperOk,
    ShaShortOk,
    UtcNoZOk,
    UtcMonthOk,
    SepTabOk,
    SilentFallback,
    ConstantBuildId,
    VersionBloat,
    UnameDropVersion,
}

pub const ACU_MUTATIONS: [AcuMut; 16] = [
    AcuMut::StaleNoClear,
    AcuMut::ClearLate,
    AcuMut::ClearSwallowsFresh,
    AcuMut::UnknownToBoot,
    AcuMut::KeySixAsMenu,
    AcuMut::NoShapeCheck,
    AcuMut::OverlongAccept,
    AcuMut::ShaUpperOk,
    AcuMut::ShaShortOk,
    AcuMut::UtcNoZOk,
    AcuMut::UtcMonthOk,
    AcuMut::SepTabOk,
    AcuMut::SilentFallback,
    AcuMut::ConstantBuildId,
    AcuMut::VersionBloat,
    AcuMut::UnameDropVersion,
];

impl AcuMut {
    fn tag(self) -> &'static str {
        match self {
            AcuMut::Clean => "clean",
            AcuMut::StaleNoClear => "stale-no-clear",
            AcuMut::ClearLate => "clear-late",
            AcuMut::ClearSwallowsFresh => "clear-swallows-fresh",
            AcuMut::UnknownToBoot => "unknown-to-boot",
            AcuMut::KeySixAsMenu => "key-six-as-menu",
            AcuMut::NoShapeCheck => "no-shape-check",
            AcuMut::OverlongAccept => "overlong-accept",
            AcuMut::ShaUpperOk => "sha-upper-ok",
            AcuMut::ShaShortOk => "sha-short-ok",
            AcuMut::UtcNoZOk => "utc-no-z-ok",
            AcuMut::UtcMonthOk => "utc-month-ok",
            AcuMut::SepTabOk => "sep-tab-ok",
            AcuMut::SilentFallback => "silent-fallback",
            AcuMut::ConstantBuildId => "constant-build-id",
            AcuMut::VersionBloat => "version-bloat",
            AcuMut::UnameDropVersion => "uname-drop-version",
        }
    }
    fn index(self) -> usize {
        match self {
            AcuMut::Clean => 0,
            AcuMut::StaleNoClear => 1,
            AcuMut::ClearLate => 2,
            AcuMut::ClearSwallowsFresh => 3,
            AcuMut::UnknownToBoot => 4,
            AcuMut::KeySixAsMenu => 5,
            AcuMut::NoShapeCheck => 6,
            AcuMut::OverlongAccept => 7,
            AcuMut::ShaUpperOk => 8,
            AcuMut::ShaShortOk => 9,
            AcuMut::UtcNoZOk => 10,
            AcuMut::UtcMonthOk => 11,
            AcuMut::SepTabOk => 12,
            AcuMut::SilentFallback => 13,
            AcuMut::ConstantBuildId => 14,
            AcuMut::VersionBloat => 15,
            AcuMut::UnameDropVersion => 16,
        }
    }
}

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

/// Host transcription of the required P0 behavior: the `$C010`
/// pre-clear plus the a2boot `key()`/`countdown()` mapping, and the
/// `/etc/wozix-release` reader + `uname` field rendering. Scenario
/// selectors arrive on stdin; the driver never touches the host file
/// system.
///
/// Ops:
///   K <stale_class> <fresh_class> <frame_sel>
///     -> R K <read_class> <which> <stale_seen>
///   S <file_state> <sha_sel> <utc_sel> <mode>
///     -> R S <state> <version> <fields> <len>
const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ACU_VER_MAX 24
#define ACU_READ_MAX 127

static const int acu_codes[7] = { 0x00, 0x31, 0x32, 0x36, 0x6F, 0x0D, 0xFF };
static const int acu_frames[8] = { 0, 1, 30, 61, 121, 179, 180, 255 };

static int acu_class_of(int k)
{
    int i;
    for (i = 0; i < 7; i++)
        if (acu_codes[i] == k)
            return i;
    return 0;
}

static int acu_map(int k)
{
    if (k == 0x32) return 1; /* acu-map-2 */
    if (k == 0x31 || k == 0x0D) return 0; /* acu-map-1 */
    if (k == 0x36) return 3; /* acu-map-6 */
    return 2; /* acu-map-other */
}

static int acu_latch;
static int acu_stale_live;
static int acu_stale_seen;
static int acu_last_class;

static void acu_kbd_init(int stale)
{
    acu_latch = stale ? (0x80 | stale) : 0;
    acu_stale_live = stale ? 1 : 0;
    acu_stale_seen = 0;
    acu_last_class = 0;
}

/* acu-preclear: required P0 clear of a stale $C000 latch via $C010
 * before countdown() polls the keyboard. */
static void acu_preclear(void)
{
    acu_latch = 0;
    acu_stale_live = 0;
}

static void acu_arrive(int code)
{
    acu_latch = 0x80 | code;
    acu_stale_live = 0;
}

static int acu_key(void)
{
    int k = acu_latch;
    if (!(k & 0x80))
        return 0;
    acu_latch = 0;
    if (acu_stale_live) {
        acu_stale_live = 0;
        acu_stale_seen = 1;
    }
    acu_last_class = acu_class_of(k & 0x7F);
    return k;
}

static int acu_countdown(int fresh_code, int fresh_frame)
{
    int s, f;
    for (s = 3; s; s--) {
        for (f = 0; f < 60; f++) {
            int frame = (3 - s) * 60 + f + 1;
            if (fresh_code && fresh_frame && frame == fresh_frame)
                acu_arrive(fresh_code);
            int k = acu_key();
            if (k)
                return acu_map(k & 0x7F);
        }
    }
    return 0;
}

static void acu_op_kbd(int stale_class, int fresh_class, int frame_sel)
{
    int which;
    acu_kbd_init(acu_codes[stale_class]);
    acu_preclear(); /* acu-preclear-call */
    which = acu_countdown(acu_codes[fresh_class], acu_frames[frame_sel]); /* acu-countdown-call */
    printf("R K %d %d %d\n", acu_last_class, which, acu_stale_seen);
}

static const char *acu_sha[4] = {
    "0a1b2c3d4e5f60718293a4b5c6d7e8f901234567",
    "fedcba9876543210fedcba9876543210fedcba98",
    "0a1b2c3d4e5f60718293a4b5c6d7e8f901234567",
    "0011223344556677889900112233445566778899"
};
static const char *acu_utc[4] = {
    "2026-12-16T20:50:07Z",
    "2026-12-16T21:10:42Z",
    "2026-12-17T09:00:00Z",
    "2026-01-01T00:00:00Z"
};

static int acu_dig(char c) { return c >= '0' && c <= '9'; }

static int acu_utc_ok(const char *s)
{
    int mo, da, hh, mm, ss;
    if (!(acu_dig(s[0]) && acu_dig(s[1]) && acu_dig(s[2]) && acu_dig(s[3]))) return 0;
    if (s[4] != '-') return 0;
    if (!(acu_dig(s[5]) && acu_dig(s[6]))) return 0;
    if (s[7] != '-') return 0;
    if (!(acu_dig(s[8]) && acu_dig(s[9]))) return 0;
    if (s[10] != 'T') return 0;
    if (!(acu_dig(s[11]) && acu_dig(s[12]))) return 0;
    if (s[13] != ':') return 0;
    if (!(acu_dig(s[14]) && acu_dig(s[15]))) return 0;
    if (s[16] != ':') return 0;
    if (!(acu_dig(s[17]) && acu_dig(s[18]))) return 0;
    if (s[19] != 'Z') return 0; /* acu-utc-z */
    mo = (s[5] - '0') * 10 + (s[6] - '0');
    da = (s[8] - '0') * 10 + (s[9] - '0');
    hh = (s[11] - '0') * 10 + (s[12] - '0');
    mm = (s[14] - '0') * 10 + (s[15] - '0');
    ss = (s[17] - '0') * 10 + (s[18] - '0');
    if (mo < 1 || mo > 12) return 0; /* acu-utc-month */
    if (da < 1 || da > 31) return 0;
    if (hh > 23 || mm > 59 || ss > 59) return 0;
    return 1;
}

/* Synthesize the release-file bytes for a scenario; the scenario
 * selects content, it does not read the host file system. */
static void acu_release_bytes(int state, int sha_sel, int utc_sel, char *out, int outsz, int *n)
{
    const char *sha = acu_sha[sha_sel & 3];
    const char *utc = acu_utc[utc_sel & 3];
    char buf[256];
    int len = 0;
    memset(buf, 0, sizeof buf);
    switch (state) {
    case 0:
        len = snprintf(buf, sizeof buf, "%s %s\n", sha, utc);
        break;
    case 2: {
        char s[41];
        memcpy(s, sha, 41);
        s[1] = 'A';
        len = snprintf(buf, sizeof buf, "%s %s\n", s, utc);
        break;
    }
    case 3:
        len = snprintf(buf, sizeof buf, "%.39s %s\n", sha, utc);
        break;
    case 4:
        len = snprintf(buf, sizeof buf, "%.40s %.19s\n", sha, utc);
        break;
    case 5: {
        char u[21];
        memcpy(u, utc, 21);
        u[5] = '1';
        u[6] = '3';
        len = snprintf(buf, sizeof buf, "%s %s\n", sha, u);
        break;
    }
    case 6:
        len = snprintf(buf, sizeof buf, "%s %s extra\n", sha, utc);
        break;
    case 7:
        len = snprintf(buf, sizeof buf, "%s\t%s\n", sha, utc);
        break;
    case 8:
        len = 0;
        break;
    case 9: {
        char junk[140];
        memset(junk, 'a', sizeof junk);
        len = snprintf(buf, sizeof buf, "%s %s ", sha, utc);
        memcpy(buf + len, junk, 139);
        len += 139;
        buf[len] = '\n';
        len += 1;
        break;
    }
    default:
        *n = 0;
        return;
    }
    if (len > outsz - 1)
        len = outsz - 1;
    memcpy(out, buf, (size_t)len);
    out[len] = 0;
    *n = (int)strlen(buf);
}

/* state: 0 absent, 1 valid, 2 malformed. */
static int acu_parse_release(char *raw, int n, char *sha, char *utc)
{
    int len = n, i;
    if (len > ACU_READ_MAX)
        len = ACU_READ_MAX; /* acu-read-bound */
    if (len == 0)
        return 2; /* acu-empty */
    while (len > 0 && (raw[len - 1] == '\n' || raw[len - 1] == '\r'))
        len--;
    raw[len] = 0; /* acu-strip-boundary */
    if (len < 41)
        return 2; /* acu-short */
    for (i = 0; i < 40; i++) /* acu-hex-loop */
        if (!((raw[i] >= '0' && raw[i] <= '9') || (raw[i] >= 'a' && raw[i] <= 'f')))
            return 2; /* acu-hex */
    if (raw[40] != ' ') /* acu-sep */
        return 2; /* acu-sep-fail */
    if (len != 61) /* acu-shape */
        return 2; /* acu-shape-fail */
    if (!acu_utc_ok(raw + 41)) /* acu-utc */
        return 2; /* acu-utc-fail */
    memcpy(sha, raw, 40); sha[40] = 0;
    memcpy(utc, raw + 41, 20); utc[20] = 0;
    return 1;
}

static int acu_fields(const char *s)
{
    int n = 0, in = 0;
    for (; *s; s++) {
        if (*s == ' ' || *s == '\t')
            in = 0;
        else if (!in) {
            in = 1;
            n++;
        }
    }
    return n;
}

static void acu_uname(int mode, const char *ver, char *out, size_t outsz)
{
    if (mode == 0)
        snprintf(out, outsz, "maux");
    else if (mode == 1)
        snprintf(out, outsz, "%s", ver);
    else if (mode == 2)
        snprintf(out, outsz, "maux apple2e 1.0 %s 65c02", ver); /* acu-uname-a */
    else
        snprintf(out, outsz, "65c02");
}

static void acu_op_stamp(int state, int sha_sel, int utc_sel, int mode)
{
    char raw[128];
    char sha[41], utc[21], ver[ACU_VER_MAX + 1], line[160];
    int pst;
    memset(raw, 0, sizeof raw);
    memset(sha, 0, sizeof sha);
    memset(utc, 0, sizeof utc);
    if (state == 1) {
        pst = ACU_ST_ABSENT_DEF;
    } else {
        int m = 0;
        acu_release_bytes(state, sha_sel, utc_sel, raw, (int)sizeof raw, &m);
        if (m > ACU_READ_MAX) /* acu-overlong */
            pst = 2; /* acu-overlong-fail */
        else
            pst = acu_parse_release(raw, m, sha, utc);
    }
    if (pst == 1)
        snprintf(ver, sizeof ver, "1.0+g%.8s+%c%c%c%c", /* acu-version */
                 sha, utc[11], utc[12], utc[14], utc[15]);
    else
        snprintf(ver, sizeof ver, "1.0"); /* acu-fallback */
    acu_uname(mode, ver, line, sizeof line);
    printf("R S %d %s %d %zu\n", pst, ver, acu_fields(line), strlen(line));
}

int main(void)
{
    static char linebuf[4096];
    while (fgets(linebuf, sizeof linebuf, stdin)) {
        char op[8] = { 0 };
        if (sscanf(linebuf, "%7s", op) != 1)
            continue;
        if (!strcmp(op, "K")) {
            int a = 0, b = 0, c = 0;
            sscanf(linebuf, "%*s %d %d %d", &a, &b, &c);
            acu_op_kbd(a, b, c);
        } else if (!strcmp(op, "S")) {
            int a = 0, b = 0, c = 0, d = 0;
            sscanf(linebuf, "%*s %d %d %d %d", &a, &b, &c, &d);
            acu_op_stamp(a, b, c, d);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

/// `ACU_ST_ABSENT` is defined in Rust; mirror it for the C driver.
const DRIVER_ABSENT_SHIM: &str = "#define ACU_ST_ABSENT_DEF 0\n";

fn build_exe(mode: AcuMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-acu-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut src = format!("{DRIVER_ABSENT_SHIM}{DRIVER_C}");
    match mode {
        AcuMut::Clean => {}
        AcuMut::StaleNoClear => src = patch(&src,
            "    acu_preclear(); /* acu-preclear-call */",
            "    /* A2-1331 mutation: stale latch not cleared */", "StaleNoClear")?,
        AcuMut::ClearLate => src = patch(&src,
            "    acu_preclear(); /* acu-preclear-call */\n    which = acu_countdown(acu_codes[fresh_class], acu_frames[frame_sel]); /* acu-countdown-call */",
            "    which = acu_countdown(acu_codes[fresh_class], acu_frames[frame_sel]); /* A2-1331 mutation: clear too late */\n    acu_preclear();",
            "ClearLate")?,
        AcuMut::ClearSwallowsFresh => src = patch(&src,
            "    acu_preclear(); /* acu-preclear-call */",
            "    acu_preclear(); if (frame_sel == 1) fresh_class = 0; /* A2-1331 mutation */",
            "ClearSwallowsFresh")?,
        AcuMut::UnknownToBoot => src = patch(&src,
            "    return 2; /* acu-map-other */",
            "    return 0; /* A2-1331 mutation */", "UnknownToBoot")?,
        AcuMut::KeySixAsMenu => src = patch(&src,
            "    if (k == 0x36) return 3; /* acu-map-6 */",
            "    if (k == 0x36) return 2; /* A2-1331 mutation */", "KeySixAsMenu")?,
        AcuMut::NoShapeCheck => src = patch(&src,
            "    if (len != 61) /* acu-shape */",
            "    if (0) /* A2-1331 mutation: shape unchecked */", "NoShapeCheck")?,
        AcuMut::OverlongAccept => {
            src = patch(&src,
                "        if (m > ACU_READ_MAX) /* acu-overlong */",
                "        if (0) /* A2-1331 mutation: overlong accepted */", "OverlongAccept")?;
            src = patch(&src,
                "    if (len != 61) /* acu-shape */",
                "    if (0) /* A2-1331 mutation: shape unchecked */", "OverlongAcceptShape")?;
        }
        AcuMut::ShaUpperOk => src = patch(&src,
            "        if (!((raw[i] >= '0' && raw[i] <= '9') || (raw[i] >= 'a' && raw[i] <= 'f')))",
            "        if (!((raw[i] >= '0' && raw[i] <= '9') || (raw[i] >= 'a' && raw[i] <= 'f') || (raw[i] >= 'A' && raw[i] <= 'F'))) /* A2-1331 mutation */",
            "ShaUpperOk")?,
        AcuMut::ShaShortOk => {
            src = patch(&src,
                "    for (i = 0; i < 40; i++) /* acu-hex-loop */",
                "    for (i = 0; i < 39; i++) /* A2-1331 mutation */", "ShaShortOkHex")?;
            src = patch(&src,
                "    if (raw[40] != ' ') /* acu-sep */",
                "    if (raw[39] != ' ') /* A2-1331 mutation */", "ShaShortOkSep")?;
            src = patch(&src,
                "    if (len != 61) /* acu-shape */",
                "    if (len != 60) /* A2-1331 mutation */", "ShaShortOkShape")?;
            src = patch(&src,
                "    if (!acu_utc_ok(raw + 41)) /* acu-utc */",
                "    if (!acu_utc_ok(raw + 40)) /* A2-1331 mutation */", "ShaShortOkUtc")?;
            src = patch(&src,
                "    memcpy(sha, raw, 40); sha[40] = 0;\n    memcpy(utc, raw + 41, 20); utc[20] = 0;",
                "    memcpy(sha, raw, 39); sha[39] = 0;\n    memcpy(utc, raw + 40, 20); utc[20] = 0; /* A2-1331 mutation */",
                "ShaShortOkCopy")?;
        }
        AcuMut::UtcNoZOk => {
            src = patch(&src,
                "    if (len != 61) /* acu-shape */",
                "    if (len != 61 && len != 60) /* A2-1331 mutation */", "UtcNoZShape")?;
            src = patch(&src,
                "    if (s[19] != 'Z') return 0; /* acu-utc-z */",
                "    if (s[19] != 'Z' && s[19] != 0) return 0; /* A2-1331 mutation */", "UtcNoZ")?;
        }
        AcuMut::UtcMonthOk => src = patch(&src,
            "    if (mo < 1 || mo > 12) return 0; /* acu-utc-month */",
            "    if (mo < 1 || mo > 13) return 0; /* A2-1331 mutation */", "UtcMonthOk")?,
        AcuMut::SepTabOk => src = patch(&src,
            "    if (raw[40] != ' ') /* acu-sep */",
            "    if (raw[40] != ' ' && raw[40] != '\\t') /* A2-1331 mutation */", "SepTabOk")?,
        AcuMut::SilentFallback => src = patch(&src,
            "snprintf(ver, sizeof ver, \"1.0\"); /* acu-fallback */",
            "ver[0] = 0; /* A2-1331 mutation */", "SilentFallback")?,
        AcuMut::ConstantBuildId => src = patch(&src,
            "snprintf(ver, sizeof ver, \"1.0+g%.8s+%c%c%c%c\", /* acu-version */",
            "snprintf(ver, sizeof ver, \"1.0+g00000000+%c%c%c%c\", /* A2-1331 mutation */",
            "ConstantBuildId")?,
        AcuMut::VersionBloat => {
            src = patch(&src,
                "    char sha[41], utc[21], ver[ACU_VER_MAX + 1], line[160];",
                "    char sha[41], utc[21], ver[64], line[160]; /* A2-1331 mutation */", "VersionBloatBuf")?;
            src = patch(&src,
                "snprintf(ver, sizeof ver, \"1.0+g%.8s+%c%c%c%c\", /* acu-version */",
                "snprintf(ver, sizeof ver, \"1.0+g%.8s+%c%c%c%c-bloated-build-token\", /* A2-1331 mutation */",
                "VersionBloatFmt")?;
        }
        AcuMut::UnameDropVersion => src = patch(&src,
            "        snprintf(out, outsz, \"maux apple2e 1.0 %s 65c02\", ver); /* acu-uname-a */",
            "        snprintf(out, outsz, \"maux apple2e 1.0 65c02\"); /* A2-1331 mutation */",
            "UnameDropVersion")?,
    }
    std::fs::write(dir.join("driver.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("acu_driver");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc a2boot_c010_uname ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: AcuMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 17] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference model of the specified contract ----

/// Frame-by-frame keyboard model: the required pre-clear, then the
/// a2boot mapping. Returns `(read_class, which, stale_seen)`.
pub fn kbd_model(stale_class: u8, fresh_class: u8, frame_sel: u8) -> (u8, u8, u8) {
    let fresh = ACU_CODES[(fresh_class as usize) % 7] as u32;
    let frame = ACU_FRAMES[(frame_sel as usize) % 8] as u32;
    // The required pre-clear drops any stale latch before the first poll.
    let mut latch: u32 = 0;
    let _ = stale_class;
    for fr in 1..=180u32 {
        if fresh != 0 && frame != 0 && fr == frame {
            latch = 0x80 | fresh;
        }
        if latch & 0x80 != 0 {
            let k = (latch & 0x7F) as u8;
            let read_class = ACU_CODES.iter().position(|&c| c == k).unwrap_or(0) as u8;
            let which = match k {
                0x32 => 1,
                0x31 | 0x0D => 0,
                0x36 => 3,
                _ => 2,
            };
            return (read_class, which, 0);
        }
    }
    (0, 0, 0)
}

/// Synthesize the release bytes for a scenario exactly as the driver
/// does (selectors, not host file system).
pub fn release_bytes(state: u8, sha_sel: u8, utc_sel: u8) -> Vec<u8> {
    let sha = ACU_SHA[(sha_sel as usize) % 4];
    let utc = ACU_UTC[(utc_sel as usize) % 4];
    match state {
        0 => format!("{sha} {utc}\n").into_bytes(),
        2 => {
            let mut s = sha.as_bytes().to_vec();
            s[1] = b'A';
            format!("{} {utc}\n", String::from_utf8_lossy(&s)).into_bytes()
        }
        3 => format!("{} {utc}\n", &sha[..39]).into_bytes(),
        4 => format!("{} {}\n", &sha[..40], &utc[..19]).into_bytes(),
        5 => {
            let mut u = utc.as_bytes().to_vec();
            u[5] = b'1';
            u[6] = b'3';
            format!("{sha} {}\n", String::from_utf8_lossy(&u)).into_bytes()
        }
        6 => format!("{sha} {utc} extra\n").into_bytes(),
        7 => format!("{sha}\t{utc}\n").into_bytes(),
        8 => Vec::new(),
        9 => {
            let mut v = format!("{sha} {utc} ").into_bytes();
            v.extend(std::iter::repeat(b'a').take(139));
            v.push(b'\n');
            v
        }
        _ => Vec::new(),
    }
}

fn is_lower_hex(b: u8) -> bool {
    b.is_ascii_digit() || (b'a'..=b'f').contains(&b)
}

fn utc_ok(s: &[u8]) -> bool {
    if s.len() < 20 {
        return false;
    }
    let dig = |i: usize| s[i].is_ascii_digit();
    let mo = (s[5] - b'0') * 10 + (s[6] - b'0');
    let da = (s[8] - b'0') * 10 + (s[9] - b'0');
    let hh = (s[11] - b'0') * 10 + (s[12] - b'0');
    let mm = (s[14] - b'0') * 10 + (s[15] - b'0');
    let ss = (s[17] - b'0') * 10 + (s[18] - b'0');
    dig(0) && dig(1) && dig(2) && dig(3)
        && s[4] == b'-'
        && dig(5) && dig(6)
        && s[7] == b'-'
        && dig(8) && dig(9)
        && s[10] == b'T'
        && dig(11) && dig(12)
        && s[13] == b':'
        && dig(14) && dig(15)
        && s[16] == b':'
        && dig(17) && dig(18)
        && s[19] == b'Z'
        && (1..=12).contains(&mo)
        && (1..=31).contains(&da)
        && hh <= 23 && mm <= 59 && ss <= 59
}

/// Parse model: `Ok((sha, utc))` for a valid stamp, `None` otherwise.
pub fn parse_model(state: u8, sha_sel: u8, utc_sel: u8) -> Option<(String, String)> {
    if state == 1 {
        return None; // absent
    }
    let raw = release_bytes(state, sha_sel, utc_sel);
    if raw.is_empty() || raw.len() > ACU_RELEASE_READ_MAX {
        return None;
    }
    let mut len = raw.len();
    while len > 0 && (raw[len - 1] == b'\n' || raw[len - 1] == b'\r') {
        len -= 1;
    }
    if len != 61 {
        return None;
    }
    if !raw[..40].iter().all(|&b| is_lower_hex(b)) || raw[40] != b' ' {
        return None;
    }
    if !utc_ok(&raw[41..len]) {
        return None;
    }
    Some((
        String::from_utf8_lossy(&raw[..40]).into_owned(),
        String::from_utf8_lossy(&raw[41..61]).into_owned(),
    ))
}

pub fn release_state(state: u8, sha_sel: u8, utc_sel: u8) -> u8 {
    match state {
        1 => ACU_ST_ABSENT,
        _ => {
            if parse_model(state, sha_sel, utc_sel).is_some() {
                ACU_ST_VALID
            } else {
                ACU_ST_MALFORMED
            }
        }
    }
}

/// Effective build identity of a valid stamp. Drive-1 rebuild selectors
/// `b=0` and `b=2` share `ACU_SHA[0]` by design, so stamp-distinct must
/// compare the resolved `(sha, utc)` identity instead of raw selectors.
pub fn stamp_identity(sha_sel: u8, utc_sel: u8) -> (&'static str, &'static str) {
    (
        ACU_SHA[(sha_sel as usize) % ACU_SHA.len()],
        ACU_UTC[(utc_sel as usize) % ACU_UTC.len()],
    )
}

/// True when two valid stamps have distinct effective identities but render
/// the same version token (the oracle collision `stamp-distinct` rejects).
pub fn stamp_collision(
    id1: (&str, &str),
    v1: &str,
    id2: (&str, &str),
    v2: &str,
) -> bool {
    id1 != id2 && v1 == v2
}

/// Version token: valid stamp -> `1.0+g<sha8>+<HHMM>`, else `1.0`.
pub fn version_model(state: u8, sha_sel: u8, utc_sel: u8) -> String {
    match parse_model(state, sha_sel, utc_sel) {
        Some((sha, utc)) => format!(
            "1.0+g{}+{}{}{}{}",
            &sha[..8],
            utc.as_bytes()[11] as char,
            utc.as_bytes()[12] as char,
            utc.as_bytes()[14] as char,
            utc.as_bytes()[15] as char
        ),
        None => ACU_VERSION_FALLBACK.to_string(),
    }
}

/// `uname` output for a mode: 0 default, 1 `-v`, 2 `-a`, 3 `-m`.
pub fn uname_model(mode: u8, ver: &str) -> String {
    match mode {
        0 => "maux".into(),
        1 => ver.into(),
        2 => format!("maux apple2e 1.0 {ver} 65c02"),
        _ => "65c02".into(),
    }
}

pub fn count_fields(s: &str) -> usize {
    s.split_whitespace().count()
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct AcuRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn tok(s: &str, i: usize) -> &str {
    s.split_whitespace().nth(i).unwrap_or("")
}

fn signature_for(inp: &AcuInput, expected: &str, actual: &str) -> &'static str {
    if inp.kind == 0 {
        // R K <read_class> <which> <stale_seen>
        if inp.a != 0 && inp.b == 0 {
            "acu:c010-stale-trap"
        } else if tok(expected, 2) != tok(actual, 2) && inp.b != 0 && tok(actual, 2) == "0" {
            "acu:c010-fresh-lost"
        } else {
            "acu:key-map"
        }
    } else {
        // R S <state> <version> <fields> <len>
        if tok(expected, 2) != tok(actual, 2) {
            match inp.a {
                0 => "acu:stamp-valid",
                2 => "acu:stamp-sha-charset",
                3 => "acu:stamp-sha-bound",
                4 => "acu:stamp-utc-format",
                5 => "acu:stamp-utc-range",
                6 => "acu:stamp-extra",
                7 => "acu:stamp-utc-sep",
                8 => "acu:stamp-empty",
                9 => "acu:stamp-truncate",
                _ => "acu:stamp-fallback",
            }
        } else if tok(expected, 3) != tok(actual, 3) {
            if tok(expected, 2) == "1" {
                "acu:stamp-version"
            } else {
                "acu:stamp-fallback"
            }
        } else if tok(expected, 4) != tok(actual, 4) {
            "acu:uname-fields"
        } else {
            "acu:uname-len"
        }
    }
}

fn run_case(case: &AcuCase, mode: AcuMut) -> Result<AcuRun, String> {
    if !pins_ok() {
        return Ok(AcuRun { passed: false, failure_signature: Some("acu:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    let mut valid_idx: Vec<(usize, u8, u8)> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        if inp.kind == 0 {
            input.push_str(&format!("K {} {} {}\n", inp.a, inp.b, inp.c));
            let (read_class, which, stale_seen) = kbd_model(inp.a, inp.b, inp.c);
            expected.push(format!("R K {} {} {}", read_class, which, stale_seen));
        } else {
            input.push_str(&format!("S {} {} {} {}\n", inp.a, inp.b, inp.c, inp.d));
            let ver = version_model(inp.a, inp.b, inp.c);
            let line = uname_model(inp.d, &ver);
            expected.push(format!(
                "R S {} {} {} {}",
                release_state(inp.a, inp.b, inp.c),
                ver,
                count_fields(&line),
                line.len()
            ));
            if release_state(inp.a, inp.b, inp.c) == ACU_ST_VALID {
                valid_idx.push((i, inp.b, inp.c));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-acu-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(AcuRun { passed: false, failure_signature: Some("acu:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let sha = format!("{:x}", fnv(out.stdout.as_slice()));

    // Bounded-token and build-distinguishability checks read the
    // actual versions directly (they are the contract).
    let mut versions: Vec<((&str, &str), String)> = Vec::new();
    let mut all_valid_ok = true;
    for &(i, b, c) in &valid_idx {
        let line = actual.get(i).copied().unwrap_or("");
        let ver = tok(line, 3).to_string();
        if tok(line, 2) != "1" {
            all_valid_ok = false;
        }
        if ver.len() > ACU_VERSION_MAX {
            return Ok(AcuRun { passed: false, failure_signature: Some("acu:stamp-bound".into()), transcript_sha: sha });
        }
        versions.push((stamp_identity(b, c), ver));
    }
    if all_valid_ok {
        for i in 0..versions.len() {
            for j in (i + 1)..versions.len() {
                let (id1, v1) = &versions[i];
                let (id2, v2) = &versions[j];
                if stamp_collision(*id1, v1, *id2, v2) {
                    return Ok(AcuRun { passed: false, failure_signature: Some("acu:stamp-distinct".into()), transcript_sha: sha });
                }
            }
        }
    }

    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_ACU_DEBUG").is_some() {
                eprintln!("ACU MISMATCH line {i}: expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp, e, a).to_string());
            break;
        }
    }
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("acu:count".into());
    }
    Ok(AcuRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_acu(case: &AcuCase, mode: AcuMut) -> Result<AcuRun, String> {
    run_case(case, mode)
}

pub fn run_acu_clean(case: &AcuCase, _mutate: bool) -> Result<AcuRun, String> {
    run_case(case, AcuMut::Clean)
}

pub fn acu_witness_case() -> AcuCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        // a2boot stale-latch / fresh-press window.
        (0, 0, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 1, 0, 0, 0),
        (0, 6, 0, 0, 0),
        (0, 0, 4, 1, 0),
        (0, 0, 2, 1, 0),
        (0, 0, 3, 2, 0),
        (0, 0, 5, 3, 0),
        (0, 0, 1, 6, 0),
        (0, 4, 1, 5, 0),
        (0, 1, 2, 1, 0),
        (0, 4, 4, 7, 0),
        // release stamp / uname field contract.
        (1, 0, 0, 0, 2),
        (1, 0, 1, 1, 2),
        (1, 0, 2, 2, 2),
        (1, 0, 1, 0, 2),
        (1, 4, 0, 0, 1),
        (1, 5, 0, 0, 1),
        (1, 7, 0, 0, 1),
        (1, 9, 0, 0, 1),
        (1, 6, 0, 0, 1),
        (1, 8, 0, 0, 1),
        (1, 1, 0, 0, 1),
        (1, 2, 0, 0, 1),
        (1, 3, 0, 0, 1),
        (1, 1, 3, 3, 2),
        (1, 0, 0, 0, 0),
        (1, 0, 0, 0, 3),
    ];
    AcuCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| AcuInput { kind, a, b, c, d }).collect(),
    }
}

pub const ACU_MAX: usize = ACU_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = acu_witness_case();
        assert!(case.in_support());
        let r = run_acu(&case, AcuMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn stamp_distinct_uses_effective_build_identity() {
        // Valid Drive-1 rebuild aliases (b=0 vs b=2, same ACU_SHA[0]) with
        // the same UTC selector are one build and must not fail stamp-distinct.
        for c in 0u8..4 {
            let id0 = stamp_identity(0, c);
            let id2 = stamp_identity(2, c);
            assert_eq!(id0, id2);
            let v0 = version_model(0, 0, c);
            let v2 = version_model(0, 2, c);
            assert_eq!(v0, v2);
            assert!(!stamp_collision(id0, &v0, id2, &v2));
        }
        // Distinct full identities whose rendered version still collides fail.
        let v = version_model(0, 0, 0);
        let id_a = stamp_identity(0, 0);
        let id_b = stamp_identity(1, 0);
        assert_ne!(id_a, id_b);
        assert!(stamp_collision(id_a, &v, id_b, &v));
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = acu_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in ACU_MUTATIONS {
            let r = run_acu(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            let sig = r.failure_signature.expect("signature");
            if std::env::var_os("A2_ACU_DEBUG").is_some() {
                eprintln!("{m:?} -> {sig}");
            }
            sigs.insert(sig);
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}
