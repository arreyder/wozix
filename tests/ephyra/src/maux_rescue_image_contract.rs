//! ROCK Slice 115 `maux_rescue_image_contract` (A2-1570): pin A2-1563
//! (`77365fba`). The Drive-7 rescue image is a deterministic, slim
//! ProDOS-hosted maux volume (`maux-rescue.hdv`). Contract:
//!
//!   - builder (`scripts/build-rescue-image.sh`): exactly 2 MiB
//!     (4096 x 512 B blocks), `SOURCE_DATE_EPOCH=1767225600` posture with
//!     ProDOS 2000-01-01 date normalization, `RESCUE` volume, the
//!     curated 19-tool recovery roster, absent-in-tree tools never
//!     staged, excluded daemons/toolchain never staged, atomic output
//!     (`tmp` + `os.replace`), carrier boot-block assert, and no
//!     reference to `/dev/ttyUSB0` or canonical `wozix`
//!   - HOST suite (`scripts/test-rescue-image-host.sh`): exact 2 MiB
//!     size check + <16 MiB bound, deterministic SHA-256 over two fresh
//!     builds, `--image` match, test tool/excluded lists identical to
//!     the builder's, mktemp+trap cleanup
//!   - manifest (`docs/architecture/maux-rescue-image.md`): Drive 7,
//!     2 MiB, the corrections/absent list, and the 0-kernel-bytes claim
//!
//! The model parses the pinned shell/Python/doc text into facts so every
//! faithful mutant changes behaviour, not only a text pin.

use crate::case::{MriCase, MriInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const MRI_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const MRI_BUILD_SHA: &str = "dbce5352c6fe9be0a8ae15f5106ce305429ac54c2c77a04f113ae9dea3270f63";
pub const MRI_TEST_SHA: &str = "c1aea92e3e6ae3b8a44a63127b3a825bd8eba6fda15255bf6ef3bcd6ad2ef2d8";
pub const MRI_DOC_SHA: &str = "cae05109aa101230531c15e530235eb2fa531f737fa28f0a8f83674d301f8aa8";

const REL_BUILD: &str = "scripts/build-rescue-image.sh";
const REL_TEST: &str = "scripts/test-rescue-image-host.sh";
const REL_DOC: &str = "docs/architecture/maux-rescue-image.md";

fn mri_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_BUILD, sha: MRI_BUILD_SHA },
        PinFile { rel: REL_TEST, sha: MRI_TEST_SHA },
        PinFile { rel: REL_DOC, sha: MRI_DOC_SHA },
    ]
}

fn mri_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MRI_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1563")); }
    cands.push(root);
    cands
}

pub fn mri_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&mri_candidates(), MRI_REV, &mri_files())
}

fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start_matches([' ', '\t']);
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

fn quoted_after(src: &str, anchor: &str) -> String {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return String::new() };
    let rest = &src[i..];
    let start = match rest.find('"') { Some(s) => s + 1, None => return String::new() };
    let end = match rest[start..].find('"') { Some(e) => start + e, None => return String::new() };
    rest[start..end].to_string()
}

/// Parse a Python-style `NAME = ["a", "b", ...]` list following `anchor`.
fn parse_list(src: &str, anchor: &str) -> Vec<String> {
    let i = match src.find(anchor) { Some(i) => i, None => return Vec::new() };
    let rest = &src[i..];
    let (j, k) = match (rest.find('['), rest.find(']')) {
        (Some(j), Some(k)) if j < k => (j, k),
        _ => return Vec::new(),
    };
    let inner = &rest[j + 1..k];
    let mut out = Vec::new();
    let mut cur = String::new();
    let mut in_str = false;
    for c in inner.chars() {
        match c {
            '"' => {
                if in_str { out.push(cur.clone()); cur.clear(); }
                in_str = !in_str;
            }
            _ if in_str => cur.push(c),
            _ => {}
        }
    }
    out
}

// ---- model ---------------------------------------------------------------

struct MriBuild {
    build: String, test: String, doc: String,
    blocks: u64, epoch: u64, volume: String,
    rescue_tools: Vec<String>, absent: Vec<String>, excluded: Vec<String>,
    normalize: bool, atomic: bool, boot_assert: bool,
    no_tty: bool, no_integ: bool,
    size_exact: bool, size_bound: bool, sha_replay: bool, image_match: bool,
    trap_cleanup: bool, test_tools: Vec<String>, test_excluded: Vec<String>,
    doc_path: bool, doc_size: bool, doc_drive7: bool, doc_volume: bool,
    doc_epoch: bool, doc_dates: bool, doc_zero_kernel: bool,
    doc_spflash: bool, doc_msh: bool,
}

fn build(mode: MriMut) -> Result<MriBuild, String> {
    let tree = mri_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let build_txt = mutated(mode, REL_BUILD, &rd(REL_BUILD)?)?;
    let test_txt = mutated(mode, REL_TEST, &rd(REL_TEST)?)?;
    let doc = mutated(mode, REL_DOC, &rd(REL_DOC)?)?;
    let lowered = doc.to_lowercase();
    Ok(MriBuild {
        blocks: dec_after(&build_txt, "BLOCKS="),
        epoch: dec_after(&build_txt, "SOURCE_DATE_EPOCH:-"),
        volume: quoted_after(&build_txt, "VOL = "),
        rescue_tools: parse_list(&build_txt, "RESCUE_TOOLS = "),
        absent: parse_list(&build_txt, "ABSENT = "),
        excluded: parse_list(&build_txt, "EXCLUDED = "),
        normalize: build_txt.contains("prodos_dates.normalize_image_dates(tmp)"),
        atomic: build_txt.contains("tmp = OUT + \".tmp\"") && build_txt.contains("os.replace(tmp, OUT)"),
        boot_assert: build_txt.contains("assert len(boot) == BOOT_BYTES and boot != bytes(BOOT_BYTES)"),
        no_tty: !build_txt.contains("/dev/ttyUSB0"),
        no_integ: !build_txt.contains("wozix"),
        size_exact: test_txt.contains("[[ $SZ -eq 2097152 ]]"),
        size_bound: test_txt.contains("(( SZ < 16777216 ))"),
        sha_replay: test_txt.contains("$H1 == \"$H2\""),
        image_match: test_txt.contains("$HI == \"$H1\""),
        trap_cleanup: test_txt.contains("trap 'rm -rf \"$TMPD\"' EXIT"),
        test_tools: parse_list(&test_txt, "TOOLS = "),
        test_excluded: parse_list(&test_txt, "EXCLUDED = "),
        doc_path: doc.contains("| File | `build/disks/maux-rescue.hdv` (override with `--out`) |"),
        doc_size: doc.contains("2 MiB exactly"),
        doc_drive7: lowered.contains("drive 7"),
        doc_volume: doc.contains("`RESCUE`"),
        doc_epoch: doc.contains("SOURCE_DATE_EPOCH=1767225600"),
        doc_dates: doc.contains("2000-01-01"),
        doc_zero_kernel: doc.contains("0 kernel bytes changed"),
        doc_spflash: doc.contains("spflash"),
        doc_msh: doc.contains("msh"),
        build: build_txt, test: test_txt, doc,
    })
}

fn text_pins(b: &MriBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("build blocks 4096", b.build.contains("BLOCKS=4096   # 4096 * 512 = 2 MiB")),
        ("build epoch default", b.build.contains("SOURCE_DATE_EPOCH:-1767225600")),
        ("build volume", b.build.contains("VOL = \"RESCUE\"")),
        ("build tool sh", b.build.contains("\"sh\", \"echo\"")),
        ("build tool mount", b.build.contains("\"mount\", \"umount\", \"dd\"")),
        ("build absent line", b.build.contains("ABSENT = [\"fsck\", \"stat\", \"sync\", \"free\", \"spflash\"]")),
        ("build excluded line", b.build.contains("\"bpatch\"]")),
        ("build normalize", b.build.contains("prodos_dates.normalize_image_dates(tmp)")),
        ("build atomic", b.build.contains("tmp = OUT + \".tmp\"") && b.build.contains("os.replace(tmp, OUT)")),
        ("build boot assert", b.build.contains("assert len(boot) == BOOT_BYTES and boot != bytes(BOOT_BYTES)")),
        ("build no tty", !b.build.contains("/dev/ttyUSB0")),
        ("build no integ", !b.build.contains("wozix")),
        ("test size exact", b.test.contains("[[ $SZ -eq 2097152 ]]")),
        ("test size bound", b.test.contains("(( SZ < 16777216 ))")),
        ("test sha replay", b.test.contains("$H1 == \"$H2\"")),
        ("test image match", b.test.contains("$HI == \"$H1\"")),
        ("test cleanup", b.test.contains("trap 'rm -rf \"$TMPD\"' EXIT")),
        ("doc path", b.doc.contains("build/disks/maux-rescue.hdv")),
        ("doc drive 7", b.doc.to_lowercase().contains("drive 7")),
        ("doc epoch", b.doc.contains("SOURCE_DATE_EPOCH=1767225600")),
        ("doc zero kernel", b.doc.contains("0 kernel bytes changed")),
        ("doc tools", b.doc.contains("`spflash`") && b.doc.contains("msh")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match mri_tree() {
        Ok(t) => mri_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

pub fn mri_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("build-rescue-image.sh sha", crate::sha256::sha256_hex(&rd(REL_BUILD)) == MRI_BUILD_SHA),
        ("test-rescue-image-host.sh sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == MRI_TEST_SHA),
        ("maux-rescue-image.md sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == MRI_DOC_SHA),
    ];
    let b = MriBuild {
        build: txt(REL_BUILD), test: txt(REL_TEST), doc: txt(REL_DOC),
        blocks: 0, epoch: 0, volume: String::new(),
        rescue_tools: Vec::new(), absent: Vec::new(), excluded: Vec::new(),
        normalize: false, atomic: false, boot_assert: false,
        no_tty: false, no_integ: false,
        size_exact: false, size_bound: false, sha_replay: false, image_match: false,
        trap_cleanup: false, test_tools: Vec::new(), test_excluded: Vec::new(),
        doc_path: false, doc_size: false, doc_drive7: false, doc_volume: false,
        doc_epoch: false, doc_dates: false, doc_zero_kernel: false,
        doc_spflash: false, doc_msh: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- models --------------------------------------------------------------

fn absent_disjoint(b: &MriBuild) -> bool {
    !b.absent.iter().any(|a| b.rescue_tools.iter().any(|r| r == a))
}

fn model_build(b: &MriBuild, p0: u32) -> String {
    let v: String = match p0 {
        0 => (b.blocks * 512).to_string(),
        1 => ((b.epoch == 1_767_225_600 && b.normalize) as u8).to_string(),
        2 => ((b.volume == "RESCUE") as u8).to_string(),
        3 => b.rescue_tools.len().to_string(),
        4 => (absent_disjoint(b) as u8).to_string(),
        5 => ((b.excluded.iter().any(|x| x == "httpd")
               && b.excluded.iter().any(|x| x == "inetd")
               && b.excluded.iter().any(|x| x == "cron")
               && b.excluded.len() == 11) as u8).to_string(),
        6 => ((b.no_tty && b.no_integ) as u8).to_string(),
        _ => ((b.atomic && b.boot_assert) as u8).to_string(),
    };
    format!("0 {v}")
}

fn model_test(b: &MriBuild, p0: u32) -> String {
    let v = match p0 {
        0 => (b.size_exact && b.size_bound) as u8,
        1 => b.sha_replay as u8,
        2 => (b.test_tools == b.rescue_tools) as u8,
        3 => (b.test_excluded == b.excluded) as u8,
        4 => b.image_match as u8,
        _ => b.trap_cleanup as u8,
    };
    format!("1 {v}")
}

fn model_doc(b: &MriBuild, p0: u32) -> String {
    let v = match p0 {
        0 => (b.doc_path && b.doc_size) as u8,
        1 => (b.doc_drive7 && b.doc_volume) as u8,
        2 => (b.doc_epoch && b.doc_dates) as u8,
        3 => b.doc_zero_kernel as u8,
        _ => (b.doc_spflash && b.doc_msh) as u8,
    };
    format!("2 {v}")
}

fn model_line(b: &MriBuild, inp: &MriInput) -> String {
    match inp.kind {
        0 => model_build(b, inp.p0),
        1 => model_test(b, inp.p0),
        _ => model_doc(b, inp.p0),
    }
}

fn expected_line(inp: &MriInput) -> String {
    match inp.kind {
        0 => match inp.p0 {
            0 => "0 2097152".to_string(),
            3 => "0 19".to_string(),
            _ => "0 1".to_string(),
        },
        1 => "1 1".to_string(),
        _ => "2 1".to_string(),
    }
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MriMut {
    Clean,
    SizeCeilingRaised,
    EpochChanged,
    NormDatesDropped,
    VolumeRenamed,
    ExcludedShrunk,
    AbsentStaged,
    TtyProbeAdded,
    AtomicWriteDropped,
    BootAssertDropped,
    SizeCheckLoosened,
    ShaReplayDropped,
    ImageMatchDropped,
    TrapCleanupDropped,
    DocPathDrifted,
    DocZeroKernelDropped,
    DocAbsentDrifted,
}

pub const MRI_MUTATIONS: [MriMut; 16] = [
    MriMut::SizeCeilingRaised, MriMut::EpochChanged, MriMut::NormDatesDropped,
    MriMut::VolumeRenamed, MriMut::ExcludedShrunk, MriMut::AbsentStaged,
    MriMut::TtyProbeAdded, MriMut::AtomicWriteDropped, MriMut::BootAssertDropped,
    MriMut::SizeCheckLoosened, MriMut::ShaReplayDropped, MriMut::ImageMatchDropped,
    MriMut::TrapCleanupDropped, MriMut::DocPathDrifted, MriMut::DocZeroKernelDropped,
    MriMut::DocAbsentDrifted,
];

impl MriMut {
    pub fn tag(self) -> &'static str {
        match self {
            MriMut::Clean => "clean",
            MriMut::SizeCeilingRaised => "SizeCeilingRaised",
            MriMut::EpochChanged => "EpochChanged",
            MriMut::NormDatesDropped => "NormDatesDropped",
            MriMut::VolumeRenamed => "VolumeRenamed",
            MriMut::ExcludedShrunk => "ExcludedShrunk",
            MriMut::AbsentStaged => "AbsentStaged",
            MriMut::TtyProbeAdded => "TtyProbeAdded",
            MriMut::AtomicWriteDropped => "AtomicWriteDropped",
            MriMut::BootAssertDropped => "BootAssertDropped",
            MriMut::SizeCheckLoosened => "SizeCheckLoosened",
            MriMut::ShaReplayDropped => "ShaReplayDropped",
            MriMut::ImageMatchDropped => "ImageMatchDropped",
            MriMut::TrapCleanupDropped => "TrapCleanupDropped",
            MriMut::DocPathDrifted => "DocPathDrifted",
            MriMut::DocZeroKernelDropped => "DocZeroKernelDropped",
            MriMut::DocAbsentDrifted => "DocAbsentDrifted",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            MriMut::Clean => "clean",
            MriMut::SizeCeilingRaised => "size_ceiling",
            MriMut::EpochChanged | MriMut::NormDatesDropped => "determinism",
            MriMut::VolumeRenamed => "volume",
            MriMut::ExcludedShrunk => "roster_excluded",
            MriMut::AbsentStaged => "roster_absent",
            MriMut::TtyProbeAdded => "isolation",
            MriMut::AtomicWriteDropped | MriMut::BootAssertDropped => "atomic_boot",
            MriMut::SizeCheckLoosened => "host_size",
            MriMut::ShaReplayDropped => "host_replay",
            MriMut::ImageMatchDropped => "host_image",
            MriMut::TrapCleanupDropped => "host_cleanup",
            MriMut::DocPathDrifted | MriMut::DocZeroKernelDropped | MriMut::DocAbsentDrifted => "manifest",
        }
    }
    fn index(self) -> usize {
        if self == MriMut::Clean { return 0; }
        MRI_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: MriMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MriMut::Clean, _) => Ok(src.to_string()),
        (MriMut::SizeCeilingRaised, REL_BUILD) => one(src, "BLOCKS=4096", "BLOCKS=16384"),
        (MriMut::EpochChanged, REL_BUILD) => one(src, ":-1767225600}", ":-0}"),
        (MriMut::NormDatesDropped, REL_BUILD) => one(src,
            "prodos_dates.normalize_image_dates(tmp)", "# normalize dropped"),
        (MriMut::VolumeRenamed, REL_BUILD) => one(src, "VOL = \"RESCUE\"", "VOL = \"RESCUE2\""),
        (MriMut::ExcludedShrunk, REL_BUILD) => one(src,
            "EXCLUDED = [\"httpd\", \"inetd\", \"cron\",", "EXCLUDED = [\"inetd\", \"cron\","),
        (MriMut::AbsentStaged, REL_BUILD) => one(src,
            "RESCUE_TOOLS = [\"sh\", \"echo\"", "RESCUE_TOOLS = [\"fsck\", \"sh\", \"echo\""),
        (MriMut::TtyProbeAdded, REL_BUILD) => one(src,
            "set -euo pipefail", "set -euo pipefail\n# probes /dev/ttyUSB0 when present"),
        (MriMut::AtomicWriteDropped, REL_BUILD) => one(src, "os.replace(tmp, OUT)", "os.rename(tmp, OUT)"),
        (MriMut::BootAssertDropped, REL_BUILD) => one(src,
            "assert len(boot) == BOOT_BYTES and boot != bytes(BOOT_BYTES), \"carrier has no boot blocks\"",
            "pass"),
        (MriMut::SizeCheckLoosened, REL_TEST) => one(src, "[[ $SZ -eq 2097152 ]]", "[[ $SZ -gt 0 ]]"),
        (MriMut::ShaReplayDropped, REL_TEST) => one(src,
            "[[ -n $H1 && $H1 == \"$H2\" ]]", "[[ -n $H1 ]]"),
        (MriMut::ImageMatchDropped, REL_TEST) => one(src, "[[ $HI == \"$H1\" ]]", "[[ -n $HI ]]"),
        (MriMut::TrapCleanupDropped, REL_TEST) => one(src,
            "trap 'rm -rf \"$TMPD\"' EXIT", "trap - EXIT"),
        (MriMut::DocPathDrifted, REL_DOC) => one(src,
            "| File | `build/disks/maux-rescue.hdv` (override with `--out`) |",
            "| File | `build/disks/maux-rescue2.hdv` (override with `--out`) |"),
        (MriMut::DocZeroKernelDropped, REL_DOC) => one(src,
            "**0 kernel bytes changed**", "**some kernel bytes changed**"),
        (MriMut::DocAbsentDrifted, REL_DOC) => one(src,
            "fabricated as placeholders): `fsck`, `stat`, `sync`, `free`, `spflash`.",
            "fabricated as placeholders): none."),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MriRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

fn build_for(mode: MriMut) -> Result<&'static MriBuild, String> {
    static B: [OnceLock<Result<MriBuild, String>>; 17] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

pub fn run_mri(case: &MriCase, mode: MriMut) -> Result<MriRun, String> {
    if !pins_ok() { return Err("maux_rescue_image_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("maux_rescue_image_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("mri:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("mri:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MriRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_mri_clean(case: &MriCase, _mutate: bool) -> Result<MriRun, String> { run_mri(case, MriMut::Clean) }

pub fn mri_witness_case() -> MriCase { MriCase { inputs: crate::case::mri_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MriMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }

fn mri_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}

pub fn mri_audit_line(a: &MriMutantAudit) -> String {
    format!("mri: mutation {} killed={} sig={}", a.mutant, a.killed, mri_sig_kind(&a.killed_by))
}

pub fn mri_mutation_audit() -> Vec<MriMutantAudit> {
    static A: OnceLock<Vec<MriMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mri_witness_case();
        MRI_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_mri(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            MriMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}

pub fn write_audit_json(audit: &[MriMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = mri_witness_case();
        assert!(case.in_support());
        let r = run_mri(&case, MriMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mri_mutation_audit();
        assert_eq!(audit.len(), MRI_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", mri_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("mri:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = MriCase { inputs: vec![
            MriInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            MriInput { kind: 1, p0: 3, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::mri_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = mri_witness_case();
        for cand in crate::case::mri_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
