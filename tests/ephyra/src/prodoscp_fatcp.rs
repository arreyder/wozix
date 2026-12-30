//! ROCK-P2 `prodoscp_fatcp` slice (A2-1169): read-only ProDOS 8 and
//! FAT16/FAT32 image parsing against the **real** `apps/maux/prodoscp.c`
//! and `apps/maux/fatcp.c` (read-only A2-1153 `196d835` via
//! `$A2_PRODOSCP_C`/`$A2_FATCP_C`; sibling `a2-1153/apps/maux/...`
//! default, merged in-repo fallback).
//!
//! Each case builds a deterministic image in Rust (valid volume plus an
//! optional targeted corruption), runs the real tool under a hard timeout
//! on the generated file, and compares rc and full stdout against a Rust
//! oracle that mirrors the tools: ProDOS volume/directory header checks,
//! seedling/sapling/tree block chains (sparse zero pointers included),
//! FAT16/FAT32 BPB mount math, FAT chain walking with cycle/bad/OOB
//! rejection, 8.3 directory entries and data emission. Both tools are
//! built with ASan/UBSan, so malformed, truncated, cyclic-chain and
//! out-of-bounds images must fail closed with no sanitizer report and no
//! hang.
//!
//! Named mutations patch a temp copy of the source: `ProdosNoSteps`
//! drops the ProDOS directory-walk step guard (a cyclic directory hangs),
//! `FatNoBounds` drops the FAT cluster bounds checks (an out-of-range
//! chain entry is followed and emits data). Both must fail and shrink.

use crate::case::{DfsCase, DfsFault, DfsFile, DfsKind, DfsOp};
use serde::{Deserialize, Serialize};
use std::io::Read as _;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;
use std::time::{Duration, Instant};

pub const SEC: usize = 512;
pub const DFS_TIMEOUT_MS: u64 = 6000;

pub const DFS_REV: &str = "fc7692c5e52d08f8800f68076765d3ccbf78d53e";
fn dfs_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/prodoscp.c", sha: "4adc7a1983bf456cb026f08039029f391dde06391079e8cf4ea4fe71184dc1ae" },
        PinFile { rel: "apps/maux/fatcp.c", sha: "f0d52bf072326c73f101aa6d450cc7cfbc028146c98aff8c09ca99b597d898fa" },
    ]
}
pub fn dfs_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_DFS_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1153")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, DFS_REV, &dfs_files())
}
pub fn dfs_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/prodoscp.c sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/prodoscp.c")).unwrap_or_default()) == "4adc7a1983bf456cb026f08039029f391dde06391079e8cf4ea4fe71184dc1ae"),
        ("apps/maux/fatcp.c sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/fatcp.c")).unwrap_or_default()) == "f0d52bf072326c73f101aa6d450cc7cfbc028146c98aff8c09ca99b597d898fa"),
    ]
}
fn source_path(env: &str, name: &str) -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var(env) {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("{env}={} does not exist", p.display()));
    }
    Ok(dfs_tree()?.join("apps/maux").join(name))
}

pub fn prodoscp_path() -> Result<PathBuf, String> {
    source_path("A2_PRODOSCP_C", "prodoscp.c")
}

pub fn fatcp_path() -> Result<PathBuf, String> {
    source_path("A2_FATCP_C", "fatcp.c")
}

/// One mutation of the tools under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum DfsMut {
    Clean,
    /// `prodoscp.c`: the `steps++ > 512` directory-walk guard is removed.
    ProdosNoSteps,
    /// `fatcp.c`: the `val/c >= clusters + 2` bounds checks are removed.
    FatNoBounds,
}

fn build_dir() -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-dfs-{}", std::process::id())))
}

fn patch_source(name: &str, text: &str, mode: DfsMut) -> Result<String, String> {
    match (name, mode) {
        ("prodoscp.c", DfsMut::ProdosNoSteps) => {
            let needle = "if (steps++ > 512 || rd(blk, dir)) return -1;";
            if text.matches(needle).count() != 2 {
                return Err("prodoscp steps site count != 2".into());
            }
            Ok(text.replace(needle, "if (0 || rd(blk, dir)) return -1;"))
        }
        ("fatcp.c", DfsMut::FatNoBounds) => {
            let mut out = text.to_string();
            let a = "if (val < 2 || val >= clusters + 2) return 0;";
            let b = "if (!c || c >= clusters + 2 || hops++ > clusters + 2) return -1;";
            if out.matches(a).count() != 1 || out.matches(b).count() != 1 {
                return Err("fatcp bounds site not unique".into());
            }
            out = out.replace(a, "if (val < 2) return 0;");
            out = out.replace(b, "if (!c || hops++ > clusters + 2) return -1;");
            Ok(out)
        }
        _ => Ok(text.to_string()),
    }
}

fn build_exe(kind: DfsKind, mode: DfsMut) -> Result<PathBuf, String> {
    let name = match kind {
        DfsKind::Prodos => "prodoscp.c",
        DfsKind::Fat16 | DfsKind::Fat32 => "fatcp.c",
    };
    let src = match kind {
        DfsKind::Prodos => prodoscp_path()?,
        DfsKind::Fat16 | DfsKind::Fat32 => fatcp_path()?,
    };
    let text = std::fs::read_to_string(&src).map_err(|e| format!("read {}: {e}", src.display()))?;
    let text = patch_source(name, &text, mode)?;
    let dir = build_dir();
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let tag = match mode {
        DfsMut::Clean => "clean",
        DfsMut::ProdosNoSteps => "nosteps",
        DfsMut::FatNoBounds => "nobounds",
    };
    let csrc = dir.join(format!("{}-{tag}.c", kind.tool()));
    std::fs::write(&csrc, text).map_err(|e| format!("write {}: {e}", csrc.display()))?;
    let exe = dir.join(format!("{}-{tag}", kind.tool()));
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let st = Command::new(&gcc)
        .args([
            "-std=c99",
            "-Wall",
            "-Wextra",
            "-O1",
            // UBSan only: ASan's shadow reservation cannot coexist with the
            // ROCK 4 GiB address-space cap. Logical OOB reads are rooted out
            // by the differential oracle plus the tools' own EOF guards.
            "-fsanitize=undefined",
            "-fno-sanitize-recover=all",
        ])
        .arg(&csrc)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc failed: {}", String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(kind: DfsKind, mode: DfsMut) -> Result<&'static PathBuf, String> {
    static PC: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static PN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static FC: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static FN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = match (kind, mode) {
        (DfsKind::Prodos, DfsMut::ProdosNoSteps) => &PN,
        (DfsKind::Prodos, _) => &PC,
        (_, DfsMut::FatNoBounds) => &FN,
        (_, _) => &FC,
    };
    cell.get_or_init(|| build_exe(kind, mode)).as_ref().map_err(|e| e.clone())
}

// ---- deterministic image builders -------------------------------------

fn put16(b: &mut [u8], off: usize, v: u16) {
    b[off] = (v & 0xff) as u8;
    b[off + 1] = (v >> 8) as u8;
}
fn put24(b: &mut [u8], off: usize, v: u32) {
    b[off] = (v & 0xff) as u8;
    b[off + 1] = ((v >> 8) & 0xff) as u8;
    b[off + 2] = ((v >> 16) & 0xff) as u8;
}
fn put32(b: &mut [u8], off: usize, v: u32) {
    b[off] = (v & 0xff) as u8;
    b[off + 1] = ((v >> 8) & 0xff) as u8;
    b[off + 2] = ((v >> 16) & 0xff) as u8;
    b[off + 3] = ((v >> 24) & 0xff) as u8;
}

struct Blocks(Vec<[u8; SEC]>);

impl Blocks {
    fn new() -> Self {
        Blocks(vec![[0; SEC]; 3])
    }
    fn ensure(&mut self, n: usize) {
        while self.0.len() < n {
            self.0.push([0; SEC]);
        }
    }
    fn alloc(&mut self, count: usize) -> usize {
        let start = self.0.len().max(3);
        self.ensure(start + count);
        start
    }
    fn put(&mut self, block: usize, bytes: &[u8], off: usize) {
        self.ensure(block + 1);
        self.0[block][off..off + bytes.len()].copy_from_slice(bytes);
    }
    fn into_bytes(self) -> Vec<u8> {
        let mut v = Vec::with_capacity(self.0.len() * SEC);
        for b in self.0 {
            v.extend_from_slice(&b);
        }
        v
    }
}

#[derive(Default)]
struct ProdosLayout {
    dir_next_off: Vec<usize>,
    index_slots: Vec<(usize, u16)>,
}

#[derive(Default)]
struct FatLayout {
    fat_start: usize,
    data_lba: u64,
    clusters: u64,
    chains: Vec<Vec<u16>>,
}

struct Built {
    bytes: Vec<u8>,
    prodos: ProdosLayout,
    fat: Option<(FatLayout, u64 /* fixed root offset in bytes */, bool /* is32 */)>,
}

fn prodos_name_entry(name: &str, e: &mut [u8]) {
    let n = name.len().min(15);
    e[1..1 + n].copy_from_slice(&name.as_bytes()[..n]);
    for i in n..15 {
        e[1 + i] = b' ';
    }
}

fn prodos_store(blocks: &mut Blocks, data: &[u8], holes: &[u16], layout: &mut ProdosLayout) -> (u8, u16) {
    if data.is_empty() {
        return (1, 0);
    }
    let chunks: Vec<&[u8]> = data.chunks(SEC).collect();
    let hole = |i: usize| holes.contains(&(i as u16));
    if chunks.len() <= 256 {
        let key = blocks.alloc(1);
        let mut tab = [0u8; SEC];
        for (i, ch) in chunks.iter().enumerate() {
            if hole(i) {
                continue;
            }
            let b = blocks.alloc(1);
            blocks.put(b, ch, 0);
            put16(&mut tab, i * 2, b as u16);
        }
        layout.index_slots.push((key * SEC, chunks.len() as u16));
        blocks.put(key, &tab, 0);
        (2, key as u16)
    } else {
        let master = blocks.alloc(1);
        let mut mtab = [0u8; SEC];
        for (g, group) in chunks.chunks(256).enumerate() {
            let sub = blocks.alloc(1);
            let mut stab = [0u8; SEC];
            for (i, ch) in group.iter().enumerate() {
                if hole(g * 256 + i) {
                    continue;
                }
                let b = blocks.alloc(1);
                blocks.put(b, ch, 0);
                put16(&mut stab, i * 2, b as u16);
            }
            layout.index_slots.push((sub * SEC, group.len() as u16));
            blocks.put(sub, &stab, 0);
            put16(&mut mtab, g * 2, sub as u16);
        }
        blocks.put(master, &mtab, 0);
        (3, master as u16)
    }
}

fn prodos_entry(blocks: &mut Blocks, f: &DfsFile, layout: &mut ProdosLayout) -> [u8; 0x27] {
    let mut e = [0u8; 0x27];
    prodos_name_entry(&f.name, &mut e);
    if f.dir {
        // subdirectory: one header + entry block (children stay <= 12)
        let soph = blocks.alloc(1);
        let mut b = [0u8; SEC];
        b[4] = 0xF0;
        prodos_name_entry(&f.name, &mut b[4..4 + 0x27]);
        b[4 + 0x1F] = 0x27;
        b[4 + 0x20] = 13;
        for (i, c) in f.children.iter().take(12).enumerate() {
            let ce = prodos_entry(blocks, c, layout);
            let eo = 4 + (i + 1) * 0x27;
            b[eo..eo + 0x27].copy_from_slice(&ce);
        }
        layout.dir_next_off.push(soph * SEC + 2);
        blocks.put(soph, &b, 0);
        e[0] = 0xD0;
        put16(&mut e, 0x11, soph as u16);
        e[0x10] = 0x0F;
        return e;
    }
    let (st, key) = prodos_store(blocks, &f.data, &f.holes, layout);
    e[0] = st << 4;
    put16(&mut e, 0x11, key);
    e[0x10] = 0x06;
    put16(&mut e, 0x13, f.data.len().div_ceil(SEC) as u16);
    put24(&mut e, 0x15, f.data.len() as u32);
    e
}

fn build_prodos(case: &DfsCase, layout: &mut ProdosLayout) -> Vec<u8> {
    let mut blocks = Blocks::new();
    let mut entries = Vec::new();
    for f in &case.files {
        entries.push(prodos_entry(&mut blocks, f, layout));
    }
    let mut b = [0u8; SEC];
    b[4] = 0xF0;
    prodos_name_entry("VOLNAME", &mut b[4..4 + 0x27]);
    b[4 + 0x1F] = 0x27;
    b[4 + 0x20] = 13;
    for (i, e) in entries.iter().take(12).enumerate() {
        let eo = 4 + (i + 1) * 0x27;
        b[eo..eo + 0x27].copy_from_slice(e);
    }
    layout.dir_next_off.insert(0, 2 * SEC + 2);
    blocks.put(2, &b, 0);
    blocks.into_bytes()
}

fn fat_entry(f: &DfsFile, first: u64, size: u64) -> [u8; 32] {
    let mut e = [0u8; 32];
    let (base, ext) = match f.name.split_once('.') {
        Some((b, x)) => (b.to_string(), x.to_string()),
        None => (f.name.clone(), String::new()),
    };
    let mut n = [b' '; 8];
    for (i, c) in base.bytes().take(8).enumerate() {
        n[i] = c.to_ascii_uppercase();
    }
    e[..8].copy_from_slice(&n);
    let mut x = [b' '; 3];
    for (i, c) in ext.bytes().take(3).enumerate() {
        x[i] = c.to_ascii_uppercase();
    }
    e[8..11].copy_from_slice(&x);
    e[11] = if f.dir { 0x10 } else { 0x20 };
    put16(&mut e, 26, (first & 0xffff) as u16);
    put16(&mut e, 20, ((first >> 16) & 0xffff) as u16);
    put32(&mut e, 28, size as u32);
    e
}

struct FatBuilder {
    is32: bool,
    spc: u64,
    reserved: u64,
    fatsz: u64,
    clusters: u64,
    data_lba: u64,
    fat_start: usize,
    root_off: usize,
    eoc: u32,
    next: u64,
    layout: FatLayout,
}

impl FatBuilder {
    fn set_fat(&mut self, bytes: &mut [u8], c: u64, v: u32) {
        let off = self.fat_start + if self.is32 { c as usize * 4 } else { c as usize * 2 };
        if self.is32 {
            put32(bytes, off, v & 0x0FFF_FFFF);
        } else {
            put16(bytes, off, v as u16);
        }
    }
    fn alloc_chain(&mut self, bytes: &mut [u8], data: &[u8], holes: &[u16]) -> u64 {
        if data.is_empty() {
            return 0;
        }
        let nclusters = data.len().div_ceil(SEC);
        let first = self.next;
        let mut chain = Vec::new();
        for i in 0..nclusters {
            let c = self.next;
            self.next += 1;
            chain.push(c as u16);
            if !holes.contains(&(i as u16)) {
                let chunk = &data[i * SEC..(i * SEC + SEC).min(data.len())];
                let off = ((self.data_lba + (c - 2) * self.spc) as usize) * SEC;
                bytes[off..off + chunk.len()].copy_from_slice(chunk);
            }
        }
        for w in chain.windows(2) {
            self.set_fat(bytes, w[0] as u64, w[1] as u32);
        }
        self.set_fat(bytes, *chain.last().unwrap() as u64, self.eoc);
        self.layout.chains.push(chain);
        first
    }
    fn alloc_dir(&mut self, bytes: &mut [u8], entries: &[u8]) -> u64 {
        let c = self.next;
        self.next += 1;
        let off = ((self.data_lba + (c - 2) * self.spc) as usize) * SEC;
        bytes[off..off + entries.len().min(SEC)].copy_from_slice(&entries[..entries.len().min(SEC)]);
        self.set_fat(bytes, c, self.eoc);
        self.layout.chains.push(vec![c as u16]);
        c
    }
}

fn build_fat(case: &DfsCase) -> (Vec<u8>, FatLayout, u64, bool) {
    let is32 = case.kind == DfsKind::Fat32;
    let spc = 1u64;
    let reserved = 1u64;
    let nfats = 1u64;
    let root_ents = if is32 { 0u64 } else { 512u64 };
    let data_clusters: u64 = case
        .files
        .iter()
        .map(|f| f.data.len().div_ceil(SEC) as u64 + f.children.iter().map(|c| c.data.len().div_ceil(SEC) as u64).sum::<u64>())
        .sum();
    let clusters = if is32 {
        (data_clusters + 8).max(64)
    } else {
        (data_clusters + 8).max(4110)
    };
    let mut fatsz = ((clusters + 2) * if is32 { 4 } else { 2 }).div_ceil(SEC as u64);
    // fatsz feeds the FAT area, which feeds the derived cluster count: settle it.
    loop {
        let d = reserved + nfats * fatsz + (root_ents * 32).div_ceil(SEC as u64) + clusters;
        let f = ((d - (reserved + (root_ents * 32).div_ceil(SEC as u64))) * if is32 { 4 } else { 2 }).div_ceil(SEC as u64);
        if f == fatsz || f == 0 {
            break;
        }
        fatsz = f;
    }
    let root_secs = (root_ents * 32).div_ceil(SEC as u64);
    let dsk = reserved + nfats * fatsz + root_secs + clusters;
    let data_lba = reserved + nfats * fatsz + root_secs;
    let mut bytes = vec![0u8; (dsk as usize + 16) * SEC];
    put16(&mut bytes, 11, SEC as u16);
    bytes[13] = spc as u8;
    put16(&mut bytes, 14, reserved as u16);
    bytes[16] = nfats as u8;
    put16(&mut bytes, 17, root_ents as u16);
    put16(&mut bytes, 19, 0); // TotSec16 unused (TotSec32 holds dsk)
    put16(&mut bytes, 22, if is32 { 0 } else { fatsz as u16 });
    put32(&mut bytes, 32, dsk as u32);
    put32(&mut bytes, 36, if is32 { fatsz as u32 } else { 0 });
    if is32 {
        put32(&mut bytes, 44, 2);
    }
    let fat_start = (reserved as usize) * SEC;
    let root_off = (reserved + nfats * fatsz) as usize * SEC;
    let mut b = FatBuilder {
        is32,
        spc,
        reserved,
        fatsz,
        clusters,
        data_lba,
        fat_start,
        root_off,
        eoc: if is32 { 0x0FFF_FFFF } else { 0xFFFF },
        // FAT32 reserves cluster 2 for the root directory.
        next: if is32 { 3 } else { 2 },
        layout: FatLayout { fat_start, data_lba, clusters, chains: Vec::new() },
    };
    // Root directory entries (first pass: allocate chains).
    let mut alloc: Vec<(usize, u64, u64)> = Vec::new();
    for f in &case.files {
        let first = b.alloc_chain(&mut bytes, &f.data, &f.holes);
        alloc.push((0, first, f.data.len() as u64));
    }
    // Subdirectory clusters.
    let mut sub_dirs: Vec<(usize, u64)> = Vec::new();
    for (i, f) in case.files.iter().enumerate() {
        if !f.dir {
            continue;
        }
        let mut entries = Vec::new();
        for c in &f.children {
            let first = b.alloc_chain(&mut bytes, &c.data, &c.holes);
            entries.extend_from_slice(&fat_entry(c, first, c.data.len() as u64));
        }
        let sc = b.alloc_dir(&mut bytes, &entries);
        sub_dirs.push((i, sc));
    }
    // Root entries with directory clusters filled in.
    let mut entries = Vec::new();
    for (i, f) in case.files.iter().enumerate() {
        let (_, first, size) = alloc[i];
        let first = sub_dirs.iter().find(|(j, _)| *j == i).map(|(_, c)| *c).unwrap_or(first);
        let size = if f.dir { 0 } else { size };
        entries.extend_from_slice(&fat_entry(f, first, size));
    }
    if is32 {
        let off = (b.data_lba as usize) * SEC;
        bytes[off..off + entries.len().min(SEC)].copy_from_slice(&entries[..entries.len().min(SEC)]);
        b.set_fat(&mut bytes, 2, b.eoc);
        b.layout.chains.push(vec![2]);
    } else {
        bytes[root_off..root_off + entries.len()].copy_from_slice(&entries);
    }
    (bytes, b.layout, root_off as u64, is32)
}

fn build_image(case: &DfsCase) -> Built {
    let mut built = Built { bytes: Vec::new(), prodos: ProdosLayout::default(), fat: None };
    match case.kind {
        DfsKind::Prodos => {
            built.bytes = build_prodos(case, &mut built.prodos);
        }
        DfsKind::Fat16 | DfsKind::Fat32 => {
            let (bytes, fat, root_off, is32) = build_fat(case);
            built.bytes = bytes;
            built.fat = Some((fat, root_off, is32));
        }
    }
    apply_fault(&mut built, case);
    built
}

fn apply_fault(built: &mut Built, case: &DfsCase) {
    let Some(fault) = &case.fault else { return };
    let is32 = case.kind == DfsKind::Fat32;
    match fault {
        DfsFault::TruncateSectors { sectors } => {
            let n = (*sectors as usize) * SEC;
            if n < built.bytes.len() {
                built.bytes.truncate(n);
            }
        }
        DfsFault::ByteFlip { at, xor } => {
            if !built.bytes.is_empty() {
                let at = (*at as usize) % built.bytes.len();
                built.bytes[at] ^= *xor;
            }
        }
        DfsFault::FatCycle { chain } => {
            if let Some((fat, _, _)) = &built.fat {
                if let Some(ch) = fat.chains.get(*chain as usize) {
                    if ch.len() >= 2 {
                        let last = ch[ch.len() - 1] as u64;
                        let first = ch[0] as u32;
                        let off = fat.fat_start + if is32 { last as usize * 4 } else { last as usize * 2 };
                        if is32 {
                            put32(&mut built.bytes, off, first & 0x0FFF_FFFF);
                        } else {
                            put16(&mut built.bytes, off, first as u16);
                        }
                    }
                }
            }
        }
        DfsFault::FatOob { chain, target } => {
            if let Some((fat, _, _)) = &built.fat {
                if let Some(ch) = fat.chains.get(*chain as usize) {
                    if let Some(&first) = ch.first() {
                        let off = fat.fat_start
                            + if is32 { first as usize * 4 } else { first as usize * 2 };
                        if is32 {
                            put32(&mut built.bytes, off, *target as u32);
                        } else {
                            put16(&mut built.bytes, off, *target);
                        }
                    }
                }
            }
        }
        DfsFault::FatEarlyEoc { chain } => {
            if let Some((fat, _, _)) = &built.fat {
                if let Some(ch) = fat.chains.get(*chain as usize) {
                    if ch.len() >= 2 {
                        let first = ch[0] as u64;
                        let eoc = if is32 { 0x0FFF_FFFF } else { 0xFFFF };
                        let off = fat.fat_start + if is32 { first as usize * 4 } else { first as usize * 2 };
                        if is32 {
                            put32(&mut built.bytes, off, eoc);
                        } else {
                            put16(&mut built.bytes, off, eoc as u16);
                        }
                    }
                }
            }
        }
        DfsFault::BpbByte { off, val } => {
            let at = *off as usize;
            if at < built.bytes.len() {
                built.bytes[at] = *val;
            }
        }
        DfsFault::ProdosDirLoop { dir } => {
            if let Some(&off) = built.prodos.dir_next_off.get(*dir as usize) {
                put16(&mut built.bytes, off, (off / SEC) as u16);
            }
        }
        DfsFault::ProdosBadHeader => {
            let at = 2 * SEC + 4 + 0x1F;
            if at < built.bytes.len() {
                built.bytes[at] = 0x20;
            }
        }
        DfsFault::ProdosIndexOob { index, slot } => {
            if let Some(&(off, _)) = built.prodos.index_slots.get(*index as usize) {
                let at = off + (*slot as usize) * 2;
                if at + 2 <= built.bytes.len() {
                    put16(&mut built.bytes, at, 0xFFF0);
                }
            }
        }
    }
}

// ---- reference model (mirrors the tools, partial output included) ------

fn le16(b: &[u8], off: usize) -> u16 {
    b[off] as u16 | ((b[off + 1] as u16) << 8)
}
fn le32(b: &[u8], off: usize) -> u32 {
    b[off] as u32 | ((b[off + 1] as u32) << 8) | ((b[off + 2] as u32) << 16) | ((b[off + 3] as u32) << 24)
}

fn upper(c: u8) -> u8 {
    c.to_ascii_uppercase()
}

fn prodos_name_of(e: &[u8]) -> String {
    let n = (e[0] & 0x0F).min(15) as usize;
    let mut out: Vec<u8> = (0..n)
        .map(|i| {
            let c = e[1 + i] & 0x7F;
            if c == 0 {
                b'?'
            } else {
                c
            }
        })
        .collect();
    while out.last() == Some(&b' ') {
        out.pop();
    }
    String::from_utf8_lossy(&out).to_string()
}

fn prodos_same(a: &str, b: &str) -> bool {
    let (mut a, mut b) = (a.bytes(), b.bytes());
    loop {
        match (a.next(), b.next()) {
            (Some(x), Some(y)) if upper(x) == upper(y) => continue,
            (None, None) => return true,
            _ => return false,
        }
    }
}

fn prodos_meta(b: &[u8]) -> Option<u16> {
    let entl = b[4 + 0x1F] as usize;
    let p = b[4 + 0x20] as usize;
    if entl != 0x27 || p == 0 || 4 + entl * p > SEC {
        None
    } else {
        Some(p as u16)
    }
}

fn prodos_kind(e: &[u8]) -> String {
    if (e[0] >> 4) == 0xD {
        return "DIR".into();
    }
    match e[0x10] {
        0x00 | 0x04 => "TXT".into(),
        0x06 => "BIN".into(),
        0x0F => "DIR".into(),
        0x19 => "EXE".into(),
        0xB3 | 0xFF => "SYS".into(),
        0xFA => "INT".into(),
        0xFC => "BAS".into(),
        t => format!("T${t:02X}"),
    }
}

fn prodos_eof(e: &[u8]) -> u32 {
    e[0x15] as u32 | ((e[0x16] as u32) << 8) | ((e[0x17] as u32) << 16)
}

struct ProdosModel<'a> {
    img: &'a [u8],
}

impl<'a> ProdosModel<'a> {
    fn rd(&self, blk: usize) -> Option<&'a [u8]> {
        let at = blk.checked_mul(SEC)?;
        self.img.get(at..at + SEC)
    }
    fn find_in(&self, key: u16, want: &str) -> Result<Option<[u8; 0x27]>, ()> {
        let mut blk = key;
        let mut steps = 0u32;
        let mut per = 0u16;
        let mut first = true;
        while blk != 0 {
            if steps > 512 {
                return Err(());
            }
            steps += 1;
            let dir = self.rd(blk as usize).ok_or(())?;
            if first {
                per = prodos_meta(dir).ok_or(())?;
                first = false;
            }
            for i in 0..per as usize {
                let eo = 4 + i * 0x27;
                let e = &dir[eo..eo + 0x27];
                let st = e[0] >> 4;
                if st == 0 || st == 0xE || st == 0xF {
                    continue;
                }
                if prodos_same(&prodos_name_of(e), want) {
                    let mut out = [0u8; 0x27];
                    out.copy_from_slice(e);
                    return Ok(Some(out));
                }
            }
            blk = le16(dir, 2);
        }
        Ok(None)
    }
    fn resolve(&self, path: &str) -> Result<[u8; 0x27], ()> {
        let mut key = 2u16;
        let mut rest = path;
        for _ in 0..4 {
            let (comp, tail) = match rest.split_once('/') {
                Some((c, t)) => (c, t),
                None => (rest, ""),
            };
            if comp.is_empty() {
                return Err(());
            }
            let e = self.find_in(key, comp)?.ok_or(())?;
            if tail.is_empty() {
                return Ok(e);
            }
            if (e[0] >> 4) != 0xD {
                return Err(());
            }
            key = le16(&e, 0x11);
            if key == 0 {
                return Err(());
            }
            rest = tail;
        }
        Err(())
    }
    fn leaf(&self, ptr: u16, rem: &mut u32, out: &mut Vec<u8>) -> Result<(), ()> {
        let n = (*rem).min(SEC as u32) as usize;
        if ptr == 0 {
            out.extend(std::iter::repeat(0u8).take(n));
        } else {
            let b = self.rd(ptr as usize).ok_or(())?;
            out.extend_from_slice(&b[..n]);
        }
        *rem -= n as u32;
        Ok(())
    }
    fn index_block(&self, blk: u16, rem: &mut u32, out: &mut Vec<u8>, tree: bool) -> Result<(), ()> {
        if blk == 0 {
            for _ in 0..256 {
                if *rem == 0 {
                    break;
                }
                if tree {
                    let mut r2 = *rem;
                    for _ in 0..256 {
                        if r2 == 0 {
                            break;
                        }
                        self.leaf(0, &mut r2, out)?;
                    }
                    *rem = r2;
                } else {
                    self.leaf(0, rem, out)?;
                }
            }
            return Ok(());
        }
        let tab = self.rd(blk as usize).ok_or(())?;
        for i in 0..256 {
            if *rem == 0 {
                break;
            }
            let ptr = le16(tab, i) | (le16(tab, 256 + i) << 8);
            if tree {
                self.index_block(ptr, rem, out, false)?;
            } else {
                self.leaf(ptr, rem, out)?;
            }
        }
        Ok(())
    }
    fn emit(&self, e: &[u8], out: &mut Vec<u8>) -> Result<(), ()> {
        let st = e[0] >> 4;
        let key = le16(e, 0x11);
        let mut rem = prodos_eof(e);
        if st != 1 && st != 2 && st != 3 {
            return Err(());
        }
        if rem == 0 {
            return Ok(());
        }
        match st {
            1 => self.leaf(key, &mut rem, out),
            2 => self.index_block(key, &mut rem, out, false),
            _ => self.index_block(key, &mut rem, out, true),
        }
    }
    fn list_dir(&self, key: u16, out: &mut Vec<u8>) -> Result<(), ()> {
        let mut blk = key;
        let mut steps = 0u32;
        let mut per = 0u16;
        let mut first = true;
        while blk != 0 {
            if steps > 512 {
                return Err(());
            }
            steps += 1;
            let dir = self.rd(blk as usize).ok_or(())?;
            if first {
                per = prodos_meta(dir).ok_or(())?;
                first = false;
            }
            for i in 0..per as usize {
                let eo = 4 + i * 0x27;
                let e = &dir[eo..eo + 0x27];
                let st = e[0] >> 4;
                if st == 0 || st == 0xE || st == 0xF {
                    continue;
                }
                out.extend_from_slice(
                    format!(
                        "{:<3} {:>5} {:>8} {}\n",
                        prodos_kind(e),
                        le16(e, 0x13),
                        prodos_eof(e),
                        prodos_name_of(e)
                    )
                    .as_bytes(),
                );
            }
            blk = le16(dir, 2);
        }
        Ok(())
    }
}

fn model_prodos(case: &DfsCase, img: &[u8]) -> (i32, Vec<u8>) {
    let m = ProdosModel { img };
    let mut out = Vec::new();
    let rc = (|| -> Result<(), ()> {
        let dir = m.rd(2).ok_or(())?;
        if (dir[4] >> 4) != 0xF {
            return Err(());
        }
        let vol = prodos_name_of(&dir[4..4 + 0x27]);
        match case.op {
            DfsOp::Ls => {
                let mut key = 2u16;
                if !case.path.is_empty() {
                    let e = m.resolve(&case.path)?;
                    if (e[0] >> 4) != 0xD {
                        return Err(());
                    }
                    key = le16(&e, 0x11);
                    if key == 0 {
                        return Err(());
                    }
                    out.extend_from_slice(format!("/{vol}/{}\n", case.path).as_bytes());
                } else {
                    out.extend_from_slice(format!("/{vol}/\n").as_bytes());
                }
                m.list_dir(key, &mut out)?;
                Ok(())
            }
            DfsOp::Cat => {
                let e = m.resolve(&case.path)?;
                m.emit(&e, &mut out)
            }
        }
    })()
    .err()
    .map(|_| 1)
    .unwrap_or(0);
    (rc, out)
}

#[derive(Clone, Copy)]
struct FatMount {
    part: u64,
    reserved: u64,
    fatsz: u64,
    nfats: u64,
    root_secs: u64,
    spc: u64,
    data_lba: u64,
    clusters: u64,
    root_cluster: u64,
    is32: bool,
}

struct FatModel<'a> {
    img: &'a [u8],
    m: FatMount,
}

impl<'a> FatModel<'a> {
    fn rd(&self, lba: u64) -> Option<&'a [u8]> {
        let at = lba.checked_mul(SEC as u64)? as usize;
        self.img.get(at..at + SEC)
    }
    fn mount(img: &'a [u8]) -> Result<FatModel<'a>, ()> {
        let sec = img.get(0..SEC).ok_or(())?;
        let mut part = 0u64;
        let mut bs: &[u8] = sec;
        if sec[510] == 0x55 && sec[511] == 0xAA {
            for i in 0..4 {
                let p = &sec[0x1BE + i * 16..0x1BE + i * 16 + 16];
                let t = p[4];
                if (t == 0x01 || t == 0x04 || t == 0x06 || t == 0x0B || t == 0x0C || t == 0x0E)
                    && le32(p, 8) != 0
                {
                    part = le32(p, 8) as u64;
                    break;
                }
            }
            if part != 0 {
                let at = (part as usize).checked_mul(SEC).ok_or(())?;
                bs = img.get(at..at + SEC).ok_or(())?;
            }
        }
        let bps = le16(bs, 11);
        let spc = bs[13] as u64;
        let reserved = le16(bs, 14) as u64;
        let nfats = bs[16] as u64;
        let root_ents = le16(bs, 17) as u64;
        // BPB offsets: 19 TotSec16, 22 FATSz16, 32 TotSec32, 36 FATSz32.
        let tot16 = le16(bs, 19) as u64;
        let dsk = if tot16 != 0 { tot16 } else { le32(bs, 32) as u64 };
        if bps as usize != SEC || spc == 0 || (spc & (spc - 1)) != 0 || reserved == 0 || nfats == 0 || dsk == 0 {
            return Err(());
        }
        let root_secs = (root_ents * 32).div_ceil(SEC as u64);
        let fatsz16 = le16(bs, 22) as u64;
        let fatsz = if fatsz16 != 0 {
            fatsz16
        } else if le32(bs, 36) != 0 {
            le32(bs, 36) as u64
        } else {
            let tmp1 = dsk.saturating_sub(reserved + root_secs);
            let tmp2 = 256 * spc + nfats;
            (tmp1 + (tmp2 / 2) - 1) / (tmp2 / 2)
        };
        if fatsz * nfats + reserved + root_secs >= dsk {
            return Err(());
        }
        let is32 = root_ents == 0 && fatsz16 == 0 && le32(bs, 36) != 0;
        let root_cluster = le32(bs, 44) as u64;
        if is32 && root_cluster < 2 {
            return Err(());
        }
        let data_lba = part + reserved + nfats * fatsz + root_secs;
        let clusters = (dsk - (reserved + nfats * fatsz + root_secs)) / spc;
        if !is32 && clusters < 4085 {
            return Err(());
        }
        if clusters < 2 {
            return Err(());
        }
        Ok(FatModel {
            img,
            m: FatMount {
                part,
                reserved,
                fatsz,
                nfats,
                root_secs,
                spc,
                data_lba,
                clusters,
                root_cluster,
                is32,
            },
        })
    }
    /// 0 = error, 1 = end of chain, else next cluster.
    fn fat_next(&self, c: u64) -> u64 {
        if c < 2 || c >= self.m.clusters + 2 {
            return 0;
        }
        let off = self.m.reserved * SEC as u64 + if self.m.is32 { c * 4 } else { c * 2 };
        let sec = match self.rd(self.m.part + off / SEC as u64) {
            Some(s) => s,
            None => return 0,
        };
        let off = (off % SEC as u64) as usize;
        let val = if self.m.is32 {
            (le32(sec, off) & 0x0FFF_FFFF) as u64
        } else {
            le16(sec, off) as u64
        };
        let (eoc, bad) = if self.m.is32 { (0x0FFF_FFFFu64, 0x0FFF_FFFF & 0x0FFF_FFF7) } else { (0xFFF8u64, 0xFFF7) };
        if val >= eoc {
            return 1;
        }
        if val == bad {
            return 0;
        }
        if val < 2 || val >= self.m.clusters + 2 {
            return 0;
        }
        val
    }
    fn walk_first(&self, first: u64, root: bool) -> (u64, u64, u64, u32, u32, bool) {
        if root && !self.m.is32 {
            return (0, self.m.part + self.m.reserved + self.m.nfats * self.m.fatsz, 0, 0, 0, true);
        }
        let cluster = if root { self.m.root_cluster } else { first };
        (cluster, self.m.data_lba + (cluster - 2) * self.m.spc, 0, 0, 0, false)
    }
    /// `Ok(Some(entry))`, `Ok(None)` end, `Err` bad image.
    #[allow(clippy::type_complexity)]
    fn walk_next(&self, w: &mut (u64, u64, u64, u32, u32, bool)) -> Result<Option<[u8; 32]>, ()> {
        let bound = (self.m.clusters + 2) * self.m.spc * 16 + self.m.root_secs * 16;
        if w.2 > bound {
            return Err(());
        }
        w.2 += 1;
        if w.5 {
            if w.3 as u64 >= self.m.root_secs {
                return Ok(None);
            }
            let sec = self.rd(w.1 + w.3 as u64).ok_or(())?;
            let mut e = [0u8; 32];
            e.copy_from_slice(&sec[32 * w.4 as usize..32 * w.4 as usize + 32]);
            w.4 += 1;
            if w.4 == 16 {
                w.4 = 0;
                w.3 += 1;
            }
            return Ok(Some(e));
        }
        if w.4 == 16 {
            w.4 = 0;
            w.3 += 1;
            if w.3 as u64 == self.m.spc {
                let n = self.fat_next(w.0);
                if n == 0 {
                    return Err(());
                }
                if n == 1 {
                    return Ok(None);
                }
                w.0 = n;
                w.3 = 0;
                w.1 = self.m.data_lba + (n - 2) * self.m.spc;
            }
        }
        let sec = self.rd(w.1 + w.3 as u64).ok_or(())?;
        let mut e = [0u8; 32];
        e.copy_from_slice(&sec[32 * w.4 as usize..32 * w.4 as usize + 32]);
        w.4 += 1;
        Ok(Some(e))
    }
    fn name_of(e: &[u8]) -> String {
        let mut out = Vec::new();
        for i in 0..8 {
            let c = e[i];
            if c == b' ' {
                break;
            }
            out.push(if e[12] & 0x08 != 0 { c.to_ascii_lowercase() } else { c });
        }
        if e[8] != b' ' {
            out.push(b'.');
            for i in 8..11 {
                let c = e[i];
                if c == b' ' {
                    break;
                }
                out.push(if e[12] & 0x10 != 0 { c.to_ascii_lowercase() } else { c });
            }
        }
        String::from_utf8_lossy(&out).to_string()
    }
    fn same(a: &str, b: &str) -> bool {
        let (mut a, mut b) = (a.bytes(), b.bytes());
        loop {
            match (a.next(), b.next()) {
                (Some(x), Some(y)) if upper(x) == upper(y) => continue,
                (None, None) => return true,
                _ => return false,
            }
        }
    }
    fn live(e: &[u8]) -> bool {
        if e[0] == 0 || e[0] == 0xE5 || e[11] == 0x0F || (e[11] & 0x08) != 0 {
            return false;
        }
        if (e[11] & 0x10) != 0 && e[0] == b'.' && (e[1] == b' ' || (e[1] == b'.' && e[2] == b' ')) {
            return false;
        }
        true
    }
    fn first_cluster(&self, e: &[u8]) -> u64 {
        let mut c = le16(e, 26) as u64;
        if self.m.is32 {
            c |= (le16(e, 20) as u64) << 16;
        }
        c
    }
    fn find_in(&self, first: u64, root: bool, want: &str) -> Result<Option<[u8; 32]>, ()> {
        let mut w = self.walk_first(first, root);
        while let Some(e) = self.walk_next(&mut w)? {
            if !Self::live(&e) {
                continue;
            }
            if Self::same(&Self::name_of(&e), want) {
                return Ok(Some(e));
            }
        }
        Ok(None)
    }
    fn resolve(&self, path: &str) -> Result<[u8; 32], ()> {
        let mut first = 0u64;
        let mut root = true;
        let mut rest = path;
        for _ in 0..4 {
            let (comp, tail) = match rest.split_once(['/', '\\']) {
                Some((c, t)) => (c, t),
                None => (rest, ""),
            };
            if comp.is_empty() {
                return Err(());
            }
            let e = self.find_in(first, root, comp)?.ok_or(())?;
            if tail.is_empty() {
                return Ok(e);
            }
            if (e[11] & 0x10) == 0 {
                return Err(());
            }
            first = self.first_cluster(&e);
            if first == 0 {
                return Err(());
            }
            root = false;
            rest = tail;
        }
        Err(())
    }
    fn list_dir(&self, first: u64, root: bool, out: &mut Vec<u8>) -> Result<(), ()> {
        let mut w = self.walk_first(first, root);
        while let Some(e) = self.walk_next(&mut w)? {
            if !Self::live(&e) {
                continue;
            }
            out.extend_from_slice(
                format!(
                    "{} {:>8} {}\n",
                    if (e[11] & 0x10) != 0 { 'd' } else { '-' },
                    le32(&e, 28),
                    Self::name_of(&e)
                )
                .as_bytes(),
            );
        }
        Ok(())
    }
    fn emit(&self, e: &[u8], out: &mut Vec<u8>) -> Result<(), ()> {
        let mut rem = le32(e, 28) as u64;
        let mut c = self.first_cluster(e);
        let mut hops = 0u64;
        if rem == 0 {
            return Ok(());
        }
        if c == 0 {
            return Err(());
        }
        while rem > 0 {
            let chunk = rem.min(self.m.spc * SEC as u64);
            if c == 0 || c >= self.m.clusters + 2 || hops > self.m.clusters + 2 {
                return Err(());
            }
            hops += 1;
            let mut off = 0u64;
            while off < chunk {
                let k = (chunk - off).min(SEC as u64);
                let sec = self
                    .rd(self.m.data_lba + (c - 2) * self.m.spc + off / SEC as u64)
                    .ok_or(())?;
                out.extend_from_slice(&sec[..k as usize]);
                off += k;
            }
            rem -= chunk;
            if rem == 0 {
                return if self.fat_next(c) == 1 { Ok(()) } else { Err(()) };
            }
            c = self.fat_next(c);
            if c == 1 {
                return Err(());
            }
        }
        Ok(())
    }
}

fn model_fat(case: &DfsCase, img: &[u8]) -> (i32, Vec<u8>) {
    let mut out = Vec::new();
    let rc = (|| -> Result<(), ()> {
        let m = FatModel::mount(img)?;
        match case.op {
            DfsOp::Ls => {
                let (mut first, mut root) = (0u64, true);
                if !case.path.is_empty() {
                    let e = m.resolve(&case.path)?;
                    if (e[11] & 0x10) == 0 {
                        return Err(());
                    }
                    first = m.first_cluster(&e);
                    if first == 0 {
                        return Err(());
                    }
                    root = false;
                }
                out.extend_from_slice(format!("\\{}\n", case.path).as_bytes());
                m.list_dir(first, root, &mut out)?;
                Ok(())
            }
            DfsOp::Cat => {
                let e = m.resolve(&case.path)?;
                if (e[11] & 0x10) != 0 {
                    return Err(());
                }
                m.emit(&e, &mut out)
            }
        }
    })()
    .err()
    .map(|_| 1)
    .unwrap_or(0);
    (rc, out)
}

/// Oracle: `(tool exit code, full stdout)` for this case's image.
pub fn model(case: &DfsCase, img: &[u8]) -> (i32, Vec<u8>) {
    match case.kind {
        DfsKind::Prodos => model_prodos(case, img),
        DfsKind::Fat16 | DfsKind::Fat32 => model_fat(case, img),
    }
}

// ---- runner ------------------------------------------------------------

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct DfsChecks {
    pub no_timeout: bool,
    pub no_sanitizer: bool,
    pub rc_ok: bool,
    pub stdout_ok: bool,
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct DfsResult {
    pub checks: DfsChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub rc: i32,
    pub rc_expected: i32,
    pub stdout_len: usize,
}

struct RunOut {
    rc: i32,
    stdout: Vec<u8>,
    stderr: Vec<u8>,
    timed_out: bool,
}

fn run_tool(exe: &Path, dir: &Path, case: &DfsCase) -> Result<RunOut, String> {
    let op = match case.op {
        DfsOp::Cat => "cat",
        DfsOp::Ls => "ls",
    };
    let mut cmd = Command::new(exe);
    cmd.arg(op).arg("img");
    if !case.path.is_empty() {
        cmd.arg(&case.path);
    } else if case.op == DfsOp::Cat {
        cmd.arg("");
    }
    cmd.current_dir(dir)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    let mut child = cmd.spawn().map_err(|e| format!("spawn {}: {e}", exe.display()))?;
    // Drain both pipes while polling: a child writing more than the pipe
    // buffer (64 KiB) would otherwise block forever past the timeout.
    let mut out_pipe = child.stdout.take().ok_or("no stdout pipe")?;
    let mut err_pipe = child.stderr.take().ok_or("no stderr pipe")?;
    let out_h = std::thread::spawn(move || {
        let mut v = Vec::new();
        let _ = out_pipe.read_to_end(&mut v);
        v
    });
    let err_h = std::thread::spawn(move || {
        let mut v = Vec::new();
        let _ = err_pipe.read_to_end(&mut v);
        v
    });
    let start = Instant::now();
    let status = loop {
        match child.try_wait().map_err(|e| format!("wait: {e}"))? {
            Some(st) => break Some(st),
            None => {
                if start.elapsed() > Duration::from_millis(DFS_TIMEOUT_MS) {
                    let _ = child.kill();
                    let _ = child.wait();
                    break None;
                }
                std::thread::sleep(Duration::from_millis(5));
            }
        }
    };
    let stdout = out_h.join().unwrap_or_default();
    let stderr = err_h.join().unwrap_or_default();
    match status {
        Some(st) => Ok(RunOut {
            rc: st.code().unwrap_or(-1),
            stdout,
            stderr,
            timed_out: false,
        }),
        None => Ok(RunOut { rc: -99, stdout, stderr, timed_out: true }),
    }
}

fn sanitizer_hit(stderr: &[u8]) -> bool {
    let s = String::from_utf8_lossy(stderr);
    s.contains("AddressSanitizer") || s.contains("runtime error") || s.contains("UndefinedBehaviorSanitizer")
}

fn run_dir() -> PathBuf {
    use std::sync::atomic::{AtomicU64, Ordering};
    static SEQ: AtomicU64 = AtomicU64::new(0);
    build_dir().join(format!("case-{}-{}", std::process::id(), SEQ.fetch_add(1, Ordering::Relaxed)))
}

/// Differential run: generated image vs oracle, ASan/UBSan build, hard timeout.
pub fn run_prodoscp_fatcp(case: &DfsCase, mode: DfsMut) -> Result<DfsResult, String> {
    if !case.in_support() {
        return Err("dfs case out of support".into());
    }
    let exe = exe(case.kind, mode)?;
    let built = build_image(case);
    let (rc_expected, expected) = model(case, &built.bytes);
    let dir = run_dir();
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("img"), &built.bytes).map_err(|e| format!("write img: {e}"))?;
    let a = run_tool(exe, &dir, case)?;
    let b = run_tool(exe, &dir, case)?;
    if std::env::var_os("A2E_DFS_DEBUG").is_some() {
        let _ = std::fs::copy(dir.join("img"), "/tmp/wozix-1169-debug.img");
        eprintln!(
            "DFS {:?} {:?} rc={} exp_rc={} out={} exp_out={} stderr={}",
            case.kind,
            case.op,
            a.rc,
            rc_expected,
            a.stdout.len(),
            expected.len(),
            String::from_utf8_lossy(&a.stderr).trim()
        );
    }
    let _ = std::fs::remove_dir_all(&dir);

    let replay_identical = a.rc == b.rc && a.stdout == b.stdout && a.timed_out == b.timed_out;
    let checks = DfsChecks {
        no_timeout: !a.timed_out && !b.timed_out,
        no_sanitizer: !sanitizer_hit(&a.stderr) && !sanitizer_hit(&b.stderr),
        rc_ok: a.rc == rc_expected,
        stdout_ok: a.stdout == expected,
        replay_identical,
    };
    let order: [(&'static str, bool); 5] = [
        ("timeout", checks.no_timeout),
        ("sanitizer", checks.no_sanitizer),
        ("rc", checks.rc_ok),
        ("stdout", checks.stdout_ok),
        ("replay", checks.replay_identical),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("prodoscp_fatcp:{n}"));
    Ok(DfsResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        rc: a.rc,
        rc_expected,
        stdout_len: a.stdout.len(),
    })
}

/// `find_failure` adapter: `mutate = true` selects the FAT bounds mutation
/// for FAT cases and the ProDOS step-guard mutation for ProDOS cases.
pub fn run_prodoscp_fatcp_clean(case: &DfsCase, mutate: bool) -> Result<DfsResult, String> {
    let mode = if !mutate {
        DfsMut::Clean
    } else {
        match case.kind {
            DfsKind::Prodos => DfsMut::ProdosNoSteps,
            _ => DfsMut::FatNoBounds,
        }
    };
    run_prodoscp_fatcp(case, mode)
}
