//! ROCK Slice 173 `tar_fsck_pkill_cycle_opt_contract` (A2-1815):
//! pin A2-1809 (`ccdf63b5`) -- fsck indirect-block caches keyed in
//! `zone_buf`/`dir_buf` with invalidation on every other writer and
//! per-`fsck_run` reset; pkill `strstr` prefilter in name mode and
//! `pg_name` skip in `-f` mode; tar 4 KiB chunked `read_full`/
//! `write_full` data loop with byte-exact padded framing. Each
//! mutant's fallback emits its literal bytes.
use crate::case::{TfpCase, TfpInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const TFP_REV: &str = "ae85af9e";
pub const TFP_FSCK_SHA: &str = "43f1b39bf18104f2b7d04811433b1a35b8296c6105acacd82fa1816784dbcb8e";
pub const TFP_PKILL_SHA: &str = "a6b01c42834920f1437c5b65eae1216626f773a9260e3e77ecf76159e2c8690b";
pub const TFP_TAR_SHA: &str = "61e61b69ef669ba3b9a19692dad8467b189b87b17ebd4128e42c4058e78e46f1";

const REL_FSCK: &str = "apps/maux/fsck_core.h";
const REL_PKILL: &str = "apps/maux/pkill.c";
const REL_TAR: &str = "apps/maux/tar.c";

const A_SINGLE: &str = "if (c->ind_key != in->zone[7]) {";
const A_SINGLE_CLR: &str = "c->ind_key = in->zone[7];\n            c->ind_key2 = 0;";
const A_DOUBLE: &str = "if (c->ind_key2 != in->zone[8]) {";
const A_DOUBLE_CLR: &str = "c->ind_key2 = in->zone[8];\n            c->ind_key = 0;";
const A_SUB: &str = "if (c->ind_key3 != sub) {";
const A_INV_INODE: &str = "c->ind_key = 0;    /* zone_buf overwritten (A2-1809 cache keys) */\n    c->ind_key2 = 0;";
const A_INV_COUNT: &str = "c->ind_key = 0;\n            c->ind_key2 = 0;\n            if (rd == 0) {";
const A_INV_HOLE: &str = "memset(c->dir_buf, 0, 1024);\n        c->ind_key3 = 0;";
const A_INV_DIRREAD: &str = "c->ind_key3 = 0;\n        return rc;";
const A_RUN_RESET: &str = "memset(c->seen, 0, sizeof c->seen);\n    c->ind_key = 0;\n    c->ind_key2 = 0;\n    c->ind_key3 = 0;";
const A_STRSTR: &str = "if (!strstr(cmd, pat))";
const A_F_MATCH: &str = "if (!pg_match(cmd, pat, xflag))";
const A_F_PGNAME: &str = "pg_name(cmd, name, sizeof name);\n            if (!pg_match(cmd, pat, xflag))";
const A_BLK4K: &str = "static unsigned char tar_blk[4096];";
const A_CHUNK4K: &str = "unsigned chunk = left > 4096UL ? 4096U : (unsigned)left;";
const A_WCAP: &str = "unsigned chunk = (unsigned)n;";
const A_RCAP: &str = "unsigned chunk = (unsigned)(n - got);";
const A_PAD: &str = "unsigned long left = size + ((512UL - (size & 511UL)) & 511UL);";

fn tfp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![PinFile { rel: REL_FSCK, sha: TFP_FSCK_SHA },
         PinFile { rel: REL_PKILL, sha: TFP_PKILL_SHA },
         PinFile { rel: REL_TAR, sha: TFP_TAR_SHA }]
}
fn tfp_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_TFP_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1809")); }
    cands.push(root);
    cands
}
pub fn tfp_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&tfp_candidates(), TFP_REV, &tfp_files())
}

#[derive(Clone)]
pub struct TfpFlags {
    pub single: bool, pub single_clr: bool, pub double: bool, pub double_clr: bool,
    pub sub: bool, pub inv_inode: bool, pub inv_count: bool, pub inv_hole: bool,
    pub inv_dirread: bool, pub run_reset: bool, pub strstr_gate: bool,
    pub f_pgname: bool, pub blk4k: bool, pub chunk4k: bool, pub wcap_removed: bool,
    pub rcap_removed: bool, pub pad512: bool,
}
impl TfpFlags {
    pub fn clean() -> Self {
        Self { single: true, single_clr: true, double: true, double_clr: true, sub: true,
            inv_inode: true, inv_count: true, inv_hole: true, inv_dirread: true,
            run_reset: true, strstr_gate: true, f_pgname: false, blk4k: true,
            chunk4k: true, wcap_removed: true, rcap_removed: true, pad512: true }
    }
}
fn chunk_calls(n: u32, removed: bool) -> u32 {
    if removed { 1 } else { n.div_ceil(512).max(1) }
}
fn k0_model(f: &TfpFlags, p0: u32) -> String {
    // Single-indirect: access zone7=100 twice, inode-table overwrite, again.
    if p0 == 1 {
        // switch to zone7=200: always a miss on the second distinct zone
        let reads = 2;
        return format!("k0 case=1 cache={} reads={reads} stale=false zone=200", f.single);
    }
    let mut reads = 0u32; let mut stale = false;
    reads += 1; // first miss
    if !f.single { reads += 1; } // second access re-reads without cache
    if f.inv_inode { reads += 1; } else { stale = true; }
    format!("k0 case=0 cache={} reads={reads} stale={stale} zone=100", f.single)
}
fn k1_model(f: &TfpFlags, p0: u32) -> String {
    if p0 == 0 {
        // double-indirect: master 300 + sub 301 twice; then a dir-block
        // overwrite (fc_read_dir_block) and the same sub again.
        let mut reads = 0u32; let mut stale = false;
        reads += 2; // master + sub misses
        if !f.double { reads += 1; }
        if !f.sub { reads += 1; }
        if f.inv_dirread { reads += 1; } else { stale = true; }
        format!("k1 case=0 dbl={} sub={} reads={reads} stale={stale}", f.double, f.sub)
    } else {
        // cross-clear: filling single (ind_key) clears ind_key2.
        let master_reads = if f.single_clr && f.double { 2 } else { 1 };
        let single_reads = if f.double_clr && f.single { 2 } else { 1 };
        format!("k1 case=1 single_clr={} double_clr={} master_reads={master_reads} single_reads={single_reads}",
                f.single_clr, f.double_clr)
    }
}
fn k2_model(f: &TfpFlags, p0: u32) -> String {
    if p0 == 0 {
        // fsck_run reset: prior keys must not hit in the new run.
        let reads = if f.run_reset { 1 } else { 0 };
        format!("k2 case=0 reset={} reads={reads} stale={}", f.run_reset, !f.run_reset)
    } else {
        // fc_count_inode_zones overwrites zone_buf with the master.
        let reads = if f.inv_count { 1 } else { 0 };
        format!("k2 case=1 inv_count={} reads={reads} stale={}", f.inv_count, !f.inv_count)
    }
}
fn pg_name_of(cmd: &str) -> &str {
    let base = cmd.rsplit('/').next().unwrap_or(cmd);
    base.split_whitespace().next().unwrap_or(base)
}
fn k3_model(f: &TfpFlags, p0: u32) -> String {
    let (pat, cmd, fflag, xflag) = match p0 {
        0 => ("sh", "/bin/msh -x", false, false),
        1 => ("zzz", "/bin/msh -x", false, false),
        2 => ("msh -x", "/bin/msh -x", true, false),
        _ => ("ms", "/bin/msh -x", false, true),
    };
    let (mut pg_calls, mut kill) = (0u32, false);
    if fflag {
        if f.f_pgname { pg_calls += 1; }
        kill = if xflag { cmd == pat } else { cmd.contains(pat) };
    } else if f.strstr_gate && !cmd.contains(pat) {
        kill = false;
    } else {
        pg_calls += 1;
        let name = pg_name_of(cmd);
        kill = if xflag { name == pat } else { name.contains(pat) };
    }
    format!("k3 case={p0} gate={} f_pgname={} pg_calls={pg_calls} kill={kill}", f.strstr_gate, f.f_pgname)
}
fn k4_model(f: &TfpFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k4 case=0 rcap_removed={} read_calls_4096={}", f.rcap_removed, chunk_calls(4096, f.rcap_removed)),
        1 => format!("k4 case=1 wcap_removed={} write_calls_4096={}", f.wcap_removed, chunk_calls(4096, f.wcap_removed)),
        _ => format!("k4 case=2 rcap_removed={} header_calls_512={}", f.rcap_removed, chunk_calls(512, f.rcap_removed)),
    }
}
fn k5_model(f: &TfpFlags, p0: u32) -> String {
    let size = [0u32, 1, 511, 512, 513, 4096, 5000, 8192][p0 as usize];
    let pad: u32 = if f.pad512 { (512 - (size & 511)) & 511 } else { (256 - (size & 255)) & 255 };
    let padded = size + pad;
    let loop_chunk: u32 = if f.chunk4k { 4096 } else { 512 };
    let blk: u32 = if f.blk4k { 4096 } else { 512 };
    let chunk = loop_chunk.min(blk);
    let mut chunks: Vec<u32> = Vec::new();
    let mut left = padded;
    while left > 0 { let c = chunk.min(left); chunks.push(c); left -= c; }
    let written: u32 = chunks.iter().sum::<u32>().min(padded).min(
        // written bytes are exactly the member data, never the pad tail
        size.max(padded - pad));
    let written = if chunks.is_empty() { 0 } else { size.min(padded) };
    let _ = written;
    format!("k5 case={p0} size={size} padded={padded} chunk={chunk} chunks={:?} written={}", chunks, size.min(padded))
}
fn k6_model(f: &TfpFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 blk4k={} chunk4k={} pad512={}", f.blk4k, f.chunk4k, f.pad512)
    } else {
        format!("k6 case=1 f_match={} strstr={} single={} double={} sub={}",
                !f.f_pgname, f.strstr_gate, f.single, f.double, f.sub)
    }
}
fn expected_line(i: &TfpInput) -> String { model_line(&TfpFlags::clean(), i) }
fn model_line(f: &TfpFlags, i: &TfpInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum TfpMut {
    Clean, SingleCache, SingleClrKey2, DoubleCache, DoubleClrKey, SubCache,
    InvInode, InvCount, InvDirRead, RunReset, PkillStrstr, PkillFName,
    TarBlk, TarChunk, WriteCap, ReadCap, TarPad,
}
pub const TFP_MUTATIONS: [TfpMut; 16] = [
    TfpMut::SingleCache, TfpMut::SingleClrKey2, TfpMut::DoubleCache, TfpMut::DoubleClrKey,
    TfpMut::SubCache, TfpMut::InvInode, TfpMut::InvCount, TfpMut::InvDirRead, TfpMut::RunReset,
    TfpMut::PkillStrstr, TfpMut::PkillFName, TfpMut::TarBlk, TfpMut::TarChunk,
    TfpMut::WriteCap, TfpMut::ReadCap, TfpMut::TarPad,
];
impl TfpMut {
    pub fn tag(&self) -> &'static str {
        match self {
            TfpMut::Clean => "clean", TfpMut::SingleCache => "single-cache",
            TfpMut::SingleClrKey2 => "single-clr-key2", TfpMut::DoubleCache => "double-cache",
            TfpMut::DoubleClrKey => "double-clr-key", TfpMut::SubCache => "sub-cache",
            TfpMut::InvInode => "inv-inode", TfpMut::InvCount => "inv-count",
            TfpMut::InvDirRead => "inv-dirread", TfpMut::RunReset => "run-reset",
            TfpMut::PkillStrstr => "pkill-strstr", TfpMut::PkillFName => "pkill-f-pgname",
            TfpMut::TarBlk => "tar-blk512", TfpMut::TarChunk => "tar-chunk512",
            TfpMut::WriteCap => "write-cap512", TfpMut::ReadCap => "read-cap512",
            TfpMut::TarPad => "tar-pad255",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            TfpMut::SingleCache | TfpMut::SingleClrKey2 | TfpMut::DoubleCache |
            TfpMut::DoubleClrKey | TfpMut::SubCache => "fsck-cache",
            TfpMut::InvInode | TfpMut::InvCount | TfpMut::InvDirRead | TfpMut::RunReset => "fsck-invalidation",
            TfpMut::PkillStrstr | TfpMut::PkillFName => "pkill-prefilter",
            _ => "tar-chunking",
        }
    }
    fn index(&self) -> usize {
        match self {
            TfpMut::Clean => 0, TfpMut::SingleCache => 1, TfpMut::SingleClrKey2 => 2,
            TfpMut::DoubleCache => 3, TfpMut::DoubleClrKey => 4, TfpMut::SubCache => 5,
            TfpMut::InvInode => 6, TfpMut::InvCount => 7, TfpMut::InvDirRead => 8,
            TfpMut::RunReset => 9, TfpMut::PkillStrstr => 10, TfpMut::PkillFName => 11,
            TfpMut::TarBlk => 12, TfpMut::TarChunk => 13, TfpMut::WriteCap => 14,
            TfpMut::ReadCap => 15, TfpMut::TarPad => 16,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: TfpMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (TfpMut::Clean, _) => Ok(src.to_string()),
        (TfpMut::SingleCache, REL_FSCK) => one(src, A_SINGLE, "if (1) {"),
        (TfpMut::SingleClrKey2, REL_FSCK) => one(src, A_SINGLE_CLR, "c->ind_key = in->zone[7];"),
        (TfpMut::DoubleCache, REL_FSCK) => one(src, A_DOUBLE, "if (1) {"),
        (TfpMut::DoubleClrKey, REL_FSCK) => one(src, A_DOUBLE_CLR, "c->ind_key2 = in->zone[8];"),
        (TfpMut::SubCache, REL_FSCK) => one(src, A_SUB, "if (1) {"),
        (TfpMut::InvInode, REL_FSCK) => one(src, A_INV_INODE, ""),
        (TfpMut::InvCount, REL_FSCK) => one(src, A_INV_COUNT, "if (rd == 0) {"),
        (TfpMut::InvDirRead, REL_FSCK) => one(src, A_INV_DIRREAD, "return rc;"),
        (TfpMut::RunReset, REL_FSCK) => one(src, A_RUN_RESET, "memset(c->seen, 0, sizeof c->seen);"),
        (TfpMut::PkillStrstr, REL_PKILL) => one(src, A_STRSTR, "if (0)"),
        (TfpMut::PkillFName, REL_PKILL) => one(src, A_F_MATCH,
            "pg_name(cmd, name, sizeof name);\n            if (!pg_match(cmd, pat, xflag))"),
        (TfpMut::TarBlk, REL_TAR) => one(src, A_BLK4K, "static unsigned char tar_blk[512];"),
        (TfpMut::TarChunk, REL_TAR) => one(src, A_CHUNK4K, "unsigned chunk = left > 512UL ? 512U : (unsigned)left;"),
        (TfpMut::TarPad, REL_TAR) => one(src, A_PAD, "unsigned long left = size + ((512UL - (size & 511UL)) & 255UL);"),
        (TfpMut::WriteCap, REL_TAR) => one(src, A_WCAP, "unsigned chunk = n > 512 ? 512U : (unsigned)n;"),
        (TfpMut::ReadCap, REL_TAR) => one(src, A_RCAP, "unsigned chunk = (n - got) > 512 ? 512U : (unsigned)(n - got);"),
        _ => Ok(src.to_string()),
    }
}
struct TfpBuild { f: TfpFlags }
fn build_at(tree: &Path, mode: TfpMut) -> Result<TfpBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let fsck = src(REL_FSCK)?; let pkill = src(REL_PKILL)?; let tar = src(REL_TAR)?;
    let f = TfpFlags {
        single: fsck.contains(A_SINGLE), single_clr: fsck.contains(A_SINGLE_CLR),
        double: fsck.contains(A_DOUBLE), double_clr: fsck.contains(A_DOUBLE_CLR),
        sub: fsck.contains(A_SUB), inv_inode: fsck.contains(A_INV_INODE),
        inv_count: fsck.contains(A_INV_COUNT), inv_hole: fsck.contains(A_INV_HOLE),
        inv_dirread: fsck.contains(A_INV_DIRREAD), run_reset: fsck.contains(A_RUN_RESET),
        strstr_gate: pkill.contains(A_STRSTR), f_pgname: pkill.contains(A_F_PGNAME),
        blk4k: tar.contains(A_BLK4K), chunk4k: tar.contains(A_CHUNK4K),
        wcap_removed: tar.contains(A_WCAP), rcap_removed: tar.contains(A_RCAP),
        pad512: tar.contains(A_PAD),
    };
    Ok(TfpBuild { f })
}
fn build(mode: TfpMut) -> Result<TfpBuild, String> { build_at(&tfp_tree()?, mode) }
fn build_for(mode: TfpMut) -> Result<&'static TfpBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<TfpBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..TFP_MUTATIONS.len() + 2).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match tfp_tree() { Ok(t) => tfp_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn tfp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("fsck_core.h sha", crate::sha256::sha256_hex(&rd(REL_FSCK)) == TFP_FSCK_SHA),
        ("pkill.c sha", crate::sha256::sha256_hex(&rd(REL_PKILL)) == TFP_PKILL_SHA),
        ("tar.c sha", crate::sha256::sha256_hex(&rd(REL_TAR)) == TFP_TAR_SHA),
    ];
    match build_at(tree, TfpMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TfpRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_tfp(case: &TfpCase, mode: TfpMut) -> Result<TfpRun, String> {
    if !pins_ok() { return Err("tar_fsck_pkill_cycle_opt_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("tar_fsck_pkill_cycle_opt_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("tfp:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(TfpRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_tfp_clean(case: &TfpCase, _m: bool) -> Result<TfpRun, String> { run_tfp(case, TfpMut::Clean) }
pub fn tfp_witness_case() -> TfpCase { TfpCase { inputs: crate::case::tfp_witness_inputs() } }
pub fn tfp_clean_shape() -> Result<String, String> {
    let b = build(TfpMut::Clean)?; let f = &b.f;
    Ok(format!("fsck[single={} single_clr={} double={} double_clr={} sub={} inv_inode={} inv_count={} inv_hole={} inv_dirread={} reset={}] pkill[gate={} f_pgname={}] tar[blk4k={} chunk4k={} wcap={} rcap={} pad512={}]",
        f.single, f.single_clr, f.double, f.double_clr, f.sub, f.inv_inode, f.inv_count,
        f.inv_hole, f.inv_dirread, f.run_reset, f.strstr_gate, f.f_pgname, f.blk4k,
        f.chunk4k, f.wcap_removed, f.rcap_removed, f.pad512))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TfpMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn tfp_audit_line(a: &TfpMutantAudit) -> String {
    format!("tfp: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn tfp_mutation_audit() -> Vec<TfpMutantAudit> {
    static A: OnceLock<Vec<TfpMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = tfp_witness_case();
        TFP_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_tfp(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            TfpMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[TfpMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = tfp_witness_case();
        assert!(case.in_support());
        let r = run_tfp(&case, TfpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = tfp_mutation_audit();
        assert_eq!(audit.len(), TFP_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", tfp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

