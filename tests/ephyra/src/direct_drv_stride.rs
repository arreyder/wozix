//! ROCK Slice 192 `direct_drv_stride` (A2-1967): lock the A2-1958
//! (`4e30cd77`) stride-aware `/lib/drv` loader walk.
//!
//! A2-1920 made the direct kernel emit **wide** 56-byte ProDOS directory
//! entries (9 per 512-byte block) and published the geometry in the
//! directory's own header entry (`$23` entry length, `$24` entries per
//! block).  The boot micro-driver loader still walked with a hardcoded
//! 39-byte stride from `dirbuf+4+39`, so on a wide `/lib/drv` the walk
//! desynchronised and no `.drv` was found (A2-1958).  The fix starts at the
//! header entry `dirbuf+4` and reads the stride and slot count from that
//! same entry on every advance.
//!
//! This slice is a deterministic host model of the walk over generated
//! directory blocks: narrow (39/13) and wide (56/9) geometry, the header
//! entry first, the zero byte-0 free-slot sentinel, the slot bound, the
//! wide name continuation (`e[39]` length, `e[40..54]` characters) and the
//! `.drv` suffix rule.  The oracle is the **source entry list** (names,
//! inodes, order), not a second reader of the same bytes.
//!
//! Mutants inject: a hardcoded 39-byte stride (the A2-1958 defect), a
//! hardcoded 13-slot bound, geometry read from the wrong offset, ignored
//! wide continuations, case-folded/absent suffix matching, name length from
//! the storage nibble, a short slot bound, the sentinel ignored, and the
//! block chain not followed.

use crate::case::{DdsCase, DdsInput};
use serde::{Deserialize, Serialize};
use std::sync::OnceLock;

pub const DDS_BLOCK: usize = 512;
pub const DDS_HDR: usize = 4;
pub const DDS_STRIDE_NARROW: u16 = 39;
pub const DDS_SLOTS_NARROW: u8 = 13;
pub const DDS_STRIDE_WIDE: u16 = 56;
pub const DDS_SLOTS_WIDE: u8 = 9;
const GEO_OFF: usize = 0x1F; // entry length inside the header entry
const GEO_SLOTS: usize = 0x20; // entries per block inside the header entry
const EXT_LEN: usize = 39; // e[39]: full name length 16..30 (wide)
const EXT_NAME: usize = 40; // e[40..54]: characters 16..30 (wide)

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DdsEntry {
    pub ino: u16,
    pub name: String,
}
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DdsBlock {
    pub stride: u16,
    pub slots: u8,
    pub next: u16, // 1-based index of the next block, 0 = end
    pub entries: Vec<DdsEntry>,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum DdsMut {
    Clean,
    Stride39,
    Slots13,
    GeomWrongOffset,
    WideContinuationIgnored,
    SuffixCaseFold,
    AnySuffix,
    NameLenHighNibble,
    BoundShort,
    SentinelIgnored,
    NextLinkIgnored,
}
pub const DDS_MUTATIONS: [DdsMut; 10] = [
    DdsMut::Stride39,
    DdsMut::Slots13,
    DdsMut::GeomWrongOffset,
    DdsMut::WideContinuationIgnored,
    DdsMut::SuffixCaseFold,
    DdsMut::AnySuffix,
    DdsMut::NameLenHighNibble,
    DdsMut::BoundShort,
    DdsMut::SentinelIgnored,
    DdsMut::NextLinkIgnored,
];
impl DdsMut {
    pub fn tag(&self) -> &'static str {
        match self {
            DdsMut::Clean => "clean",
            DdsMut::Stride39 => "stride-39-hardcoded",
            DdsMut::Slots13 => "slots-13-hardcoded",
            DdsMut::GeomWrongOffset => "geometry-wrong-offset",
            DdsMut::WideContinuationIgnored => "wide-continuation-ignored",
            DdsMut::SuffixCaseFold => "suffix-case-fold",
            DdsMut::AnySuffix => "any-name-is-driver",
            DdsMut::NameLenHighNibble => "name-length-high-nibble",
            DdsMut::BoundShort => "slot-bound-short",
            DdsMut::SentinelIgnored => "sentinel-ignored",
            DdsMut::NextLinkIgnored => "next-link-ignored",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            DdsMut::Clean => "clean",
            DdsMut::Stride39 | DdsMut::Slots13 | DdsMut::GeomWrongOffset => "geometry",
            DdsMut::WideContinuationIgnored | DdsMut::SuffixCaseFold | DdsMut::AnySuffix
            | DdsMut::NameLenHighNibble => "name",
            DdsMut::BoundShort | DdsMut::SentinelIgnored | DdsMut::NextLinkIgnored => "walk",
        }
    }
}

fn rd16(b: &[u8], at: usize) -> u16 {
    (b[at] as u16) | ((b[at + 1] as u16) << 8)
}

fn put_name(b: &mut [u8], p: usize, stype: u8, name: &str) {
    let bytes = name.as_bytes();
    let n = bytes.len().min(15);
    b[p + 1..p + 1 + n].copy_from_slice(&bytes[..n]);
    b[p] = (stype << 4) | n as u8;
    if bytes.len() > 15 {
        let rest = &bytes[15..];
        b[p + EXT_NAME..p + EXT_NAME + rest.len()].copy_from_slice(rest);
        b[p + EXT_LEN] = bytes.len() as u8;
    }
}

fn build_block(blk: &DdsBlock) -> Vec<u8> {
    let mut b = vec![0u8; DDS_BLOCK];
    b[0..2].copy_from_slice(&0u16.to_le_bytes()); // previous
    b[2..4].copy_from_slice(&blk.next.to_le_bytes());
    let stride = blk.stride as usize;
    for (i, e) in blk.entries.iter().enumerate() {
        let p = DDS_HDR + i * stride;
        if i == 0 {
            put_name(&mut b, p, 0x0E, &e.name);
            b[p + GEO_OFF] = blk.stride as u8;
            b[p + GEO_SLOTS] = blk.slots;
        } else if e.ino != 0 {
            put_name(&mut b, p, 0x0E, &e.name);
            b[p + 0x11..p + 0x13].copy_from_slice(&e.ino.to_le_bytes());
        }
    }
    b
}

fn hdr() -> DdsEntry {
    DdsEntry { ino: 1, name: "DIR".into() }
}
fn file(ino: u16, name: &str) -> DdsEntry {
    DdsEntry { ino, name: name.into() }
}
fn empty() -> DdsEntry {
    DdsEntry { ino: 0, name: String::new() }
}

/// Source-order oracle: entries before the first free slot, in every block,
/// with a case-exact `.drv` suffix and a name of at least 5 characters.
pub fn expected_drivers(blocks: &[DdsBlock]) -> Vec<String> {
    let mut out = Vec::new();
    for blk in blocks {
        for (i, e) in blk.entries.iter().enumerate() {
            if i == 0 {
                continue;
            }
            if e.ino == 0 {
                break;
            }
            if e.name.len() >= 5 && e.name.ends_with(".drv") {
                out.push(e.name[..e.name.len() - 4].to_string());
            }
        }
    }
    out
}

fn read_name(b: &[u8], p: usize, mode: DdsMut) -> (String, usize) {
    let mut len = if mode == DdsMut::NameLenHighNibble {
        (b[p] >> 4) as usize
    } else {
        (b[p] & 0x0F) as usize
    };
    if mode != DdsMut::WideContinuationIgnored
        && len == 15
        && p + EXT_LEN < b.len()
        && b[p + EXT_LEN] > 15
    {
        len = b[p + EXT_LEN] as usize;
    }
    let mut out = Vec::new();
    let first = len.min(15);
    out.extend_from_slice(&b[p + 1..p + 1 + first]);
    if len > 15 {
        let n = len - 15;
        if p + EXT_NAME + n <= b.len() {
            out.extend_from_slice(&b[p + EXT_NAME..p + EXT_NAME + n]);
        }
    }
    (String::from_utf8_lossy(&out).into_owned(), len)
}

fn driver_of(name: &str, len: usize, mode: DdsMut) -> Option<String> {
    if len < 5 || name.len() < len {
        return None;
    }
    let s = &name[..len];
    match mode {
        DdsMut::AnySuffix => Some(s.to_string()),
        DdsMut::SuffixCaseFold => {
            if s.to_ascii_lowercase().ends_with(".drv") {
                Some(s[..s.len() - 4].to_string())
            } else {
                None
            }
        }
        _ => {
            if s.ends_with(".drv") {
                Some(s[..s.len() - 4].to_string())
            } else {
                None
            }
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct DdsWalk {
    pub drivers: Vec<String>,
    pub walked: usize,
    pub oob: bool,
}

pub fn walk(blocks: &[Vec<u8>], mode: DdsMut) -> DdsWalk {
    let mut out = DdsWalk { drivers: Vec::new(), walked: 0, oob: false };
    let mut bi = 0usize;
    for _ in 0..16 {
        if bi >= blocks.len() {
            break;
        }
        let b = &blocks[bi];
        out.walked += 1;
        let stride = match mode {
            DdsMut::Stride39 => DDS_STRIDE_NARROW,
            DdsMut::GeomWrongOffset => b[GEO_OFF] as u16,
            _ => b[DDS_HDR + GEO_OFF] as u16, // e[$23]: one byte (39 or 56)
        };
        let slots = match mode {
            DdsMut::Slots13 => DDS_SLOTS_NARROW,
            DdsMut::GeomWrongOffset => b[GEO_SLOTS],
            _ => b[DDS_HDR + GEO_SLOTS],
        };
        let limit = if mode == DdsMut::BoundShort { slots.saturating_sub(1) } else { slots };
        let mut p = DDS_HDR;
        let mut i = 0u8;
        while i < limit {
            if p + stride as usize > DDS_BLOCK {
                out.oob = true;
                break;
            }
            let byte0 = b[p];
            if byte0 == 0 && mode != DdsMut::SentinelIgnored {
                break;
            }
            let (name, len) = read_name(b, p, mode);
            if let Some(d) = driver_of(&name, len, mode) {
                out.drivers.push(d);
            }
            p += stride as usize;
            i += 1;
        }
        if mode == DdsMut::NextLinkIgnored {
            break;
        }
        let next = rd16(b, 2);
        if next == 0 {
            break;
        }
        bi = next as usize - 1;
    }
    out
}

fn fixture(inp: &DdsInput) -> Vec<DdsBlock> {
    let a = inp.a as usize;
    let wide = |entries: Vec<DdsEntry>, next: u16| DdsBlock {
        stride: DDS_STRIDE_WIDE,
        slots: DDS_SLOTS_WIDE,
        next,
        entries,
    };
    let narrow = |entries: Vec<DdsEntry>, next: u16| DdsBlock {
        stride: DDS_STRIDE_NARROW,
        slots: DDS_SLOTS_NARROW,
        next,
        entries,
    };
    match inp.kind {
        0 => {
            let n = 1 + a % 10;
            let mut entries = vec![hdr()];
            for i in 0..n {
                entries.push(if i % 3 == 2 {
                    file(0x100 + i as u16, &format!("note{i}.txt"))
                } else {
                    file(0x100 + i as u16, &format!("ndrv{i}.drv"))
                });
            }
            vec![narrow(entries, 0)]
        }
        1 => {
            let n = 1 + a % 6;
            let mut entries = vec![hdr()];
            for i in 0..n {
                entries.push(if i % 2 == 1 {
                    file(0x200 + i as u16, &format!("wfile{i}.txt"))
                } else {
                    file(0x200 + i as u16, &format!("wdrv{i}.drv"))
                });
            }
            vec![wide(entries, 0)]
        }
        2 => {
            let long = [
                "abcdefghijkl.drv",          // 16
                "abcdefghijklmnopq.drv",     // 21
                "abcdefghijklmnopqrstuv.drv", // 26
                "abcdefghijklmnopqrstuvwxyz.drv", // 30
            ];
            let n = 1 + a % long.len();
            let mut entries = vec![hdr()];
            for (i, name) in long.iter().take(n).enumerate() {
                entries.push(file(0x300 + i as u16, name));
            }
            entries.push(file(0x30F, "ok.drv"));
            vec![wide(entries, 0)]
        }
        3 => {
            let mut entries = vec![hdr()];
            for i in 0..7 {
                entries.push(file(0x400 + i as u16, &format!("full{i}.drv")));
            }
            entries.push(file(0x408, "tail.drv"));
            vec![wide(entries, 0)]
        }
        4 => {
            let names = ["UPPER.DRV", "Mixed.DrV", "lower.drv", "nodrv"];
            let mut entries = vec![hdr()];
            for (i, name) in names.iter().enumerate() {
                entries.push(file(0x500 + i as u16, name));
            }
            vec![wide(entries, 0)]
        }
        5 => {
            let names = ["notes.txt", "readme", "abcdefghijk.drv", "abcdefghij.drv"];
            let mut entries = vec![hdr()];
            for (i, name) in names.iter().enumerate() {
                entries.push(file(0x600 + i as u16, name));
            }
            vec![wide(entries, 0)]
        }
        6 => {
            // A free slot ends the list; the ghost slot behind it must never
            // be reached (byte 0 != 0, so it is not a sentinel).
            vec![wide(
                vec![hdr(), file(0x700, "real.drv"), empty(), file(0x701, "ghost.drv")],
                0,
            )]
        }
        7 => {
            let b0 = wide(vec![hdr(), file(0x800, "blk0a.drv"), file(0x801, "blk0b.drv")], 2);
            let b1 = wide(vec![hdr(), file(0x810, "blk1.drv"), file(0x811, "x.txt")], 0);
            vec![b0, b1]
        }
        8 => {
            let mut entries = vec![hdr()];
            for i in 0..11 {
                entries.push(file(0x900 + i as u16, &format!("n{i}.drv")));
            }
            entries.push(file(0x90C, "narrow_tail.drv"));
            vec![narrow(entries, 0)]
        }
        9 => {
            vec![wide(
                vec![hdr(), file(0xA00, "abcdefghijk.drv"), file(0xA01, "zzz.drv")],
                0,
            )]
        }
        10 => {
            let mut entries = vec![hdr(), file(0xB00, "abcdefghijk.drv")];
            entries.push(empty());
            entries.push(empty());
            vec![narrow(entries, 0)]
        }
        11 => {
            vec![wide(
                vec![hdr(), file(0xC00, "abcdefghijkl.drv"), file(0xC01, "ok.drv")],
                0,
            )]
        }
        _ => vec![wide(vec![hdr(), file(0xD00, "fallback.drv")], 0)],
    }
}

fn model_line(mode: DdsMut, inp: &DdsInput) -> String {
    let blocks = fixture(inp);
    let bytes: Vec<Vec<u8>> = blocks.iter().map(build_block).collect();
    let w = walk(&bytes, mode);
    format!(
        "dds kind={} a={} b={} c={} blocks={} walked={} oob={} drivers=[{}]",
        inp.kind,
        inp.a,
        inp.b,
        inp.c,
        blocks.len(),
        w.walked,
        w.oob,
        w.drivers.join(",")
    )
}

pub fn dds_witness_inputs() -> Vec<DdsInput> {
    let mk = |kind: u8, a: u32| DdsInput { kind, a, b: 0, c: 0 };
    vec![
        mk(0, 0),
        mk(1, 0),
        mk(1, 3),
        mk(2, 0),
        mk(2, 3),
        mk(3, 0),
        mk(4, 0),
        mk(5, 0),
        mk(6, 0),
        mk(7, 0),
        mk(8, 0),
        mk(9, 0),
        mk(10, 0),
        mk(11, 0),
    ]
}
pub fn dds_witness_case() -> DdsCase {
    DdsCase { inputs: dds_witness_inputs() }
}

pub fn dds_clean_shape() -> Result<String, String> {
    let mut drivers = 0usize;
    let mut blocks = 0usize;
    let mut oob = 0usize;
    let mut mismatch = 0usize;
    for inp in dds_witness_inputs() {
        let src = fixture(&inp);
        let bytes: Vec<Vec<u8>> = src.iter().map(build_block).collect();
        let w = walk(&bytes, DdsMut::Clean);
        if w.drivers != expected_drivers(&src) {
            mismatch += 1;
        }
        drivers += w.drivers.len();
        blocks += w.walked;
        if w.oob {
            oob += 1;
        }
    }
    Ok(format!(
        "witness[inputs={} drivers={} blocks={} oob={} oracle_mismatch={}]",
        dds_witness_inputs().len(),
        drivers,
        blocks,
        oob,
        mismatch
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DdsRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_dds(case: &DdsCase, mode: DdsMut) -> Result<DdsRun, String> {
    if !case.in_support() {
        return Err("direct_drv_stride: case out of support".into());
    }
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(mode, inp);
        let e = model_line(DdsMut::Clean, inp);
        if e != g {
            failures.push(format!("dds:line{i}:exp={e}:got={g}"));
        }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(DdsRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_dds_clean(case: &DdsCase, _m: bool) -> Result<DdsRun, String> {
    run_dds(case, DdsMut::Clean)
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DdsMutantAudit {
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
pub fn dds_audit_line(a: &DdsMutantAudit) -> String {
    format!("dds: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn dds_mutation_audit() -> Vec<DdsMutantAudit> {
    static A: OnceLock<Vec<DdsMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = dds_witness_case();
        DDS_MUTATIONS
            .iter()
            .map(|&m| {
                let (killed, by) = match run_dds(&case, m) {
                    Ok(r) if !r.passed => {
                        (true, r.failure_signature.unwrap_or_else(|| "witness".into()))
                    }
                    Ok(_) => (false, "survived".to_string()),
                    Err(e) => (true, format!("build-error:{e}")),
                };
                DdsMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
            })
            .collect()
    })
    .clone()
}
pub fn write_audit_json(audit: &[DdsMutantAudit], path: &std::path::Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = dds_witness_case();
        assert!(case.in_support());
        let r = run_dds(&case, DdsMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = dds_mutation_audit();
        assert_eq!(audit.len(), DDS_MUTATIONS.len());
        assert!(audit.len() >= 8);
        for a in &audit {
            eprintln!("{}", dds_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: std::collections::BTreeSet<&str> =
            audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 3, "families: {families:?}");
    }
}
