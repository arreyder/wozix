//! ROCK-P2 Slice 23 `chime_ay` (A2-1183): the 6522 VIA -> AY-3-8910
//! bus-cycle oracle for the real-silicon `LATCH -> IDLE` bug fixed in
//! A2-1172/A2-1179, differential against the **real**
//! `apps/maux/chime_core.h` from the read-only A2-1134 worktree
//! (`$A2_CHIME_H` overrides; sibling `a2-1134/apps/maux/chime_core.h` is
//! the default, the in-repo `apps/maux/chime_core.h` the merged-tree
//! fallback).
//!
//! The host harness compiles the pinned header with `-DCHIME_HOST` plus a
//! deterministic mock card: port A is the AY data bus, port B is the
//! control bus (`bit0 BC1`, `bit1 BDIR`, `bit2 /RESET`), a missing card
//! floats reads to `$FF` and drops every write, and every access is
//! logged. The Rust side replays the raw stream through three oracles:
//!
//!   * `order_violations` -- the strict bus cycle
//!     `IDLE -> ORA(reg) -> LATCH -> IDLE -> ORA(val) -> WRITE -> IDLE`
//!     (the A2-1161 assertion, ported from `scripts/test-boot-chime.py`);
//!   * `ay_model` -- the real chip's falling-edge latch: the register
//!     number is sampled when `BDIR:BC1` leaves `11`, the data byte when
//!     it leaves `10`, so an ORA change inside a window latches the wrong
//!     byte (the real Slot 4 A2FPGA static);
//!   * the full raw reference stream (`ref_play`, `ref_probe`) -- the
//!     docs/BRANDING.md nine-note sequence, the floating-slot skip and
//!     the `nochime` boot option.
//!
//! The named mutation `MissingLatchIdle` rebuilds the harness from a
//! temp copy of the header with the mid-cycle `IDLE` removed (the pre-fix
//! A2-1161 order); it must fail on `order` (and the AY model's wrong
//! latch) and shrink to a one-write witness.

use crate::case::{CHIME_AY_MAX_WRITES, ChimeAyCase, ChimeAyOp};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// The spec sequence is 180 ticks at 60 Hz (docs/BRANDING.md rows 1-9).
pub const CHIME_TICKS: usize = 180;
/// The AY is out of reset and idle: no bus cycle.
pub const CHIME_CTRL_IDLE: u8 = 0x04;
/// BDIR=1, BC1=1: the register-number latch cycle.
pub const CHIME_CTRL_LATCH: u8 = 0x07;
/// BDIR=1, BC1=0: the data write cycle.
pub const CHIME_CTRL_WRITE: u8 = 0x06;

/// `apps/maux/chime_core.h` from the read-only A2-1134 worktree.
pub const CHIME_REV: &str = "165e82cfd6c53e6abc1f5e03443d982b39280b19";
pub const CHIME_SHA: &str = "55b21ec6d9d440508a0f9e53670e31138955ec746d92e4944a19b623458a184d";
fn chime_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![PinFile { rel: "apps/maux/chime_core.h", sha: CHIME_SHA }]
}
pub fn chime_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_CHIME_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1134")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, CHIME_REV, &chime_files())
}
pub fn chime_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![("apps/maux/chime_core.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/chime_core.h")).unwrap_or_default()) == CHIME_SHA)]
}

pub const CHIME_PATH: &str = "apps/maux/chime_core.h";
pub fn chime_h_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_CHIME_H") {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("A2_CHIME_H={} does not exist", p.display()));
    }
    Ok(chime_tree()?.join(CHIME_PATH))
}

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ChimeMut {
    Clean,
    /// A2-1161 pre-fix order: `chime_ay_write` no longer returns ORB to
    /// idle between the latch cycle and ORA(val), so the AY latches the
    /// data byte as the register address.
    MissingLatchIdle,
}

/// One raw line from the harness: a VIA access, a tick count, or one of
/// the DUT's own results.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum RawEvent {
    Read { reg: u8, val: u8 },
    Write { reg: u8, val: u8 },
    /// One `chime_delay_ticks(n)` call (the rig marks it, the C logs it).
    Tick { ticks: u16 },
    Probe { found: u8 },
    Nochime { found: u8 },
    Boot { played: u8 },
    /// End of one scenario.
    Done,
}

fn wy(reg: u8, val: u8) -> RawEvent {
    RawEvent::Write { reg, val }
}

fn rr(reg: u8, val: u8) -> RawEvent {
    RawEvent::Read { reg, val }
}

fn tick(ticks: u16) -> RawEvent {
    RawEvent::Tick { ticks }
}

/// One AY register write as the card's own bus cycles.
fn ref_ay_write(reg: u8, val: u8) -> Vec<RawEvent> {
    vec![
        wy(0x00, CHIME_CTRL_IDLE),
        wy(0x01, reg),
        wy(0x00, CHIME_CTRL_LATCH),
        wy(0x00, CHIME_CTRL_IDLE),
        wy(0x01, val),
        wy(0x00, CHIME_CTRL_WRITE),
        wy(0x00, CHIME_CTRL_IDLE),
    ]
}

fn ref_period(period: u16) -> Vec<RawEvent> {
    let mut v = ref_ay_write(0x00, period as u8);
    v.extend(ref_ay_write(0x01, (period >> 8) as u8));
    v
}

fn ref_note(period: u16, ticks: u16) -> Vec<RawEvent> {
    let mut v = ref_period(period);
    v.push(tick(ticks));
    v
}

fn ref_bend(period: u16, hold: u16, ramp: &[u8]) -> Vec<RawEvent> {
    let mut v = ref_period(period);
    if hold > 0 {
        v.push(tick(hold));
    }
    for &p in ramp {
        v.extend(ref_period(p as u16));
        v.push(tick(1));
    }
    v
}

fn ref_decay(period: u16, ticks: u16) -> Vec<RawEvent> {
    let mut v = ref_period(period);
    let mut vol = 12u8;
    let mut left = ticks;
    while left > 0 {
        let n = if left > 5 { 5 } else { left };
        v.extend(ref_ay_write(0x08, vol));
        v.push(tick(n));
        left -= n;
        if vol > 0 {
            vol -= 1;
        }
    }
    v
}

/// docs/BRANDING.md rows 1-9: the exact raw stream of `chime_play()`.
pub fn ref_play() -> Vec<RawEvent> {
    let mut v = vec![
        wy(0x03, 0xFF), // DDRA: port A out
        wy(0x02, 0xFF), // DDRB: port B out
        wy(0x00, 0x00), // the AY in reset
        wy(0x00, CHIME_CTRL_IDLE),
    ];
    v.extend(ref_ay_write(0x07, 0x3E)); // mixer: tone A only
    v.extend(ref_ay_write(0x09, 0x00));
    v.extend(ref_ay_write(0x0A, 0x00));
    v.extend(ref_ay_write(0x08, 12)); // channel A volume
    v.extend(ref_note(77, 15)); // 1 Ab5
    v.extend(ref_note(97, 15)); // 2 E5
    v.extend(ref_note(77, 15)); // 3 Ab5
    v.extend(ref_bend(69, 10, &[69, 67, 65, 63, 61])); // 4 Bb5, bend up
    v.extend(ref_note(61, 15)); // 5 C6, the peak
    v.extend(ref_bend(61, 0, &[61, 63, 65, 67, 69])); // 6 Bb5, release
    v.extend(ref_note(69, 10));
    v.extend(ref_note(77, 15)); // 7 Ab5
    v.extend(ref_note(92, 15)); // 8 F5
    v.extend(ref_decay(103, 60)); // 9 Eb5, let ring
    v.extend(ref_ay_write(0x08, 0x00)); // clean silence ...
    v.extend(ref_ay_write(0x07, 0x3F)); // ... all channels off ...
    v.push(wy(0x00, 0x00)); // ... and back in reset
    v
}

/// The T1L-L presence probe: what the wire carries for a present card and
/// for a floating slot (reads `$FF`, writes dropped).
pub fn ref_probe(card: bool, t1_saved: u8) -> Vec<RawEvent> {
    if card {
        vec![
            rr(0x06, t1_saved),
            wy(0x06, 0xA5),
            rr(0x06, 0xA5),
            wy(0x06, 0x5A),
            rr(0x06, 0x5A),
            wy(0x06, t1_saved),
        ]
    } else {
        vec![
            rr(0x06, 0xFF),
            wy(0x06, 0xA5),
            rr(0x06, 0xFF),
            wy(0x06, 0xFF),
        ]
    }
}

/// The C `chime_nochime` word matcher, byte for byte (word at a word
/// boundary, case-sensitively, in any position of the boot line).
pub fn ref_nochime(line: &str) -> bool {
    let b = line.as_bytes();
    let word = b"nochime";
    let mut i = 0;
    while i < b.len() {
        if b[i] <= b' ' {
            i += 1;
            continue;
        }
        let mut j = 0;
        while j < word.len() && i + j < b.len() && b[i + j] == word[j] {
            j += 1;
        }
        if j == word.len() && (i + j >= b.len() || b[i + j] <= b' ') {
            return true;
        }
        while i < b.len() && b[i] > b' ' {
            i += 1;
        }
    }
    false
}

/// One AY register write as `(register, value)`.
pub type AyPair = (u8, u8);

/// The AY-3-8910 as the wire sees it: `addr` is latched when BDIR:BC1
/// leaves `11`, the data byte when it leaves `10`, and the write lands in
/// the register file. A `/RESET`-low write holds the chip off the bus.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct AyModel {
    pub addr: Option<u8>,
    pub pairs: Vec<AyPair>,
    pub regs: [u8; 16],
}

impl AyModel {
    /// Fold one raw stream through the chip; `init_orb`/`init_ora` are
    /// the bus state the scenario starts from.
    pub fn run(raw: &[RawEvent], init_orb: u8, init_ora: u8) -> AyModel {
        let mut m = AyModel::default();
        let mut prev = init_orb & 0x07;
        let mut ora = init_ora;
        for ev in raw {
            let (reg, val) = match *ev {
                RawEvent::Write { reg, val } => (reg, Some(val)),
                _ => continue,
            };
            if reg == 0x01 {
                if let Some(v) = val {
                    ora = v;
                }
            } else if reg == 0x00 {
                if let Some(v) = val {
                    let ctrl = v & 0x07;
                    let out_before = prev & 0x04 != 0;
                    let out_now = ctrl & 0x04 != 0;
                    if out_before && out_now {
                        if prev & 0x03 == 0x03 && ctrl & 0x03 != 0x03 {
                            m.addr = Some(ora);
                        } else if prev & 0x03 == 0x02 && ctrl & 0x03 != 0x02 {
                            if let Some(a) = m.addr {
                                m.pairs.push((a, ora));
                                m.regs[(a & 0x0F) as usize] = ora;
                            }
                        }
                    }
                    if !out_now {
                        m.addr = None;
                    }
                    prev = ctrl;
                }
            }
        }
        m
    }
}

/// The strict one-operation bus cycle `scripts/test-boot-chime.py` pins.
pub const AY_ORDER: &str = "IDLE -> ORA(reg) -> LATCH -> IDLE -> ORA(val) -> WRITE -> IDLE";

/// Every deviation from `AY_ORDER` in one raw stream (empty is the
/// assertion; the state machine is the Python test's, ported).
pub fn order_violations(raw: &[RawEvent]) -> Vec<String> {
    fn note(bad: &mut Vec<String>, what: &str, at: String, st: &str) {
        bad.push(format!("{what} at {at} (state {st})"));
    }
    let mut bad = Vec::new();
    let mut st = "idle";
    for ev in raw {
        let (reg, val) = match *ev {
            RawEvent::Write { reg, val } => (reg, val),
            _ => continue,
        };
        if reg == 0x00 {
            let ctrl = val & 0x07;
            if ctrl & 0x04 == 0 {
                st = "idle";
            } else if ctrl & 0x03 == 0x03 {
                if st != "reg" {
                    note(&mut bad, "LATCH", format!("ORB={val:02X}"), st);
                }
                st = "latch";
            } else if ctrl & 0x03 == 0x02 {
                if st != "val" {
                    note(&mut bad, "WRITE", format!("ORB={val:02X}"), st);
                }
                st = "write";
            } else if st == "latch" {
                st = "latched";
            } else if st == "write" {
                st = "idle";
            } else if st != "idle" && st != "latched" {
                note(&mut bad, "IDLE", format!("ORB={val:02X}"), st);
                st = "idle";
            }
        } else if reg == 0x01 {
            if st == "idle" {
                st = "reg";
            } else if st == "latched" {
                st = "val";
            } else {
                note(&mut bad, "ORA", format!("ORA={val:02X}"), st);
            }
        }
    }
    if st != "idle" {
        note(&mut bad, "END", "the stream ended".into(), st);
    }
    bad
}

/// One scenario, planned independently of the C build.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ChimePlan {
    pub raw: Vec<RawEvent>,
    pub pairs: Vec<AyPair>,
    pub probe: Option<u8>,
    pub nochime: Option<u8>,
    pub boot: Option<u8>,
}

/// What the DUT's own result function must return.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ChimeResults {
    pub probe: Option<u8>,
    pub nochime: Option<u8>,
    pub boot: Option<u8>,
}

/// The reference plan for one case: the exact raw stream the pinned
/// header must emit, plus its result values.
pub fn plan(case: &ChimeAyCase) -> ChimePlan {
    let mut raw: Vec<RawEvent> = Vec::new();
    let mut probe = None;
    let mut nochime = None;
    let mut boot = None;
    match case.op {
        ChimeAyOp::Probe => {
            raw.extend(ref_probe(case.card, case.t1_saved));
            raw.push(RawEvent::Probe {
                found: case.card as u8,
            });
            probe = Some(case.card as u8);
        }
        ChimeAyOp::Nochime => {
            let found = ref_nochime(&case.cmdline) as u8;
            raw.push(RawEvent::Nochime { found });
            nochime = Some(found);
        }
        ChimeAyOp::WriteSeq => {
            for &(reg, val) in &case.writes {
                raw.extend(ref_ay_write(reg, val));
            }
        }
        ChimeAyOp::Play => {
            raw.extend(ref_play());
        }
        ChimeAyOp::Boot => {
            let quiet = ref_nochime(&case.cmdline);
            if quiet {
                boot = Some(0);
            } else {
                raw.extend(ref_probe(case.card, case.t1_saved));
                if case.card {
                    raw.extend(ref_play());
                    boot = Some(1);
                } else {
                    boot = Some(0);
                }
            }
            raw.push(RawEvent::Boot {
                played: boot.unwrap_or(0),
            });
        }
    }
    raw.push(RawEvent::Done);
    let pairs = AyModel::run(&raw, case.init_orb, case.init_ora).pairs;
    ChimePlan {
        raw,
        pairs,
        probe,
        nochime,
        boot,
    }
}

fn observed_results(raw: &[RawEvent]) -> ChimeResults {
    let mut r = ChimeResults::default();
    for ev in raw {
        match *ev {
            RawEvent::Probe { found } => r.probe = Some(found),
            RawEvent::Nochime { found } => r.nochime = Some(found),
            RawEvent::Boot { played } => r.boot = Some(played),
            _ => {}
        }
    }
    r
}

/// Checks one run records (all five must hold for a pass).
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ChimeChecks {
    pub order_ok: bool,
    pub latch_ok: bool,
    pub raw_ok: bool,
    pub results_ok: bool,
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct ChimeResult {
    pub checks: ChimeChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub events: usize,
}

// ---- the harness ----

const HARNESS_C: &str = r#"/* A2-1183 chime_ay harness: runs one scenario line from stdin against the
 * pinned apps/maux/chime_core.h and prints the raw 6522 VIA/AY register
 * stream (one record per line) plus the DUT's probe/nochime/boot results.
 * The mock card is the wire: port A is the AY data bus, port B the
 * control bus, reads float to $FF and writes drop on a missing card. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHIME_HOST
#include "chime_core.h"

static int card;
static uint8_t io_regs[16];

uint8_t chime_io_read(uint8_t reg)
{
    uint8_t v = card ? io_regs[reg & 0x0F] : 0xFF;

    printf("R %u %u\n", (unsigned)(reg & 0x0F), (unsigned)v);
    return v;
}

void chime_io_write(uint8_t reg, uint8_t val)
{
    printf("W %u %u\n", (unsigned)(reg & 0x0F), (unsigned)val);
    if (card)
        io_regs[reg & 0x0F] = val;
}

void chime_delay_ticks(uint16_t ticks)
{
    printf("T %u\n", (unsigned)ticks);
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int main(void)
{
    char line[4096];
    char cmdline[256];

    while (fgets(line, (int)sizeof line, stdin)) {
        char *tok;
        char op[16];
        unsigned long cardv, t1, orb, ora, nw, i;
        unsigned char writes[8][2];
        size_t n = 0;

        tok = strtok(line, " \t\r\n");
        if (!tok || strcmp(tok, "H") != 0) {
            printf("E proto\n");
            fflush(stdout);
            continue;
        }
        tok = strtok(NULL, " \t\r\n");
        if (!tok || strlen(tok) >= sizeof op) { printf("E op\n"); fflush(stdout); continue; }
        strcpy(op, tok);
        tok = strtok(NULL, " \t\r\n"); if (!tok) { printf("E proto\n"); fflush(stdout); continue; } cardv = strtoul(tok, 0, 10);
        tok = strtok(NULL, " \t\r\n"); if (!tok) { printf("E proto\n"); fflush(stdout); continue; } t1 = strtoul(tok, 0, 10);
        tok = strtok(NULL, " \t\r\n"); if (!tok) { printf("E proto\n"); fflush(stdout); continue; } orb = strtoul(tok, 0, 10);
        tok = strtok(NULL, " \t\r\n"); if (!tok) { printf("E proto\n"); fflush(stdout); continue; } ora = strtoul(tok, 0, 10);
        tok = strtok(NULL, " \t\r\n"); if (!tok) { printf("E proto\n"); fflush(stdout); continue; } nw = strtoul(tok, 0, 10);
        tok = strtok(NULL, " \t\r\n");  /* the hex command line; may be absent */
        cmdline[0] = 0;
        if (tok) {
            while (tok[0] && tok[1] && n + 1 < sizeof cmdline) {
                int hi = hexval(tok[0]), lo = hexval(tok[1]);
                if (hi < 0 || lo < 0) break;
                cmdline[n++] = (char)(hi * 16 + lo);
                tok += 2;
            }
            cmdline[n] = 0;
        }
        if (nw > 8) nw = 8;
        for (i = 0; i < nw; i++) {
            unsigned long r, v;
            if (!fgets(line, (int)sizeof line, stdin)) return 2;
            if (sscanf(line, "%lu %lu", &r, &v) != 2) return 2;
            writes[i][0] = (unsigned char)(r & 0xFF);
            writes[i][1] = (unsigned char)(v & 0xFF);
        }
        memset(io_regs, 0, sizeof io_regs);
        card = cardv != 0;
        io_regs[0x00] = (uint8_t)(orb & 0xFF);   /* ORB: the control bus */
        io_regs[0x01] = (uint8_t)(ora & 0xFF);   /* ORA: the AY data bus */
        io_regs[0x06] = (uint8_t)(t1 & 0xFF);    /* T1L-L: the kernel's byte */

        if (strcmp(op, "probe") == 0) {
            printf("P %u\n", (unsigned)chime_probe());
        } else if (strcmp(op, "nochime") == 0) {
            printf("N %u\n", (unsigned)chime_nochime(cmdline));
        } else if (strcmp(op, "boot") == 0) {
            printf("B %u\n", (unsigned)chime_boot(cmdline));
        } else if (strcmp(op, "play") == 0) {
            chime_play();
        } else if (strcmp(op, "write") == 0) {
            for (i = 0; i < nw; i++)
                chime_ay_write(writes[i][0], writes[i][1]);
        } else {
            printf("E op\n");
        }
        printf("D\n");
        fflush(stdout);
    }
    return 0;
}
"#;

/// The pre-fix A2-1161 write order: no mid-cycle IDLE.
const MUT_NEEDLE: &str = "\
    chime_io_write(CHIME_ORB, CHIME_CTRL_LATCH);
    chime_io_write(CHIME_ORB, CHIME_CTRL_IDLE);
    chime_io_write(CHIME_ORA, val);
";
const MUT_STALE: &str = "\
    chime_io_write(CHIME_ORB, CHIME_CTRL_LATCH);
    chime_io_write(CHIME_ORA, val);
";

fn build_dir(mode: ChimeMut) -> PathBuf {
    let tag = match mode {
        ChimeMut::Clean => "clean",
        ChimeMut::MissingLatchIdle => "missing-latch-idle",
    };
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-chime-{}-{tag}", std::process::id())))
}

fn build_exe(mode: ChimeMut) -> Result<PathBuf, String> {
    let source = chime_h_path()?;
    let text = std::fs::read_to_string(&source)
        .map_err(|e| format!("read {}: {e}", source.display()))?;
    let header = match mode {
        ChimeMut::Clean => text,
        ChimeMut::MissingLatchIdle => {
            if text.matches(MUT_NEEDLE).count() != 1 {
                return Err(format!(
                    "chime mutation site not unique in {} ({} hits)",
                    source.display(),
                    text.matches(MUT_NEEDLE).count()
                ));
            }
            text.replace(MUT_NEEDLE, MUT_STALE)
        }
    };
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("chime_core.h"), header).map_err(|e| format!("write header: {e}"))?;
    std::fs::write(dir.join("chime_ay_harness.c"), HARNESS_C)
        .map_err(|e| format!("write harness: {e}"))?;
    let exe = dir.join("chime-ay");
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-O2"])
        .arg("-I")
        .arg(&dir)
        .arg(dir.join("chime_ay_harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc chime_ay failed: {}",
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: ChimeMut) -> Result<&'static PathBuf, String> {
    static CLEAN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static MISSING: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = match mode {
        ChimeMut::Clean => &CLEAN,
        ChimeMut::MissingLatchIdle => &MISSING,
    };
    cell.get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

fn hex_of(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn render_scenario(case: &ChimeAyCase) -> String {
    let op = match case.op {
        ChimeAyOp::Probe => "probe",
        ChimeAyOp::Play => "play",
        ChimeAyOp::WriteSeq => "write",
        ChimeAyOp::Boot => "boot",
        ChimeAyOp::Nochime => "nochime",
    };
    let writes = if case.op == ChimeAyOp::WriteSeq {
        case.writes.as_slice()
    } else {
        &[]
    };
    let mut s = format!(
        "H {op} {} {} {} {} {} {}\n",
        case.card as u8,
        case.t1_saved,
        case.init_orb,
        case.init_ora,
        writes.len().min(CHIME_AY_MAX_WRITES),
        hex_of(case.cmdline.as_bytes())
    );
    for &(reg, val) in writes.iter().take(CHIME_AY_MAX_WRITES) {
        s.push_str(&format!("{reg} {val}\n"));
    }
    s
}

fn parse_line(line: &str) -> Result<RawEvent, String> {
    let f: Vec<&str> = line.split_whitespace().collect();
    let num = |s: &str| -> Result<u8, String> {
        s.parse::<u16>()
            .ok()
            .filter(|v| *v <= 0xFF)
            .map(|v| v as u8)
            .ok_or_else(|| format!("bad number {s:?} in {line:?}"))
    };
    match f.first().copied() {
        Some("R") if f.len() == 3 => Ok(RawEvent::Read {
            reg: num(f[1])?,
            val: num(f[2])?,
        }),
        Some("W") if f.len() == 3 => Ok(RawEvent::Write {
            reg: num(f[1])?,
            val: num(f[2])?,
        }),
        Some("T") if f.len() == 2 => Ok(RawEvent::Tick {
            ticks: f[1]
                .parse::<u16>()
                .map_err(|_| format!("bad tick {line:?}"))?,
        }),
        Some("P") if f.len() == 2 => Ok(RawEvent::Probe { found: num(f[1])? }),
        Some("N") if f.len() == 2 => Ok(RawEvent::Nochime { found: num(f[1])? }),
        Some("B") if f.len() == 2 => Ok(RawEvent::Boot { played: num(f[1])? }),
        Some("D") if f.len() == 1 => Ok(RawEvent::Done),
        _ => Err(format!("harness protocol error: {line:?}")),
    }
}

fn run_scenario(exe: &Path, script: &str) -> Result<Vec<RawEvent>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn chime harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write chime harness: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("wait chime harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "chime harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    let text = String::from_utf8_lossy(&out.stdout);
    let mut raw = Vec::new();
    for line in text.lines() {
        if line.trim().is_empty() {
            continue;
        }
        raw.push(parse_line(line)?);
    }
    Ok(raw)
}

/// `find_failure` adapter: `mutate = true` selects the pre-fix order.
pub fn run_chime_ay_clean(case: &ChimeAyCase, mutate: bool) -> Result<ChimeResult, String> {
    run_chime_ay(
        case,
        if mutate {
            ChimeMut::MissingLatchIdle
        } else {
            ChimeMut::Clean
        },
    )
}

/// Differential run: the pinned header's raw wire stream vs the reference
/// plan, under the strict order, falling-edge latch and result oracles,
/// with a 2x byte-identical replay.
pub fn run_chime_ay(case: &ChimeAyCase, mode: ChimeMut) -> Result<ChimeResult, String> {
    if !case.in_support() {
        return Err("chime_ay case out of support".into());
    }
    let exe = exe(mode)?;
    let script = render_scenario(case);
    let raw = run_scenario(exe, &script)?;
    let raw2 = run_scenario(exe, &script)?;
    let replay_identical = raw == raw2;
    let plan = plan(case);
    let order = order_violations(&raw);
    let order_ok = order.is_empty();
    let model = AyModel::run(&raw, case.init_orb, case.init_ora);
    let reference = AyModel::run(&plan.raw, case.init_orb, case.init_ora);
    let latch_ok = model.pairs == reference.pairs && model.regs == reference.regs;
    let raw_ok = raw == plan.raw;
    let results_ok = observed_results(&raw)
        == ChimeResults {
            probe: plan.probe,
            nochime: plan.nochime,
            boot: plan.boot,
        }
        && raw.iter().filter(|e| **e == RawEvent::Done).count() == 1;
    let checks = ChimeChecks {
        order_ok,
        latch_ok,
        raw_ok,
        results_ok,
        replay_identical,
    };
    let order_of_checks = [
        ("order", order_ok),
        ("latch", latch_ok),
        ("raw", raw_ok),
        ("results", results_ok),
        ("replay", replay_identical),
    ];
    let signature = order_of_checks
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(name, _)| format!("chime_ay:{name}"));
    Ok(ChimeResult {
        checks,
        passed: signature.is_none(),
        failure_signature: signature,
        events: raw.len(),
    })
}
