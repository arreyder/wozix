//! ROCK slice `pd_stat_contract` (A2-3891, gh#35 Slice 2): pin the
//! Slice-1 PD_STAT (`0xDE`) implementation at `17144f21` (A2-3860 +
//! A2-3886, A2-3907, A2-3927, A2-3930). Model: the explicit 22-byte little-endian wire reply
//! (offsets in pdos.h, `blocks_of` ceil(size/512) with 1 for empty,
//! Minix dev 0), the SDK `native_fill` offsets in stat.c (including the
//! A2-2119 directory rule: if `S_ISDIR` and wire size is non-zero,
//! `st_size = st_blocks << 9`; a volume/synthetic root with size 0
//! stays 0), the scoped
//! direct-POSIX errno translation (`native_result` maps only PD_STAT;
//! legacy opcodes keep ProDOS codes), and credential-aware access
//! (bad-mask EINVAL, read-only-mount EROFS, owner/group/other/root via
//! the mx_perm rule). No 65C02 absolute addresses are used anywhere.

use crate::case::{PdsCase, PdsInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const PDS_REV: &str = "17144f21b4efa26eb86da6f172ce394667366c95";
pub const PDS_PDOS_SHA: &str = "975b36afbfeb2c4f4d9c311b06b1e23d3292019bc50f12a868759a950573599f";
pub const PDS_PDOSH_SHA: &str = "0ba9b375b1b77fc49d29202cc425e05e9ef709d7dc7fd5f5537771b7f1af88d7";
pub const PDS_STAT_SHA: &str = "8f7a23ea56e8643e645839983dd380dea5a16739e46e885b4b41640041685037";

const REL_PDOS: &str = "os/maux/direct/pdos.c";
const REL_PDOSH: &str = "os/maux/direct/pdos.h";
const REL_STAT: &str = "sdk/maux/common/stat.c";

fn pds_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PDOS, sha: PDS_PDOS_SHA },
        PinFile { rel: REL_PDOSH, sha: PDS_PDOSH_SHA },
        PinFile { rel: REL_STAT, sha: PDS_STAT_SHA },
    ]
}
fn pds_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_PDS_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    cands.push(root);
    cands
}
pub fn pds_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&pds_candidates(), PDS_REV, &pds_files())
}
fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start();
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}
fn define_val(src: &str, name: &str) -> u64 {
    dec_after(src, &format!("#define {name}"))
}
fn return_name_after(src: &str, anchor: &str) -> String {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return String::new() };
    let rest = &src[i..];
    let start = match rest.find("return ") { Some(s) => s + 7, None => return String::new() };
    rest[start..].chars().take_while(|c| c.is_ascii_alphanumeric() || *c == '_').collect()
}

struct PdsBuild {
    pdos: String, pdosh: String, stat: String,
    stat_len: u64, swapped: bool, blocks_shift: u32, dev_val: u64,
    scope_ok: bool, notfound_errno: u64,
    sdk_size_off: usize, sdk_mtime_off: usize,
    mask_ok: bool, rofs_ok: bool, dir_norm: bool,
}
fn build(mode: PdsMut) -> Result<PdsBuild, String> {
    let tree = pds_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let pdos = mutated(mode, REL_PDOS, &rd(REL_PDOS)?)?;
    let pdosh = mutated(mode, REL_PDOSH, &rd(REL_PDOSH)?)?;
    let stat = mutated(mode, REL_STAT, &rd(REL_STAT)?)?;
    let nf_name = return_name_after(&pdos, "case E_NOTFOUND:");
    Ok(PdsBuild {
        stat_len: dec_after(&pdosh, "#define PD_STAT_LEN "),
        swapped: pdos.contains("p->size = in->mtime;"),
        blocks_shift: dec_after(&pdos, "return size ? (size + 511) >> ") as u32,
        dev_val: dec_after(&pdos, "p->dev = "),
        scope_ok: pdos.contains("return cmd == PD_STAT ? native_err(e) : e;"),
        notfound_errno: define_val(&pdos, &nf_name),
        sdk_size_off: dec_after(&stat, "st->st_size = (off_t)st32(b + ") as usize,
        sdk_mtime_off: dec_after(&stat, "st->st_mtime = st->st_atime = st->st_ctime = (time_t)st32(b + ") as usize,
        dir_norm: stat.contains("if (S_ISDIR(st->st_mode))") && stat.contains("st->st_size = (off_t)st->st_blocks << 9;"),
        mask_ok: pdos.contains("arg[3] & (uint8_t)~7"),
        rofs_ok: pdos.contains("if ((want & 2) && !MXM_RW)"),
        pdos, pdosh, stat,
    })
}
fn text_pins(b: &PdsBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("pd_stat 0xDE", b.pdosh.contains("#define PD_STAT 0xDE")),
        ("pd_stat_len 22", b.pdosh.contains("#define PD_STAT_LEN 22")),
        ("wire static assert", b.pdos.contains("_Static_assert(sizeof(struct stat_wire) == PD_STAT_LEN")),
        ("scope native_result", b.pdos.contains("return cmd == PD_STAT ? native_err(e) : e;")),
        ("kind check", b.pdos.contains("kind != PD_STAT_PATH && kind != PD_STAT_REF && kind != PD_STAT_ACCESS")),
        ("access mask", b.pdos.contains("arg[3] & (uint8_t)~7 || arg[4]")),
        ("sdk ref stat", b.stat.contains("native_stat(PD_STAT_REF, (unsigned)fd, st)")),
        ("sdk size +10", b.stat.contains("st32(b + 10)")),
        ("sdk mtime +16", b.stat.contains("st32(b + 16)")),
        ("sdk dev +20", b.stat.contains("st16(b + 20)")),
        ("sdk dir size norm A2-2119", b.stat.contains("if (S_ISDIR(st->st_mode))") && b.stat.contains("st->st_size = (off_t)st->st_blocks << 9;")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match pds_tree() {
        Ok(t) => pds_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn pds_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("pdos.c sha", crate::sha256::sha256_hex(&rd(REL_PDOS)) == PDS_PDOS_SHA),
        ("pdos.h sha", crate::sha256::sha256_hex(&rd(REL_PDOSH)) == PDS_PDOSH_SHA),
        ("stat.c sha", crate::sha256::sha256_hex(&rd(REL_STAT)) == PDS_STAT_SHA),
    ];
    let b = PdsBuild {
        pdos: txt(REL_PDOS), pdosh: txt(REL_PDOSH), stat: txt(REL_STAT),
        stat_len: 0, swapped: false, blocks_shift: 0, dev_val: 0,
        scope_ok: false, notfound_errno: 0, sdk_size_off: 0, sdk_mtime_off: 0,
        mask_ok: false, rofs_ok: false, dir_norm: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
const MTIME: u32 = 1_700_000_000;
fn size_for(p0: u32) -> u32 {
    match p0 { 0 => 0, 1 => 1, 2 => 512, 3 => 513, 4 => 66_049, _ => 1_048_576 }
}
fn blocks_of(b: &PdsBuild, size: u32) -> u64 {
    if size == 0 { 1 } else { ((size as u64) + 511) >> b.blocks_shift }
}
fn put16(buf: &mut [u8; 22], off: usize, v: u64) { buf[off] = v as u8; buf[off + 1] = (v >> 8) as u8; }
fn put32(buf: &mut [u8; 22], off: usize, v: u32) { for i in 0..4 { buf[off + i] = (v >> (8 * i)) as u8; } }
fn get32(buf: &[u8; 22], off: usize) -> u64 { (0..4).map(|i| (buf[off + i] as u64) << (8 * i)).sum() }
/// Canonical wire image (pdos.h offsets), optionally with the parsed facts.
fn wire(b: &PdsBuild, size: u32, canonical: bool) -> [u8; 22] {
    let mut buf = [0u8; 22];
    put16(&mut buf, 0, 0x1234);
    put16(&mut buf, 2, 0x81A4);
    put16(&mut buf, 4, 1000);
    put16(&mut buf, 6, 1001);
    put16(&mut buf, 8, 3);
    if canonical || !b.swapped { put32(&mut buf, 10, size); put32(&mut buf, 16, MTIME); }
    else { put32(&mut buf, 10, MTIME); put32(&mut buf, 16, size); }
    put16(&mut buf, 14, blocks_of(b, size));
    put16(&mut buf, 20, if canonical { 0 } else { b.dev_val });
    buf
}
fn model_wire(b: &PdsBuild, p0: u32) -> String {
    let size = size_for(p0);
    let buf = wire(b, size, false);
    format!("0 {} {} {} {} {} {} {}", blocks_of(b, size), b.stat_len, b.dev_val, buf[10], buf[13], buf[16], buf[20])
}
fn model_sdk(b: &PdsBuild, inp: &PdsInput) -> String {
    let buf = wire(b, size_for(inp.p0), true);
    let mut size = get32(&buf, b.sdk_size_off.min(18));
    if inp.p1 == 1 && size != 0 && b.dir_norm {
        // A2-2119: non-empty subdirectory reports blocks << 9; a
        // volume/synthetic root (wire size 0) stays 0.
        let blocks = buf[14] as u64 | ((buf[15] as u64) << 8);
        size = blocks << 9;
    }
    let mtime = get32(&buf, b.sdk_mtime_off.min(18));
    let dev = buf[20] as u64;
    format!("1 {size} {mtime} {dev}")
}
const LEGACY: [(&str, u64); 6] = [
    ("E_NOTFOUND", 0x46), ("E_TOOMANY", 0x42), ("E_REFNUM", 0x43),
    ("E_ACCESS", 0x4E), ("E_PARAM", 0x53), ("E_NOTDIR", 0xEC),
];
fn model_errno(b: &PdsBuild, p0: u32) -> String {
    let (name, legacy) = LEGACY[(p0 as usize).min(5)];
    if !b.scope_ok { return format!("2 {legacy}"); }
    let v = match name {
        "E_NOTFOUND" => b.notfound_errno,
        "E_TOOMANY" => define_val(&b.pdos, "N_EMFILE"),
        "E_REFNUM" => define_val(&b.pdos, "N_EBADF"),
        "E_ACCESS" => define_val(&b.pdos, "N_EACCES"),
        "E_PARAM" => define_val(&b.pdos, "N_EINVAL"),
        _ => define_val(&b.pdos, "N_ENOTDIR"),
    };
    format!("2 {v}")
}
/// mx_perm: 0 = allowed. Root (uid 0) always; owner bits 6-8 shifted,
/// else group bits, else other bits. want: 4 R, 2 W, 1 X.
fn mx_perm(mode: u16, iuid: u16, igid: u16, uid: u16, gid: u16, want: u8) -> bool {
    if uid == 0 { return false; }
    let mut m = (mode & 0xFF) as u8;
    if iuid == uid { m = (((mode >> 8) as u8) << 2) | (m >> 6); }
    else if igid == gid { m >>= 3; }
    (m & want) != want
}
fn model_access(b: &PdsBuild, p0: u32) -> String {
    // (want, mode, iuid, igid, uid, gid, is_dir, rw_mount)
    let (want, mode, iuid, igid, uid, gid, is_dir, rw): (u8, u16, u16, u16, u16, u16, bool, bool) = match p0 {
        0 => (2, 0o100644, 1000, 1000, 1000, 1000, false, false), // W on RO mount
        1 => (1, 0o100644, 1000, 1000, 1001, 1000, false, true),  // X, no exec bit, non-owner
        2 => (4, 0o100400, 1000, 1000, 1000, 1000, false, true),  // owner read
        3 => (4, 0o100040, 1000, 1000, 1001, 1000, false, true),  // group read
        4 => (4, 0o100000, 1000, 1000, 0, 0, false, true),        // root bypass
        _ => (8, 0o100644, 1000, 1000, 1000, 1000, false, true),  // bad mask bit 3
    };
    let v: u64 = if p0 == 5 && b.mask_ok {
        define_val(&b.pdos, "N_EINVAL")
    } else if (want & 2) != 0 && !rw && b.rofs_ok {
        define_val(&b.pdos, "N_EROFS")
    } else if (want & 1) != 0 && !is_dir && (mode & 0o111) == 0 {
        define_val(&b.pdos, "N_EACCES")
    } else if mx_perm(mode, iuid, igid, uid, gid, want & 7) {
        define_val(&b.pdos, "N_EACCES")
    } else { 0 };
    format!("3 {want} {v}")
}
fn model_line(b: &PdsBuild, inp: &PdsInput) -> String {
    match inp.kind {
        0 => model_wire(b, inp.p0),
        1 => model_sdk(b, inp),
        2 => model_errno(b, inp.p0),
        _ => model_access(b, inp.p0),
    }
}
fn expected_line(inp: &PdsInput) -> String {
    match inp.kind {
        0 => {
            let (blk, b10, b13) = match inp.p0 {
                0 => (1u64, 0u8, 0u8), 1 => (1, 1, 0), 2 => (1, 0, 0),
                3 => (2, 1, 0), 4 => (130, 1, 0), _ => (2048, 0, 0),
            };
            format!("0 {blk} 22 0 {b10} {b13} 0 0")
        }
        1 => {
            let sz = size_for(inp.p0);
            let v = if inp.p1 == 1 && sz != 0 { (((sz as u64) + 511) >> 9) << 9 } else { sz as u64 };
            format!("1 {} {MTIME} 0", v)
        }
        2 => match inp.p0 { 0 => "2 2".into(), 1 => "2 24".into(), 2 => "2 9".into(), 3 => "2 13".into(), 4 => "2 22".into(), _ => "2 20".into() },
        _ => match inp.p0 { 0 => "3 2 30".into(), 1 => "3 1 13".into(), 2 => "3 4 0".into(), 3 => "3 4 0".into(), 4 => "3 4 0".into(), _ => "3 8 22".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PdsMut {
    Clean, WireSwap, BlocksShift, DevNonzero, StatLenChanged, SdkSizeOffset,
    ErrnoScopeDropped, ErrnoNotfoundWrong, AccessMaskDropped, AccessRofsDropped,
    SdkDirNormDropped,
}
pub const PDS_MUTATIONS: [PdsMut; 10] = [
    PdsMut::WireSwap, PdsMut::BlocksShift, PdsMut::DevNonzero,
    PdsMut::StatLenChanged, PdsMut::SdkSizeOffset, PdsMut::ErrnoScopeDropped,
    PdsMut::ErrnoNotfoundWrong, PdsMut::AccessMaskDropped, PdsMut::AccessRofsDropped,
    PdsMut::SdkDirNormDropped,
];
impl PdsMut {
    pub fn tag(self) -> &'static str {
        match self {
            PdsMut::Clean => "clean", PdsMut::WireSwap => "WireSwap",
            PdsMut::BlocksShift => "BlocksShift", PdsMut::DevNonzero => "DevNonzero",
            PdsMut::StatLenChanged => "StatLenChanged", PdsMut::SdkSizeOffset => "SdkSizeOffset",
            PdsMut::ErrnoScopeDropped => "ErrnoScopeDropped", PdsMut::ErrnoNotfoundWrong => "ErrnoNotfoundWrong",
            PdsMut::AccessMaskDropped => "AccessMaskDropped", PdsMut::AccessRofsDropped => "AccessRofsDropped",
            PdsMut::SdkDirNormDropped => "SdkDirNormDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            PdsMut::Clean => "clean",
            PdsMut::WireSwap | PdsMut::DevNonzero => "wire_layout",
            PdsMut::BlocksShift => "blocks_of",
            PdsMut::StatLenChanged => "wire_len",
            PdsMut::SdkSizeOffset => "sdk_parse",
            PdsMut::SdkDirNormDropped => "sdk_parse",
            PdsMut::ErrnoScopeDropped | PdsMut::ErrnoNotfoundWrong => "errno_scope",
            PdsMut::AccessMaskDropped | PdsMut::AccessRofsDropped => "access",
        }
    }
    fn index(self) -> usize {
        if self == PdsMut::Clean { return 0; }
        PDS_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: PdsMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PdsMut::Clean, _) => Ok(src.to_string()),
        (PdsMut::WireSwap, REL_PDOS) => one(src,
            "    p->size = in->size;\n    p->blocks = (uint16_t)blocks_of(in->size);\n    p->mtime = in->mtime;",
            "    p->size = in->mtime;\n    p->blocks = (uint16_t)blocks_of(in->size);\n    p->mtime = in->size;"),
        (PdsMut::BlocksShift, REL_PDOS) => one(src,
            "return size ? (size + 511) >> 9 : 1;",
            "return size ? (size + 511) >> 8 : 1;"),
        (PdsMut::DevNonzero, REL_PDOS) => one(src,
            "    p->dev = 0;                                 /* Minix is 0 */",
            "    p->dev = 1;                                 /* Minix is 0 */"),
        (PdsMut::StatLenChanged, REL_PDOSH) => one(src,
            "#define PD_STAT_LEN 22", "#define PD_STAT_LEN 20"),
        (PdsMut::SdkSizeOffset, REL_STAT) => one(src,
            "    st->st_size = (off_t)st32(b + 10);",
            "    st->st_size = (off_t)st32(b + 8);"),
        (PdsMut::ErrnoScopeDropped, REL_PDOS) => one(src,
            "    return cmd == PD_STAT ? native_err(e) : e;",
            "    return e;"),
        (PdsMut::ErrnoNotfoundWrong, REL_PDOS) => one(src,
            "    case E_NOTFOUND:  return N_ENOENT;",
            "    case E_NOTFOUND:  return N_EIO;"),
        (PdsMut::AccessMaskDropped, REL_PDOS) => one(src,
            "    if (kind == PD_STAT_ACCESS && (arg[3] & (uint8_t)~7 || arg[4]))\n        return E_PARAM;",
            "    if (0)\n        return E_PARAM;"),
        (PdsMut::SdkDirNormDropped, REL_STAT) => one(src,
            "st->st_size = (off_t)st->st_blocks << 9;",
            "st->st_size = st->st_size;"),
        (PdsMut::AccessRofsDropped, REL_PDOS) => one(src,
            "        if ((want & 2) && !MXM_RW)\n            return E_ROFS;",
            "        if (0)\n            return E_ROFS;"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PdsRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for(mode: PdsMut) -> Result<&'static PdsBuild, String> {
    static B: [OnceLock<Result<PdsBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_pds(case: &PdsCase, mode: PdsMut) -> Result<PdsRun, String> {
    if !pins_ok() { return Err("pd_stat_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("pd_stat_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("pds:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("pds:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PdsRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_pds_clean(case: &PdsCase, _mutate: bool) -> Result<PdsRun, String> { run_pds(case, PdsMut::Clean) }
pub fn pds_witness_case() -> PdsCase { PdsCase { inputs: crate::case::pds_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PdsMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn pds_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn pds_audit_line(a: &PdsMutantAudit) -> String {
    format!("pds: mutation {} killed={} sig={}", a.mutant, a.killed, pds_sig_kind(&a.killed_by))
}
pub fn pds_mutation_audit() -> Vec<PdsMutantAudit> {
    static A: OnceLock<Vec<PdsMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = pds_witness_case();
        PDS_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_pds(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            PdsMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[PdsMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = pds_witness_case();
        assert!(case.in_support());
        let r = run_pds(&case, PdsMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = pds_mutation_audit();
        assert_eq!(audit.len(), PDS_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", pds_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("pds:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = PdsCase { inputs: vec![
            PdsInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            PdsInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::pds_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = pds_witness_case();
        for cand in crate::case::pds_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
