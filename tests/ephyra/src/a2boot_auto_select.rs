//! ROCK Slice 56 `a2boot_auto_select` (A2-1325): pin the a2boot
//! unit auto-select and RamWorks probe invariants from the
//! read-only A2-1321 tree (`645ef55a`, sibling default for
//! `$A2_BOOT_AUTO_TREE`): stage1's `$03E0` handoff override vs
//! the unit-1 default (`params_unit` `.byte 1`, `BI_UNIT` store,
//! `sp_unit = BI[BI_UNIT]` in main.c), `mx_mount` stage-2 image
//! presence/magic validation (Minix v2 magics `$2468`/`$2478` at
//! meta+16, zone-size word at meta+10 must be zero), and
//! `count_banks`' 128-bank probe ceiling: banks are written
//! highest-first so a missing (aliasing) bank ends up holding a
//! lower bank's number, the count is monotonic in the physical
//! bank count and saturates at exactly 128 with no u8 overflow.
//! Slice 32 (`a2boot_select`) pins the separate menu/wozix128
//! diversion; this slice pins the probe/mount/unit machinery
//! underneath it. The driver host-transcribes `count_banks`,
//! `mx_mount`'s validation head, and stage1 unit selection from
//! the pinned sources; independent Rust models predict them.

use crate::case::{BasCase, BasInput, BAS_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const MAIN_C_SHA: &str = "ad30b98eb60627fd0c5f417ffaab754913cdca977da8e519dd7e3da2ec459fdf";
const CORE_C_SHA: &str = "ad466811a2d89bd9cdd486f049b1672b357d6637428206c942ba065e0ad7fa65";
const CORE_H_SHA: &str = "8ab34791295658da93f503d8a2c80288dca78bf811c4d0da62d068fc0412ebca";
const HANDOFF_H_SHA: &str = "2849cbff93ff17b62537615b4fa19f48f5038d5719a7b188839333103b2229d7";
const STAGE1_SHA: &str = "1cc6bd111aca82561e1e53e01803a8ed1564331579247947012304c2b90d6f90";
const A2BOOT_H_SHA: &str = "d33c8e8680c8b32aa1c67c458fcb2c6ee21dd9dfef1a18ff86c2e89c5fe6264b";
const HOST_TEST_SHA: &str = "00a0ccb2d08bab383a1575cd3be5df2e39dd85197c697396e8580e5edcefdb78";

/// Resolve the pinned a2-1321 tree (`$A2_BOOT_AUTO_TREE`, sibling
/// `a2-1321`, then root) by the `main.c` pin.
pub fn bas_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_BOOT_AUTO_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1321"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if crate::sha256::sha256_hex(&std::fs::read(p.join("os/maux/a2boot/main.c")).unwrap_or_default()) == MAIN_C_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned a2boot tree ({}); set A2_BOOT_AUTO_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned a2-1321 bytes.
pub fn bas_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (mc, cc, ch, hh, s1, ah, ht) = (
        rd("os/maux/a2boot/main.c"),
        rd("os/maux/a2boot/core.c"),
        rd("os/maux/a2boot/core.h"),
        rd("os/maux/a2boot/handoff.h"),
        rd("os/maux/a2boot/stage1.S"),
        rd("os/maux/a2boot/a2boot.h"),
        rd("os/maux/a2boot/host_test.c"),
    );
    let t = |b: &[u8]| String::from_utf8_lossy(b).into_owned();
    let (mcs, ccs, chs, hhs, s1s, ahs, hts) = (t(&mc), t(&cc), t(&ch), t(&hh), t(&s1), t(&ah), t(&ht));
    vec![
        ("main_c_sha", crate::sha256::sha256_hex(&mc) == MAIN_C_SHA),
        ("core_c_sha", crate::sha256::sha256_hex(&cc) == CORE_C_SHA),
        ("core_h_sha", crate::sha256::sha256_hex(&ch) == CORE_H_SHA),
        ("handoff_h_sha", crate::sha256::sha256_hex(&hh) == HANDOFF_H_SHA),
        ("stage1_sha", crate::sha256::sha256_hex(&s1) == STAGE1_SHA),
        ("a2boot_h_sha", crate::sha256::sha256_hex(&ah) == A2BOOT_H_SHA),
        ("host_test_sha", crate::sha256::sha256_hex(&ht) == HOST_TEST_SHA),
        ("count_descend128", mcs.contains("b = 128;") && mcs.contains("RWBANK = b;")),
        ("count_loop128", mcs.contains("for (b = 0; b < 128; b++)")),
        ("mount_magic16", ccs.contains("get16(meta + 16)") && ccs.contains("0x2468")),
        ("mount_magic32", ccs.contains("0x2478")),
        ("mount_zone", ccs.contains("get16(meta + 10)")),
        ("mount_enofs", ccs.contains("MX_ENOFS")),
        ("mount_eread", ccs.contains("MX_EREAD")),
        ("unit_sp", mcs.contains("sp_unit = BI[BI_UNIT];")),
        ("unit_bi", ahs.contains("#define BI_UNIT       11")),
        ("stage1_default1", s1s.contains(".byte   1               ; the boot volume is unit 1")),
        ("stage1_bi_unit", s1s.contains("sta     BOOTINFO+11     ; BI_UNIT")),
        ("handoff_magic", hhs.contains("BYE_HANDOFF_M0    0x42") && hhs.contains("BYE_HANDOFF_M1    0x59")),
        ("host_128park", hts.contains("A2K_PARK_BANK(128) == 126")),
        ("host_128select", hts.contains("a2b_select(128, A2B_MAUX, 1) == A2B_MAUX")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| bas_tree().map(|t| bas_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the host driver transcription (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum BasMut {
    Clean,
    Bound64,
    WriteValuePlusOne,
    AliasNoWrap,
    MagicSwap,
    MagicAcceptAny,
    ZoneSkip,
    ReadFailIgnore,
    UnitFallbackZero,
    UnitRangeSkip,
    UnitMagicSkip,
}

pub const BAS_MUTATIONS: [BasMut; 10] = [
    BasMut::Bound64,
    BasMut::WriteValuePlusOne,
    BasMut::AliasNoWrap,
    BasMut::MagicSwap,
    BasMut::MagicAcceptAny,
    BasMut::ZoneSkip,
    BasMut::ReadFailIgnore,
    BasMut::UnitFallbackZero,
    BasMut::UnitRangeSkip,
    BasMut::UnitMagicSkip,
];

impl BasMut {
    fn tag(self) -> &'static str {
        match self {
            BasMut::Clean => "clean",
            BasMut::Bound64 => "bound64",
            BasMut::WriteValuePlusOne => "write-value-plus-one",
            BasMut::AliasNoWrap => "alias-no-wrap",
            BasMut::MagicSwap => "magic-swap",
            BasMut::MagicAcceptAny => "magic-accept-any",
            BasMut::ZoneSkip => "zone-skip",
            BasMut::ReadFailIgnore => "read-fail-ignore",
            BasMut::UnitFallbackZero => "unit-fallback-zero",
            BasMut::UnitRangeSkip => "unit-range-skip",
            BasMut::UnitMagicSkip => "unit-magic-skip",
        }
    }
    fn index(self) -> usize {
        match self {
            BasMut::Clean => 0,
            BasMut::Bound64 => 1,
            BasMut::WriteValuePlusOne => 2,
            BasMut::AliasNoWrap => 3,
            BasMut::MagicSwap => 4,
            BasMut::MagicAcceptAny => 5,
            BasMut::ZoneSkip => 6,
            BasMut::ReadFailIgnore => 7,
            BasMut::UnitFallbackZero => 8,
            BasMut::UnitRangeSkip => 9,
            BasMut::UnitMagicSkip => 10,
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

/// Host transcription of count_banks (aliasing physical banks:
/// probe bank b lands on physical b % P; P=0 reads a sentinel),
/// mx_mount's validation head, and stage1 unit selection.
/// Ops on stdin:
///   C <phys_banks> -> R <count> <writes>
///   M <magic> <zonesize> <read_ok> -> R <ok16|ok32|enofs|eread>
///   U <m0> <m1> <unit> -> R <sp_unit>
const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PROBE_MAX 128
static unsigned char phys[256];
static unsigned char saved[256];
static int P;
static unsigned char pget(int b){ if (!P) return 0xFF; return phys[b % P]; }
static void pset(int b, unsigned char v){ if (!P) return; phys[b % P] = v; }
static void op_count(int p){
    P = p;
    memset(phys, 0xEE, sizeof phys);
    int writes = 0;
    for (int b = PROBE_MAX - 1; b >= 0; b--) {   /* bas-descend */
        saved[b] = pget(b);
        pset(b, (unsigned char)b);
        writes++;
    }
    int n = 0;
    for (int b = 0; b < PROBE_MAX; b++) {        /* bas-count-loop */
        if (pget(b) == (unsigned char)b) n++;
    }
    for (int b = 0; b < PROBE_MAX; b++) pset(b, saved[b]);
    printf("R %d %d\n", n, writes);
}
static void op_mount(int magic, int zonesz, int read_ok){
    if (!read_ok) { printf("R eread\n"); return; }  /* bas-read-fail */
    const char *r;
    if (magic == 0x2468) r = "ok16";                /* bas-magic16 */
    else if (magic == 0x2478) r = "ok32";           /* bas-magic32 */
    else { printf("R enofs\n"); return; }           /* bas-magic-any */
    if (zonesz != 0) { printf("R enofs\n"); return; } /* bas-zone */
    printf("R %s\n", r);
}
static void op_unit(int m0, int m1, int unit){
    int sp = 1;                                     /* bas-unit-fallback */
    if (m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 8) sp = unit; /* bas-unit-select */
    printf("R %d\n", sp);
}
int main(void){
    static char linebuf[4096];
    while (fgets(linebuf, sizeof linebuf, stdin)) {
        char op[8]={0};
        if (sscanf(linebuf, "%7s", op) != 1) continue;
        if (!strcmp(op,"C")) {
            int a=0; sscanf(linebuf, "%*s %d", &a); op_count(a);
        } else if (!strcmp(op,"M")) {
            int a=0,b=0,c=0; sscanf(linebuf, "%*s %d %d %d", &a,&b,&c); op_mount(a,b,c);
        } else if (!strcmp(op,"U")) {
            int a=0,b=0,c=0; sscanf(linebuf, "%*s %d %d %d", &a,&b,&c); op_unit(a,b,c);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: BasMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-bas-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut src = DRIVER_C.to_string();
    match mode {
        BasMut::Clean => {}
        BasMut::Bound64 => src = patch(&src, "#define PROBE_MAX 128",
            "#define PROBE_MAX 64 /* A2-1325 mutation */", "Bound64")?,
        BasMut::WriteValuePlusOne => src = patch(&src, "        pset(b, (unsigned char)b);",
            "        pset(b, (unsigned char)(b + 1)); /* A2-1325 mutation */", "WriteValuePlusOne")?,
        BasMut::AliasNoWrap => src = patch(&src, "static unsigned char pget(int b){ if (!P) return 0xFF; return phys[b % P]; }",
            "static unsigned char pget(int b){ if (!P) return 0xFF; return phys[b]; } /* A2-1325 mutation */", "AliasNoWrapPget")?,
        BasMut::MagicSwap => {
            src = patch(&src, "if (magic == 0x2468) r = \"ok16\";                /* bas-magic16 */",
                "if (magic == 0x2468) r = \"ok32\"; /* A2-1325 mutation */", "MagicSwap16")?;
            src = patch(&src, "else if (magic == 0x2478) r = \"ok32\";           /* bas-magic32 */",
                "else if (magic == 0x2478) r = \"ok16\"; /* A2-1325 mutation */", "MagicSwap32")?;
        }
        BasMut::MagicAcceptAny => src = patch(&src, "    else { printf(\"R enofs\\n\"); return; }           /* bas-magic-any */",
            "    else r = \"ok16\"; /* A2-1325 mutation */", "MagicAcceptAny")?,
        BasMut::ZoneSkip => src = patch(&src, "    if (zonesz != 0) { printf(\"R enofs\\n\"); return; } /* bas-zone */",
            "    /* A2-1325 mutation: zone word ignored */", "ZoneSkip")?,
        BasMut::ReadFailIgnore => src = patch(&src, "    if (!read_ok) { printf(\"R eread\\n\"); return; }  /* bas-read-fail */",
            "    /* A2-1325 mutation: read failure ignored */", "ReadFailIgnore")?,
        BasMut::UnitFallbackZero => src = patch(&src, "    int sp = 1;                                     /* bas-unit-fallback */",
            "    int sp = 0; /* A2-1325 mutation */", "UnitFallbackZero")?,
        BasMut::UnitRangeSkip => src = patch(&src, "if (m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 8) sp = unit; /* bas-unit-select */",
            "if (m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 9) sp = unit; /* A2-1325 mutation */", "UnitRangeSkip")?,
        BasMut::UnitMagicSkip => src = patch(&src, "if (m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 8) sp = unit; /* bas-unit-select */",
            "if (m0 == 0x42 && unit >= 1 && unit <= 8) sp = unit; /* A2-1325 mutation */", "UnitMagicSkip")?,
    }
    if mode == BasMut::AliasNoWrap {
        src = patch(&src, "static void pset(int b, unsigned char v){ if (!P) return; phys[b % P] = v; }",
            "static void pset(int b, unsigned char v){ if (!P) return; phys[b] = v; } /* A2-1325 mutation */", "AliasNoWrapPset")?;
    }
    std::fs::write(dir.join("driver.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("bas_driver");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc a2boot_auto_select ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: BasMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the a2-1321 spec) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

/// Physical bank counts per kind-0 variant.
pub const BANK_VARIANTS: [u16; 8] = [0, 1, 2, 8, 64, 127, 128, 4];

fn count_model(p: u16) -> String {
    // Descending writes leave each present bank holding its own
    // number; aliased probes lose. Count saturates at 128.
    let n = p.min(128);
    format!("R {n} 128")
}

/// (magic, zonesize, read_ok) per kind-1 variant.
pub const MOUNT_VARIANTS: [(u16, u16, u8); 8] = [
    (0x2468, 0, 1),
    (0x2478, 0, 1),
    (0x2468, 1, 1),
    (0x1234, 0, 1),
    (0x2478, 2, 1),
    (0x2468, 0, 0),
    (0x0000, 0, 1),
    (0x2479, 0, 1),
];

fn mount_model(v: &(u16, u16, u8)) -> String {
    let (magic, zonesz, ok) = *v;
    if ok == 0 {
        "R eread".into()
    } else if magic == 0x2468 && zonesz == 0 {
        "R ok16".into()
    } else if magic == 0x2478 && zonesz == 0 {
        "R ok32".into()
    } else {
        "R enofs".into()
    }
}

/// (m0, m1, unit) per kind-2 variant.
pub const UNIT_VARIANTS: [(u16, u16, u16); 8] = [
    (0x42, 0x59, 5),
    (0x42, 0x59, 1),
    (0x00, 0x59, 5),
    (0x42, 0x59, 9),
    (0x42, 0x59, 0),
    (0x42, 0x00, 8),
    (0x42, 0x59, 8),
    (0x43, 0x59, 3),
];

fn unit_model(v: &(u16, u16, u16)) -> String {
    let sp = if v.0 == 0x42 && v.1 == 0x59 && (1..=8).contains(&v.2) { v.2 } else { 1 };
    format!("R {sp}")
}

fn tok(s: &str, i: usize) -> &str {
    s.split_whitespace().nth(i).unwrap_or("")
}

fn signature_for(inp: &BasInput, expected: &str, actual: &str) -> &'static str {
    match inp.kind {
        0 => {
            let exp_n: u16 = tok(expected, 1).parse().unwrap_or(0);
            let act_n: u16 = tok(actual, 1).parse().unwrap_or(0);
            if act_n == 0 && exp_n > 0 {
                "bas:write-order"
            } else if exp_n == 128 {
                "bas:ceiling"
            } else if act_n == 128 {
                "bas:alias-wrap"
            } else if act_n == 0 {
                "bas:write-order"
            } else {
                "bas:count"
            }
        }
        1 => match inp.a {
            0 | 1 => "bas:magic-dirsize",
            2 | 4 => "bas:zone-check",
            5 => "bas:read-fail",
            _ => "bas:magic-accept",
        },
        _ => {
            if tok(actual, 1) == "9" {
                "bas:unit-range"
            } else if tok(actual, 1) == "0" {
                "bas:unit-fallback"
            } else if inp.a == 5 {
                "bas:unit-magic"
            } else {
                "bas:unit-fallback"
            }
        }
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct BasRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &BasCase, mode: BasMut) -> Result<BasRun, String> {
    if !pins_ok() {
        return Ok(BasRun { passed: false, failure_signature: Some("bas:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let p = BANK_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("C {p}\n"));
                expected.push(count_model(p));
            }
            1 => {
                let v = MOUNT_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("M {} {} {}\n", v.0, v.1, v.2));
                expected.push(mount_model(&v));
            }
            _ => {
                let v = UNIT_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("U {} {} {}\n", v.0, v.1, v.2));
                expected.push(unit_model(&v));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-bas-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(BasRun { passed: false, failure_signature: Some("bas:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_BAS_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("BAS MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp, e, a).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("bas:count".into());
    }
    Ok(BasRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_bas(case: &BasCase, mode: BasMut) -> Result<BasRun, String> {
    run_case(case, mode)
}

pub fn run_bas_clean(case: &BasCase, _mutate: bool) -> Result<BasRun, String> {
    run_case(case, BasMut::Clean)
}

pub fn bas_witness_case() -> BasCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 6, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (0, 0, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (1, 3, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 3, 0, 0, 0),
        (0, 3, 0, 0, 0),
        (1, 2, 0, 0, 0),
        (1, 5, 0, 0, 0),
        (2, 5, 0, 0, 0),
        (0, 5, 0, 0, 0),
    ];
    BasCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| BasInput { kind, a, b, c, d }).collect(),
    }
}

pub const BAS_MAX: usize = BAS_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = bas_witness_case();
        assert!(case.in_support());
        let r = run_bas(&case, BasMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = bas_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in BAS_MUTATIONS {
            let r = run_bas(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 6, "distinct signatures: {sigs:?}");
    }
}

