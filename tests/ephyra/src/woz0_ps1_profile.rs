//! ROCK Slice 174 `woz0_ps1_profile_contract` (A2-1830): pin A2-1814
//! (`2f71421e`) -- `profile_core.h` parser, `mw_apply_profile()`
//! non-clobbering `setenv(..., 0)`, `PS1="a2e0$ "` in `etc/profile`,
//! and the `msh.c` 0-byte invariant (`msh.bin` unchanged).
use crate::case::{PscCase, PscInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const PSC_REV: &str = "ae85af9e";
pub const PSC_PROFILE_SHA: &str = "9bc6cac14ed9c5840ef5fce7b9c8f04ac02d95602d539c91811dcaa0adf02184";
pub const PSC_CORE_SHA: &str = "94312d70eb91f36a8dbc3f1fd6b3e80079d6be89d9a53acc572f50048a66db9a";
pub const PSC_MSHWRAP_SHA: &str = "be348d70b43790ec5f832a93219281b61843902e7683ae51eed74b38d6c4ff19";
pub const PSC_MSH_SHA: &str = "48b19231f80a41dd9162ef0d34f09fa02aefee05da478fe30707b3471ac2605d";
pub const PSC_TEST_SHA: &str = "13b0e0a76ce8b6948359c1e244e460e39b6768f210fd336fed1150b6164e53e4";
pub const PSC_IMAGE_SHA: &str = "2fb0788a202a284c0269f2688a1a24903541660ff2100081e6c4c2e14e997832";

const REL_PROFILE: &str = "etc/profile";
const REL_CORE: &str = "apps/maux/profile_core.h";
const REL_MSHWRAP: &str = "apps/maux/mshwrap.c";
const REL_MSH: &str = "apps/maux/msh.c";
const REL_TEST: &str = "scripts/test-a21814-ps1.py";
const REL_IMAGE: &str = "scripts/build-direct-workstation-image.sh";

const A_SPACE: &str = "return c == ' ' || c == '\\t' || c == '\\r';";
const A_IDENT0: &str = "return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';";
const A_EXPORT: &str = "!memcmp(line + i, \"export\", 6)";
const A_QUOTE: &str = "char q = line[i++];";
const A_COMMENT: &str = "line[j] == '#' &&";
const A_TRAIL: &str = "while (end > i && pf__space(line[end - 1]))";
const A_TRUNC_K: &str = "if (k < kcap - 1)";
const A_TRUNC_V: &str = "if (n < vcap - 1)";
const A_SETENV: &str = "(void)setenv(k, v, 0);";
const A_PATH: &str = "#define MW_PROFILE    \"/etc/profile\"";
const A_STAGE: &str = "etc/resolv.conf etc/profile ";
const A_PS1: &str = "PS1=\"a2e0$ \"";

fn psc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PROFILE, sha: PSC_PROFILE_SHA },
        PinFile { rel: REL_CORE, sha: PSC_CORE_SHA },
        PinFile { rel: REL_MSHWRAP, sha: PSC_MSHWRAP_SHA },
        PinFile { rel: REL_MSH, sha: PSC_MSH_SHA },
        PinFile { rel: REL_TEST, sha: PSC_TEST_SHA },
        PinFile { rel: REL_IMAGE, sha: PSC_IMAGE_SHA },
    ]
}
fn psc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_PSC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1814")); }
    cands.push(root);
    cands
}
pub fn psc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&psc_candidates(), PSC_REV, &psc_files())
}

#[derive(Clone)]
pub struct PscFlags {
    pub space_cr: bool, pub ident0_digit: bool, pub export_ok: bool,
    pub quote_dq: bool, pub quote_sq: bool, pub comment_cut: bool,
    pub trail_trim: bool, pub trunc_k: bool, pub trunc_v: bool,
    pub setenv_overwrite: bool, pub path_ok: bool, pub stage_ok: bool,
    pub ps1_ok: bool, pub msh_ok: bool,
}
impl PscFlags {
    pub fn clean() -> Self {
        Self { space_cr: true, ident0_digit: false, export_ok: true,
            quote_dq: true, quote_sq: true, comment_cut: true, trail_trim: true,
            trunc_k: true, trunc_v: true, setenv_overwrite: false, path_ok: true,
            stage_ok: true, ps1_ok: true, msh_ok: true }
    }
}
fn sp(f: &PscFlags, c: u8) -> bool {
    c == b' ' || c == b'\t' || (f.space_cr && c == b'\r')
}
fn ident0(f: &PscFlags, c: u8) -> bool {
    c.is_ascii_alphabetic() || c == b'_' || (f.ident0_digit && c.is_ascii_digit())
}
fn ident(c: u8) -> bool { c.is_ascii_alphanumeric() || c == b'_' }
/// Faithful `pf_parse_line` with mshwrap caps kcap=32, vcap=96.
fn parse(f: &PscFlags, line: &[u8]) -> Option<(Vec<u8>, Vec<u8>)> {
    let (kcap, vcap): (usize, usize) = (32, 96);
    let mut i = 0usize;
    while i < line.len() && sp(f, line[i]) { i += 1; }
    if i >= line.len() || line[i] == b'#' { return None; }
    if f.export_ok && i + 6 <= line.len() && &line[i..i + 6] == b"export"
        && (i + 6 == line.len() || sp(f, line[i + 6])) { i += 6; }
    while i < line.len() && sp(f, line[i]) { i += 1; }
    if i >= line.len() || !ident0(f, line[i]) { return None; }
    let mut k: Vec<u8> = Vec::new();
    while i < line.len() && ident(line[i]) {
        if (f.trunc_k && k.len() < kcap - 1) || (!f.trunc_k && k.len() < kcap) { k.push(line[i]); }
        i += 1;
    }
    while i < line.len() && sp(f, line[i]) { i += 1; }
    if i >= line.len() || line[i] != b'=' { return None; }
    i += 1;
    while i < line.len() && sp(f, line[i]) { i += 1; }
    let mut v: Vec<u8> = Vec::new();
    let quoted = i < line.len() && ((f.quote_dq && line[i] == b'"') || (f.quote_sq && line[i] == b'\''));
    if quoted {
        let q = line[i]; i += 1;
        while i < line.len() && line[i] != q {
            if (f.trunc_v && v.len() < vcap - 1) || (!f.trunc_v && v.len() < vcap) { v.push(line[i]); }
            i += 1;
        }
    } else {
        let mut end = line.len();
        if f.comment_cut {
            for j in i..end {
                if line[j] == b'#' && (j == i || line[j - 1] == b' ' || line[j - 1] == b'\t') { end = j; break; }
            }
        }
        if f.trail_trim { while end > i && sp(f, line[end - 1]) { end -= 1; } }
        while i < end {
            if (f.trunc_v && v.len() < vcap - 1) || (!f.trunc_v && v.len() < vcap) { v.push(line[i]); }
            i += 1;
        }
    }
    Some((k, v))
}
fn esc(b: &[u8]) -> String {
    b.iter().map(|&c| match c {
        b'\\' => "\\\\".to_string(), b'\n' => "\\n".to_string(),
        b'\r' => "\\r".to_string(), b'\t' => "\\t".to_string(),
        0x20..=0x7E => (c as char).to_string(), _ => format!("\\x{c:02x}"),
    }).collect()
}
fn fmt_parse(f: &PscFlags, line: &[u8]) -> String {
    match parse(f, line) {
        Some((k, v)) => format!("{}=[{}]", esc(&k), esc(&v)),
        None => "none".to_string(),
    }
}
fn k0_model(f: &PscFlags, p0: u32) -> String {
    let line: &[u8] = match p0 {
        0 => b"PS1=\"a2e0$ \"", 1 => b"PS1=a2e0$", 2 => b"export PS1=\"a2e0$ \"",
        3 => b"  # comment", 4 => b"", 5 => b"PS1 = \"a2e0$ \"",
        6 => b"1PS1=x", 7 => b"PS1=\"a2e0$", 8 => b"PS1='a2e0$ '",
        9 => b"PS1=a2e0$ # prompt", 10 => b"PS1=a2e0$#x", _ => b"PS1=",
    };
    format!("k0 case={p0} {}", fmt_parse(f, line))
}
fn k1_model(f: &PscFlags, p0: u32) -> String {
    // setenv(k, v, overwrite): inherited value wins when overwrite=0.
    let (inherited, kval) = match p0 {
        0 => (Some("custom$ ".to_string()), "a2e0$ ".to_string()),
        1 => (None, "a2e0$ ".to_string()),
        _ => (Some("x".to_string()), "y".to_string()),
    };
    let out = match &inherited {
        Some(old) if !f.setenv_overwrite => old.clone(),
        _ => kval.clone(),
    };
    format!("k1 case={p0} overwrite={} inherited={} out=[{}]",
            f.setenv_overwrite, inherited.is_some(), esc(out.as_bytes()))
}
fn k2_model(f: &PscFlags, p0: u32) -> String {
    if p0 == 0 {
        let mut line = vec![b'K'; 40]; line.extend_from_slice(b"=v");
        format!("k2 case=0 trunc_k={} {}", f.trunc_k, fmt_parse(f, &line))
    } else {
        let mut line = b"PS1=".to_vec(); line.extend_from_slice(&vec![b'x'; 120]);
        format!("k2 case=1 trunc_v={} {}", f.trunc_v, fmt_parse(f, &line))
    }
}
fn k3_model(f: &PscFlags, p0: u32) -> String {
    let line: &[u8] = match p0 {
        0 => b"PS1='a2e0$ '", 1 => b"PS1=\"a2e0$ \" # trailing",
        2 => b"PS1=\"a2e0$", 3 => b"PS1=a2e0$ # c", _ => b"PS1=a2e0$#x",
    };
    format!("k3 case={p0} dq={} sq={} cut={} {}", f.quote_dq, f.quote_sq, f.comment_cut, fmt_parse(f, line))
}
fn k4_model(f: &PscFlags, p0: u32) -> String {
    let line: &[u8] = match p0 {
        0 => b"exportPS1=x", 1 => b"export PS1=x", 2 => b"PS-1=x",
        3 => b"\tPS1=x", _ => b"PS1=x\r",
    };
    format!("k4 case={p0} export={} cr={} digit0={} {}", f.export_ok, f.space_cr, f.ident0_digit, fmt_parse(f, line))
}
fn k5_model(f: &PscFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 path={} overwrite={} msh_untouched={}", f.path_ok, f.setenv_overwrite, f.msh_ok)
    } else {
        format!("k5 case=1 trim={} trunc_k={} trunc_v={}", f.trail_trim, f.trunc_k, f.trunc_v)
    }
}
fn k6_model(f: &PscFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 ps1={} stage={}", f.ps1_ok, f.stage_ok)
    } else {
        let line = b"PS1=\"a2e0$ \"";
        format!("k6 case=1 profile_parse={}", fmt_parse(f, line))
    }
}
fn expected_line(i: &PscInput) -> String { model_line(&PscFlags::clean(), i) }
fn model_line(f: &PscFlags, i: &PscInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum PscMut {
    Clean, SpaceCr, IdentDigit, ExportOk, QuoteDq, QuoteSq, CommentCut, TrailTrim,
    TruncK, TruncV, SetenvOverwrite, ProfilePath, ProfilePs1, ImageStage, MshTouch,
}
pub const PSC_MUTATIONS: [PscMut; 14] = [
    PscMut::SpaceCr, PscMut::IdentDigit, PscMut::ExportOk, PscMut::QuoteDq, PscMut::QuoteSq,
    PscMut::CommentCut, PscMut::TrailTrim, PscMut::TruncK, PscMut::TruncV,
    PscMut::SetenvOverwrite, PscMut::ProfilePath, PscMut::ProfilePs1, PscMut::ImageStage,
    PscMut::MshTouch,
];
impl PscMut {
    pub fn tag(&self) -> &'static str {
        match self {
            PscMut::Clean => "clean", PscMut::SpaceCr => "space-cr",
            PscMut::IdentDigit => "ident-digit-lead", PscMut::ExportOk => "export-prefix",
            PscMut::QuoteDq => "quote-double", PscMut::QuoteSq => "quote-single",
            PscMut::CommentCut => "comment-cut", PscMut::TrailTrim => "trailing-trim",
            PscMut::TruncK => "key-trunc-cap", PscMut::TruncV => "value-trunc-cap",
            PscMut::SetenvOverwrite => "setenv-overwrite", PscMut::ProfilePath => "profile-path",
            PscMut::ProfilePs1 => "profile-ps1-value", PscMut::ImageStage => "image-stage",
            PscMut::MshTouch => "msh-c-touch",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            PscMut::SpaceCr | PscMut::IdentDigit | PscMut::ExportOk => "lexical",
            PscMut::QuoteDq | PscMut::QuoteSq | PscMut::CommentCut | PscMut::TrailTrim => "quoting-comments",
            PscMut::TruncK | PscMut::TruncV => "truncation",
            PscMut::SetenvOverwrite | PscMut::ProfilePath => "apply-profile",
            _ => "card-config",
        }
    }
    fn index(&self) -> usize {
        match self {
            PscMut::Clean => 0, PscMut::SpaceCr => 1, PscMut::IdentDigit => 2,
            PscMut::ExportOk => 3, PscMut::QuoteDq => 4, PscMut::QuoteSq => 5,
            PscMut::CommentCut => 6, PscMut::TrailTrim => 7, PscMut::TruncK => 8,
            PscMut::TruncV => 9, PscMut::SetenvOverwrite => 10, PscMut::ProfilePath => 11,
            PscMut::ProfilePs1 => 12, PscMut::ImageStage => 13, PscMut::MshTouch => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: PscMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PscMut::Clean, _) => Ok(src.to_string()),
        (PscMut::SpaceCr, REL_CORE) => one(src, A_SPACE, "return c == ' ' || c == '\\t';"),
        (PscMut::IdentDigit, REL_CORE) => one(src, A_IDENT0,
            "return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || (c >= '0' && c <= '9');"),
        (PscMut::ExportOk, REL_CORE) => one(src, A_EXPORT, "!memcmp(line + i, \"exporx\", 6)"),
        (PscMut::QuoteDq, REL_CORE) => one(src, "line[i] == '\"'", "line[i] == '\"' && 0"),
        (PscMut::QuoteSq, REL_CORE) => one(src, "line[i] == '\\''", "line[i] == '\\'' && 0"),
        (PscMut::CommentCut, REL_CORE) => one(src, A_COMMENT, "line[j] == '#' && 0 &&"),
        (PscMut::TrailTrim, REL_CORE) => one(src, A_TRAIL, "while (0)"),
        (PscMut::TruncK, REL_CORE) => one(src, A_TRUNC_K, "if (k <= kcap - 1)"),
        (PscMut::TruncV, REL_CORE) => {
            if src.matches(A_TRUNC_V).count() != 2 { return Err("trunc-v anchor count".into()); }
            Ok(src.replace(A_TRUNC_V, "if (n <= vcap - 1)"))
        }
        (PscMut::SetenvOverwrite, REL_MSHWRAP) => {
            if src.matches(A_SETENV).count() != 2 { return Err("setenv anchor count".into()); }
            Ok(src.replace(A_SETENV, "(void)setenv(k, v, 1);"))
        }
        (PscMut::ProfilePath, REL_MSHWRAP) => one(src, A_PATH, "#define MW_PROFILE    \"/etc/profilf\""),
        (PscMut::ProfilePs1, REL_PROFILE) => one(src, A_PS1, "PS1=\"msh$ \""),
        (PscMut::ImageStage, REL_IMAGE) => one(src, A_STAGE, "etc/resolv.conf "),
        (PscMut::MshTouch, REL_MSH) => Ok(format!("{src}/* A2-1830 mutant touch */\n")),
        _ => Ok(src.to_string()),
    }
}
struct PscBuild { f: PscFlags }
fn build_at(tree: &Path, mode: PscMut) -> Result<PscBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let core = src(REL_CORE)?; let wrap = src(REL_MSHWRAP)?;
    let profile = src(REL_PROFILE)?; let image = src(REL_IMAGE)?;
    let msh = src(REL_MSH)?;
    let f = PscFlags {
        space_cr: core.contains(A_SPACE),
        ident0_digit: core.contains("|| c == '_' || (c >= '0' && c <= '9');"),
        export_ok: core.contains(A_EXPORT),
        quote_dq: core.contains("line[i] == '\"' ||"),
        quote_sq: core.contains("|| line[i] == '\\''))"),
        comment_cut: !core.contains("line[j] == '#' && 0"),
        trail_trim: core.contains(A_TRAIL),
        trunc_k: core.contains(A_TRUNC_K),
        trunc_v: core.contains(A_TRUNC_V),
        setenv_overwrite: wrap.contains("(void)setenv(k, v, 1);"),
        path_ok: wrap.contains(A_PATH),
        stage_ok: image.contains(A_STAGE),
        ps1_ok: profile.contains(A_PS1),
        msh_ok: crate::sha256::sha256_hex(msh.as_bytes()) == PSC_MSH_SHA,
    };
    Ok(PscBuild { f })
}
fn build(mode: PscMut) -> Result<PscBuild, String> { build_at(&psc_tree()?, mode) }
fn build_for(mode: PscMut) -> Result<&'static PscBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<PscBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=PSC_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match psc_tree() { Ok(t) => psc_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn psc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("etc/profile sha", crate::sha256::sha256_hex(&rd(REL_PROFILE)) == PSC_PROFILE_SHA),
        ("profile_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == PSC_CORE_SHA),
        ("mshwrap.c sha", crate::sha256::sha256_hex(&rd(REL_MSHWRAP)) == PSC_MSHWRAP_SHA),
        ("msh.c sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == PSC_MSH_SHA),
        ("test-a21814 sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == PSC_TEST_SHA),
        ("image script sha", crate::sha256::sha256_hex(&rd(REL_IMAGE)) == PSC_IMAGE_SHA),
    ];
    match build_at(tree, PscMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PscRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_psc(case: &PscCase, mode: PscMut) -> Result<PscRun, String> {
    if !pins_ok() { return Err("woz0_ps1_profile_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("woz0_ps1_profile_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("psc:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PscRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_psc_clean(case: &PscCase, _m: bool) -> Result<PscRun, String> { run_psc(case, PscMut::Clean) }
pub fn psc_witness_case() -> PscCase { PscCase { inputs: crate::case::psc_witness_inputs() } }
pub fn psc_clean_shape() -> Result<String, String> {
    let b = build(PscMut::Clean)?; let f = &b.f;
    Ok(format!("core[cr={} digit0={} export={} dq={} sq={} cut={} trim={} trunc_k={} trunc_v={}] apply[overwrite={} path={}] card[ps1={} stage={} msh={}]",
        f.space_cr, f.ident0_digit, f.export_ok, f.quote_dq, f.quote_sq, f.comment_cut,
        f.trail_trim, f.trunc_k, f.trunc_v, f.setenv_overwrite, f.path_ok, f.ps1_ok,
        f.stage_ok, f.msh_ok))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PscMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn psc_audit_line(a: &PscMutantAudit) -> String {
    format!("psc: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn psc_mutation_audit() -> Vec<PscMutantAudit> {
    static A: OnceLock<Vec<PscMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = psc_witness_case();
        PSC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_psc(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            PscMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[PscMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = psc_witness_case();
        assert!(case.in_support());
        let r = run_psc(&case, PscMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = psc_mutation_audit();
        assert_eq!(audit.len(), PSC_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", psc_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

