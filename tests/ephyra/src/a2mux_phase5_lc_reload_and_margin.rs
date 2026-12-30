//! ROCK Slice 125 `a2mux_phase5_lc_reload_and_margin_contract`
//! (A2-1609): pin A2-1604 (`6d03dd51`). Phase 5 contracts: `MAUX_LC=1`
//! cold paths in `.lc.text`, mandatory `maux_lc_reload()` in the
//! forked `do_session` child before any LC-resident code (fresh bank
//! has no overlay), signature-verified reload with `(void)0` host
//! fallback, the >=4096 B `$BE00` margin guard in the host test, and
//! the `^A ?` help overlay (dismiss on any key + redraw) with
//! `-h`/`--help` exiting 0. Probes use routine windows.

use crate::case::{Am5Case, Am5Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const AM5_REV: &str = "6d03dd5136abb428c232065461452ac95f198511";
pub const AM5_GUEST_SHA: &str = "e538ee03e0579d7439a15090990bc05d048338e5cc3c239a02dee2b9672ac276";
pub const AM5_HOSTTEST_SHA: &str = "146014228aa80c5536300fb7295dd879cd724efe1167cd8538e3f6efb98797e0";
pub const AM5_MAKE_SHA: &str = "efd477c8ec3ad4620f0214cf16e23231cedac79064aeb3af7d33f2057d0f7a38";

const REL_GUEST: &str = "apps/maux/a2mux.c";
const REL_HOSTTEST: &str = "scripts/test-a2mux-host.sh";
const REL_MAKE: &str = "Makefile";

fn am5_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_GUEST, sha: AM5_GUEST_SHA },
        PinFile { rel: REL_HOSTTEST, sha: AM5_HOSTTEST_SHA },
        PinFile { rel: REL_MAKE, sha: AM5_MAKE_SHA },
    ]
}
fn am5_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_AM5_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1604")); }
    cands.push(root);
    cands
}
pub fn am5_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&am5_candidates(), AM5_REV, &am5_files())
}
fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start_matches([' ', '\t']);
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

struct Am5Build {
    guest: String, hosttest: String, make: String,
    margin_threshold: u64,
    lc_define: bool, lc_guard: bool, reload_sig_check: bool, reload_fallback_macro: bool,
    reload_before_server: bool, do_session_flat: bool, cold_attr_count: u64,
    makefile_lc: bool, margin_formula: bool, margin_fail_msg: bool,
    help_dismiss: bool, help_exit0: bool, show_help_lc: bool, reload_self_path: bool,
}
fn build(mode: Am5Mut) -> Result<Am5Build, String> {
    let tree = am5_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let guest = mutated(mode, REL_GUEST, &rd(REL_GUEST)?)?;
    let hosttest = mutated(mode, REL_HOSTTEST, &rd(REL_HOSTTEST)?)?;
    let make = mutated(mode, REL_MAKE, &rd(REL_MAKE)?)?;
    use crate::probe_window::{extract_function_body, function_body_contains};
    let child = extract_function_body(&guest, "static int do_session(void)").unwrap_or("");
    let reload_at = child.find("maux_lc_reload();").unwrap_or(usize::MAX);
    let server_at = child.find("server_main()").unwrap_or(usize::MAX);
    Ok(Am5Build {
        margin_threshold: dec_after(&hosttest, "if [ \"$margin\" -lt "),
        lc_define: guest.contains("#define A2MUX_LC __attribute__((noinline, section(\".lc.text\")))"),
        lc_guard: guest.contains("#if defined(A2MUX_USE_LC) && !defined(A2MUX_HOST)\n#define A2MUX_LC"),
        reload_sig_check: function_body_contains(&guest, "static void maux_lc_reload(void)", "if (dst[i] != __maux_lc_sig_ref[i]) _exit(126);"),
        reload_fallback_macro: guest.contains("#define maux_lc_reload() ((void)0)"),
        reload_before_server: reload_at < server_at && reload_at != usize::MAX,
        do_session_flat: !guest.contains("A2MUX_LC static int do_session"),
        cold_attr_count: guest.matches("A2MUX_LC static").count() as u64,
        makefile_lc: crate::probe_window::routine_window_contains(
            &make,
            "$(BIN)/maux-llvm/a2mux.bin:",
            "classic-tools:",
            "MAUX_LC=1 $(MAUX_LLVM) -Oz -DA2MUX_USE_LC",
        ),
        margin_formula: hosttest.contains("margin=$(( 0xbe00 - 0x$hs ))"),
        margin_fail_msg: hosttest.contains("margin ${margin} B < 4096 B"),
        help_dismiss: function_body_contains(&guest, "static int feed_input(unsigned char byte)", "if (help_overlay) {"),
        help_exit0: function_body_contains(&guest, "int a2mux_main(int argc, char **argv)", "usage(1);\n            return 0;"),
        show_help_lc: guest.contains("A2MUX_LC static void show_help(void)"),
        reload_self_path: guest.contains("static char lc_self_path[] = \"/bin/a2mux\";"),
        guest, hosttest, make,
    })
}
fn text_pins(b: &Am5Build) -> Vec<(&'static str, bool)> {
    vec![
        ("lc section define", b.guest.contains("section(\".lc.text\")")),
        ("lc guard", b.guest.contains("defined(A2MUX_USE_LC)")),
        ("reload sig check", b.guest.contains("__maux_lc_sig_ref[i]")),
        ("reload fallback", b.guest.contains("#define maux_lc_reload() ((void)0)")),
        ("child reload call", b.guest.contains("        maux_lc_reload();               /* fresh bank: restore the overlay */")),
        ("margin guard 4096", b.hosttest.contains("-lt 4096")),
        ("margin formula", b.hosttest.contains("0xbe00 - 0x$hs")),
        ("help dismiss", b.guest.contains("dismiss_overlay();")),
        ("help exit", b.guest.contains("!strcmp(a, \"--help\")")),
        ("makefile lc", b.make.contains("-DA2MUX_USE_LC")),
        ("show_help lc", b.guest.contains("A2MUX_LC static void show_help(void)")),
        ("lc self path", b.guest.contains("static char lc_self_path[] = \"/bin/a2mux\";")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match am5_tree() {
        Ok(t) => am5_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn am5_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("a2mux.c sha", crate::sha256::sha256_hex(&rd(REL_GUEST)) == AM5_GUEST_SHA),
        ("test-a2mux-host.sh sha", crate::sha256::sha256_hex(&rd(REL_HOSTTEST)) == AM5_HOSTTEST_SHA),
        ("Makefile sha", crate::sha256::sha256_hex(&rd(REL_MAKE)) == AM5_MAKE_SHA),
    ];
    let b = Am5Build {
        guest: txt(REL_GUEST), hosttest: txt(REL_HOSTTEST), make: txt(REL_MAKE),
        margin_threshold: 0,
        lc_define: false, lc_guard: false, reload_sig_check: false, reload_fallback_macro: false,
        reload_before_server: false, do_session_flat: false, cold_attr_count: 0,
        makefile_lc: false, margin_formula: false, margin_fail_msg: false,
        help_dismiss: false, help_exit0: false, show_help_lc: false, reload_self_path: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn model_reload(b: &Am5Build, p0: u32) -> String {
    // 0 reload-before-server in child; 1 sig check present; 2 fallback macro;
    // 3 LC section define; 4 do_session flat (no LC attr); 5 cold fns >=5 attributed
    let v: u64 = match p0 {
        0 => b.reload_before_server as u8 as u64,
        1 => b.reload_sig_check as u8 as u64,
        2 => b.reload_fallback_macro as u8 as u64,
        3 => (b.lc_define && b.lc_guard) as u8 as u64,
        4 => b.do_session_flat as u8 as u64,
        _ => if b.cold_attr_count >= 5 { 1 } else { 0 },
    };
    format!("0 {}", v)
}
fn model_margin(b: &Am5Build, p0: u32) -> String {
    // measured __heap_start $98D4 -> margin 0xBE00-0x98D4 = 9516 (passes >=4096)
    let v: u64 = match p0 {
        0 => b.margin_threshold,
        1 => if b.margin_formula { 1 } else { 0 },
        2 => if b.margin_fail_msg { 1 } else { 0 },
        3 => if b.makefile_lc { 1 } else { 0 },
        4 => {
            let margin = 0xBE00u64 - 0x98D4;
            if margin >= b.margin_threshold { 1 } else { 0 }
        }
        _ => {
            // phase-4 margin 2678 must FAIL the guard
            if 2678u64 >= b.margin_threshold { 1 } else { 0 }
        }
    };
    format!("1 {}", v)
}
fn model_help(b: &Am5Build, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => b.help_dismiss as u8 as u64,
        1 => b.help_exit0 as u8 as u64,
        2 => b.show_help_lc as u8 as u64,
        3 => if b.help_exit0 { 0 } else { 2 },   // exit code on -h/--help
        4 => b.lc_define as u8 as u64,
        _ => if b.cold_attr_count >= 5 { 1 } else { 0 },
    };
    format!("2 {}", v)
}
fn model_line(b: &Am5Build, inp: &Am5Input) -> String {
    match inp.kind {
        0 => model_reload(b, inp.p0),
        1 => model_margin(b, inp.p0),
        2 => model_help(b, inp.p0),
        _ => format!("3 {}", (b.reload_before_server && b.reload_self_path) as u8),
    }
}
fn expected_line(inp: &Am5Input) -> String {
    match inp.kind {
        0 => "0 1".into(),
        1 => match inp.p0 { 0 => "1 4096".into(), 4 => "1 1".into(), 5 => "1 0".into(), _ => "1 1".into() },
        2 => match inp.p0 { 3 => "2 0".into(), _ => "2 1".into() },
        _ => "3 1".into(),
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Am5Mut {
    Clean, ReloadCallDropped, SigCheckDropped, LcSectionChanged,
    LcGuardDropped, MarginThresholdChanged, MarginFormulaChanged,
    HelpDismissDropped, HelpExitChanged, ColdAttrDropped,
    MakefileLcDropped, SelfPathChanged, FallbackMacroDropped,
}
pub const AM5_MUTATIONS: [Am5Mut; 12] = [
    Am5Mut::ReloadCallDropped, Am5Mut::SigCheckDropped, Am5Mut::LcSectionChanged,
    Am5Mut::LcGuardDropped, Am5Mut::MarginThresholdChanged, Am5Mut::MarginFormulaChanged,
    Am5Mut::HelpDismissDropped, Am5Mut::HelpExitChanged, Am5Mut::ColdAttrDropped,
    Am5Mut::MakefileLcDropped, Am5Mut::SelfPathChanged, Am5Mut::FallbackMacroDropped,
];
impl Am5Mut {
    pub fn tag(self) -> &'static str {
        match self {
            Am5Mut::Clean => "clean", Am5Mut::ReloadCallDropped => "ReloadCallDropped",
            Am5Mut::SigCheckDropped => "SigCheckDropped", Am5Mut::LcSectionChanged => "LcSectionChanged",
            Am5Mut::LcGuardDropped => "LcGuardDropped", Am5Mut::MarginThresholdChanged => "MarginThresholdChanged",
            Am5Mut::MarginFormulaChanged => "MarginFormulaChanged", Am5Mut::HelpDismissDropped => "HelpDismissDropped",
            Am5Mut::HelpExitChanged => "HelpExitChanged", Am5Mut::ColdAttrDropped => "ColdAttrDropped",
            Am5Mut::MakefileLcDropped => "MakefileLcDropped", Am5Mut::SelfPathChanged => "SelfPathChanged",
            Am5Mut::FallbackMacroDropped => "FallbackMacroDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            Am5Mut::Clean => "clean",
            Am5Mut::ReloadCallDropped => "lc_reload_order",
            Am5Mut::SigCheckDropped => "sig_verify",
            Am5Mut::LcSectionChanged | Am5Mut::LcGuardDropped => "lc_placement",
            Am5Mut::MarginThresholdChanged | Am5Mut::MarginFormulaChanged => "margin_guard",
            Am5Mut::HelpDismissDropped => "help_dismiss",
            Am5Mut::HelpExitChanged => "help_exit",
            Am5Mut::ColdAttrDropped => "cold_attribution",
            Am5Mut::MakefileLcDropped => "lc_build",
            Am5Mut::SelfPathChanged => "reload_source",
            Am5Mut::FallbackMacroDropped => "host_fallback",
        }
    }
    fn index(self) -> usize {
        if self == Am5Mut::Clean { return 0; }
        AM5_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: Am5Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (Am5Mut::Clean, _) => Ok(src.to_string()),
        (Am5Mut::ReloadCallDropped, REL_GUEST) => one(src,
            "        maux_lc_reload();               /* fresh bank: restore the overlay */",
            "        /* maux_lc_reload dropped */"),
        (Am5Mut::SigCheckDropped, REL_GUEST) => one(src,
            "        if (dst[i] != __maux_lc_sig_ref[i]) _exit(126);",
            "        if (0) _exit(126);"),
        (Am5Mut::LcSectionChanged, REL_GUEST) => one(src,
            "#define A2MUX_LC __attribute__((noinline, section(\".lc.text\")))",
            "#define A2MUX_LC __attribute__((noinline, section(\".text\")))"),
        (Am5Mut::LcGuardDropped, REL_GUEST) => one(src,
            "#if defined(A2MUX_USE_LC) && !defined(A2MUX_HOST)\n#define A2MUX_LC __attribute__((noinline, section(\".lc.text\")))",
            "#if 0\n#define A2MUX_LC __attribute__((noinline, section(\".lc.text\")))"),
        (Am5Mut::MarginThresholdChanged, REL_HOSTTEST) => one(src,
            "        if [ \"$margin\" -lt 4096 ]; then",
            "        if [ \"$margin\" -lt 2048 ]; then"),
        (Am5Mut::MarginFormulaChanged, REL_HOSTTEST) => one(src,
            "        margin=$(( 0xbe00 - 0x$hs ))",
            "        margin=$(( 0xbd00 - 0x$hs ))"),
        (Am5Mut::HelpDismissDropped, REL_GUEST) => one(src,
            "    if (help_overlay) {                 /* A2-1604: any key dismisses */\n        dismiss_overlay();",
            "    if (0) {\n        dismiss_overlay();"),
        (Am5Mut::HelpExitChanged, REL_GUEST) => one(src,
            "        if (!strcmp(a, \"-h\") || !strcmp(a, \"--help\")) {\n            usage(1);\n            return 0;\n        }",
            "        if (!strcmp(a, \"-h\") || !strcmp(a, \"--help\")) {\n            usage(1);\n            return 2;\n        }"),
        (Am5Mut::ColdAttrDropped, REL_GUEST) => one(src,
            "A2MUX_LC static void show_help(void)",
            "static void show_help(void)"),
        (Am5Mut::MakefileLcDropped, REL_MAKE) => one(src,
            "MAUX_NOSTDIO=1 MAUX_LC=1 $(MAUX_LLVM) -Oz -DA2MUX_USE_LC",
            "MAUX_NOSTDIO=1 $(MAUX_LLVM) -Oz"),
        (Am5Mut::SelfPathChanged, REL_GUEST) => one(src,
            "static char lc_self_path[] = \"/bin/a2mux\";",
            "static char lc_self_path[] = \"/bin/other\";"),
        (Am5Mut::FallbackMacroDropped, REL_GUEST) => one(src,
            "#define maux_lc_reload() ((void)0)",
            "/* host fallback macro dropped */"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Am5Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_am5(mode: Am5Mut) -> Result<&'static Am5Build, String> {
    static B: [OnceLock<Result<Am5Build, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_am5(case: &Am5Case, mode: Am5Mut) -> Result<Am5Run, String> {
    if !pins_ok() { return Err("a2mux_phase5_lc_reload_and_margin_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("a2mux_phase5_lc_reload_and_margin_contract: case out of support".into()); }
    let build = build_for_am5(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("am5:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("am5:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(Am5Run {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_am5_clean(case: &Am5Case, _mutate: bool) -> Result<Am5Run, String> { run_am5(case, Am5Mut::Clean) }
pub fn am5_witness_case() -> Am5Case { Am5Case { inputs: crate::case::am5_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Am5MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn am5_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn am5_audit_line(a: &Am5MutantAudit) -> String {
    format!("am5: mutation {} killed={} sig={}", a.mutant, a.killed, am5_sig_kind(&a.killed_by))
}
pub fn am5_mutation_audit() -> Vec<Am5MutantAudit> {
    static A: OnceLock<Vec<Am5MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = am5_witness_case();
        AM5_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_am5(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            Am5MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[Am5MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = am5_witness_case();
        assert!(case.in_support());
        let r = run_am5(&case, Am5Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = am5_mutation_audit();
        assert_eq!(audit.len(), AM5_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", am5_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("am5:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = Am5Case { inputs: vec![
            Am5Input { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            Am5Input { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::am5_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = am5_witness_case();
        for cand in crate::case::am5_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
