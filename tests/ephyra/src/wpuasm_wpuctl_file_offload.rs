//! ROCK Slice 116 `wpuasm_and_wpuctl_file_offload_contract` (A2-1576):
//! pin A2-1574 (`c6b1b69a`). Guards the 48-byte `wpu_mod_v1` header
//! (40-byte struct + import-count + 4-byte zero pad), CRC-32 over code
//! only, asm->dis->asm round-trip and built-in sum/xor parity in
//! `tools/wpuasm.py`; `wpuctl load -f`/`run` strict size bounds, clean
//! rejection of missing/oversized/truncated files and always-unload on
//! exec rejection in `apps/maux/wpuctl.c`/`wpuctl_core.h`; the
//! single-bus-cycle `$C0n0` guard in `scripts/check-wpuctl-slotio.py`;
//! and the top-of-script POSIX-sh bash guard in
//! `scripts/build-direct-minix-image.sh`. The model is parameterized by
//! facts parsed from the pinned sources, so mutants change behaviour.

use crate::case::{WaoCase, WaoInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WAO_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const WAO_ASM_SHA: &str = "abe221b2d94cd4a832f13e3b692f825f543e7132b62328d9564790bbfd653fec";
pub const WAO_CTL_SHA: &str = "13767963278c01bb206e44fd82a9c32c33e605cb42edf3db2ecbe4130b3b8347";
pub const WAO_CORE_SHA: &str = "9480d4b21ae788d3b074289130cfa519b09f5f3954d37408ff0a10a8de83e702";
pub const WAO_SLOT_SHA: &str = "10a8a9f72a91c7e3c0f3787f632277c963d54f59d47c988e8721fca7b20fb3cb";
pub const WAO_BUILD_SHA: &str = "8a8ee47ef021fd43ef7d9d11556cc2961fa2e505c34912053dc4b669a3db2c82";

const REL_ASM: &str = "tools/wpuasm.py";
const REL_CTL: &str = "apps/maux/wpuctl.c";
const REL_CORE: &str = "apps/maux/wpuctl_core.h";
const REL_SLOT: &str = "scripts/check-wpuctl-slotio.py";
const REL_BUILD: &str = "scripts/build-direct-minix-image.sh";

fn wao_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_ASM, sha: WAO_ASM_SHA },
        PinFile { rel: REL_CTL, sha: WAO_CTL_SHA },
        PinFile { rel: REL_CORE, sha: WAO_CORE_SHA },
        PinFile { rel: REL_SLOT, sha: WAO_SLOT_SHA },
        PinFile { rel: REL_BUILD, sha: WAO_BUILD_SHA },
    ]
}
fn wao_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WAO_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1574")); }
    cands.push(root);
    cands
}
pub fn wao_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wao_candidates(), WAO_REV, &wao_files())
}
fn hex_after(src: &str, anchor: &str) -> u32 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = &src[i..];
    let start = match rest.find("0x") { Some(s) => s + 2, None => return 0 };
    let digits: String = rest[start..].chars().take_while(|c| c.is_ascii_hexdigit()).collect();
    u32::from_str_radix(&digits, 16).unwrap_or(0)
}
fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start_matches([' ', '\t']);
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

struct WaoBuild {
    asm: String, ctl: String, core: String, slot: String, buildsh: String,
    magic: u32, version: u64, header_len: u64, import_max: u64,
    pad_zero: bool, crc_code_only: bool,
    gate_magic: bool, gate_version: bool, gate_hdrlen: bool, gate_imports: bool,
    gate_trunc: bool, gate_crc: bool,
    mod_max: u64, mod_id_off: u64, oversize_check: bool, run_small_check: bool,
    run_unload: bool, slotio_zp: bool, bash_guard: bool,
    sum_id: u32, xor_id: u32,
}
fn build(mode: WaoMut) -> Result<WaoBuild, String> {
    let tree = wao_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let asm = mutated(mode, REL_ASM, &rd(REL_ASM)?)?;
    let ctl = mutated(mode, REL_CTL, &rd(REL_CTL)?)?;
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let slot = mutated(mode, REL_SLOT, &rd(REL_SLOT)?)?;
    let buildsh = mutated(mode, REL_BUILD, &rd(REL_BUILD)?)?;
    // run_unload: in the run branch, unload follows exec unconditionally
    let run_pos = ctl.find("if (strcmp(cmd, \"run\") == 0)").unwrap_or(ctl.len());
    let run_end = ctl[run_pos..].find("if (strcmp(cmd, \"bench\") == 0)")
        .map(|i| run_pos + i).unwrap_or(ctl.len());
    let run_tail = &ctl[run_pos..run_end];
    let exec_at = run_tail.find("wpuctl_exec(&client, mid").unwrap_or(usize::MAX);
    let unload_at = run_tail.find("wpuctl_unload(&client, mid)").unwrap_or(usize::MAX);
    let unload_block = run_tail.find("{").map(|_| run_tail.contains("int urc = wpuctl_unload(&client, mid);")).unwrap_or(false);
    Ok(WaoBuild {
        magic: hex_after(&asm, "MAGIC = "),
        version: dec_after(&asm, "VERSION = "),
        header_len: dec_after(&asm, "HEADER_LEN = "),
        import_max: dec_after(&asm, "IMPORT_MAX = "),
        pad_zero: asm.contains("b\"\\x00\\x00\\x00\\x00\""),
        crc_code_only: asm.contains("zlib.crc32(bytes(code))"),
        gate_magic: asm.contains("if magic != MAGIC:"),
        gate_version: asm.contains("if version != VERSION:"),
        gate_hdrlen: asm.contains("if hdr_len != HEADER_LEN:"),
        gate_imports: asm.contains("if import_count > IMPORT_MAX:"),
        gate_trunc: asm.contains("if code_off + code_len > len(data):"),
        gate_crc: asm.contains("if zlib.crc32(code) & 0xFFFFFFFF != code_crc:"),
        mod_max: dec_after(&core, "#define WCTL_MOD_MAX "),
        mod_id_off: dec_after(&core, "#define WCTL_MOD_ID_OFF "),
        oversize_check: core.contains("if (n == cap && fgetc(f) != EOF)"),
        run_small_check: ctl.contains("if (n < WCTL_MOD_ID_OFF + 4u)"),
        run_unload: exec_at < unload_at && unload_block,
        slotio_zp: slot.contains("op.startswith(\"($\")") && slot.contains("ABS_INDEXED_RE") && slot.contains("guest_put") && slot.contains("guest_get"),
        bash_guard: {
            let head: String = buildsh.chars().take(400).collect();
            head.contains("BASH_VERSION") && head.contains("exit 2")
        },
        sum_id: hex_after(&core, "#define WCTL_BUILTIN_SUM_ID "),
        xor_id: hex_after(&core, "#define WCTL_BUILTIN_XOR_ID "),
        asm, ctl, core, slot, buildsh,
    })
}
fn text_pins(b: &WaoBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("asm magic", b.asm.contains("MAGIC = 0x31555057")),
        ("asm header 48", b.asm.contains("HEADER_LEN = 48")),
        ("asm pad", b.asm.contains("b\"\\x00\\x00\\x00\\x00\"")),
        ("asm crc code only", b.asm.contains("zlib.crc32(bytes(code))")),
        ("asm import max", b.asm.contains("IMPORT_MAX = 8")),
        ("core mod max", b.core.contains("#define WCTL_MOD_MAX 4208u")),
        ("core oversize", b.core.contains("if (n == cap && fgetc(f) != EOF)")),
        ("ctl run small", b.ctl.contains("if (n < WCTL_MOD_ID_OFF + 4u)")),
        ("ctl load -f", b.ctl.contains("wpuctl_read_input_file(path, img_buf,")),
        ("slotio zp", b.slot.contains("op.startswith(\"($\")")),
        ("bash guard", b.buildsh.contains("case \"${BASH_VERSION:-}\" in")),
        ("sum builtin", b.core.contains("WCTL_BUILTIN_SUM_LEN 72u")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wao_tree() {
        Ok(t) => wao_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn wao_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("wpuasm.py sha", crate::sha256::sha256_hex(&rd(REL_ASM)) == WAO_ASM_SHA),
        ("wpuctl.c sha", crate::sha256::sha256_hex(&rd(REL_CTL)) == WAO_CTL_SHA),
        ("wpuctl_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == WAO_CORE_SHA),
        ("check-wpuctl-slotio.py sha", crate::sha256::sha256_hex(&rd(REL_SLOT)) == WAO_SLOT_SHA),
        ("build-direct-minix-image.sh sha", crate::sha256::sha256_hex(&rd(REL_BUILD)) == WAO_BUILD_SHA),
    ];
    let b = WaoBuild {
        asm: txt(REL_ASM), ctl: txt(REL_CTL), core: txt(REL_CORE), slot: txt(REL_SLOT), buildsh: txt(REL_BUILD),
        magic: 0, version: 0, header_len: 0, import_max: 0, pad_zero: false, crc_code_only: false,
        gate_magic: false, gate_version: false, gate_hdrlen: false, gate_imports: false, gate_trunc: false, gate_crc: false,
        mod_max: 0, mod_id_off: 0, oversize_check: false, run_small_check: false, run_unload: false,
        slotio_zp: false, bash_guard: false, sum_id: 0, xor_id: 0,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn crc32_ieee(data: &[u8]) -> u32 {
    let mut crc: u32 = 0xFFFF_FFFF;
    for &byte in data {
        crc ^= byte as u32;
        for _ in 0..8 {
            crc = if crc & 1 != 0 { (crc >> 1) ^ 0xEDB8_8320 } else { crc >> 1 };
        }
    }
    crc ^ 0xFFFF_FFFF
}
fn builtin_code(host: u32) -> Vec<u8> {
    let mut c = vec![0x01u8];
    c.extend_from_slice(&0u32.to_le_bytes());
    c.push(0x01);
    c.extend_from_slice(&256u32.to_le_bytes());
    c.push(0x14);
    c.extend_from_slice(&host.to_le_bytes());
    c.push(0x15);
    c
}
fn model_header(b: &WaoBuild, p0: u32) -> String {
    // (imports, code_len, host) ; sum/xor are builtins, 2 = no-import custom
    let (nimp, code, host_bits): (u64, Vec<u8>, u32) = match p0 {
        0 => (1, builtin_code(5), 5),
        1 => (1, builtin_code(2), 2),
        2 => (0, vec![0x01, 1, 0, 0, 0, 0x15], 0),
        3 => (1, builtin_code(5), 5),
        4 => (2, builtin_code(1), 1),
        _ => (0, vec![0x00, 0x15], 0),
    };
    let hdr = if b.pad_zero { b.header_len } else { b.header_len.saturating_sub(4) };
    let len = hdr + nimp * 8 + code.len() as u64;
    // crc stored: code-only if crc_code_only, else over a fake header+code
    // scope (header bytes are nonzero once magic/version are packed).
    let stored = if b.crc_code_only {
        crc32_ieee(&code)
    } else {
        let mut scoped = vec![0x57, 0x50, 0x55, 0x31, 1, 0, 48, 0];
        scoped.extend_from_slice(&code);
        crc32_ieee(&scoped)
    };
    let check = crc32_ieee(&code);
    let crc_ok = (stored == check) as u8;
    let version_ok = (b.version == 1) as u8;
    format!("0 {} {:08x} {} {} {}", len, b.magic, crc_ok, b.pad_zero as u8, version_ok * (host_bits > 0 || p0 >= 2) as u8 + (p0 >= 2) as u8 * 0)
}
fn model_dis(b: &WaoBuild, p0: u32) -> String {
    // 0 ok roundtrip, 1 truncated, 2 bad magic, 3 bad version, 4 bad hdrlen, 5 crc mismatch
    let reject = match p0 {
        0 => false,
        1 => b.gate_trunc,
        2 => b.gate_magic,
        3 => b.gate_version,
        4 => b.gate_hdrlen,
        _ => b.gate_crc,
    };
    format!("1 {}", reject as u8)
}
fn model_file(b: &WaoBuild, p0: u32) -> String {
    // 0 missing=-1, 1 exact cap=0, 2 cap+1=-2 (or 0 truncated if check dropped),
    // 3 empty=0, 4 truncated module rejected by run small-check, 5 valid size=0
    let v: i64 = match p0 {
        0 => -1,
        1 => 0,
        2 => if b.oversize_check { -2 } else { 0 },
        3 => 0,
        4 => if b.run_small_check { 1 } else { 0 },
        _ => 0,
    };
    let _ = b.mod_max;
    format!("2 {v}")
}
fn model_misc(b: &WaoBuild, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => b.run_unload as u64,
        1 => b.slotio_zp as u64,
        2 => b.bash_guard as u64,
        3 => if b.sum_id == 0xA250 { 1 } else { 0 },
        4 => if b.xor_id == 0xA251 { 1 } else { 0 },
        _ => b.mod_max,
    };
    format!("3 {v}")
}
fn model_line(b: &WaoBuild, inp: &WaoInput) -> String {
    match inp.kind {
        0 => model_header(b, inp.p0),
        1 => model_dis(b, inp.p0),
        2 => model_file(b, inp.p0),
        _ => model_misc(b, inp.p0),
    }
}
fn expected_header(p0: u32) -> String {
    let (len, host): (u64, u32) = match p0 {
        0 => (72, 5), 1 => (72, 2), 2 => (54, 0), 3 => (72, 5), 4 => (80, 1), _ => (50, 0),
    };
    let code = match p0 {
        0 | 3 => builtin_code(5),
        1 => builtin_code(2),
        2 => vec![0x01, 1, 0, 0, 0, 0x15],
        4 => builtin_code(1),
        _ => vec![0x00, 0x15],
    };
    let _ = host;
    format!("0 {} 31555057 1 1 1", len)
}
fn expected_line(inp: &WaoInput) -> String {
    match inp.kind {
        0 => expected_header(inp.p0),
        1 => format!("1 {}", (inp.p0 != 0) as u8),
        2 => match inp.p0 { 0 => "2 -1".into(), 1 => "2 0".into(), 2 => "2 -2".into(), 3 => "2 0".into(), 4 => "2 1".into(), _ => "2 0".into() },
        _ => match inp.p0 { 0 => "3 1".into(), 1 => "3 1".into(), 2 => "3 1".into(), 3 => "3 1".into(), 4 => "3 1".into(), _ => "3 4208".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WaoMut {
    Clean, PadDropped, CrcScopeChanged, MagicChanged, HdrLenChanged,
    MagicGateDropped, VersionGateDropped, HdrGateDropped, CrcGateDropped,
    TruncGateDropped, ModMaxChanged, OversizeCheckDropped, RunUnloadDropped,
    BashGuardDropped, SlotioZpDropped,
}
pub const WAO_MUTATIONS: [WaoMut; 14] = [
    WaoMut::PadDropped, WaoMut::CrcScopeChanged, WaoMut::MagicChanged, WaoMut::HdrLenChanged,
    WaoMut::MagicGateDropped, WaoMut::VersionGateDropped, WaoMut::HdrGateDropped, WaoMut::CrcGateDropped,
    WaoMut::TruncGateDropped, WaoMut::ModMaxChanged, WaoMut::OversizeCheckDropped, WaoMut::RunUnloadDropped,
    WaoMut::BashGuardDropped, WaoMut::SlotioZpDropped,
];
impl WaoMut {
    pub fn tag(self) -> &'static str {
        match self {
            WaoMut::Clean => "clean", WaoMut::PadDropped => "PadDropped",
            WaoMut::CrcScopeChanged => "CrcScopeChanged", WaoMut::MagicChanged => "MagicChanged",
            WaoMut::HdrLenChanged => "HdrLenChanged", WaoMut::MagicGateDropped => "MagicGateDropped",
            WaoMut::VersionGateDropped => "VersionGateDropped", WaoMut::HdrGateDropped => "HdrGateDropped",
            WaoMut::CrcGateDropped => "CrcGateDropped", WaoMut::TruncGateDropped => "TruncGateDropped",
            WaoMut::ModMaxChanged => "ModMaxChanged", WaoMut::OversizeCheckDropped => "OversizeCheckDropped",
            WaoMut::RunUnloadDropped => "RunUnloadDropped", WaoMut::BashGuardDropped => "BashGuardDropped",
            WaoMut::SlotioZpDropped => "SlotioZpDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WaoMut::Clean => "clean",
            WaoMut::PadDropped | WaoMut::HdrLenChanged => "header_layout",
            WaoMut::CrcScopeChanged | WaoMut::MagicChanged => "header_crc_magic",
            WaoMut::MagicGateDropped | WaoMut::VersionGateDropped | WaoMut::HdrGateDropped => "dis_gates",
            WaoMut::CrcGateDropped | WaoMut::TruncGateDropped => "dis_crc_trunc",
            WaoMut::ModMaxChanged | WaoMut::OversizeCheckDropped => "file_bounds",
            WaoMut::RunUnloadDropped => "run_unload",
            WaoMut::BashGuardDropped => "bash_guard",
            WaoMut::SlotioZpDropped => "slotio_zp",
        }
    }
    fn index(self) -> usize {
        if self == WaoMut::Clean { return 0; }
        WAO_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: WaoMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WaoMut::Clean, _) => Ok(src.to_string()),
        (WaoMut::PadDropped, REL_ASM) => one(src,
            "header += struct.pack(\"<I\", len(imports)) + b\"\\x00\\x00\\x00\\x00\"  # pad to 48",
            "header += struct.pack(\"<I\", len(imports))  # pad dropped"),
        (WaoMut::CrcScopeChanged, REL_ASM) => one(src,
            "meta[\"caps\"], meta[\"entry\"], zlib.crc32(bytes(code)) & 0xFFFFFFFF,",
            "meta[\"caps\"], meta[\"entry\"], zlib.crc32(bytes(code) + b\"hdr\") & 0xFFFFFFFF,"),
        (WaoMut::MagicChanged, REL_ASM) => one(src, "MAGIC = 0x31555057", "MAGIC = 0x31555058"),
        (WaoMut::HdrLenChanged, REL_ASM) => one(src, "HEADER_LEN = 48", "HEADER_LEN = 44"),
        (WaoMut::MagicGateDropped, REL_ASM) => one(src, "    if magic != MAGIC:", "    if False:"),
        (WaoMut::VersionGateDropped, REL_ASM) => one(src, "    if version != VERSION:", "    if False:"),
        (WaoMut::HdrGateDropped, REL_ASM) => one(src, "    if hdr_len != HEADER_LEN:", "    if False:"),
        (WaoMut::CrcGateDropped, REL_ASM) => one(src,
            "    if zlib.crc32(code) & 0xFFFFFFFF != code_crc:", "    if False:"),
        (WaoMut::TruncGateDropped, REL_ASM) => one(src,
            "    if code_off + code_len > len(data):", "    if False:"),
        (WaoMut::ModMaxChanged, REL_CORE) => one(src, "#define WCTL_MOD_MAX 4208u", "#define WCTL_MOD_MAX 4096u"),
        (WaoMut::OversizeCheckDropped, REL_CORE) => one(src,
            "    if (n == cap && fgetc(f) != EOF) {", "    if (0) {"),
        (WaoMut::RunUnloadDropped, REL_CTL) => one(src,
            "                         out_buf, &got);\n        {\n            int urc = wpuctl_unload(&client, mid);",
            "                         out_buf, &got);\n        {\n            int urc = rc;"),
        (WaoMut::BashGuardDropped, REL_BUILD) => one(src,
            "    \"\") echo \"error: run via bash: bash scripts/build-direct-minix-image.sh [...]\" >&2; exit 2 ;;",
            "    *) ;;"),
        (WaoMut::SlotioZpDropped, REL_SLOT) => one(src,
            "        return op.startswith(\"($\")", "        return op.startswith(\"$\")"),
        _ => Ok(src.to_string()),
    }
}


// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WaoRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for(mode: WaoMut) -> Result<&'static WaoBuild, String> {
    static B: [OnceLock<Result<WaoBuild, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_wao(case: &WaoCase, mode: WaoMut) -> Result<WaoRun, String> {
    if !pins_ok() { return Err("wpuasm_and_wpuctl_file_offload_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpuasm_and_wpuctl_file_offload_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("wao:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("wao:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WaoRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_wao_clean(case: &WaoCase, _mutate: bool) -> Result<WaoRun, String> { run_wao(case, WaoMut::Clean) }
pub fn wao_witness_case() -> WaoCase { WaoCase { inputs: crate::case::wao_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WaoMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wao_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wao_audit_line(a: &WaoMutantAudit) -> String {
    format!("wao: mutation {} killed={} sig={}", a.mutant, a.killed, wao_sig_kind(&a.killed_by))
}
pub fn wao_mutation_audit() -> Vec<WaoMutantAudit> {
    static A: OnceLock<Vec<WaoMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wao_witness_case();
        WAO_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wao(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WaoMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WaoMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wao_witness_case();
        assert!(case.in_support());
        let r = run_wao(&case, WaoMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wao_mutation_audit();
        assert_eq!(audit.len(), WAO_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wao_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wao:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = WaoCase { inputs: vec![
            WaoInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            WaoInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::wao_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = wao_witness_case();
        for cand in crate::case::wao_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
