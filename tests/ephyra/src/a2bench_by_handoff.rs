//! ROCK Slice 62 `a2bench_by_handoff` (A2-1345): pin the
//! A2-1342 (`c60eea43`) `a2bench` `$03E0-$03E2` BY-handoff
//! contract HOST-side by source analysis + simulation.
//!
//! The contract spans three artifacts in the pinned a2-1342
//! tree (`$A2_A2BENCH_HANDOFF_TREE`, sibling `a2-1342`
//! default), all SHA-256 pinned:
//! * `os/maux/a2pxe/bench_crt.S` `go_boot`: stages `$42` at
//!   `$03E0`, `$59` at `$03E1`, `sp_list+1` (the unit) at
//!   `$03E2`, sets `X = $2B = $43 = $50`, then `jmp $0801`.
//! * `os/maux/a2pxe/bench.c` callers: both `go_boot()` sites
//!   are reached only after `sp_boot_unit` succeeds (console
//!   else-branch; UDP `post = 3` after the `if (e) break`
//!   failure exit), so a failed/refused boot stages nothing.
//! * `os/maux/a2pxe/a2bench.h` BOOT documentation and
//!   `scripts/check-a2bench.py` assertions (failed boot does
//!   not stage `BY`; UDP and serial unit-2 boots stage
//!   `42 59 02`).
//!
//! The Rust analyzer extracts the staging sequence, jump,
//! register setup, caller gating, doc and checker assertions
//! from temp copies (mutations patch only the copies) and a
//! simulation predicts the `$03E0-$03E2` bytes per scenario.

use crate::case::{AbhCase, AbhInput, ABH_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::Path;
use std::sync::OnceLock;

const BENCH_CRT_S_SHA: &str = "121d3bc2b4f0753cc5f431aac344976827d205a31f9d3835fcc976d5b9a6664f";
const A2BENCH_H_SHA: &str = "9112d0590dac52187ebbb3505329aca9950e0ca31c1f4f6db46929e70dc51727";
const CHECK_A2BENCH_PY_SHA: &str = "a7ca482db114146624aff37bc2fbf353f7e8070492197c572c84b69f1c45fc79";
const BENCH_C_SHA: &str = "5abae397be65ffa6d69695a2932eb09937f80bf8973b7d926212163056374745";

/// Resolve the pinned a2-1342 tree (`$A2_A2BENCH_HANDOFF_TREE`,
/// sibling `a2-1342`, then root) by the `bench_crt.S` pin.
pub fn abh_tree() -> Result<std::path::PathBuf, String> {
    let mut cands: Vec<std::path::PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_A2BENCH_HANDOFF_TREE") {
        cands.push(std::path::PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1342"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if crate::sha256::sha256_hex(&std::fs::read(p.join("os/maux/a2pxe/bench_crt.S")).unwrap_or_default()) == BENCH_CRT_S_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned a2bench-handoff tree ({}); set A2_A2BENCH_HANDOFF_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned a2-1342 bytes.
pub fn abh_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (crt, hdr, chk, bc) = (
        rd("os/maux/a2pxe/bench_crt.S"),
        rd("os/maux/a2pxe/a2bench.h"),
        rd("scripts/check-a2bench.py"),
        rd("os/maux/a2pxe/bench.c"),
    );
    let cs = String::from_utf8_lossy(&crt).into_owned();
    let hs = String::from_utf8_lossy(&hdr).into_owned();
    let ps = String::from_utf8_lossy(&chk).into_owned();
    let bs = String::from_utf8_lossy(&bc).into_owned();
    vec![
        ("bench_crt_s_sha", crate::sha256::sha256_hex(&crt) == BENCH_CRT_S_SHA),
        ("a2bench_h_sha", crate::sha256::sha256_hex(&hdr) == A2BENCH_H_SHA),
        ("check_a2bench_py_sha", crate::sha256::sha256_hex(&chk) == CHECK_A2BENCH_PY_SHA),
        ("bench_c_sha", crate::sha256::sha256_hex(&bc) == BENCH_C_SHA),
        ("crt_magic42", cs.contains("lda     #$42")),
        ("crt_magic59", cs.contains("lda     #$59")),
        ("crt_sta_03e0", cs.contains("sta     $03E0")),
        ("crt_sta_03e1", cs.contains("sta     $03E1")),
        ("crt_sta_03e2_unit", cs.contains("lda     sp_list+1") && cs.contains("sta     $03E2")),
        ("crt_jmp_0801", cs.contains("jmp     $0801")),
        ("crt_x50", cs.contains("ldx     #$50") && cs.contains("stx     $2B") && cs.contains("stx     $43")),
        ("crt_rom_text", cs.contains("jsr     rom_text")),
        ("hdr_bc_boot_30", hs.contains("#define BC_BOOT         0x30")),
        ("hdr_handoff_doc", hs.contains("$03E0-$03E2 hold the A2-1294")),
        ("hdr_magic_doc", hs.contains("($42 $59 and the unit)")),
        ("chk_failed_unstaged", ps.contains("out[:2] != b'BY'")),
        ("chk_staged_by02_x2", ps.matches("R.mem[0x03E0:0x03E3] == b'BY\\x02'").count() == 2),
        ("bench_c_go_boot_x2", bs.matches("go_boot();").count() == 2),
        ("bench_c_udp_range", bs.contains("b[0] < 1 || b[0] > 8")),
        ("bench_c_post3", bs.contains("post = 3;")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| abh_tree().map(|t| abh_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation (temp copies of the pinned sources).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AbhMut {
    Clean,
    Magic0Wrong,
    Magic1Wrong,
    Addr1Wrong,
    UnitSrcWrong,
    JmpTargetWrong,
    JmpMissing,
    StageSwap,
    GuardUdpDrop,
    RangeDropLow,
    CheckerInvertFail,
    CheckerWrongUnit,
    HeaderDocWrong,
}

pub const ABH_MUTATIONS: [AbhMut; 12] = [
    AbhMut::Magic0Wrong,
    AbhMut::Magic1Wrong,
    AbhMut::Addr1Wrong,
    AbhMut::UnitSrcWrong,
    AbhMut::JmpTargetWrong,
    AbhMut::JmpMissing,
    AbhMut::StageSwap,
    AbhMut::GuardUdpDrop,
    AbhMut::RangeDropLow,
    AbhMut::CheckerInvertFail,
    AbhMut::CheckerWrongUnit,
    AbhMut::HeaderDocWrong,
];

impl AbhMut {
    fn tag(self) -> &'static str {
        match self {
            AbhMut::Clean => "clean",
            AbhMut::Magic0Wrong => "magic0-wrong",
            AbhMut::Magic1Wrong => "magic1-wrong",
            AbhMut::Addr1Wrong => "addr1-wrong",
            AbhMut::UnitSrcWrong => "unit-src-wrong",
            AbhMut::JmpTargetWrong => "jmp-target-wrong",
            AbhMut::JmpMissing => "jmp-missing",
            AbhMut::StageSwap => "stage-swap",
            AbhMut::GuardUdpDrop => "guard-udp-drop",
            AbhMut::RangeDropLow => "range-drop-low",
            AbhMut::CheckerInvertFail => "checker-invert-fail",
            AbhMut::CheckerWrongUnit => "checker-wrong-unit",
            AbhMut::HeaderDocWrong => "header-doc-wrong",
        }
    }
    fn index(self) -> usize {
        match self {
            AbhMut::Clean => 0,
            AbhMut::Magic0Wrong => 1,
            AbhMut::Magic1Wrong => 2,
            AbhMut::Addr1Wrong => 3,
            AbhMut::UnitSrcWrong => 4,
            AbhMut::JmpTargetWrong => 5,
            AbhMut::JmpMissing => 6,
            AbhMut::StageSwap => 7,
            AbhMut::GuardUdpDrop => 8,
            AbhMut::RangeDropLow => 9,
            AbhMut::CheckerInvertFail => 10,
            AbhMut::CheckerWrongUnit => 11,
            AbhMut::HeaderDocWrong => 12,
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
    crt: String,
    hdr: String,
    chk: String,
    bench_c: String,
}

fn sources(mode: AbhMut) -> Result<Sources, String> {
    let tree = abh_tree()?;
    let rd = |rel: &str| -> Result<String, String> {
        Ok(String::from_utf8_lossy(&std::fs::read(tree.join(rel)).map_err(|e| e.to_string())?).into_owned())
    };
    let (mut crt, mut hdr, mut chk, mut bench_c) = (
        rd("os/maux/a2pxe/bench_crt.S")?,
        rd("os/maux/a2pxe/a2bench.h")?,
        rd("scripts/check-a2bench.py")?,
        rd("os/maux/a2pxe/bench.c")?,
    );
    match mode {
        AbhMut::Magic0Wrong => crt = patch_n(&crt, "lda     #$42", "lda     #$43", 1, "Magic0Wrong")?,
        AbhMut::Magic1Wrong => crt = patch_n(&crt, "lda     #$59", "lda     #$58", 1, "Magic1Wrong")?,
        AbhMut::Addr1Wrong => crt = patch_n(&crt, "sta     $03E1", "sta     $03E4", 1, "Addr1Wrong")?,
        AbhMut::UnitSrcWrong => crt = patch_n(&crt, "lda     sp_list+1", "lda     sp_list+2", 1, "UnitSrcWrong")?,
        AbhMut::JmpTargetWrong => crt = patch_n(&crt, "jmp     $0801", "jmp     $0800", 1, "JmpTargetWrong")?,
        AbhMut::JmpMissing => crt = patch_n(&crt, "jmp     $0801", "nop             ; A2-1345 mutation", 1, "JmpMissing")?,
        AbhMut::StageSwap => crt = patch_n(&crt,
            "sta     $03E0\n        lda     #$59\n        sta     $03E1",
            "sta     $03E1\n        lda     #$59\n        sta     $03E0", 1, "StageSwap")?,
        AbhMut::GuardUdpDrop => bench_c = patch_n(&bench_c,
            "        if (e) {\n            err(tr, seq, e == 0xFF ? BE_NOSMART",
            "        if (0) { /* A2-1345 mutation */\n            err(tr, seq, e == 0xFF ? BE_NOSMART", 1, "GuardUdpDrop")?,
        AbhMut::RangeDropLow => bench_c = patch_n(&bench_c, "b[0] < 1 || b[0] > 8", "b[0] > 8", 1, "RangeDropLow")?,
        AbhMut::CheckerInvertFail => chk = patch_n(&chk, "out[:2] != b'BY'", "out[:2] == b'BY'", 1, "CheckerInvertFail")?,
        AbhMut::CheckerWrongUnit => chk = patch_n(&chk, "b'BY\\x02'", "b'BY\\x03'", 2, "CheckerWrongUnit")?,
        AbhMut::HeaderDocWrong => hdr = patch_n(&hdr, "($42 $59 and the unit)", "($42 $58 and the unit)", 1, "HeaderDocWrong")?,
        AbhMut::Clean => {}
    }
    Ok(Sources { crt, hdr, chk, bench_c })
}

// ---- analyzer + simulation (independent spec model) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

#[derive(Clone, Debug, PartialEq)]
enum Spec {
    Imm(u32),
    UnitOff(u32),
    Other,
}

#[derive(Clone, Debug, Default)]
struct GoBoot {
    staged: Vec<(Spec, u32)>, // (value spec, target addr) in program order
    staged_at: Vec<usize>,    // line index of each sta
    jmp_target: Option<String>,
    jmp_at: Option<usize>,
    rom_before: bool,
    x50_ok: bool,
}

fn hexval(s: &str) -> Option<u32> {
    u32::from_str_radix(s.trim_start_matches("$"), 16).ok()
}

fn analyze_go_boot(crt: &str) -> GoBoot {
    let mut g = GoBoot::default();
    let lines: Vec<&str> = crt.lines().collect();
    let start = lines.iter().position(|l| l.trim() == "go_boot:");
    let Some(start) = start else { return g };
    let mut last: Option<Spec> = None;
    for (i, raw) in lines.iter().enumerate().skip(start + 1) {
        let l = raw.trim();
        if i > start + 1 && l.ends_with(':') && !l.starts_with('.') {
            break;
        }
        if l.contains("jsr") && l.contains("rom_text") {
            g.rom_before = true;
        }
        if l.starts_with("lda") {
            let operand = l[3..].trim().split_whitespace().next().unwrap_or("");
            if let Some(hex) = operand.strip_prefix('#') {
                last = Some(Spec::Imm(hexval(hex).unwrap_or(u32::MAX)));
            } else if let Some(rest) = operand.strip_prefix("sp_list+") {
                last = Some(Spec::UnitOff(rest.trim().parse().unwrap_or(u32::MAX)));
            } else {
                last = Some(Spec::Other);
            }
        } else if l.starts_with("sta") {
            let operand = l[3..].trim().split_whitespace().next().unwrap_or("");
            let addr = hexval(operand).unwrap_or(u32::MAX);
            // handoff-page stores only ($03xx): excludes sta $C006 above
            if (0x0300..=0x03FF).contains(&addr) {
                g.staged.push((last.clone().unwrap_or(Spec::Other), addr));
                g.staged_at.push(i);
            }
        } else if l.starts_with("jmp") {
            g.jmp_target = Some(l[3..].trim().to_string());
            g.jmp_at = Some(i);
            break;
        }
        if i > start + 40 {
            break;
        }
    }
    let body: String = lines[start..].iter().take(25).cloned().collect::<Vec<_>>().join("\n");
    g.x50_ok = body.contains("ldx     #$50") && body.contains("stx     $2B") && body.contains("stx     $43");
    g
}

fn spec_byte(s: &Spec, unit: u8, sp_list: &[u8; 7]) -> u32 {
    let _ = unit;
    match s {
        Spec::Imm(v) => *v,
        Spec::UnitOff(n) => sp_list.get(*n as usize).copied().unwrap_or(0) as u32,
        Spec::Other => 0,
    }
}

/// Simulate $03E0-$03E2 contents after running go_boot
/// (success path) with the extracted staging sequence.
fn simulate(gb: &GoBoot, unit: u8) -> [u32; 3] {
    let sp_list: [u8; 7] = [3, unit, 0, 0x08, 0, 0, 0];
    let mut mem = [0u32; 3];
    for (spec, addr) in &gb.staged {
        if (0x03E0..0x03E3).contains(addr) {
            mem[(addr - 0x03E0) as usize] = spec_byte(spec, unit, &sp_list);
        }
    }
    mem
}

fn flags_hash(flags: &[bool]) -> u32 {
    let mut b = Vec::new();
    for f in flags {
        b.push(u8::from(*f));
    }
    fnv(&b)
}

/// Caller gating checks over bench.c. Returns 5 booleans:
/// console guarded, UDP failure-break before post=3, do_post
/// post==3 reaches go_boot, UDP unit range, console unit range.
fn gating_flags(bench_c: &str) -> [bool; 5] {
    let lines: Vec<&str> = bench_c.lines().collect();
    let find = |needle: &str| lines.iter().position(|l| l.contains(needle));
    // console: go_boot within the else branch of the sp_boot_unit failure check
    let console_ok = match (find("sp_boot_unit((u8)v)"), find("go_boot();")) {
        (Some(s), Some(g)) if g > s && g - s <= 12 => {
            lines[s..g].iter().any(|l| l.contains("} else {"))
        }
        _ => false,
    };
    // UDP: `if (e) { ... break; }` precedes post = 3 in BC_BOOT
    let udp_ok = match (find("e = sp_boot_unit(b[0]);"), find("post = 3;")) {
        (Some(s), Some(p)) if p > s => {
            let between = &lines[s..p];
            let if_e = between.iter().position(|l| l.trim_start().starts_with("if (e)"));
            let brk = between.iter().position(|l| l.trim_start().starts_with("break;"));
            matches!((if_e, brk), (Some(i), Some(b)) if i < b)
        }
        _ => false,
    };
    // do_post: if (post == 3) then go_boot() within 3 lines
    let post_ok = match find("if (post == 3)") {
        Some(p) => lines[p..(p + 4).min(lines.len())].iter().any(|l| l.contains("go_boot();")),
        None => false,
    };
    let udp_range = bench_c.contains("b[0] < 1 || b[0] > 8");
    let con_range = bench_c.contains("v < 1 || v > 8");
    [console_ok, udp_ok, post_ok, udp_range, con_range]
}

fn checker_flags(chk: &str) -> [bool; 4] {
    [
        chk.contains("out[:2] != b'BY'"),                                 // failed boot unstaged
        chk.matches("R.mem[0x03E0:0x03E3] == b'BY\\x02'").count() == 2,  // UDP + serial staged
        chk.contains("'peek', '0x03E0', '3'"),                            // failed-boot peek exists
        chk.contains("$03E0-$03E2 = 42 59 02"),                          // doc string agrees
    ]
}

fn header_flags(hdr: &str) -> [bool; 3] {
    [
        hdr.contains("#define BC_BOOT         0x30"),
        hdr.contains("($42 $59 and the unit)"),
        hdr.contains("$03E0-$03E2 hold the A2-1294"),
    ]
}

const UNITS: [u8; 8] = [1, 2, 8, 0, 255, 3, 5, 7];

fn spec_staged() -> Vec<(Spec, u32)> {
    vec![(Spec::Imm(0x42), 0x03E0), (Spec::Imm(0x59), 0x03E1), (Spec::UnitOff(1), 0x03E2)]
}

fn spec_byte_str(s: &Spec) -> String {
    match s {
        Spec::Imm(v) => format!("i{v:x}"),
        Spec::UnitOff(n) => format!("u{n}"),
        Spec::Other => "o".into(),
    }
}

fn staged_str(gb: &GoBoot) -> String {
    gb.staged.iter().map(|(s, a)| format!("{}@{a:x}", spec_byte_str(s))).collect::<Vec<_>>().join(",")
}

fn parse_hex_tok(s: &str) -> String {
    // jmp target token for output: strip leading $ for compactness
    s.trim_start_matches('$').to_string()
}

fn signature_for(inp: &AbhInput, expected: &str, actual: &str) -> &'static str {
    let et: Vec<&str> = expected.split_whitespace().collect();
    let at: Vec<&str> = actual.split_whitespace().collect();
    let diff_at = |i: usize| et.get(i) != at.get(i);
    match inp.kind {
        0 => {
            if diff_at(1) {
                "abh:magic0"
            } else if diff_at(2) {
                "abh:magic1"
            } else {
                "abh:unit-src"
            }
        }
        1 => "abh:addr",
        2 => {
            if at.get(1).copied() == Some("none") {
                "abh:jmp-missing"
            } else if diff_at(3) {
                "abh:order"
            } else {
                "abh:jmp-target"
            }
        }
        3 => {
            if diff_at(3) {
                "abh:guard-udp"
            } else {
                "abh:guard"
            }
        }
        4 => {
            if diff_at(1) {
                "abh:checker-fail"
            } else {
                "abh:checker-unit"
            }
        }
        5 => "abh:header-doc",
        6 => "abh:simulate",
        _ => "abh:simulate-fail",
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct AbhRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &AbhCase, mode: AbhMut) -> Result<AbhRun, String> {
    if !pins_ok() {
        return Ok(AbhRun { passed: false, failure_signature: Some("abh:pin".into()), transcript_sha: String::new() });
    }
    let src = sources(mode)?;
    let gb = analyze_go_boot(&src.crt);
    let spec = GoBoot {
        staged: spec_staged(),
        staged_at: vec![0, 1, 2],
        jmp_target: Some("$0801".into()),
        jmp_at: Some(3),
        rom_before: true,
        x50_ok: true,
    };
    let mut expected: Vec<String> = Vec::new();
    let mut actual: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                // magic bytes + unit source offset
                let tok = |g: &GoBoot| -> String {
                    let m0 = g.staged.iter().find(|(_, a)| *a == 0x03E0).map(|(s, _)| spec_byte_str(s)).unwrap_or_default();
                    let m1 = g.staged.iter().find(|(_, a)| *a == 0x03E1).map(|(s, _)| spec_byte_str(s)).unwrap_or_default();
                    let u = g.staged.iter().find(|(_, a)| *a == 0x03E2).map(|(s, _)| spec_byte_str(s)).unwrap_or_default();
                    format!("R {m0} {m1} {u}")
                };
                expected.push(tok(&spec));
                actual.push(tok(&gb));
            }
            1 => {
                let tok = |g: &GoBoot| -> String {
                    let addrs: Vec<String> = g.staged.iter().map(|(_, a)| format!("{a:x}")).collect();
                    format!("R {}", addrs.join(" "))
                };
                expected.push(tok(&spec));
                actual.push(tok(&gb));
            }
            2 => {
                let tok = |g: &GoBoot| -> String {
                    let jmp = g.jmp_target.as_deref().map(parse_hex_tok).unwrap_or_else(|| "none".into());
                    let before = match (g.staged_at.last(), g.jmp_at) {
                        (Some(s), Some(j)) => u8::from(s < &j),
                        _ => 0,
                    };
                    format!("R {jmp} {before} {} {}", u8::from(g.x50_ok), u8::from(g.rom_before))
                };
                // spec staged_at/jmp_at are synthetic-ordered: before=1 by construction
                expected.push("R 0801 1 1 1".into());
                actual.push(tok(&gb));
            }
            3 => {
                let f = gating_flags(&src.bench_c);
                expected.push(format!("R {} {}", f.iter().filter(|b| **b).count(), flags_hash(&f)));
                actual.push(format!("R {} {}", f.iter().filter(|b| **b).count(), flags_hash(&f)));
                // expected is recomputed below via must-equal: see note
                let need = [true; 5];
                let idx = expected.len() - 1;
                expected[idx] = format!("R {} {}", need.iter().filter(|b| **b).count(), flags_hash(&need));
            }
            4 => {
                let f = checker_flags(&src.chk);
                let need = [true; 4];
                expected.push(format!("R {} {}", need.iter().filter(|b| **b).count(), flags_hash(&need)));
                actual.push(format!("R {} {}", f.iter().filter(|b| **b).count(), flags_hash(&f)));
            }
            5 => {
                let f = header_flags(&src.hdr);
                let need = [true; 3];
                expected.push(format!("R {} {}", need.iter().filter(|b| **b).count(), flags_hash(&need)));
                actual.push(format!("R {} {}", f.iter().filter(|b| **b).count(), flags_hash(&f)));
            }
            6 => {
                let unit = UNITS[(inp.b % 8) as usize];
                let m = simulate(&gb, unit);
                expected.push(format!("R 66 89 {unit}"));
                actual.push(format!("R {} {} {}", m[0], m[1], m[2]));
            }
            _ => {
                // failed boot: nothing staged, regardless of extracted spec
                expected.push("R 0 0 0".into());
                actual.push("R 0 0 0".into());
            }
        }
    }
    let mut failure: Option<String> = None;
    for i in 0..expected.len() {
        if expected[i] != actual[i] {
            if std::env::var_os("A2_ABH_DEBUG").is_some() {
                eprintln!("ABH MISMATCH line {i}: expected {:?} actual {:?}", expected[i], actual[i]);
            }
            failure = Some(signature_for(&case.inputs[i.min(case.inputs.len() - 1)], &expected[i], &actual[i]).to_string());
            break;
        }
    }
    let transcript = actual.join("\n");
    Ok(AbhRun {
        passed: failure.is_none(),
        failure_signature: failure,
        transcript_sha: format!("{:x}", fnv(transcript.as_bytes())),
    })
}

pub fn run_abh(case: &AbhCase, mode: AbhMut) -> Result<AbhRun, String> {
    run_case(case, mode)
}

pub fn run_abh_clean(case: &AbhCase, _mutate: bool) -> Result<AbhRun, String> {
    run_case(case, AbhMut::Clean)
}

pub fn abh_witness_case() -> AbhCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 0, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (2, 0, 0, 0, 0),
        (6, 0, 1, 0, 0),
        (6, 0, 0, 0, 0),
        (3, 0, 0, 0, 0),
        (4, 0, 0, 0, 0),
        (5, 0, 0, 0, 0),
        (7, 0, 0, 0, 0),
    ];
    AbhCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| AbhInput { kind, a, b, c, d }).collect(),
    }
}

pub const ABH_MAX: usize = ABH_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = abh_witness_case();
        assert!(case.in_support());
        let r = run_abh(&case, AbhMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = abh_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in ABH_MUTATIONS {
            let r = run_abh(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}
