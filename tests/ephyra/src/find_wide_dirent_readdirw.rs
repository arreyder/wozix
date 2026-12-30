//! ROCK Slice 194 `find_wide_dirent_readdirw` (A2-1986): lock the A2-1972
//! (`656ee89d`) wide `READDIRW` record contract of `readdir.s`.
//!
//! A2-1920 synthesizes 56-byte ProDOS directory entries for a direct-boot
//! Minix directory that holds a name over 15 characters: the standard 39
//! bytes, `e[39]` = the full length (16..30) and `e[40..54]` = the
//! characters after the standard 15 (`os/maux/direct/pdos.c` `put_name`).
//! `readdir.s` had one record shape -- `RD_SIZE=32`, `RD_NAME` 16 bytes --
//! so `find` printed `/root/cogs-ab-bench.m` for a 21-character name.
//!
//! A2-1972 added a second record **layout**, not a second walk:
//! `READDIRW` stores `RD_FOFF=15` (the classic `READDIR` stores 0, and
//! `:rdentry` clears `RDWIDE` on every call) and every post-name field
//! offset is the classic one + 15, because the name field grew from 16 to
//! 31 bytes.  Inside a 56-byte entry `e[39]` in 16..30 sets the record
//! length to `min(e[39], 30)` and copies characters 15.. from
//! `e[40..54]`; a classic entry, or `e[39] <= 15`, keeps the standard
//! 15-char path.  The case word runs out of bits after 15 shifts, so
//! continuation characters are never case-folded.  `sh` reaches the
//! walkers directly (`shpth2.s`, no `readdir.s` linked), so it states the
//! classic layout itself (`stz RD_FOFF`) before `RD_READSYN`.
//!
//! This slice models the record producer as a **buffer** writer plus the
//! reader that consumes the record at the door's own layout offsets: a
//! write at the wrong base is invisible in the writer's return value but
//! visible here, exactly as it is to `find`.  Fixtures cover classic
//! narrow entries, wide entries at the 15/16/30 boundaries, a wide door on
//! a 39-byte block (`e[39]` is then the *next* entry's byte 0 -- the
//! `RD_ENTLEN >= 40` guard), a classic door on a wide 56-byte block (the
//! door, not the entry, selects the layout), an inconsistent `e[39] < 16`,
//! a corrupt `e[39] > 30`, free slots, and door sequences that expose a
//! stale `RD_FOFF`.  The oracle is the **source entry** the fixture was
//! built from (name, storage type, type, blocks, EOF, dates), never a
//! second read of the same bytes.
//!
//! The TCB boundary is pinned: the patch and the synthesizer are resolved
//! from `656ee89d` and verified by SHA-256, and the model's wide offsets
//! are *derived* from the patch's own `equ` lines, so a drift in either
//! fails the boundary test instead of silently changing what is asserted.
//!
//! Mutants inject: the base 15-char cap, post-name fields stored at the
//! classic base (ignoring `RD_FOFF`), the classic door not resetting
//! `RD_FOFF`, shpth2's direct call not resetting it, a classic name stride
//! for the continuation, an off-by-one continuation base, no
//! `min(e[39],30)` clamp, no `RD_ENTLEN >= 40` guard, `e[39]` accepted
//! below 16, case-folding the continuation, storage type from the wrong
//! nibble, a missing NUL terminator, and `RDWIDE` never set.

use crate::case::{FwdCase, FwdInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

// --- TCB pins -------------------------------------------------------------
const REL_PATCH: &str = "third_party/patches/maux/0038-A2-1972-find-wide-dirents.patch";
const REL_PDOS: &str = "os/maux/direct/pdos.c";
const FWD_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
const FWD_PATCH_SHA: &str = "9af914878672ef966ede9d6f82b79d494ba190ea6685e39b14e04517551d91be";
const FWD_PDOS_SHA: &str = "15cdbc935d2fe0906560cc408d467c253a5ae40e3ee6acd02cb0fc302b46a012";

// --- classic record (inc/readdir.equ at the pinned rev) -------------------
pub const RD_LEN: usize = 0;
pub const RD_NAME: usize = 1;
pub const RD_FTYPE: usize = 17;
pub const RD_STYPE: usize = 18;
pub const RD_EOF: usize = 20;
pub const RD_MDATE: usize = 23;
pub const RD_MTIME: usize = 25;
pub const RD_BLOCKS: usize = 27;
pub const RD_SIZE: usize = 32;

// --- wide record: every post-name field +15, 31-byte name field ----------
pub const RDW_NAME_LEN: usize = 31;
pub const RDW_SIZE: usize = 48;
pub const OFF_WIDE: u8 = 15;
pub const NAME15: usize = 15;
pub const NAME_MAX: usize = 30;

// --- raw ProDOS entry field offsets (readdir.s reads these) --------------
pub const E_FTYPE: usize = 0x10;
pub const E_BLOCKS: usize = 0x13;
pub const E_EOF: usize = 0x15;
pub const E_CASELO: usize = 0x1C;
pub const E_CASEHI: usize = 0x1D;
pub const E_MDATE: usize = 0x21;
pub const E_MTIME: usize = 0x23;
pub const E_EXT_LEN: usize = 39;
pub const E_EXT_NAME: usize = 40;
pub const RAW_NARROW: usize = 39;
pub const RAW_WIDE: usize = 56;

pub const FWD_MAX_INPUTS: usize = 16;

/// The `equ` relations the patch adds: (wide name, classic name, delta).
pub const FWD_WIDE_EQU: [(&str, &str, u8); 6] = [
    ("RDW_FTYPE", "RD_FTYPE", OFF_WIDE),
    ("RDW_STYPE", "RD_STYPE", OFF_WIDE),
    ("RDW_EOF", "RD_EOF", OFF_WIDE),
    ("RDW_MDATE", "RD_MDATE", OFF_WIDE),
    ("RDW_MTIME", "RD_MTIME", OFF_WIDE),
    ("RDW_BLOCKS", "RD_BLOCKS", OFF_WIDE),
];

fn fwd_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PATCH, sha: FWD_PATCH_SHA },
        PinFile { rel: REL_PDOS, sha: FWD_PDOS_SHA },
    ]
}

fn fwd_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_FWD_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1972"));
    }
    cands.push(root);
    cands
}

pub fn fwd_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&fwd_candidates(), FWD_REV, &fwd_files())
}

fn read_rel(tree: &Path, rel: &str) -> Vec<u8> {
    std::fs::read(tree.join(rel)).unwrap_or_default()
}

/// The added (`+`) lines of the pinned patch, one leading `+` stripped.
pub fn fwd_patch_added(patch: &str) -> Vec<String> {
    patch
        .lines()
        .filter(|l| l.starts_with('+') && !l.starts_with("+++"))
        .map(|l| l[1..].to_string())
        .collect()
}

/// Parse `RDW_<FIELD>  equ  RD_<FIELD>+15` out of the pinned added lines.
/// The model's wide offsets come from the source, not a second hand copy.
pub fn fwd_parse_wide_equ(add: &[String]) -> Vec<(String, String, u8)> {
    let mut out = Vec::new();
    for l in add {
        let t: Vec<&str> = l.split_whitespace().collect();
        if t.len() >= 3 && t[0].starts_with("RDW_") && t[1] == "equ" {
            if let Some((base, delta)) = t[2].split_once('+') {
                if let Ok(d) = delta.trim().parse::<u8>() {
                    out.push((t[0].to_string(), base.trim().to_string(), d));
                }
            }
        }
    }
    out
}

/// Boundary assertions against the pinned patch and synthesizer.
pub fn fwd_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let patch = String::from_utf8_lossy(&read_rel(tree, REL_PATCH)).to_string();
    let pdos = String::from_utf8_lossy(&read_rel(tree, REL_PDOS)).to_string();
    let add = fwd_patch_added(&patch);
    let has = |needle: &str| add.iter().any(|l| l.trim_end() == needle);
    let equ = fwd_parse_wide_equ(&add);
    let eq = |w: &str, c: &str, d: u8| equ.iter().any(|(a, b, x)| a == w && b == c && *x == d);
    let p = |needle: &str| pdos.contains(needle);
    let mut v = vec![
        ("patch sha", crate::sha256::sha256_hex(&read_rel(tree, REL_PATCH)) == FWD_PATCH_SHA),
        ("pdos sha", crate::sha256::sha256_hex(&read_rel(tree, REL_PDOS)) == FWD_PDOS_SHA),
        ("wide equ all +15", FWD_WIDE_EQU.iter().all(|(w, c, d)| eq(w, c, *d))),
        ("wide name 31", has("RDW_NAME    equ   1         ;31 name + NUL, case-decoded")),
        ("wide size 48", has("RDW_SIZE    equ   48        ;44 used, 4 pad -- same alignment")),
        ("wide door stores 15", has("            lda   #15              ;wide RDW_* record layout") && has("            sta   RD_FOFF")),
        ("classic door stores 0", has("            stz   RD_FOFF          ;classic RD_* record layout")),
        ("entry resets RDWIDE", has("            stz   RDWIDE")),
        ("wide needs 56-byte entry", has("            cmp   #40")),
        ("wide floor 16", has("            cmp   #16")),
        ("wide ceiling 31", has("            cmp   #31")),
        ("wide clamp 30", has("            lda   #30")),
        ("continuation base 40", has("            adc   #25              ;15 -> 40, 16 -> 41, ...")),
        ("field base PTR0+RD_FOFF", has("RD_GFIELD   lda   PTR0") && has("            adc   RD_FOFF")),
        ("shpth2 states classic", has("            stz   RD_FOFF                ;classic RD_* record --")),
        ("put_name 15-char first copy", p("while (name[n] && n < NAME15) {")),
        ("put_name length nibble", p("e[0] = (uint8_t)(stype << 4 | n);")),
        ("put_name continuation gate", p("    if (name[n]) {")),
        ("put_name full length", p("        e[EXT_LEN] = n;")),
        ("EXT_LEN 39", p("#define EXT_LEN   39")),
        ("EXT_NAME 40", p("#define EXT_NAME  40")),
        ("wide blocks 42", RD_BLOCKS + OFF_WIDE as usize == 42),
        ("wide record holds every field", RDW_SIZE >= RD_BLOCKS + OFF_WIDE as usize + 2 && RDW_SIZE == 48),
        ("classic record holds every field", RD_SIZE >= RD_BLOCKS + 2 && RD_SIZE == 32),
    ];
    v.push(("wide equ parses every field", equ.len() >= FWD_WIDE_EQU.len()));
    v
}

// --- mutants --------------------------------------------------------------
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum FwdMut {
    Clean,
    Len15Cap,
    NoFoff,
    FoffNotReset,
    Shpth2NoReset,
    NoContinuation,
    ContOff1,
    NoClamp30,
    NoEntlenGuard,
    WideAtAnyLen,
    FoldContinuation,
    StTypeNibble,
    NoNul,
    NoWideFlag,
}
pub const FWD_MUTATIONS: [FwdMut; 13] = [
    FwdMut::Len15Cap,
    FwdMut::NoFoff,
    FwdMut::FoffNotReset,
    FwdMut::Shpth2NoReset,
    FwdMut::NoContinuation,
    FwdMut::ContOff1,
    FwdMut::NoClamp30,
    FwdMut::NoEntlenGuard,
    FwdMut::WideAtAnyLen,
    FwdMut::FoldContinuation,
    FwdMut::StTypeNibble,
    FwdMut::NoNul,
    FwdMut::NoWideFlag,
];
impl FwdMut {
    pub fn tag(&self) -> &'static str {
        match self {
            FwdMut::Clean => "clean",
            FwdMut::Len15Cap => "base-15-char-cap",
            FwdMut::NoFoff => "fields-ignore-rd-foff",
            FwdMut::FoffNotReset => "classic-door-keeps-foff",
            FwdMut::Shpth2NoReset => "shpth2-keeps-foff",
            FwdMut::NoContinuation => "classic-stride-continuation",
            FwdMut::ContOff1 => "continuation-base-off-by-one",
            FwdMut::NoClamp30 => "no-min-e39-30",
            FwdMut::NoEntlenGuard => "no-entlen-40-guard",
            FwdMut::WideAtAnyLen => "wide-below-16",
            FwdMut::FoldContinuation => "fold-continuation",
            FwdMut::StTypeNibble => "stype-low-nibble",
            FwdMut::NoNul => "no-nul-terminator",
            FwdMut::NoWideFlag => "rdwide-never-set",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            FwdMut::Clean => "clean",
            FwdMut::Len15Cap | FwdMut::NoFoff | FwdMut::NoNul => "record-layout",
            FwdMut::FoffNotReset | FwdMut::Shpth2NoReset => "door-state",
            FwdMut::NoContinuation | FwdMut::ContOff1 | FwdMut::FoldContinuation | FwdMut::NoWideFlag => "continuation",
            FwdMut::NoClamp30 | FwdMut::NoEntlenGuard | FwdMut::WideAtAnyLen => "length-bound",
            FwdMut::StTypeNibble => "field-encoding",
        }
    }
    fn index(&self) -> usize {
        match self {
            FwdMut::Clean => 0,
            FwdMut::Len15Cap => 1,
            FwdMut::NoFoff => 2,
            FwdMut::FoffNotReset => 3,
            FwdMut::Shpth2NoReset => 4,
            FwdMut::NoContinuation => 5,
            FwdMut::ContOff1 => 6,
            FwdMut::NoClamp30 => 7,
            FwdMut::NoEntlenGuard => 8,
            FwdMut::WideAtAnyLen => 9,
            FwdMut::FoldContinuation => 10,
            FwdMut::StTypeNibble => 11,
            FwdMut::NoNul => 12,
            FwdMut::NoWideFlag => 13,
        }
    }
}

// --- the producer side (pdos.c put_name) ---------------------------------
/// A source directory entry: the **oracle** for the model.  The fixture
/// builds raw ProDOS bytes from it exactly as `put_name` does.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FwdSrc {
    pub name: String,
    pub stype: u8,
    pub ftype: u8,
    pub ino: u16,
    pub blocks: u16,
    pub eof: u32,
    pub mdate: u16,
    pub mtime: u16,
    /// `e[39]` override for the inconsistent-entry families (0 = natural).
    pub ext_override: u8,
}

fn name_char(i: usize, variant: u32) -> char {
    const BASE: &[u8] = b"abcdefghijklmnopqrstuvwxyz0123456789.-_";
    // Every fourth position is an uppercase letter, so a continuation
    // (index >= 15) always carries one for the fold mutant to spoil.
    if (i + variant as usize) % 4 == 3 {
        (b'A' + (i % 26) as u8) as char
    } else {
        BASE[(i * 7 + variant as usize * 3) % BASE.len()] as char
    }
}

pub fn fwd_name(len: usize, variant: u32) -> String {
    (0..len).map(|i| name_char(i, variant)).collect()
}

/// Build the raw 56-byte window a wide entry occupies.  A narrow entry's
/// window still carries the following bytes: `e[39]` is then the next
/// entry's byte 0, which is exactly what the `RD_ENTLEN` guard protects.
pub fn fwd_raw_entry(src: &FwdSrc, entlen: u16) -> Vec<u8> {
    let name = src.name.as_bytes();
    let mut e = vec![0u8; RAW_WIDE];
    let n = name.len().min(NAME15);
    e[0] = (src.stype << 4) | n as u8;
    let mut word: u16 = 0x8000; // bit 15 = "case word valid"
    for i in 0..n {
        let fold = name[i].is_ascii_lowercase();
        e[1 + i] = if fold { name[i].to_ascii_uppercase() } else { name[i] };
        if fold {
            word |= 1 << (14 - i);
        }
    }
    e[E_CASELO] = (word & 0xFF) as u8;
    e[E_CASEHI] = (word >> 8) as u8;
    e[E_FTYPE] = src.ftype;
    e[0x11..0x13].copy_from_slice(&src.ino.to_le_bytes());
    e[E_BLOCKS..E_BLOCKS + 2].copy_from_slice(&src.blocks.to_le_bytes());
    let b = src.eof.to_le_bytes();
    e[E_EOF..E_EOF + 3].copy_from_slice(&b[..3]);
    e[E_MDATE..E_MDATE + 2].copy_from_slice(&src.mdate.to_le_bytes());
    e[E_MTIME..E_MTIME + 2].copy_from_slice(&src.mtime.to_le_bytes());
    // continuation: verbatim after the 15th character, full length in e[39]
    // (an override models a corrupt/oversized e[39] on a consistent entry)
    let ext = if src.ext_override != 0 { src.ext_override } else { name.len() as u8 };
    if name.len() > NAME15 && entlen as usize >= RAW_WIDE {
        for (k, c) in name[NAME15..].iter().enumerate() {
            e[E_EXT_NAME + k] = *c;
        }
        e[E_EXT_LEN] = ext;
    } else if src.ext_override != 0 {
        e[E_EXT_LEN] = src.ext_override;
    }
    if (entlen as usize) < RAW_WIDE {
        // a 39-byte entry: e[39] is the next slot's byte 0 (storage << 4 | len)
        e[E_EXT_LEN] = (1u8 << 4) | n as u8;
    }
    e
}

/// The `e[39]` the synthesizer wrote, from the source entry alone.
fn src_ext_len(src: &FwdSrc) -> u8 {
    if src.ext_override != 0 {
        src.ext_override
    } else if src.name.len() > NAME15 {
        src.name.len() as u8
    } else {
        0
    }
}

// --- the record producer (readdir.s) -------------------------------------
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Door {
    Classic,
    Wide,
    /// `shpth2.s`'s direct `RD_READSYN` call: classic, but the *caller*
    /// stores `RD_FOFF=0` because `sh` links no `readdir.s`.
    Shpth2Direct,
}
impl Door {
    pub fn tag(&self) -> &'static str {
        match self {
            Door::Classic => "classic",
            Door::Wide => "wide",
            Door::Shpth2Direct => "shpth2",
        }
    }
    pub fn foff(&self) -> u8 {
        match self {
            Door::Classic | Door::Shpth2Direct => 0,
            Door::Wide => OFF_WIDE,
        }
    }
}

/// Per-process BSS the real module keeps: `RD_FOFF` and `RDWIDE`.
#[derive(Clone, Copy, Debug, Default)]
pub struct RdState {
    pub foff: u8,
    pub wide: u8,
}

/// One deterministic call: a door, an entry window, the block's entry
/// length, and the caller's record buffer size.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FwdStep {
    pub door: Door,
    pub entlen: u16,
    pub buf_len: usize,
    pub raw: Vec<u8>,
    pub dirty: u8,
}

/// The record as the **reader** sees it, read at the door's own layout
/// offsets (the classic `RD_*` or the wide `RDW_*` cells).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FwdRec {
    pub len: u8,
    pub name: Vec<u8>,
    pub nul_ok: bool,
    pub ftype: u8,
    pub stype: u8,
    pub eof: u32,
    pub mdate: u16,
    pub mtime: u16,
    pub blocks: u16,
    pub wide: bool,
    pub overflow: bool,
}

fn put(buf: &mut [u8], at: usize, v: u8, ovf: &mut bool) {
    if at < buf.len() {
        buf[at] = v;
    } else {
        *ovf = true;
    }
}
fn put16(buf: &mut [u8], at: usize, v: u16, ovf: &mut bool) {
    for (k, b) in v.to_le_bytes().iter().enumerate() {
        put(buf, at + k, *b, ovf);
    }
}

fn door_store(st: &mut RdState, door: Door, m: FwdMut) {
    let f = door.foff();
    let reset = match door {
        Door::Classic | Door::Wide => m != FwdMut::FoffNotReset,
        Door::Shpth2Direct => m != FwdMut::Shpth2NoReset,
    };
    if reset {
        st.foff = f;
    }
}

/// One `READDIR`/`READDIRW`/direct-`RD_READSYN` call over `step.raw`.
/// `None` = free slot.  The record is written into a caller buffer and
/// read back at the door's layout base, so a write at the wrong base is
/// observable exactly as it is to `find`/`ls`/`sh`.
pub fn fwd_read(st: &mut RdState, step: &FwdStep, m: FwdMut) -> Option<FwdRec> {
    door_store(st, step.door, m);
    let e = &step.raw;
    let nlen = e[0] & 0x0F;
    if nlen == 0 {
        return None; // `and #$0F` / `beq :skip`
    }
    st.wide = 0; // `:rdentry` stz RDWIDE
    let mut len = nlen as usize;
    let entlen_ok = m == FwdMut::NoEntlenGuard || step.entlen as usize >= RAW_WIDE;
    if st.foff != 0 && entlen_ok && e.len() > E_EXT_LEN {
        let l = e[E_EXT_LEN];
        let floor = if m == FwdMut::WideAtAnyLen { 1 } else { 16 };
        if l >= floor {
            len = if m == FwdMut::NoClamp30 { l as usize } else { (l as usize).min(NAME_MAX) };
            if m != FwdMut::NoWideFlag {
                st.wide = 1;
            }
        }
    }
    if m == FwdMut::Len15Cap {
        len = len.min(NAME15);
    }
    let mut buf = vec![step.dirty; step.buf_len];
    let mut ovf = false;
    // len and the name go through PTR0 (RDW_LEN/RDW_NAME == RD_LEN/RD_NAME).
    put(&mut buf, RD_LEN, len as u8, &mut ovf);
    let word = (e[E_CASEHI] as u16) << 8 | e[E_CASELO] as u16;
    let valid = word & 0x8000 != 0;
    for i in 0..len {
        let src = if i >= NAME15 && st.wide != 0 {
            match m {
                FwdMut::NoContinuation => 1 + i,
                FwdMut::ContOff1 => E_EXT_NAME + (i - NAME15) - 1,
                _ => E_EXT_NAME + (i - NAME15),
            }
        } else {
            1 + i
        };
        let byte = *e.get(src).unwrap_or(&0);
        let mut c = byte | 0x80;
        let bit = 14i32 - i as i32;
        let mut fold = valid && bit >= 0 && (word >> bit) & 1 == 1;
        if m == FwdMut::FoldContinuation && i >= NAME15 {
            fold = true;
        }
        if fold && (0xC1..0xDB).contains(&c) {
            c |= 0x20;
        }
        put(&mut buf, RD_NAME + i, c, &mut ovf);
    }
    if m != FwdMut::NoNul {
        put(&mut buf, RD_NAME + len, 0, &mut ovf);
    }
    let foff = if m == FwdMut::NoFoff { 0 } else { st.foff as usize };
    let stype = if m == FwdMut::StTypeNibble { e[0] & 0x0F } else { e[0] >> 4 };
    put(&mut buf, foff + RD_FTYPE, e[E_FTYPE], &mut ovf);
    put(&mut buf, foff + RD_STYPE, stype, &mut ovf);
    for k in 0..3 {
        put(&mut buf, foff + RD_EOF + k, e[E_EOF + k], &mut ovf);
    }
    put16(&mut buf, foff + RD_MDATE, u16::from_le_bytes([e[E_MDATE], e[E_MDATE + 1]]), &mut ovf);
    put16(&mut buf, foff + RD_MTIME, u16::from_le_bytes([e[E_MTIME], e[E_MTIME + 1]]), &mut ovf);
    put16(&mut buf, foff + RD_BLOCKS, u16::from_le_bytes([e[E_BLOCKS], e[E_BLOCKS + 1]]), &mut ovf);
    // --- the reader: the door's own layout offsets ---
    let rf = step.door.foff() as usize;
    let get = |o: usize| -> u8 { *buf.get(rf + o).unwrap_or(&0) };
    let rlen = buf[RD_LEN] as usize;
    let name = (0..rlen).map(|i| buf.get(RD_NAME + i).copied().unwrap_or(0)).collect::<Vec<u8>>();
    let nul_ok = buf.get(RD_NAME + rlen) == Some(&0);
    let eof = u32::from_le_bytes([get(RD_EOF), get(RD_EOF + 1), get(RD_EOF + 2), 0]);
    Some(FwdRec {
        len: rlen as u8,
        name,
        nul_ok,
        ftype: get(RD_FTYPE),
        stype: get(RD_STYPE),
        eof,
        mdate: u16::from_le_bytes([get(RD_MDATE), get(RD_MDATE + 1)]),
        mtime: u16::from_le_bytes([get(RD_MTIME), get(RD_MTIME + 1)]),
        blocks: u16::from_le_bytes([get(RD_BLOCKS), get(RD_BLOCKS + 1)]),
        wide: st.wide != 0,
        overflow: ovf,
    })
}

/// The **contract** answer for one step, built from the source entry (the
/// oracle).  Deliberately history-free: every door states its own layout,
/// which is what the `RD_FOFF` reset buys.
pub fn fwd_expect(src: &FwdSrc, step: &FwdStep) -> Option<FwdRec> {
    let nlen = src.name.len().min(NAME15) as u8;
    if nlen == 0 {
        return None;
    }
    let mut len = nlen as usize;
    let mut wide = false;
    if step.door == Door::Wide && step.entlen as usize >= RAW_WIDE {
        let l = src_ext_len(src);
        if l >= 16 {
            len = (l as usize).min(NAME_MAX);
            wide = true;
        }
    }
    let name = src.name.as_bytes()[..len].iter().map(|c| c | 0x80).collect::<Vec<u8>>();
    let foff = step.door.foff() as usize;
    let mut overflow = 1 + len >= step.buf_len;
    for (o, n) in [
        (RD_FTYPE, 1usize),
        (RD_STYPE, 1),
        (RD_EOF, 3),
        (RD_MDATE, 2),
        (RD_MTIME, 2),
        (RD_BLOCKS, 2),
    ] {
        if foff + o + n > step.buf_len {
            overflow = true;
        }
    }
    Some(FwdRec {
        len: len as u8,
        name,
        nul_ok: true,
        ftype: src.ftype,
        stype: src.stype,
        eof: src.eof,
        mdate: src.mdate,
        mtime: src.mtime,
        blocks: src.blocks,
        wide,
        overflow,
    })
}

/// Deterministic fixture: a source entry plus the call(s) that read it.
pub fn fwd_fixture(inp: &FwdInput) -> (FwdSrc, Vec<FwdStep>) {
    let a = inp.a as usize;
    // (name length, block entry length, first door, optional second door,
    //  e[39] override, storage type)
    let (len, entlen, door0, door1, ext_override, stype) = match inp.kind {
        0 => (1 + a % 14, RAW_NARROW as u16, Door::Classic, None, 0, 1),
        1 => (15, RAW_NARROW as u16, Door::Classic, None, 0, 1),
        2 => (16, RAW_WIDE as u16, Door::Wide, None, 0, 1),
        3 => (16 + a % 6, RAW_WIDE as u16, Door::Wide, None, 0, 2),
        4 => (30, RAW_WIDE as u16, Door::Wide, None, 0, 0x0E),
        5 => (1 + a % 15, RAW_NARROW as u16, Door::Wide, None, 0, 1),
        6 => (12, RAW_WIDE as u16, Door::Wide, None, 5, 1),
        7 => (30, RAW_WIDE as u16, Door::Wide, None, (31 + a % 200) as u8, 1),
        8 => (18, RAW_WIDE as u16, Door::Classic, None, 0, 1),
        9 => (21, RAW_WIDE as u16, Door::Wide, Some(Door::Classic), 0, 1),
        _ => (21, RAW_WIDE as u16, Door::Wide, Some(Door::Shpth2Direct), 0, 1),
    };
    let len = len.max(1).min(NAME_MAX);
    let src = FwdSrc {
        name: fwd_name(len, inp.b),
        stype,
        ftype: 0x04 + (inp.c as u8 & 0x03),
        ino: 0x0100 + inp.b as u16,
        blocks: 1 + (inp.a as u16 % 40),
        eof: 0x1000 + inp.a * 7,
        mdate: 0x3000 + (inp.c as u16 & 0x1FF),
        mtime: 0x0B00 + (inp.b as u16 & 0xFF),
        ext_override,
    };
    let raw = fwd_raw_entry(&src, entlen);
    let mut steps = vec![FwdStep {
        door: door0,
        entlen,
        buf_len: if door0 == Door::Wide { RDW_SIZE } else { RD_SIZE },
        raw: raw.clone(),
        dirty: 0xA5,
    }];
    if let Some(d1) = door1 {
        steps.push(FwdStep { door: d1, entlen, buf_len: RD_SIZE, raw, dirty: 0xA5 });
    }
    (src, steps)
}

fn shape(r: &FwdRec) -> String {
    format!(
        "len={} name={} nul={} ft={} st={} eof={} md={} mt={} bl={} wide={} ovf={}",
        r.len,
        String::from_utf8_lossy(&r.name),
        r.nul_ok as u8,
        r.ftype,
        r.stype,
        r.eof,
        r.mdate,
        r.mtime,
        r.blocks,
        r.wide as u8,
        r.overflow as u8
    )
}

pub fn fwd_witness_inputs() -> Vec<FwdInput> {
    let mk = |kind: u8, a: u32, b: u32, c: u32| FwdInput { kind, a, b, c };
    vec![
        mk(0, 3, 1, 0),   // classic short
        mk(1, 0, 2, 1),   // classic 15 (max)
        mk(2, 0, 3, 0),   // wide 16 (min)
        mk(3, 2, 4, 0),   // wide 18 (cogs-ab-bench shape)
        mk(4, 0, 5, 0),   // wide 30 (max)
        mk(5, 9, 6, 0),   // wide door on a 39-byte block
        mk(6, 0, 7, 0),   // inconsistent e[39] < 16
        mk(7, 0, 8, 0),   // corrupt e[39] > 30
        mk(8, 0, 9, 0),   // classic door on a wide block
        mk(9, 0, 10, 0),  // wide then classic (stale RD_FOFF)
        mk(10, 0, 11, 0), // wide then shpth2 direct (stale RD_FOFF)
        mk(4, 0, 12, 0),  // wide 30, second variant
        mk(3, 5, 13, 0),  // wide 21, second variant
    ]
}
pub fn fwd_witness_case() -> FwdCase {
    FwdCase { inputs: fwd_witness_inputs() }
}

/// Truth-table shape: the classic/wide totals the model depends on.
pub fn fwd_clean_shape() -> Result<String, String> {
    let mut classic = 0usize;
    let mut wide = 0usize;
    let mut calls = 0usize;
    for inp in fwd_witness_inputs() {
        let (_, steps) = fwd_fixture(&inp);
        let mut st = RdState::default();
        for s in &steps {
            calls += 1;
            if let Some(r) = fwd_read(&mut st, s, FwdMut::Clean) {
                if r.wide {
                    wide += 1
                } else {
                    classic += 1
                }
            }
        }
    }
    Ok(format!(
        "witness[inputs={} calls={} classic={} wide={}]",
        fwd_witness_inputs().len(),
        calls,
        classic,
        wide
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FwdRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_fwd(case: &FwdCase, mode: FwdMut) -> Result<FwdRun, String> {
    if !case.in_support() {
        return Err("find_wide_dirent_readdirw: case out of support".into());
    }
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let (src, steps) = fwd_fixture(inp);
        let mut st = RdState::default();
        for (k, step) in steps.iter().enumerate() {
            let g = fwd_read(&mut st, step, mode);
            let e = fwd_expect(&src, step);
            if g != e {
                failures.push(format!(
                    "fwd:input{i}:step{k}:exp=[{}]:got=[{}]",
                    e.as_ref().map(shape).unwrap_or_else(|| "none".into()),
                    g.as_ref().map(shape).unwrap_or_else(|| "none".into())
                ));
            }
            got.push(format!(
                "fwd i={i} k={k} door={} entlen={} got=[{}]",
                step.door.tag(),
                step.entlen,
                g.as_ref().map(shape).unwrap_or_else(|| "none".into())
            ));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(FwdRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_fwd_clean(case: &FwdCase, _m: bool) -> Result<FwdRun, String> {
    run_fwd(case, FwdMut::Clean)
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FwdMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}
fn fwd_sig_kind(k: &str) -> String {
    if k == "survived" {
        "survived".into()
    } else if k.starts_with("build-error:") {
        "build-error".into()
    } else {
        k.split(':').nth(1).unwrap_or("fail").to_string()
    }
}
pub fn fwd_audit_line(a: &FwdMutantAudit) -> String {
    format!("fwd: mutation {} killed={} sig={}", a.mutant, a.killed, fwd_sig_kind(&a.killed_by))
}
pub fn fwd_mutation_audit() -> Vec<FwdMutantAudit> {
    static A: OnceLock<Vec<FwdMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = fwd_witness_case();
        FWD_MUTATIONS
            .iter()
            .map(|&m| {
                let (killed, by) = match run_fwd(&case, m) {
                    Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                    Ok(_) => (false, "survived".to_string()),
                    Err(e) => (true, format!("build-error:{e}")),
                };
                FwdMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
            })
            .collect()
    })
    .clone()
}
pub fn write_audit_json(audit: &[FwdMutantAudit], path: &std::path::Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = fwd_witness_case();
        assert!(case.in_support());
        let r = run_fwd(&case, FwdMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = fwd_mutation_audit();
        assert_eq!(audit.len(), FWD_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", fwd_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
