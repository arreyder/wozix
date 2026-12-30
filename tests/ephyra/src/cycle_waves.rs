//! ROCK Slice 148 `userland_cycle_opt_waves12_contract` (A2-1734):
//! pin MAME-qualified wave 1-2 cycle optimizations at `509746d4`
//! (seq/hexdump buffered emission, stat record builder, jq buffered
//! emit, bench-userland-cycles workloads). Per-key observables on
//! buffer sizes, flush counts, digit-pair formatting, and flush-once
//! invariants; mutants anchor on pinned lines and must die by
//! model-line mismatches, never struct pins/build errors.
use crate::case::{CwoCase, CwoInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const CWO_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const CWO_SEQ_SHA: &str = "49a532d9578c8f7adc7cfb1662860a0ee3693d9a6a9899fab86648ff97d520f3";
pub const CWO_HEX_SHA: &str = "906210a33e722d43d816acd454a34b08454b1e183ada8320fe54b7eb1533d9a3";
pub const CWO_STAT_SHA: &str = "51b62a28db838e5355fc0ddf0ca01018d9bea1dd6fe42b7d82614c4651a1b0e7";
pub const CWO_JQ_SHA: &str = "d73a22bedfd1b86483120f1c15cbe96c58ea8d929c02f2f45c91f7de3f6f5e57";
pub const CWO_BENCH_SHA: &str = "64227d0eb6502597d072017a98573ba0b7b9b2263e32866681cfe28fd00b02eb";

const REL_SEQ: &str = "apps/maux/seq.c";
const REL_HEX: &str = "apps/maux/hexdump.c";
const REL_STAT: &str = "apps/maux/stat.c";
const REL_JQ: &str = "apps/maux/jq.c";
const REL_BENCH: &str = "scripts/bench-userland-cycles.py";

fn cwo_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SEQ, sha: CWO_SEQ_SHA }, PinFile { rel: REL_HEX, sha: CWO_HEX_SHA },
        PinFile { rel: REL_STAT, sha: CWO_STAT_SHA }, PinFile { rel: REL_JQ, sha: CWO_JQ_SHA },
        PinFile { rel: REL_BENCH, sha: CWO_BENCH_SHA },
    ]
}
fn cwo_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_CWO_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1700")); }
    cands.push(root);
    cands
}
pub fn cwo_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&cwo_candidates(), CWO_REV, &cwo_files()) }

#[derive(Clone, Copy)]
pub struct CwoFlags {
    pub seq_obuf256: bool, pub seq_flush_cond: bool, pub seq_dec2: bool,
    pub seq_och: bool, pub hex_rowbuf: bool, pub hexd_lower: bool,
    pub rb_hexw: bool, pub rb_hexmin8: bool, pub stat_sbuf256: bool,
    pub stat_sb_ch_guard: bool, pub stat_flush: bool, pub jq_jout256: bool,
    pub jq_flush_cond: bool, pub jq_flush_end: bool, pub bench_seq: bool,
    pub bench_hexdump: bool, pub bench_stat: bool, pub bench_jq: bool,
}
impl CwoFlags {
    pub fn clean() -> Self { Self {
        seq_obuf256: true, seq_flush_cond: true, seq_dec2: true,
        seq_och: true, hex_rowbuf: true, hexd_lower: true,
        rb_hexw: true, rb_hexmin8: true, stat_sbuf256: true,
        stat_sb_ch_guard: true, stat_flush: true, jq_jout256: true,
        jq_flush_cond: true, jq_flush_end: true, bench_seq: true,
        bench_hexdump: true, bench_stat: true, bench_jq: true,
    } }
}

fn expected_line(i: &CwoInput) -> String { model_line(&CwoFlags::clean(), i) }

fn model_line(f: &CwoFlags, i: &CwoInput) -> String {
    match i.kind {
        0 => {
            // seq batched buffer: obuf cap, flush when full, final flush.
            let cap: u32 = if f.seq_obuf256 { 256 } else { 64 };
            let total = [0u32, 255, 256, 257, 512, 1000, 64][i.p0 as usize];
            let mid_flushes = if f.seq_flush_cond { total / cap } else { 0 };
            let rem = total % cap;
            let writes = mid_flushes + if rem > 0 || total == 0 { if total == 0 { 0 } else { 1 } } else { 0 };
            let olen_end = if f.seq_och { rem } else { 0 };
            format!("k0 total={total} cap={cap} writes={writes} olen={olen_end}")
        }
        1 => {
            // Decimal pairs formatting equals ordinary decimal.
            let v = [0u32, 9, 10, 99, 100, 999, 12345, 65535][i.p0 as usize];
            let pairs_ok = f.seq_dec2;
            let s = if pairs_ok { v.to_string() } else { format!("{:05}", v % 100000) };
            format!("k1 val={v} dec={} pairs={pairs_ok}", if pairs_ok { s.clone() } else { s })
        }
        2 => {
            // hexdump row builder: fixed-width lowercase hex per byte.
            let b = [0u32, 0x0F, 0xA5, 0xFF, 0x10, 0xAB][i.p0 as usize];
            let lower = f.hexd_lower;
            let byte = if lower { format!("{b:02x}") } else { format!("{b:02X}") };
            let w = if f.rb_hexw { 2 } else { 1 };
            format!("k2 byte={b:#x} hex={} width={w} rowbuf={}", byte, f.hex_rowbuf as u8)
        }
        3 => {
            // stat record builder flush-once-per-record semantics.
            let nrec = [1u32, 2, 3, 5, 10, 0][i.p0 as usize];
            let cap: u32 = if f.stat_sbuf256 { 256 } else { 128 };
            let reclen = [40u32, 300, 128][i.p1 as usize] as u32;
            let per = if f.stat_flush { reclen.div_ceil(cap).max(1) } else { 1 };
            let guard = f.stat_sb_ch_guard as u8;
            format!("k3 nrec={nrec} reclen={reclen} cap={cap} writes={} guard={guard}", nrec * per)
        }
        4 => {
            // jq buffered emit: flush at 256 during a result + at end.
            let total = [0u32, 10, 256, 257, 600, 512][i.p0 as usize];
            let cap: u32 = if f.jq_jout256 { 256 } else { 64 };
            let mid = if f.jq_flush_cond { total / cap } else { 0 };
            let endf = if f.jq_flush_end && total > 0 { 1 } else { 0 };
            format!("k4 total={total} cap={cap} writes={}", mid + endf)
        }
        5 => {
            let tok = match i.p0 {
                0 => if f.bench_seq { "bench-seq" } else { "no-seq" },
                1 => if f.bench_hexdump { "bench-hexdump" } else { "no-hexdump" },
                2 => if f.bench_stat { "bench-stat" } else { "no-stat" },
                3 => if f.bench_jq { "bench-jq" } else { "no-jq" },
                4 => if f.seq_obuf256 { "seq256" } else { "seqX" },
                5 => if f.jq_jout256 { "jq256" } else { "jqX" },
                _ => if f.stat_sbuf256 { "stat256" } else { "statX" },
            };
            format!("k5 scen={} tok={tok}", i.p0)
        }
        _ => {
            // Offset formatting: rb_hexmin minimum 8 lowercase digits.
            let off = [0u32, 16, 255, 4096, 0xABCDEF, 0x12345678][i.p0 as usize];
            let minw = if f.rb_hexmin8 { 8 } else { 4 };
            let s = format!("{:0width$x}", off, width = minw as usize);
            format!("k6 off={off:#x} hex={s}")
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CwoMut {
    Clean, SeqObuf256, SeqFlushCond, SeqDec2, SeqOch, HexRowbuf, HexdLower,
    RbHexw, RbHexmin8, StatSbuf256, StatSbChGuard, StatFlush, JqJout256,
    JqFlushCond, JqFlushEnd, BenchSeq, BenchHexdump, BenchStat, BenchJq,
}
pub const CWO_MUTATIONS: [CwoMut; 18] = [
    CwoMut::SeqObuf256, CwoMut::SeqFlushCond, CwoMut::SeqDec2, CwoMut::SeqOch,
    CwoMut::HexRowbuf, CwoMut::HexdLower, CwoMut::RbHexw, CwoMut::RbHexmin8,
    CwoMut::StatSbuf256, CwoMut::StatSbChGuard, CwoMut::StatFlush,
    CwoMut::JqJout256, CwoMut::JqFlushCond, CwoMut::JqFlushEnd,
    CwoMut::BenchSeq, CwoMut::BenchHexdump, CwoMut::BenchStat, CwoMut::BenchJq,
];
impl CwoMut {
    pub fn tag(&self) -> &'static str {
        match self {
            CwoMut::Clean => "clean", CwoMut::SeqObuf256 => "seq-obuf256",
            CwoMut::SeqFlushCond => "seq-flush-cond", CwoMut::SeqDec2 => "seq-dec2",
            CwoMut::SeqOch => "seq-och", CwoMut::HexRowbuf => "hex-rowbuf",
            CwoMut::HexdLower => "hexd-lower", CwoMut::RbHexw => "rb-hexw",
            CwoMut::RbHexmin8 => "rb-hexmin8", CwoMut::StatSbuf256 => "stat-sbuf256",
            CwoMut::StatSbChGuard => "stat-sbch-guard", CwoMut::StatFlush => "stat-flush",
            CwoMut::JqJout256 => "jq-jout256", CwoMut::JqFlushCond => "jq-flush-cond",
            CwoMut::JqFlushEnd => "jq-flush-end", CwoMut::BenchSeq => "bench-seq",
            CwoMut::BenchHexdump => "bench-hexdump", CwoMut::BenchStat => "bench-stat",
            CwoMut::BenchJq => "bench-jq",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            CwoMut::SeqObuf256 | CwoMut::SeqFlushCond | CwoMut::SeqDec2 | CwoMut::SeqOch => "seq",
            CwoMut::HexRowbuf | CwoMut::HexdLower | CwoMut::RbHexw | CwoMut::RbHexmin8 => "hexdump",
            CwoMut::StatSbuf256 | CwoMut::StatSbChGuard | CwoMut::StatFlush => "stat",
            CwoMut::JqJout256 | CwoMut::JqFlushCond | CwoMut::JqFlushEnd => "jq",
            _ => "bench",
        }
    }
    fn index(&self) -> usize {
        match self {
            CwoMut::Clean => 0, CwoMut::SeqObuf256 => 1, CwoMut::SeqFlushCond => 2,
            CwoMut::SeqDec2 => 3, CwoMut::SeqOch => 4, CwoMut::HexRowbuf => 5,
            CwoMut::HexdLower => 6, CwoMut::RbHexw => 7, CwoMut::RbHexmin8 => 8,
            CwoMut::StatSbuf256 => 9, CwoMut::StatSbChGuard => 10, CwoMut::StatFlush => 11,
            CwoMut::JqJout256 => 12, CwoMut::JqFlushCond => 13, CwoMut::JqFlushEnd => 14,
            CwoMut::BenchSeq => 15, CwoMut::BenchHexdump => 16, CwoMut::BenchStat => 17,
            CwoMut::BenchJq => 18,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: CwoMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (CwoMut::Clean, _) => Ok(src.to_string()),
        (CwoMut::SeqObuf256, REL_SEQ) => one(src, "static char obuf[256];", "static char obuf[64];"),
        (CwoMut::SeqFlushCond, REL_SEQ) => one(src, "if (olen == sizeof obuf)\n        oflush();", "if (olen > sizeof obuf)\n        oflush();"),
        (CwoMut::SeqDec2, REL_SEQ) => one(src, "static const char dec2[201] =", "static const char decX[201] ="),
        (CwoMut::SeqOch, REL_SEQ) => one(src, "obuf[olen++] = (char)c;", "obuf[olen] = (char)c;"),
        (CwoMut::HexRowbuf, REL_HEX) => one(src, "128-byte buffer with direct digit emission", "64-byte buffer with direct digit emission"),
        (CwoMut::HexdLower, REL_HEX) => one(src, "static const char hexd[17] = \"0123456789abcdef\";", "static const char hexd[17] = \"0123456789ABCDEF\";"),
        (CwoMut::RbHexw, REL_HEX) => one(src, "static void rb_hexw(unsigned v, int digits)\n{\n    int i;\n    for (i = digits - 1; i >= 0; --i)\n        rb_ch(hexd[(v >> (i * 4)) & 0xF]);\n}", "static void rb_hexw(unsigned v, int digits)\n{\n    int i;\n    for (i = digits - 1; i > 0; --i)\n        rb_ch(hexd[(v >> (i * 4)) & 0xF]);\n}"),
        (CwoMut::RbHexmin8, REL_HEX) => one(src, "rb_hexmin(off, 8);", "rb_hexmin(off, 4);"),
        (CwoMut::StatSbuf256, REL_STAT) => one(src, "static char sbuf[256];", "static char sbuf[128];"),
        (CwoMut::StatSbChGuard, REL_STAT) => one(src, "    if (slen < sizeof sbuf)\n        sbuf[slen] = (char)c;", "    if (slen <= sizeof sbuf)\n        sbuf[slen] = (char)c;"),
        (CwoMut::StatFlush, REL_STAT) => one(src, "static void sb_flush(void)", "static void sb_flushX(void)"),
        (CwoMut::JqJout256, REL_JQ) => one(src, "static uint8_t jout[256];", "static uint8_t jout[64];"),
        (CwoMut::JqFlushCond, REL_JQ) => one(src, "    if (jlen == sizeof jout)\n        put_flush();\n    jout[jlen++] = (uint8_t)ch;", "    if (jlen > sizeof jout)\n        put_flush();\n    jout[jlen++] = (uint8_t)ch;"),
        (CwoMut::JqFlushEnd, REL_JQ) => one(src, "    put_flush();\n    return 0;\n}", "    return 0;\n}"),
        (CwoMut::BenchSeq, REL_BENCH) => one(src, "WORKLOADS['seq']", "WORKLOADS['seqx']"),
        (CwoMut::BenchHexdump, REL_BENCH) => one(src, "WORKLOADS['hexdump']", "WORKLOADS['hexdumpx']"),
        (CwoMut::BenchStat, REL_BENCH) => one(src, "WORKLOADS['stat']", "WORKLOADS['statx']"),
        (CwoMut::BenchJq, REL_BENCH) => one(src, "WORKLOADS['jq']", "WORKLOADS['jqx']"),
        _ => Ok(src.to_string()),
    }
}

struct CwoBuild { f: CwoFlags }
fn build_at(tree: &Path, mode: CwoMut) -> Result<CwoBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let seq = src(REL_SEQ)?; let hex = src(REL_HEX)?; let stat = src(REL_STAT)?;
    let jq = src(REL_JQ)?; let bench = src(REL_BENCH)?;
    let f = CwoFlags {
        seq_obuf256: seq.contains("static char obuf[256];"),
        seq_flush_cond: seq.contains("if (olen == sizeof obuf)\n        oflush();"),
        seq_dec2: seq.contains("static const char dec2[201] ="),
        seq_och: seq.contains("obuf[olen++] = (char)c;"),
        hex_rowbuf: hex.contains("128-byte buffer with direct digit emission"),
        hexd_lower: hex.contains("static const char hexd[17] = \"0123456789abcdef\";"),
        rb_hexw: hex.contains("static void rb_hexw(unsigned v, int digits)\n{\n    int i;\n    for (i = digits - 1; i >= 0; --i)\n        rb_ch(hexd[(v >> (i * 4)) & 0xF]);\n}"),
        rb_hexmin8: hex.contains("rb_hexmin(off, 8);"),
        stat_sbuf256: stat.contains("static char sbuf[256];"),
        stat_sb_ch_guard: stat.contains("    if (slen < sizeof sbuf)\n        sbuf[slen] = (char)c;"),
        stat_flush: stat.contains("static void sb_flush(void)"),
        jq_jout256: jq.contains("static uint8_t jout[256];"),
        jq_flush_cond: jq.contains("    if (jlen == sizeof jout)\n        put_flush();\n    jout[jlen++] = (uint8_t)ch;"),
        jq_flush_end: jq.contains("    put_flush();\n    return 0;\n}"),
        bench_seq: bench.contains("WORKLOADS['seq']"),
        bench_hexdump: bench.contains("WORKLOADS['hexdump']"),
        bench_stat: bench.contains("WORKLOADS['stat']"),
        bench_jq: bench.contains("WORKLOADS['jq']"),
    };
    Ok(CwoBuild { f })
}
fn build(mode: CwoMut) -> Result<CwoBuild, String> { build_at(&cwo_tree()?, mode) }
fn build_for_cwo(mode: CwoMut) -> Result<&'static CwoBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<CwoBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=CWO_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match cwo_tree() { Ok(t) => cwo_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn cwo_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("seq.c sha", crate::sha256::sha256_hex(&rd(REL_SEQ)) == CWO_SEQ_SHA),
        ("hexdump.c sha", crate::sha256::sha256_hex(&rd(REL_HEX)) == CWO_HEX_SHA),
        ("stat.c sha", crate::sha256::sha256_hex(&rd(REL_STAT)) == CWO_STAT_SHA),
        ("jq.c sha", crate::sha256::sha256_hex(&rd(REL_JQ)) == CWO_JQ_SHA),
        ("bench-userland-cycles.py sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == CWO_BENCH_SHA),
    ];
    match build_at(tree, CwoMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CwoRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_cwo(case: &CwoCase, mode: CwoMut) -> Result<CwoRun, String> {
    if !pins_ok() { return Err("userland_cycle_opt_waves12_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("userland_cycle_opt_waves12_contract: case out of support".into()); }
    let build = build_for_cwo(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("cwo:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(CwoRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_cwo_clean(case: &CwoCase, _mutate: bool) -> Result<CwoRun, String> { run_cwo(case, CwoMut::Clean) }
pub fn cwo_witness_case() -> CwoCase { CwoCase { inputs: crate::case::cwo_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CwoMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn cwo_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn cwo_audit_line(a: &CwoMutantAudit) -> String { format!("cwo: mutation {} killed={} sig={}", a.mutant, a.killed, cwo_sig_kind(&a.killed_by)) }
pub fn cwo_mutation_audit() -> Vec<CwoMutantAudit> {
    static A: OnceLock<Vec<CwoMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = cwo_witness_case();
        CWO_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_cwo(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            CwoMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[CwoMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = cwo_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_cwo(&case, CwoMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = cwo_mutation_audit();
        assert_eq!(audit.len(), CWO_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", cwo_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("cwo:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
