//! ROCK Slice 53 `bye_root_handoff` (A2-1313): pin the A2-1294 /
//! A2-1303 (`34004495`, read-only sibling `a2-1303`) `bye -u <unit>`
//! non-unit-1 SmartPort root propagation HOST-side. Slice 50
//! (`bye_unit_handoff`) already pins the bye.s CLI, the
//! `PRC_BYE_UNIT` gate, and the `$03E0` handoff against a2-1294;
//! the a2-1303 folded tree carries the identical contract with the
//! patch renumbered 0035 -> 0036 (identical bytes) and this slice
//! pins that revision plus the propagation slice 50 does not:
//! stage1 stores the selected unit into `BI_UNIT` (`BOOTINFO+11`),
//! clears the handoff magic, and a2boot stage 2 boots its root
//! from `sp_unit = BI[BI_UNIT]` instead of hardcoding unit 1. The
//! driver host-transcribes stage1 selection, the BI_UNIT store,
//! the stage2 read unit, and the CLI-to-root end-to-end result;
//! independent Rust models predict all three.

use crate::case::{BrhCase, BrhInput, BRH_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const HANDOFF_H_SHA: &str = "2849cbff93ff17b62537615b4fa19f48f5038d5719a7b188839333103b2229d7";
const STAGE1_SHA: &str = "1cc6bd111aca82561e1e53e01803a8ed1564331579247947012304c2b90d6f90";
const A2BOOT_H_SHA: &str = "d33c8e8680c8b32aa1c67c458fcb2c6ee21dd9dfef1a18ff86c2e89c5fe6264b";
const MAIN_C_SHA: &str = "ad30b98eb60627fd0c5f417ffaab754913cdca977da8e519dd7e3da2ec459fdf";
const PATCH_SHA: &str = "b36248ce97da31b9f9de356cdd03f47be701c4104571b06483bc3cbb991f3cf9";
const PATCH_RELS: [&str; 2] = [
    "os/maux/direct/kernel/0036-A2-1294-bye-unit-chainboot.patch",
    "os/maux/direct/kernel/0035-A2-1294-bye-unit-chainboot.patch",
];

pub const BRH_REV: &str = "340044955f3dc1edb4376cc8a78495ee2980c10d";

fn brh_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "os/maux/a2boot/handoff.h", sha: HANDOFF_H_SHA },
        PinFile { rel: "os/maux/a2boot/stage1.S", sha: STAGE1_SHA },
        PinFile { rel: "os/maux/a2boot/a2boot.h", sha: A2BOOT_H_SHA },
        PinFile { rel: "os/maux/a2boot/main.c", sha: MAIN_C_SHA },
        PinFile { rel: "os/maux/direct/kernel/0036-A2-1294-bye-unit-chainboot.patch", sha: PATCH_SHA },
    ]
}

/// Resolve the pinned A2-1303 tree (`$A2_BYE_ROOT_TREE`, sibling
/// `a2-1303`, then root), falling back to pin_tree git-object
/// materialization at `BRH_REV` (A2-1545; the sibling worktree may
/// be a dangling symlink after cleanup churn).
pub fn brh_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_BYE_ROOT_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1303"));
    }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, BRH_REV, &brh_files())
}

fn patch_bytes(tree: &Path) -> Vec<u8> {
    for rel in PATCH_RELS {
        let b = std::fs::read(tree.join(rel)).unwrap_or_default();
        if !b.is_empty() {
            return b;
        }
    }
    Vec::new()
}

/// Fail-closed source pins against the pinned A2-1303 bytes.
pub fn brh_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (h, s, ah, mc) = (
        rd("os/maux/a2boot/handoff.h"),
        rd("os/maux/a2boot/stage1.S"),
        rd("os/maux/a2boot/a2boot.h"),
        rd("os/maux/a2boot/main.c"),
    );
    let patch = patch_bytes(tree);
    let (hs, ss, ahs, mcs, ps) = (
        String::from_utf8_lossy(&h).into_owned(),
        String::from_utf8_lossy(&s).into_owned(),
        String::from_utf8_lossy(&ah).into_owned(),
        String::from_utf8_lossy(&mc).into_owned(),
        String::from_utf8_lossy(&patch).into_owned(),
    );
    vec![
        ("handoff_h_sha", crate::sha256::sha256_hex(&h) == HANDOFF_H_SHA),
        ("stage1_sha", crate::sha256::sha256_hex(&s) == STAGE1_SHA),
        ("a2boot_h_sha", crate::sha256::sha256_hex(&ah) == A2BOOT_H_SHA),
        ("main_c_sha", crate::sha256::sha256_hex(&mc) == MAIN_C_SHA),
        ("patch_sha", crate::sha256::sha256_hex(&patch) == PATCH_SHA),
        ("handoff_0036_rev", hs.contains("0036-A2-1294-bye-unit-chainboot.patch")),
        ("handoff_addr", hs.contains("#define BYE_HANDOFF       0x03E0")),
        ("handoff_magic", hs.contains("BYE_HANDOFF_M0    0x42") && hs.contains("BYE_HANDOFF_M1    0x59")),
        ("handoff_unit_off", hs.contains("#define BYE_HANDOFF_UNIT  0x03E2")),
        ("handoff_max8", hs.contains("#define BYE_HANDOFF_MAX   8")),
        ("stage1_magic0", ss.contains("cmp     #BYE_HANDOFF_M0")),
        ("stage1_magic1", ss.contains("cmp     #BYE_HANDOFF_M1")),
        ("stage1_range", ss.contains("cmp     #BYE_HANDOFF_MAX+1")),
        ("stage1_params", ss.contains("sta     params_unit")),
        ("stage1_clear", ss.contains("sta     BYE_HANDOFF+1")),
        ("stage1_bi_unit", ss.contains("sta     BOOTINFO+11     ; BI_UNIT")),
        ("a2boot_h_bi_unit", ahs.contains("#define BI_UNIT       11")),
        ("main_sp_unit", mcs.contains("sp_unit = BI[BI_UNIT];")),
        ("main_print_unit", mcs.contains("print_num(BI[BI_UNIT]);")),
        ("patch_gate9", ps.contains("cmp   #9") && ps.contains("ERR_INVAL")),
        ("patch_writes_handoff", ps.contains("sta   HANDOFF+2") && ps.contains("#HANDOFF_0") && ps.contains("#HANDOFF_1")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| brh_tree().map(|t| brh_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the host driver transcription (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum BrhMut {
    Clean,
    BiStoreOne,
    SpHardcode1,
    NoFallbackZero,
    MagicM1Skip,
    RangeSkip,
    ClearSkip,
    ReadRotate,
    E2eRejectBoots,
    E2eBareUnit2,
    E2eDigitBase,
}

pub const BRH_MUTATIONS: [BrhMut; 10] = [
    BrhMut::BiStoreOne,
    BrhMut::SpHardcode1,
    BrhMut::NoFallbackZero,
    BrhMut::MagicM1Skip,
    BrhMut::RangeSkip,
    BrhMut::ClearSkip,
    BrhMut::ReadRotate,
    BrhMut::E2eRejectBoots,
    BrhMut::E2eBareUnit2,
    BrhMut::E2eDigitBase,
];

impl BrhMut {
    fn tag(self) -> &'static str {
        match self {
            BrhMut::Clean => "clean",
            BrhMut::BiStoreOne => "bi-store-one",
            BrhMut::SpHardcode1 => "sp-hardcode1",
            BrhMut::NoFallbackZero => "no-fallback-zero",
            BrhMut::MagicM1Skip => "magic-m1-skip",
            BrhMut::RangeSkip => "range-skip",
            BrhMut::ClearSkip => "clear-skip",
            BrhMut::ReadRotate => "read-rotate",
            BrhMut::E2eRejectBoots => "e2e-reject-boots",
            BrhMut::E2eBareUnit2 => "e2e-bare-unit2",
            BrhMut::E2eDigitBase => "e2e-digit-base",
        }
    }
    fn index(self) -> usize {
        match self {
            BrhMut::Clean => 0,
            BrhMut::BiStoreOne => 1,
            BrhMut::SpHardcode1 => 2,
            BrhMut::NoFallbackZero => 3,
            BrhMut::MagicM1Skip => 4,
            BrhMut::RangeSkip => 5,
            BrhMut::ClearSkip => 6,
            BrhMut::ReadRotate => 7,
            BrhMut::E2eRejectBoots => 8,
            BrhMut::E2eBareUnit2 => 9,
            BrhMut::E2eDigitBase => 10,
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

/// Host transcription of stage1 handoff selection + BI_UNIT store
/// + main.c `sp_unit = BI[BI_UNIT]`, stage2 read unit, and the
/// bye CLI -> root unit end-to-end result. Ops on stdin:
///   P <m0> <m1> <unit> -> R <sel> <bi> <sp> <m0after>
///   D <sel>            -> R <read_unit>
///   E <code>           -> R <boot|exit> <root>
const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* stage1.S: valid magic+unit selects it (params_unit), else the
 * unit-1 default; BI_UNIT stores it; magic cleared every entry. */
static void op_prop(int m0, int m1, int unit){
    int sel = 1;
    if (m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 8) sel = unit; /* brh-select */
    int bi = sel;                          /* brh-bi-store */
    int sp = bi;                           /* brh-sp-unit */
    int m0a = 0;                           /* brh-clear-magic */
    /* brh-fallback-slot */
    printf("R %d %d %d %d\n", sel, bi, sp, m0a);
}
/* stage 2 reads every block from sp_unit (= BI[BI_UNIT]). */
static void op_read(int sel){
    int rd = sel;                          /* brh-read-unit */
    printf("R %d\n", rd);
}
/* bye CLI -> root: bare/path write no handoff (stage1 fallback
 * unit 1), -u N boots unit N, malformed/out-of-range exits. */
static void op_e2e(int code){
    if (code == 4 || code == 5) { printf("R exit 0\n"); return; } /* brh-e2e-reject */
    int root = 1;                          /* brh-e2e-bare */
    if (code == 1) root = 1;
    else if (code == 2) root = 8;
    else if (code == 3) root = 3;          /* brh-e2e-digit */
    else if (code == 6) root = 5;
    printf("R boot %d\n", root);
}
int main(void){
    static char linebuf[4096];
    while (fgets(linebuf, sizeof linebuf, stdin)) {
        char op[8]={0};
        if (sscanf(linebuf, "%7s", op) != 1) continue;
        if (!strcmp(op,"P")) {
            int a=0,b=0,c=0; sscanf(linebuf, "%*s %d %d %d", &a,&b,&c); op_prop(a,b,c);
        } else if (!strcmp(op,"D")) {
            int a=0; sscanf(linebuf, "%*s %d", &a); op_read(a);
        } else if (!strcmp(op,"E")) {
            int a=0; sscanf(linebuf, "%*s %d", &a); op_e2e(a);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: BrhMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-brh-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut src = DRIVER_C.to_string();
    match mode {
        BrhMut::Clean => {}
        BrhMut::BiStoreOne => src = patch(&src, "int bi = sel;                          /* brh-bi-store */",
            "int bi = 1; /* A2-1313 mutation */", "BiStoreOne")?,
        BrhMut::SpHardcode1 => src = patch(&src, "int sp = bi;                           /* brh-sp-unit */",
            "int sp = 1; /* A2-1313 mutation */", "SpHardcode1")?,
        BrhMut::NoFallbackZero => src = patch(&src, "    /* brh-fallback-slot */",
            "    if (!(m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 8)) { sel = 0; bi = 0; sp = 0; } /* A2-1313 mutation */", "NoFallbackZero")?,
        BrhMut::MagicM1Skip => src = patch(&src, "if (m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 8) sel = unit; /* brh-select */",
            "if (m0 == 0x42 && unit >= 1 && unit <= 8) sel = unit; /* A2-1313 mutation */", "MagicM1Skip")?,
        BrhMut::RangeSkip => src = patch(&src, "if (m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 8) sel = unit; /* brh-select */",
            "if (m0 == 0x42 && m1 == 0x59 && unit >= 1 && unit <= 9) sel = unit; /* A2-1313 mutation */", "RangeSkip")?,
        BrhMut::ClearSkip => src = patch(&src, "int m0a = 0;                           /* brh-clear-magic */",
            "int m0a = m0; /* A2-1313 mutation */", "ClearSkip")?,
        BrhMut::ReadRotate => src = patch(&src, "int rd = sel;                          /* brh-read-unit */",
            "int rd = sel % 8 + 1; /* A2-1313 mutation */", "ReadRotate")?,
        BrhMut::E2eRejectBoots => src = patch(&src, "if (code == 4 || code == 5) { printf(\"R exit 0\\n\"); return; } /* brh-e2e-reject */",
            "if (code == 4 || code == 5) { printf(\"R boot 1\\n\"); return; } /* A2-1313 mutation */", "E2eRejectBoots")?,
        BrhMut::E2eBareUnit2 => src = patch(&src, "    int root = 1;                          /* brh-e2e-bare */",
            "    int root = (code == 0) ? 2 : 1; /* A2-1313 mutation */", "E2eBareUnit2")?,
        BrhMut::E2eDigitBase => src = patch(&src, "else if (code == 3) root = 3;          /* brh-e2e-digit */",
            "else if (code == 3) root = 4; /* A2-1313 mutation */", "E2eDigitBase")?,
    }
    std::fs::write(dir.join("driver.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("brh_driver");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc bye_root_handoff ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: BrhMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the A2-1303 spec) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

/// (m0, m1, unit) per kind-0 variant.
pub const PROP_VARIANTS: [(u16, u16, u16); 8] = [
    (0x42, 0x59, 5),
    (0x42, 0x59, 1),
    (0x00, 0x59, 5),
    (0x42, 0x59, 9),
    (0x42, 0x59, 0),
    (0x42, 0x00, 8),
    (0x42, 0x59, 8),
    (0x43, 0x59, 3),
];

fn valid(v: &(u16, u16, u16)) -> bool {
    v.0 == 0x42 && v.1 == 0x59 && (1..=8).contains(&v.2)
}

fn prop_model(v: &(u16, u16, u16)) -> String {
    let sel = if valid(v) { v.2 } else { 1 };
    format!("R {sel} {sel} {sel} 0")
}

/// kind-2 CLI codes: 0 bare, 1 -u1, 2 -u8, 3 -u3, 4 reject-range,
/// 5 reject-spelling, 6 -u5, 7 path form.
fn e2e_model(code: u8) -> String {
    match code {
        4 | 5 => "R exit 0".into(),
        2 => "R boot 8".into(),
        3 => "R boot 3".into(),
        6 => "R boot 5".into(),
        _ => "R boot 1".into(),
    }
}

fn tok(s: &str, i: usize) -> &str {
    s.split_whitespace().nth(i).unwrap_or("")
}

fn signature_for(inp: &BrhInput, expected: &str, actual: &str) -> &'static str {
    match inp.kind {
        0 => {
            let v = PROP_VARIANTS[(inp.a % 8) as usize];
            if tok(actual, 3) != tok(expected, 3) && tok(actual, 2) == tok(expected, 2) {
                "buh:root-hardcode"
            } else if tok(actual, 4) != tok(expected, 4)
                && tok(actual, 1) == tok(expected, 1)
                && tok(actual, 2) == tok(expected, 2)
                && tok(actual, 3) == tok(expected, 3)
            {
                "buh:prop-clear"
            } else if tok(actual, 2) != tok(expected, 2) {
                if valid(&v) {
                    "buh:bi-store"
                } else {
                    "buh:fallback-prop"
                }
            } else {
                match inp.a {
                    5 => "buh:magic-prop",
                    3 => "buh:range-prop",
                    _ => "buh:fallback-prop",
                }
            }
        }
        1 => "buh:read-unit",
        _ => match inp.a {
            4 | 5 => "buh:e2e-reject",
            0 => "buh:e2e-bare",
            _ => "buh:e2e-unit",
        },
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct BrhRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &BrhCase, mode: BrhMut) -> Result<BrhRun, String> {
    if !pins_ok() {
        return Ok(BrhRun { passed: false, failure_signature: Some("buh:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let v = PROP_VARIANTS[(inp.a % 8) as usize];
                input.push_str(&format!("P {} {} {}\n", v.0, v.1, v.2));
                expected.push(prop_model(&v));
            }
            1 => {
                let sel = inp.a as u16 % 8 + 1;
                input.push_str(&format!("D {sel}\n"));
                expected.push(format!("R {sel}"));
            }
            _ => {
                input.push_str(&format!("E {}\n", inp.a % 8));
                expected.push(e2e_model(inp.a % 8));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-brh-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(BrhRun { passed: false, failure_signature: Some("buh:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_BRH_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("BRH MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp, e, a).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("buh:fallback-prop".into());
    }
    Ok(BrhRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_brh(case: &BrhCase, mode: BrhMut) -> Result<BrhRun, String> {
    run_case(case, mode)
}

pub fn run_brh_clean(case: &BrhCase, _mutate: bool) -> Result<BrhRun, String> {
    run_case(case, BrhMut::Clean)
}

pub fn brh_witness_case() -> BrhCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 0, 0, 0, 0),
        (1, 4, 0, 0, 0),
        (2, 3, 0, 0, 0),
        (0, 2, 0, 0, 0),
        (0, 5, 0, 0, 0),
        (0, 3, 0, 0, 0),
        (2, 4, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (2, 1, 0, 0, 0),
        (0, 4, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (2, 7, 0, 0, 0),
    ];
    BrhCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| BrhInput { kind, a, b, c, d }).collect(),
    }
}

pub const BRH_MAX: usize = BRH_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = brh_witness_case();
        assert!(case.in_support());
        let r = run_brh(&case, BrhMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = brh_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in BRH_MUTATIONS {
            let r = run_brh(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}

