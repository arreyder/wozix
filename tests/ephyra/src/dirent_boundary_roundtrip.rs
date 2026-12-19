//! ROCK Slice 188 `dirent_boundary_roundtrip` (A2-1933): lock the
//! A2-1920 wide-entry contract of the direct-boot directory path.
//!
//! The direct kernel synthesizes ProDOS-shape directory blocks from
//! Minix v2 directories (`os/maux/direct/pdos.c make_dirblk`) and the
//! SDK reads them back (`sdk/maux/common/dir.c`).  A2-1920 made the
//! synthesized entries always the wide 56-byte shape: the standard 39
//! bytes plus `e[39]` = full length (16..30) and `e[40..54]` the
//! characters after the standard 15; the header publishes the geometry
//! (`blk[0x23]` entry length, `blk[0x24]` entries per block,
//! `blk[0x25..0x26]` active count) so a 15-char-only reader still walks
//! every block.
//!
//! This slice is a deterministic host model of that producer/reader
//! pair over boundary filenames (1, 14, 15, 16, 17 "cogs-ab-bench.msh",
//! 29, 30 chars), mixed case, dots/hyphens, zero-ino holes, and
//! multi-block directories.  Golden invariant: every name the reader
//! emits round-trips byte-identically into `lookup`/`stat` (exact
//! inode, zero 15-char truncation, zero trailing garbage, no
//! duplicate/dropped entries across block boundaries).
//!
//! Mutants inject the real defect classes: the `NAME15` cap, an
//! off-by-one continuation length, a dropped last slot, a reader that
//! does not skip zeroed slots, case corruption, a reader that ignores
//! the published geometry, a reader that ignores the continuation,
//! lost `d_ino`, 15-byte copy without the length nibble, a skipped
//! first slot after a block transition, swapped block-boundary
//! entries, and a count that includes holes.

use crate::case::{DbrCase, DbrInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::sync::OnceLock;

pub const DBR_ENTLEN: usize = 56;
pub const DBR_EPB: usize = 9;
pub const DBR_NAME15: usize = 15;
pub const DBR_NAME_MAX: usize = 30;
pub const DBR_MAX_INPUTS: usize = 24;
pub const DBR_MAX_N: u32 = 35;
pub const DBR_MAX_HOLES: u32 = 4;

/// Deterministic boundary/mixed-case name generator.  `kind` selects the
/// fixture family, `i` the entry index; lengths cycle through the
/// boundary set (1, 14, 15, 16, 17, 29, 30) so every block carries at
/// least one wide name.
pub fn dbr_name(kind: u8, i: u32) -> Vec<u8> {
    const BOUND: [usize; 7] = [1, 14, 15, 16, 17, 29, 30];
    let len = match kind {
        1 => 1 + (i as usize % 30),                       // mixed case/dots/hyphens, all lengths
        6 => 1 + (i as usize % 30),                       // every length 1..30
        8 => 17,                                          // continuation-heavy
        9 => 16 + (i as usize % 15),                      // shared 15-char prefix, differing tails
        _ => BOUND[(i as usize) % BOUND.len()],
    };
    let mut out = Vec::with_capacity(len);
    let alpha = b"aBcDeFgHiJkLmNoPqRsTuVwXyZ0123456789";
    for j in 0..len {
        let c = match kind {
            1 => {
                if j == 0 { b'A' + ((i as u8) % 26) }
                else if j == 5 { b'.' }
                else if j == 9 { b'-' }
                else if j == 12 { b'_' }
                else { alpha[((i as usize * 7 + j * 13) % alpha.len())] }
            }
            9 if j < 15 => b"cogs-ab-bench-m"[j],
            9 => b"xyz"[j % 3],
            _ => alpha[((i as usize * 7 + j * 13) % alpha.len())],
        };
        out.push(c);
    }
    if kind == 9 { out[14] = b'.'; }
    out
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum DbrMut {
    Clean,
    Name15Cap,
    OffByOneLen,
    DropLastSlot,
    HoleNotSkipped,
    CaseFold,
    StrideNarrow,
    ContIgnored,
    InoLost,
    TrailingGarbage,
    BlockSkipFirst,
    BoundarySwap,
    CountHoles,
}
pub const DBR_MUTATIONS: [DbrMut; 12] = [
    DbrMut::Name15Cap,
    DbrMut::OffByOneLen,
    DbrMut::DropLastSlot,
    DbrMut::HoleNotSkipped,
    DbrMut::CaseFold,
    DbrMut::StrideNarrow,
    DbrMut::ContIgnored,
    DbrMut::InoLost,
    DbrMut::TrailingGarbage,
    DbrMut::BlockSkipFirst,
    DbrMut::BoundarySwap,
    DbrMut::CountHoles,
];
impl DbrMut {
    pub fn tag(&self) -> &'static str {
        match self {
            DbrMut::Clean => "clean",
            DbrMut::Name15Cap => "name15-cap",
            DbrMut::OffByOneLen => "off-by-one-cont-len",
            DbrMut::DropLastSlot => "dropped-last-slot",
            DbrMut::HoleNotSkipped => "zeroed-slot-not-skipped",
            DbrMut::CaseFold => "case-fold",
            DbrMut::StrideNarrow => "narrow-stride-39",
            DbrMut::ContIgnored => "continuation-ignored",
            DbrMut::InoLost => "d-ino-lost",
            DbrMut::TrailingGarbage => "trailing-garbage",
            DbrMut::BlockSkipFirst => "block-first-slot-skipped",
            DbrMut::BoundarySwap => "boundary-swap",
            DbrMut::CountHoles => "count-includes-holes",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            DbrMut::Clean => "clean",
            DbrMut::Name15Cap | DbrMut::ContIgnored | DbrMut::StrideNarrow => "name15-cap",
            DbrMut::OffByOneLen | DbrMut::TrailingGarbage => "name-length",
            DbrMut::DropLastSlot | DbrMut::BlockSkipFirst | DbrMut::BoundarySwap => "block-walk",
            DbrMut::HoleNotSkipped | DbrMut::CountHoles => "holes",
            DbrMut::CaseFold | DbrMut::InoLost => "identity",
        }
    }
    fn index(&self) -> usize {
        match self {
            DbrMut::Clean => 0,
            DbrMut::Name15Cap => 1,
            DbrMut::OffByOneLen => 2,
            DbrMut::DropLastSlot => 3,
            DbrMut::HoleNotSkipped => 4,
            DbrMut::CaseFold => 5,
            DbrMut::StrideNarrow => 6,
            DbrMut::ContIgnored => 7,
            DbrMut::InoLost => 8,
            DbrMut::TrailingGarbage => 9,
            DbrMut::BlockSkipFirst => 10,
            DbrMut::BoundarySwap => 11,
            DbrMut::CountHoles => 12,
        }
    }
}

fn put_name(e: &mut [u8], stype: u8, name: &[u8], mode: DbrMut) {
    let mut n = 0usize;
    while n < name.len() && n < DBR_NAME15 {
        e[1 + n] = name[n];
        n += 1;
    }
    e[0] = (stype << 4) | (n as u8);
    if mode == DbrMut::Name15Cap {
        return;
    }
    if n < name.len() {
        let mut p = 40usize;
        while n < name.len() {
            e[p] = name[n];
            p += 1;
            n += 1;
        }
        e[39] = if mode == DbrMut::OffByOneLen { (n + 1) as u8 } else { n as u8 };
    }
}

/// The (block, slot) of entry index `i` in the synthesized layout: block 0
/// holds indices 0..7 in slots 1..8, later blocks hold 9 entries each from
/// slot 0 (mirrors `make_dirblk`'s `first = DIR_PER-1 + (k-1)*DIR_PER`).
fn slot_of(i: usize) -> (usize, usize) {
    if i < DBR_EPB - 1 {
        (0, i + 1)
    } else {
        (1 + (i - (DBR_EPB - 1)) / DBR_EPB, (i - (DBR_EPB - 1)) % DBR_EPB)
    }
}

/// Produce the synthesized 512-byte blocks for `entries` (live, compacted)
/// with `fcount` in the header.  `zeroed` lists entry indices whose slots
/// are blanked afterwards (deleted inside the block).  `mode` injects
/// producer-side defects.
fn produce(mode: DbrMut, entries: &[(u16, Vec<u8>)], fcount: usize, zeroed: &[usize], count_bias: usize) -> Vec<[u8; 512]> {
    let nfiles = entries.len();
    let nblocks = (nfiles + DBR_EPB) / DBR_EPB;
    let mut blocks = vec![[0u8; 512]; nblocks.max(1)];
    let dropped = if mode == DbrMut::DropLastSlot { 1 } else { 0 };
    for (i, (ino, name)) in entries.iter().enumerate() {
        if i + dropped >= nfiles {
            break;
        }
        let (b, slot) = slot_of(i);
        let base = 4 + slot * DBR_ENTLEN;
        let mut e = [0u8; DBR_ENTLEN];
        put_name(&mut e, 0x0E, name, mode);
        e[0x10] = 0x04; // file type
        e[0x11] = (*ino & 0xFF) as u8;
        e[0x12] = (*ino >> 8) as u8;
        blocks[b][base..base + DBR_ENTLEN].copy_from_slice(&e);
    }
    for z in zeroed {
        if *z < nfiles {
            let (b, slot) = slot_of(*z);
            let base = 4 + slot * DBR_ENTLEN;
            blocks[b][base..base + DBR_ENTLEN].fill(0);
        }
    }
    // Header: geometry + active count.
    let h = 4usize;
    blocks[0][h] = 0xE4; // directory header, name "DIR" (4)
    blocks[0][h + 1] = b'D';
    blocks[0][h + 2] = b'I';
    blocks[0][h + 3] = b'R';
    blocks[0][h + 0x1F] = DBR_ENTLEN as u8;
    blocks[0][h + 0x20] = DBR_EPB as u8;
    let count = fcount + count_bias;
    blocks[0][h + 0x21] = (count & 0xFF) as u8;
    blocks[0][h + 0x22] = ((count >> 8) & 0xFF) as u8;
    if mode == DbrMut::BoundarySwap {
        for b in 0..blocks.len().saturating_sub(1) {
            // swap block b's last slot with block b+1's first slot
            let last = 4 + (DBR_EPB - 1) * DBR_ENTLEN;
            let mut x = [0u8; DBR_ENTLEN];
            let mut y = [0u8; DBR_ENTLEN];
            x.copy_from_slice(&blocks[b][last..last + DBR_ENTLEN]);
            y.copy_from_slice(&blocks[b + 1][4..4 + DBR_ENTLEN]);
            blocks[b][last..last + DBR_ENTLEN].copy_from_slice(&y);
            blocks[b + 1][4..4 + DBR_ENTLEN].copy_from_slice(&x);
        }
    }
    blocks
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct Walk {
    d_ino: u32,
    ino: u16,
    name: Vec<u8>,
}

fn decode_name(e: &[u8], entlen: usize, mode: DbrMut) -> Vec<u8> {
    let mut out = Vec::with_capacity(DBR_NAME_MAX);
    if mode == DbrMut::TrailingGarbage {
        for i in 0..DBR_NAME15 {
            out.push(e[1 + i]);
        }
        return out;
    }
    let len = (e[0] & 0x0F) as usize;
    for i in 0..len {
        let mut c = e[1 + i] & 0x7F;
        if mode == DbrMut::CaseFold {
            c = c.to_ascii_lowercase();
        }
        out.push(c);
    }
    if mode != DbrMut::ContIgnored && entlen >= 40 && e[39] > 15 {
        let full = (e[39] as usize).min(DBR_NAME_MAX);
        for i in DBR_NAME15..full {
            out.push(e[40 + i - DBR_NAME15] & 0x7F);
        }
    }
    out
}

/// Reader model mirroring `dir.c` `start`/`next`/`name` with the mode's
/// injected defects.  Returns (entries, fcount as published).
fn read(mode: DbrMut, blocks: &[[u8; 512]]) -> (Vec<Walk>, usize) {
    let (entlen, epb) = if mode == DbrMut::StrideNarrow { (39usize, 13usize) } else { (DBR_ENTLEN, DBR_EPB) };
    let fcount = blocks[0][0x25] as usize | ((blocks[0][0x26] as usize) << 8);
    let mut out = Vec::new();
    let mut block = 0usize;
    let mut slot = 1usize;
    let mut index = 0u32;
    loop {
        if out.len() >= fcount || block >= blocks.len() {
            break;
        }
        if slot >= epb {
            block += 1;
            slot = if mode == DbrMut::BlockSkipFirst && block > 0 { 1 } else { 0 };
            continue;
        }
        let base = 4 + slot * entlen;
        let e = &blocks[block][base..base + DBR_ENTLEN.min(entlen.max(39))];
        slot += 1;
        index += 1;
        let active = if mode == DbrMut::HoleNotSkipped { true } else { (e[0] & 0x0F) != 0 && (e[0] & 0xF0) != 0 };
        if active {
            out.push(Walk {
                d_ino: if mode == DbrMut::InoLost { 0 } else { index },
                ino: e[0x11] as u16 | ((e[0x12] as u16) << 8),
                name: decode_name(e, entlen, mode),
            });
        }
    }
    (out, fcount)
}

/// The live source entries for one input, plus the zeroed slot indices.
fn fixture(inp: &DbrInput) -> (Vec<(u16, Vec<u8>)>, Vec<usize>) {
    let n = inp.n.min(DBR_MAX_N) as usize;
    let mut entries = Vec::with_capacity(n);
    for i in 0..n {
        // input holes: every 5th entry is a deleted (zero-ino) Minix entry
        if inp.holes > 0 && (i as u32) % 5 == 4 && (i as u32) / 5 < inp.holes {
            continue;
        }
        entries.push(((i as u16) + 2, dbr_name(inp.kind, i as u32)));
    }
    // block holes (kind 7): zeroed slots inside the synthesized blocks
    let zeroed: Vec<usize> = if inp.kind == 7 {
        (0..inp.holes.min(3) as usize).map(|k| 3 + k * 4).collect()
    } else {
        Vec::new()
    };
    (entries, zeroed)
}

fn model_line(mode: DbrMut, inp: &DbrInput) -> String {
    let (entries, zeroed) = fixture(inp);
    let live: Vec<(usize, &(u16, Vec<u8>))> = entries
        .iter()
        .enumerate()
        .filter(|(i, _)| !zeroed.contains(i))
        .collect();
    let fcount = live.len();
    let count_bias = if mode == DbrMut::CountHoles { (inp.n as usize).saturating_sub(entries.len()) } else { 0 };
    let blocks = produce(mode, &entries, fcount, &zeroed, count_bias);
    let (emitted, published) = read(mode, &blocks);
    // Golden oracle: the source order, minus zeroed slots, d_ino = slot walk
    // index (1 + entry index; zeroing does not move later entries).
    let expected: Vec<Walk> = live
        .iter()
        .map(|(i, (ino, name))| Walk { d_ino: (*i as u32) + 1, ino: *ino, name: name.clone() })
        .collect();
    let mut ok = emitted == expected;
    // Every source entry round-trips into lookup/stat exactly once; zeroed
    // slots never appear.  Names stay <= 30 bytes with no NUL garbage.
    for (i, (ino, name)) in entries.iter().enumerate() {
        let hit = emitted.iter().filter(|w| &w.name == name && w.ino == *ino).count();
        let want = if zeroed.contains(&i) { 0 } else { 1 };
        if hit != want {
            ok = false;
        }
    }
    for w in &emitted {
        if w.name.len() > DBR_NAME_MAX || w.name.iter().any(|c| *c == 0) {
            ok = false;
        }
    }
    if published != fcount || emitted.len() != fcount {
        ok = false;
    }
    let mut dig = Vec::new();
    for w in &emitted {
        dig.extend_from_slice(&w.d_ino.to_le_bytes());
        dig.extend_from_slice(&w.ino.to_le_bytes());
        dig.extend_from_slice(&w.name);
        dig.push(0xFF);
    }
    format!(
        "dbr kind={} n={} holes={} live={} blocks={} fcount={} emitted={} ok={} digest={}",
        inp.kind,
        inp.n,
        inp.holes,
        entries.len(),
        blocks.len(),
        published,
        emitted.len(),
        ok,
        &crate::sha256::sha256_hex(&dig)[..12]
    )
}

pub fn dbr_witness_inputs() -> Vec<DbrInput> {
    let mk = |kind: u8, n: u32, holes: u32| DbrInput { kind, n, holes, seed: 0 };
    vec![
        mk(0, 7, 0),   // boundary lengths 1..30
        mk(1, 12, 0),  // mixed case, dots, hyphens, all lengths
        mk(2, 26, 0),  // three blocks
        mk(3, 18, 3),  // input zero-ino holes
        mk(4, 17, 0),  // two blocks exactly full
        mk(5, 8, 0),   // block 0 exactly full
        mk(6, 30, 0),  // every length 1..30
        mk(7, 12, 3),  // zeroed slots inside blocks
        mk(8, 9, 0),   // continuation-heavy 17-char names
        mk(9, 6, 0),   // shared 15-char prefix, differing tails
    ]
}
pub fn dbr_witness_case() -> DbrCase {
    DbrCase { inputs: dbr_witness_inputs() }
}

/// Truth-table shape: geometry and fixture sizes the model depends on.
pub fn dbr_clean_shape() -> Result<String, String> {
    let (entries, zeroed) = fixture(&DbrInput { kind: 4, n: 17, holes: 0, seed: 0 });
    let blocks = produce(DbrMut::Clean, &entries, entries.len(), &zeroed, 0);
    let (emitted, fcount) = read(DbrMut::Clean, &blocks);
    Ok(format!(
        "geometry[entlen={} epb={}] fixtures[boundary=7 multi=26 exact17=17 all30=30] emitted={} fcount={} zeroed={}",
        DBR_ENTLEN,
        DBR_EPB,
        emitted.len(),
        fcount,
        zeroed.len()
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DbrRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_dbr(case: &DbrCase, mode: DbrMut) -> Result<DbrRun, String> {
    if !case.in_support() {
        return Err("dirent_boundary_roundtrip: case out of support".into());
    }
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(mode, inp);
        let e = model_line(DbrMut::Clean, inp);
        if e != g {
            failures.push(format!("dbr:line{i}:exp={e}:got={g}"));
        }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(DbrRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_dbr_clean(case: &DbrCase, _m: bool) -> Result<DbrRun, String> {
    run_dbr(case, DbrMut::Clean)
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DbrMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}
fn sig_kind(k: &str) -> String {
    if k == "survived" {
        "survived".into()
    } else if k.starts_with("build-error:") {
        "build-error".into()
    } else {
        k.split(':').nth(1).unwrap_or("fail").to_string()
    }
}
pub fn dbr_audit_line(a: &DbrMutantAudit) -> String {
    format!("dbr: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn dbr_mutation_audit() -> Vec<DbrMutantAudit> {
    static A: OnceLock<Vec<DbrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = dbr_witness_case();
        DBR_MUTATIONS
            .iter()
            .map(|&m| {
                let (killed, by) = match run_dbr(&case, m) {
                    Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                    Ok(_) => (false, "survived".to_string()),
                    Err(e) => (true, format!("build-error:{e}")),
                };
                DbrMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
            })
            .collect()
    })
    .clone()
}
pub fn write_audit_json(audit: &[DbrMutantAudit], path: &std::path::Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = dbr_witness_case();
        assert!(case.in_support());
        let r = run_dbr(&case, DbrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = dbr_mutation_audit();
        assert_eq!(audit.len(), DBR_MUTATIONS.len());
        assert!(audit.len() >= 8);
        for a in &audit {
            eprintln!("{}", dbr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
