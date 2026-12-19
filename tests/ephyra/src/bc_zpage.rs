//! ROCK-P2 Slice 25 `bc_zpage` (A2-1208): the A2-1200 `BC_ZPAGE`
//! stride-32 `stz abs,x` 256-byte zero-page fill, run under `a2emu65`
//! with a randomized destination page, a host-filled dirty pattern over
//! the whole `$0800..$0AFF` window and 16 guard sentinels on either side
//! of the page.
//!
//! The fixture transcribes `PRC_ZERO_PG -> BankCopyZ -> BC_ZPAGE ->
//! BC_RESTORE` from the read-only A2-1200 kernel (`$A2_BCZ_BUILD_DIR`,
//! sibling `a2-1200/build/direct` default) and its equates are resolved
//! from that build's Merlin listing, so the exercised addresses are the
//! production ones. The `c32_body_start..c32_body_end` bytes are
//! byte-compared with the listing's `BC_ZFILL` loop, so the fill that
//! runs is the production fill.
//!
//! Checks: `halt` (the run reached the halt page), `guard` (every byte
//! outside the page, including the 16 before/after sentinels, is
//! unchanged), `page` (all 256 bytes zero), `regs` (the ABI: Y, I and D
//! preserved, and the documented post-state A == K_BC_SAVE80, X == 32),
//! `cycles` (the matched routine cycles, <= 1,900), `provenance` (fixture
//! fill == listing fill) and `replay` (two runs byte-identical).
//!
//! Named mutations patch a temp copy of the fixture source: `StrideTail`
//! (`cpx #31` skips the x=31 lane, leaving 8 dirty bytes), `GuardOverrun`
//! (the last base starts one byte late, writing into the after-guard) and
//! `FlagsLeak` (the fill's `plp` becomes `nop`, so I stays set).

use crate::bank1::cc65_bin;
use crate::case::BczCase;
use crate::driver::{TempCase, a2emu65_bin, root, run_child};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;

pub const BCZ_BANK: u8 = 59;
pub const BCZ_BASE: u16 = 0x0800;
pub const BCZ_PATTERN_LEN: usize = 0x300;
pub const BCZ_PAGE_LEN: usize = 256;
pub const BCZ_DRIVER: u16 = 0x0300;
pub const BCZ_PARAMS: u16 = 0x0010;
pub const BCZ_MARK: u16 = 0x0014;
pub const BCZ_POST: u16 = 0x0018;
pub const BCZ_HALT: u16 = 0x0F00;
/// The matched A2-1200 routine cycles are 1,863; the slice pins <= 1,900.
pub const BCZ_CYCLE_BUDGET: u64 = 1900;

/// The symbols the fixture needs, resolved from the a2-1200 listing.
const BCZ_SYMBOLS: &[&str] = &[
    "K_BC_DSTKIND",
    "K_BC_DSTADDR",
    "K_BC_DSTBANK",
    "K_BC_LEN",
    "K_BC_ERR",
    "K_BC_SAVE80",
    "K_BC_SAVEP2",
    "K_BC_SAVEHI",
    "K_BC_ZPAGE",
    "K_CPY_PROC",
    "PRC_CHLD_BANK",
    "PRC_LOADADR",
    "PRC_IMAGE_LEN",
];

#[derive(Clone, Debug)]
pub struct BczArtifacts {
    pub kernel: PathBuf,
    pub listing: PathBuf,
}

/// Resolve the A2-1200 kernel artifacts read-only: `$A2_BCZ_BUILD_DIR`
/// (or `A2_BCZ_KERNEL`/`A2_BCZ_LISTING`), then the sibling
/// `a2-1200/build/direct`, then this worktree's own build (for merged
/// trees that already carry the A2-1200 patch).
pub fn bcz_artifacts() -> Result<BczArtifacts, String> {
    let r = root();
    let mut dirs: Vec<PathBuf> = Vec::new();
    if let Ok(d) = std::env::var("A2_BCZ_BUILD_DIR") {
        dirs.push(PathBuf::from(d));
    }
    if let Some(p) = r.parent() {
        dirs.push(p.join("a2-1200/build/direct"));
    }
    dirs.push(r.join("build/direct"));
    let pick = |env: &str, rel: &str| -> PathBuf {
        if let Ok(v) = std::env::var(env) {
            return PathBuf::from(v);
        }
        for d in &dirs {
            let p = d.join(rel);
            if p.exists() {
                return p;
            }
        }
        dirs[0].join(rel)
    };
    let a = BczArtifacts {
        kernel: pick("A2_BCZ_KERNEL", "maux/build/MAUXPLAY.SYSTEM"),
        listing: pick("A2_BCZ_LISTING", "maux/build/MAUXPLAY.SYSTEM_Output.txt"),
    };
    for (name, p) in [
        ("a2-1200 kernel image", &a.kernel),
        ("a2-1200 kernel listing", &a.listing),
    ] {
        if !p.exists() {
            return Err(format!(
                "missing {name} at {} (set A2_BCZ_BUILD_DIR or the matching A2_BCZ_* env var)",
                p.display()
            ));
        }
    }
    Ok(a)
}

fn parse_symbol(line: &str) -> Option<(&str, u16)> {
    let t = line.trim();
    let (name, rest) = t.split_once(" = ")?;
    let name = name.trim();
    if name.is_empty()
        || name.len() > 40
        || !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
    {
        return None;
    }
    let rest = rest.trim();
    let hex = rest.strip_prefix('$')?;
    let v = u16::from_str_radix(hex.trim(), 16).ok()?;
    Some((name, v))
}

/// Resolve the fixture's kernel equates from the Merlin listing's symbol
/// table (the last occurrence wins).
pub fn bcz_symbols(listing: &Path) -> Result<BTreeMap<String, u16>, String> {
    let text = std::fs::read_to_string(listing)
        .map_err(|e| format!("read {}: {e}", listing.display()))?;
    let mut map: BTreeMap<String, u16> = BTreeMap::new();
    for line in text.lines() {
        if let Some((name, v)) = parse_symbol(line) {
            if BCZ_SYMBOLS.contains(&name) {
                map.insert(name.to_string(), v);
            }
        }
    }
    for s in BCZ_SYMBOLS {
        if !map.contains_key(*s) {
            return Err(format!("symbol {s} not found in {}", listing.display()));
        }
    }
    Ok(map)
}

/// The bytes between ` : ` and ` |` on a Merlin listing line.
fn listing_bytes(line: &str) -> Option<Vec<u8>> {
    let after = line.split(" : ").nth(1)?;
    let bytes_part = after.split('|').next()?;
    let mut out = Vec::new();
    for tok in bytes_part.split_whitespace() {
        if tok.len() == 2 && tok.bytes().all(|b| b.is_ascii_hexdigit()) {
            out.push(u8::from_str_radix(tok, 16).ok()?);
        } else {
            return None;
        }
    }
    if out.is_empty() {
        None
    } else {
        Some(out)
    }
}

/// The production `BC_ZFILL` loop bytes from the kernel listing.
pub fn listing_fill(listing: &Path) -> Result<Vec<u8>, String> {
    let text = std::fs::read_to_string(listing)
        .map_err(|e| format!("read {}: {e}", listing.display()))?;
    let lines: Vec<&str> = text.lines().collect();
    let mut start = None;
    let mut end = None;
    for (i, ln) in lines.iter().enumerate() {
        if start.is_none() && ln.contains("BC_ZFILL") && ln.contains(": 9E ") {
            start = Some(i);
        }
        if start.is_some() && ln.contains("bne   BC_ZFILL") {
            end = Some(i);
            break;
        }
    }
    let (start, end) = match (start, end) {
        (Some(a), Some(b)) => (a, b),
        _ => {
            return Err(format!(
                "BC_ZFILL loop not found in {} (is this the A2-1200 patched build?)",
                listing.display()
            ))
        }
    };
    let mut body = Vec::new();
    for ln in &lines[start..=end] {
        if let Some(bytes) = listing_bytes(ln) {
            body.extend_from_slice(&bytes);
        }
    }
    if body.is_empty() {
        return Err("empty BC_ZFILL body".into());
    }
    Ok(body)
}

/// One mutation of the fill under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum BczMut {
    Clean,
    /// `cpx #31`: the x=31 lane is skipped, leaving 8 dirty bytes.
    StrideTail,
    /// The last base starts at +225: the final store lands on the guard.
    GuardOverrun,
    /// The fill's `plp` becomes `nop`, so the `sei` leaks.
    FlagsLeak,
}

impl BczMut {
    fn tag(self) -> &'static str {
        match self {
            BczMut::Clean => "clean",
            BczMut::StrideTail => "stride-tail",
            BczMut::GuardOverrun => "guard-overrun",
            BczMut::FlagsLeak => "flags-leak",
        }
    }
    fn patch(self, text: &str) -> Result<String, String> {
        let edits: Vec<(&str, &str)> = match self {
            BczMut::Clean => return Ok(text.to_string()),
            BczMut::StrideTail => vec![("        cpx   #32\n", "        cpx   #31\n")],
            BczMut::GuardOverrun => {
                vec![("        PATCH32 c32_7, 224\n", "        PATCH32 c32_7, 225\n")]
            }
            // Drop the php/plp pair (balanced, one byte each) so the fill's
            // `sei` leaks into the caller's flags.
            BczMut::FlagsLeak => vec![
                ("        php\n", "        nop\n"),
                ("        plp\n", "        nop\n"),
            ],
        };
        let mut out = text.to_string();
        for (needle, replacement) in edits {
            if out.matches(needle).count() != 1 {
                return Err(format!(
                    "{} mutation site not unique ({} hits)",
                    self.tag(),
                    out.matches(needle).count()
                ));
            }
            out = out.replacen(needle, replacement, 1);
        }
        Ok(out)
    }
}

/// The fixture: `PRC_ZERO_PG -> BankCopyZ -> BC_ZPAGE` transcribed from
/// the A2-1200 kernel, with the equates injected and one call per run.
const BCZ_HARNESS: &str = r#"
BENCH_LEN    = $10
BENCH_BANK   = $12
BENCH_Y      = $13
BENCH_MARK   = $14
BENCH_POST   = $18
BANKSEL      = $C073
RAMWRTAUX    = $C005
RAMWRTMAIN   = $C004
CLR80STORE   = $C000
SET80STORE   = $C001
RD80STORE    = $C018
RDPAGE2      = $C01C
RDHIRES      = $C01D

        .segment "CODE"

start:
        sei
        ldx   #$FF
        txs
        stz   BENCH_MARK
        lda   #>$0800
        sta   PRC_LOADADR+1
        stz   PRC_LOADADR
        lda   BENCH_LEN
        sta   PRC_IMAGE_LEN
        lda   BENCH_LEN+1
        sta   PRC_IMAGE_LEN+1
        lda   BENCH_BANK
        sta   PRC_CHLD_BANK
        ldy   BENCH_Y                  ; the caller's Y -- preserved
        clc
        cld
        cli                            ; production runs with I clear
        jsr   zero_pg_entry
        php                            ; capture the returned flags first
        sta   BENCH_POST+0
        stx   BENCH_POST+1
        sty   BENCH_POST+2
        pla
        sta   BENCH_POST+3
        lda   K_BC_SAVE80
        sta   BENCH_POST+4
        lda   #$A5
        sta   BENCH_MARK
        jmp   HALT
        .assert * <= HALT, lderror, "bc_zpage driver grows into its halt page"

; ---- PRC_ZERO_PG (A2-1200 transcription) ----
zero_pg_entry:
        lda   #1
        sta   K_BC_DSTKIND
        lda   PRC_CHLD_BANK
        sta   K_BC_DSTBANK
        clc
        lda   PRC_LOADADR
        adc   PRC_IMAGE_LEN
        sta   K_BC_DSTADDR
        lda   PRC_LOADADR+1
        adc   PRC_IMAGE_LEN+1
        sta   K_BC_DSTADDR+1
        stz   K_BC_LEN
        stz   K_BC_LEN+1
        jsr   bankcopyz_entry
        rts
zero_pg_entry_end:

        .macro PATCH32 slot, off
        clc
        lda   K_BC_DSTADDR
        adc   #off
        sta   slot+1
        lda   K_BC_DSTADDR+1
        adc   #0
        sta   slot+2
        .endmacro

; ---- BankCopyZ entry + BC_ZPAGE + BC_RESTORE (A2-1200 transcription) ----
bankcopyz_entry:
        lda   #1
        sta   K_BC_ZPAGE
        lda   RD80STORE
        and   #$80
        sta   K_BC_SAVE80
        lda   RDPAGE2
        and   #$80
        sta   K_BC_SAVEP2
        lda   RDHIRES
        and   #$80
        sta   K_BC_SAVEHI
        sta   CLR80STORE
        stz   K_BC_ERR
        lda   K_BC_LEN
        ora   K_BC_LEN+1
        beq   c32_zpage
        jmp   HALT                     ; the bench never copies
c32_zpage:
        lda   K_BC_ZPAGE
        bne   c32_zfill
        jmp   c32_restore
c32_zfill:
        lda   K_BC_DSTADDR+1
        cmp   #$BE
        bcc   c32_fillok
        lda   #1
        sta   K_BC_ERR
        jmp   c32_restore
c32_fillok:
        lda   K_BC_DSTADDR
        sta   K_CPY_PROC
        lda   K_BC_DSTADDR+1
        sta   K_CPY_PROC+1
        php
        sei
        lda   K_BC_DSTADDR             ; the eight bases, RAMWRT main
        sta   c32_0+1
        lda   K_BC_DSTADDR+1
        sta   c32_0+2
        PATCH32 c32_1, 32
        PATCH32 c32_2, 64
        PATCH32 c32_3, 96
        PATCH32 c32_4, 128
        PATCH32 c32_5, 160
        PATCH32 c32_6, 192
        PATCH32 c32_7, 224
        lda   K_BC_DSTBANK
        sta   BANKSEL
        sta   RAMWRTAUX
        ldx   #0
c32_body_start:
c32_0:  stz   a:$0100,x
c32_1:  stz   a:$0100,x
c32_2:  stz   a:$0100,x
c32_3:  stz   a:$0100,x
c32_4:  stz   a:$0100,x
c32_5:  stz   a:$0100,x
c32_6:  stz   a:$0100,x
c32_7:  stz   a:$0100,x
        inx
        cpx   #32
        bne   c32_body_start
c32_body_end:
        sta   RAMWRTMAIN
        plp
c32_restore:
        lda   K_BC_SAVE80
        beq   c32_off
        sta   SET80STORE
        bra   c32_done
c32_off:
        sta   CLR80STORE
c32_done:
        rts
bankcopyz_entry_end:
"#;

struct BczFixture {
    dir: PathBuf,
    code: PathBuf,
    labels: BTreeMap<String, u16>,
    body: Vec<u8>,
}

fn build_fixture(mode: BczMut) -> Result<BczFixture, String> {
    let arts = bcz_artifacts()?;
    let syms = bcz_symbols(&arts.listing)?;
    let cc = cc65_bin()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2ephyra-bcz-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut src = String::new();
    for (name, v) in &syms {
        src.push_str(&format!("{name} = ${v:04X}\n"));
    }
    src.push_str(&format!("HALT = ${BCZ_HALT:04X}\n"));
    let patched = mode.patch(BCZ_HARNESS)?;
    src.push_str(&patched);
    let sf = dir.join("h.s");
    std::fs::write(&sf, src.as_bytes()).map_err(|e| format!("write {}: {e}", sf.display()))?;
    let cfg = dir.join("h.cfg");
    std::fs::write(
        &cfg,
        format!(
            "MEMORY {{ M: start = ${:04X}, size = $0C00, file = \"%O\"; }}\nSEGMENTS {{ CODE: load = M, type = rw; }}\n",
            BCZ_DRIVER
        ),
    )
    .map_err(|e| format!("write cfg: {e}"))?;
    let obj = dir.join("h.o");
    run_child(
        Command::new(cc.join("ca65")).args(["-g", "--cpu", "65C02", "-o"]).arg(&obj).arg(&sf),
        "ca65 bc_zpage harness",
    )?;
    let bin = dir.join("h.bin");
    let lbl = dir.join("h.lbl");
    run_child(
        Command::new(cc.join("ld65")).arg("-C").arg(&cfg).arg("-o").arg(&bin).arg("-Ln").arg(&lbl).arg(&obj),
        "ld65 bc_zpage harness",
    )?;
    let lbl_text = std::fs::read_to_string(&lbl).map_err(|e| format!("read h.lbl: {e}"))?;
    let mut labels = BTreeMap::new();
    for line in lbl_text.lines() {
        let parts: Vec<&str> = line.split_whitespace().collect();
        if parts.len() >= 3 && parts[0] == "al" {
            if let Ok(v) = u16::from_str_radix(parts[1], 16) {
                labels.insert(parts[2].trim_start_matches('.').to_string(), v);
            }
        }
    }
    let binary = std::fs::read(&bin).map_err(|e| format!("read {}: {e}", bin.display()))?;
    let body_start = *labels.get("c32_body_start").ok_or("no c32_body_start label")?;
    let body_end = *labels.get("c32_body_end").ok_or("no c32_body_end label")?;
    let (a, b) = ((body_start - BCZ_DRIVER) as usize, (body_end - BCZ_DRIVER) as usize);
    let body = binary.get(a..b).ok_or("c32 body outside the fixture")?.to_vec();
    Ok(BczFixture { dir, code: bin, labels, body })
}

fn fixture(mode: BczMut) -> Result<&'static BczFixture, String> {
    static CLEAN: OnceLock<Result<BczFixture, String>> = OnceLock::new();
    static TAIL: OnceLock<Result<BczFixture, String>> = OnceLock::new();
    static GUARD: OnceLock<Result<BczFixture, String>> = OnceLock::new();
    static FLAGS: OnceLock<Result<BczFixture, String>> = OnceLock::new();
    let cell = match mode {
        BczMut::Clean => &CLEAN,
        BczMut::StrideTail => &TAIL,
        BczMut::GuardOverrun => &GUARD,
        BczMut::FlagsLeak => &FLAGS,
    };
    cell.get_or_init(|| build_fixture(mode)).as_ref().map_err(|e| e.clone())
}

/// The host's dirty pattern: every byte non-zero, so a missed store or an
/// overrun is always observable.
pub fn pattern(seed: u8) -> Vec<u8> {
    (0..BCZ_PATTERN_LEN)
        .map(|i| (((i * 0x37 + seed as usize) & 0x7F) | 0x80) as u8)
        .collect()
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct BczChecks {
    pub halt: bool,
    pub guard: bool,
    pub page: bool,
    pub regs: bool,
    pub cycles: bool,
    pub provenance: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct BczResult {
    pub checks: BczChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub routine_cycles: u64,
    pub run_cycles: u64,
    pub page_sha256: String,
}

fn parse_dump(out: &str, head: &str) -> Option<Vec<u8>> {
    for line in out.lines() {
        if let Some((h, tail)) = line.split_once(": ") {
            if h == head {
                return tail
                    .split_whitespace()
                    .map(|x| u8::from_str_radix(x, 16).ok())
                    .collect();
            }
        }
    }
    None
}

#[derive(Deserialize)]
struct Profile {
    samples: Vec<Sample>,
}

#[derive(Deserialize)]
struct Sample {
    location: String,
    cycles: u64,
}

fn routine_cycles(profile: &Path, labels: &BTreeMap<String, u16>) -> Result<u64, String> {
    let data = std::fs::read(profile).map_err(|e| format!("read profile: {e}"))?;
    let prof: Profile = serde_json::from_slice(&data)
        .map_err(|e| format!("profile parse: {e}"))?;
    let mut ranges: Vec<(u16, u16)> = Vec::new();
    for (a, b) in [
        ("zero_pg_entry", "zero_pg_entry_end"),
        ("bankcopyz_entry", "bankcopyz_entry_end"),
    ] {
        if let (Some(lo), Some(hi)) = (labels.get(a), labels.get(b)) {
            ranges.push((*lo, *hi));
        }
    }
    if ranges.is_empty() {
        return Err("no routine labels".into());
    }
    let mut total = 0u64;
    for s in &prof.samples {
        let (region, addr) = match s.location.split_once(":$") {
            Some(v) => v,
            None => continue,
        };
        if region != "main" {
            continue;
        }
        let pc = match u16::from_str_radix(addr, 16) {
            Ok(v) => v,
            Err(_) => continue,
        };
        if ranges.iter().any(|(lo, hi)| *lo <= pc && pc < *hi) {
            total += s.cycles;
        }
    }
    Ok(total)
}

/// Differential run: the transcribed production fill vs the invariant
/// oracle, over one randomized call.
pub fn run_bcz(case: &BczCase, mode: BczMut) -> Result<BczResult, String> {
    if !case.in_support() {
        return Err("bc_zpage case out of support".into());
    }
    let fx = fixture(mode)?;
    let arts = bcz_artifacts()?;
    let tmp = TempCase::new("bcz")?;
    let params = [case.len as u8, (case.len >> 8) as u8, BCZ_BANK, case.y];
    let f_params = tmp.write("params.bin", &params)?;
    let pat = pattern(case.seed);
    let f_pattern = tmp.write("pattern.bin", &pat)?;
    let prof_path = tmp.write("prof.json", b"")?;

    let mut run = |profile: bool| -> Result<(String, Vec<u8>, Vec<u8>, Vec<u8>), String> {
        let mut cmd = Command::new(a2emu65_bin());
        cmd.args([
            "--load",
            &format!("main:0x{:04X}:{}", BCZ_DRIVER, fx.code.display()),
            "--load",
            &format!("main:0x{:04X}:{}", BCZ_PARAMS, f_params.display()),
            "--load",
            &format!("aux{}:0x{:04X}:{}", BCZ_BANK, BCZ_BASE, f_pattern.display()),
            "--pc",
            &format!("0x{:04X}", BCZ_DRIVER),
            "--halt-pc",
            &format!("0x{:04X}", BCZ_HALT),
            "--max-cycles",
            "200000",
            "--dump",
            &format!("main:0x{:04X}:1", BCZ_MARK),
            "--dump",
            &format!("main:0x{:04X}:8", BCZ_POST),
            "--dump",
            &format!("aux{}:0x{:04X}:{}", BCZ_BANK, BCZ_BASE, BCZ_PATTERN_LEN),
        ]);
        if profile {
            cmd.arg("--profile").arg(&prof_path);
        }
        let out = run_child(&mut cmd, "bc_zpage")?;
        let mark = parse_dump(&out, &format!("main:${BCZ_MARK:04X}")).ok_or("no mark dump")?;
        let post = parse_dump(&out, &format!("main:${BCZ_POST:04X}")).ok_or("no post dump")?;
        let page = parse_dump(&out, &format!("aux{BCZ_BANK}:${BCZ_BASE:04X}")).ok_or("no page dump")?;
        Ok((out, mark, post, page))
    };

    let (out_a, mark_a, post_a, page_a) = run(false)?;
    let (_out_b, mark_b, post_b, page_b) = run(true)?;
    let run_cycles = out_a
        .lines()
        .next()
        .and_then(|l| {
            l.split_whitespace()
                .find_map(|t| t.strip_prefix("cycles=")?.parse::<u64>().ok())
        })
        .unwrap_or(0);
    let routine = routine_cycles(&prof_path, &fx.labels)?;
    let halt = out_a.lines().next().map(|l| l.starts_with("HALT=")).unwrap_or(false)
        && mark_a.first() == Some(&0xA5);
    let off = case.len as usize;
    let mut guard = true;
    for (i, byte) in page_a.iter().enumerate() {
        if i < off || i >= off + BCZ_PAGE_LEN {
            if *byte != pat[i] {
                guard = false;
            }
        }
    }
    // The explicit 16-byte sentinels on either side.
    let before = off >= 16 && page_a.get(off - 16..off) == Some(&pat[off - 16..off]);
    let after = page_a.get(off + BCZ_PAGE_LEN..off + BCZ_PAGE_LEN + 16)
        == Some(&pat[off + BCZ_PAGE_LEN..off + BCZ_PAGE_LEN + 16]);
    let guard = guard && before && after;
    let page = page_a.get(off..off + BCZ_PAGE_LEN) == Some(&vec![0u8; BCZ_PAGE_LEN][..]);
    let regs = post_a.len() >= 5
        && post_a[2] == case.y                       // Y preserved
        && post_a[3] & 0x04 == 0                     // I clear (sei restored)
        && post_a[3] & 0x08 == 0                     // D clear (cld)
        && post_a[0] == post_a[4]                    // A == K_BC_SAVE80
        && post_a[1] == 32;                          // the loop exits X=32
    let cycles = routine > 0 && routine <= BCZ_CYCLE_BUDGET;
    let provenance = fx.body == listing_fill(&arts.listing)?;
    let replay = mark_a == mark_b
        && post_a == post_b
        && page_a == page_b
        && out_a == _out_b;
    let page_sha256 = crate::sha256::sha256_hex(&page_a);
    let checks = BczChecks { halt, guard, page, regs, cycles, provenance, replay };
    let order: [(&'static str, bool); 7] = [
        ("halt", checks.halt),
        ("guard", checks.guard),
        ("page", checks.page),
        ("regs", checks.regs),
        ("cycles", checks.cycles),
        ("provenance", checks.provenance),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("bcz:{n}"));
    let _ = fx.dir.clone();
    Ok(BczResult {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        routine_cycles: routine,
        run_cycles,
        page_sha256,
    })
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (the x=31 lane skipped, leaving the page tail dirty).
pub fn run_bcz_clean(case: &BczCase, mutate: bool) -> Result<BczResult, String> {
    run_bcz(case, if mutate { BczMut::StrideTail } else { BczMut::Clean })
}
