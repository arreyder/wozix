//! ROCK Slice 90 `lsslot_cleanroom_sigs` (A2-1477): pin the
//! clean-room `slot_sig.h` registry shared by `lsslot` and the
//! `top -c` Slots: row. The pinned pure headers run in a
//! host-compiled C driver and every observable is compared with an
//! independent Rust model:
//!
//!   classification: Tech Note #8 generic-firmware family ($Cn05
//!   $38/$Cn07 $18/$Cn0B $01 with $Cn0C naming SSC/mouse/printer/
//!   Pascal) and the ProDOS block family ($Cn05 $03, $Cn07 $00/$03
//!   SmartPort, $3C Disk II, other block), incl. one-byte-off
//!   negatives and the empty/floating-bus fallback (none);
//!   probes: softSP tag scan (overlap/restart edges), A2CoGS
//!   sample validation (ID/version/status + steady version), the
//!   lsslot scan precedence (CoGS > W5100 > VIA(Mockingboard) >
//!   ROM class, softSP/A2Pico2 suffixes, internal-ROM line), the
//!   probe gates (which probes may write the bus, incl.
//!   `lss_wants_via`), the CRC-16/CCITT page hash and A2Pico2 tag
//!   recognizer, and the DS1216E BCD register validation
//!   (24 h and 12 h forms). `top -c` compact names (A2CoGS/W5100/
//!   NSClock) are pinned through `top_slot_class_name`.
//!
//! Eight targeted mutations must all be killed.

use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const LSC_SIG_SHA: &str =
    "4cb1bf086cdfbdc2b9031b19e31d2b4785e829214329ea126477ffed3fd2c87d";
pub const LSC_CORE_SHA: &str =
    "0e7630d34ce59706e288dd8c6a970d372d50ce9b570a0e441f4da239d85e5e6c";
pub const LSC_LSSLOT_SHA: &str =
    "8aae0b3d8cc6fa9c1e35caf3b68012ebb0f2db30e1ff7a7e815ed57ea1815adf";
pub const LSC_TOP_SHA: &str =
    "2aa1e3ac4ab2b1a4757420341013e1a810ab3a0d04eef69e52977257d23d4e3f";
pub const LSC_TEST_SHA: &str =
    "75904354580ddb7472ad20d4468d8e710ca64363906fcdd6b046da91e42181d5";
pub const LSC_KSTAT_SHA: &str =
    "6c433c8b5b02d99498d8f8007c495d3ebb633870c0093e69598e0a58224749e4";
pub const LSC_COGS_SHA: &str =
    "18816f8bb0f2054be67ad83618db46734aef033d8311ea323dd313027147bbec";
pub const LSC_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";

const REL_SIG: &str = "apps/maux/slot_sig.h";
const REL_CORE: &str = "apps/maux/lsslot_core.h";
const REL_LSSLOT: &str = "apps/maux/lsslot.c";
const REL_TOP: &str = "apps/maux/top_core.h";
const REL_TEST: &str = "apps/maux/lsslot_host_test.c";
const REL_KSTAT: &str = "sdk/maux/include/kstat.h";
const REL_COGS: &str = "sdk/maux/include/cogs.h";

fn lsc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SIG, sha: LSC_SIG_SHA },
        PinFile { rel: REL_CORE, sha: LSC_CORE_SHA },
        PinFile { rel: REL_LSSLOT, sha: LSC_LSSLOT_SHA },
        PinFile { rel: REL_TOP, sha: LSC_TOP_SHA },
        PinFile { rel: REL_TEST, sha: LSC_TEST_SHA },
        PinFile { rel: REL_KSTAT, sha: LSC_KSTAT_SHA },
        PinFile { rel: REL_COGS, sha: LSC_COGS_SHA },
    ]
}

/// Resolve the pinned A2-1477 tree via `pin_tree` (env, sibling
/// `a2-1477`, root, then git objects).
pub fn lsc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&lsc_candidates(), LSC_REV, &lsc_files())
}

fn lsc_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_LSSLOT_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1477"));
    }
    cands.push(root);
    cands
}

pub fn lsc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let (sig, core, lsslot, top) = (
        txt(REL_SIG), txt(REL_CORE), txt(REL_LSSLOT), txt(REL_TOP),
    );
    vec![
        ("slot_sig.h sha", crate::sha256::sha256_hex(&rd(REL_SIG)) == LSC_SIG_SHA),
        ("lsslot_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == LSC_CORE_SHA),
        ("lsslot.c sha", crate::sha256::sha256_hex(&rd(REL_LSSLOT)) == LSC_LSSLOT_SHA),
        ("top_core.h sha", crate::sha256::sha256_hex(&rd(REL_TOP)) == LSC_TOP_SHA),
        ("lsslot_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == LSC_TEST_SHA),
        ("kstat.h sha", crate::sha256::sha256_hex(&rd(REL_KSTAT)) == LSC_KSTAT_SHA),
        ("cogs.h sha", crate::sha256::sha256_hex(&rd(REL_COGS)) == LSC_COGS_SHA),
        ("core includes sig", core.contains("#include \"slot_sig.h\"")),
        ("top includes sig", top.contains("#include \"slot_sig.h\"")),
        ("lsslot shared name", lsslot.contains("tf_puts(1, lss_name(type));")),
        ("fw family", sig.contains("if (b05 == 0x38 && b07 == 0x18 && b0b == 0x01) {")),
        ("ssc id", sig.contains("{ 0x31, SLOT_SIG_SSC }")),
        ("prodos family", sig.contains("if (b05 == 0x03 && b03 == 0x00 && b01 == 0x20) {")),
        ("smartport disc", sig.contains("if (b07 == 0x00 || b07 == 0x03)")),
        ("diskii disc", sig.contains("if (b07 == 0x3C)")),
        ("cogs id", sig.contains("#define SLOT_SIG_COGS_ID    0xA2")),
        ("softsp tag", sig.contains("static const char tag[] = \"SoftSP\";")),
        ("via gate", core.contains("return type == LSS_NONE && !w5100 && !internal;")),
        ("w5100 rtr", core.contains("#define LSS_W5100_RTR  0x07D0u")),
        ("pico2 crc", core.contains("#define LSS_A2PICO2_CRC 0xB67Eu")),
        ("top compact cogs", top.contains("return SLOT_SIG_HW_COGS;")),
        ("top compact w5100", top.contains("return SLOT_SIG_HW_W5100;")),
        ("top compact nsc", top.contains("return SLOT_SIG_HW_NSC;")),
        ("nsc pattern", sig.contains("static const uint8_t pat[8] = { 0xC5, 0x3A, 0xA3, 0x5C, 0xC5, 0x3A, 0xA3, 0x5C };")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match lsc_tree() {
        Ok(t) => lsc_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LscMut {
    Clean,
    LscFwIdBroken,
    LscSmartport03Broken,
    LscDiskIIBroken,
    LscCogsIdBroken,
    LscViaGateBroken,
    LscTopNameBroken,
    LscSoftspBroken,
    LscSharedNameBroken,
}

pub const LSC_MUTATIONS: [LscMut; 8] = [
    LscMut::LscFwIdBroken,
    LscMut::LscSmartport03Broken,
    LscMut::LscDiskIIBroken,
    LscMut::LscCogsIdBroken,
    LscMut::LscViaGateBroken,
    LscMut::LscTopNameBroken,
    LscMut::LscSoftspBroken,
    LscMut::LscSharedNameBroken,
];

impl LscMut {
    fn tag(self) -> &'static str {
        match self {
            LscMut::Clean => "clean",
            LscMut::LscFwIdBroken => "LscFwIdBroken",
            LscMut::LscSmartport03Broken => "LscSmartport03Broken",
            LscMut::LscDiskIIBroken => "LscDiskIIBroken",
            LscMut::LscCogsIdBroken => "LscCogsIdBroken",
            LscMut::LscViaGateBroken => "LscViaGateBroken",
            LscMut::LscTopNameBroken => "LscTopNameBroken",
            LscMut::LscSoftspBroken => "LscSoftspBroken",
            LscMut::LscSharedNameBroken => "LscSharedNameBroken",
        }
    }
    fn index(self) -> usize {
        if self == LscMut::Clean {
            return 0;
        }
        LSC_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched_sig(src: &str, mode: LscMut) -> Result<String, String> {
    match mode {
        LscMut::LscFwIdBroken => one(src,
            "{ 0x31, SLOT_SIG_SSC }",
            "{ 0x13, SLOT_SIG_SSC }"),
        LscMut::LscSmartport03Broken => one(src,
            "if (b07 == 0x00 || b07 == 0x03)",
            "if (b07 == 0x00)"),
        LscMut::LscDiskIIBroken => one(src,
            "if (b07 == 0x3C)",
            "if (b07 == 0x3D)"),
        LscMut::LscCogsIdBroken => one(src,
            "#define SLOT_SIG_COGS_ID    0xA2",
            "#define SLOT_SIG_COGS_ID    0xA3"),
        LscMut::LscSoftspBroken => one(src,
            "static const char tag[] = \"SoftSP\";",
            "static const char tag[] = \"SoftSQ\";"),
        _ => Ok(src.to_string()),
    }
}

fn patched_core(src: &str, mode: LscMut) -> Result<String, String> {
    match mode {
        LscMut::LscViaGateBroken => one(src,
            "return type == LSS_NONE && !w5100 && !internal;",
            "return type == LSS_NONE && !internal;"),
        _ => Ok(src.to_string()),
    }
}

fn patched_top(src: &str, mode: LscMut) -> Result<String, String> {
    match mode {
        LscMut::LscTopNameBroken => one(src,
            "case MAUX_HW_SLOT_W5100: return SLOT_SIG_HW_W5100;",
            "case MAUX_HW_SLOT_W5100: return SLOT_SIG_HW_COGS;"),
        _ => Ok(src.to_string()),
    }
}

fn patched_lsslot(src: &str, mode: LscMut) -> Result<String, String> {
    match mode {
        LscMut::LscSharedNameBroken => one(src,
            "tf_puts(1, lss_name(type));",
            "tf_puts(1, \"none\");"),
        _ => Ok(src.to_string()),
    }
}

// ---- driver ----------------------------------------------------------------

const LSC_DRIVER: &str = r##"#include <stdio.h>
#include <string.h>
#include "lsslot_core.h"
#include "top_core.h"
static void hexs(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) printf("%02x", *p++);
}
static void embed(unsigned char *page, unsigned at, const char *s) {
    unsigned i;
    for (i = 0; s[i]; i++) page[at + i] = (unsigned char)s[i];
}
static void softsp_page(unsigned char *page, unsigned pat) {
    memset(page, 0, 256);
    switch (pat) {
    case 1: embed(page, 250, "SoftSP"); break;
    case 2: embed(page, 100, "SofSoftSP"); break;
    case 3: embed(page, 251, "SoftS"); break;
    case 4: embed(page, 100, "softsp"); break;
    case 5: embed(page, 100, "SSoftSP"); break;
    case 6: embed(page, 7, "SoftSP"); break;
    case 7: embed(page, 100, "6ASoftSP"); break;
    default: break;
    }
}
static void crc_page(unsigned char *page, unsigned pat) {
    if (pat == 3) memset(page, 0xFF, 256);
    else memset(page, 0, 256);
    switch (pat) {
    case 1: embed(page, 8, "123456789"); break;
    case 2: embed(page, 200, "A2Pico"); break;
    case 3: embed(page, 10, "A2retro"); break;
    case 4: embed(page, 255, "A"); break;
    default: break;
    }
}
static const unsigned char nsc_tab[10][8] = {
    {0x00,0x59,0x59,0x23,7,0x31,0x12,0x26},
    {0x50,0x05,0x30,0x91,3,0x15,0x06,0x26},
    {0x00,0x60,0x00,0x12,3,0x15,0x06,0x26},
    {0x00,0x00,0x00,0x24,3,0x15,0x06,0x26},
    {0x00,0x00,0x00,0x12,0,0x15,0x06,0x26},
    {0x00,0x00,0x00,0x12,8,0x15,0x06,0x26},
    {0x00,0x00,0x00,0x12,3,0x00,0x06,0x26},
    {0x00,0x00,0x00,0x12,3,0x15,0x13,0x26},
    {0x1A,0x00,0x00,0x12,3,0x15,0x06,0x26},
    {0x00,0x00,0x00,0x80,3,0x15,0x06,0x26},
};
int main(void) {
    char line[512];
    while (fgets(line, sizeof line, stdin)) {
        unsigned kind, p0, p1, p2, p3, p4, p5, p6, p7;
        if (sscanf(line, "%u %u %u %u %u %u %u %u %u",
                   &kind, &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7) != 9)
            continue;
        if (kind == 0) {
            unsigned id = slot_sig_classify((uint8_t)p0, (uint8_t)p1, (uint8_t)p2,
                                            (uint8_t)p3, (uint8_t)p4, (uint8_t)p5);
            printf("0 %u ", id);
            hexs(slot_sig_name(id));
            printf("\n");
        } else if (kind == 1) {
            unsigned char page[256];
            softsp_page(page, p0);
            printf("1 %u\n", (unsigned)slot_sig_softsp(page));
        } else if (kind == 2) {
            uint8_t id[3] = {0xA2, 0xA2, 0xA2};
            uint8_t ver[3] = {0x02, 0x02, 0x02};
            uint8_t sta[3] = {0x00, 0x00, 0x00};
            int n = 3;
            switch (p0) {
            case 1: ver[0] = ver[1] = ver[2] = 0x00; break;
            case 2: ver[0] = ver[1] = ver[2] = 0xFF; break;
            case 3: ver[0] = ver[1] = ver[2] = 0xA2; break;
            case 4: sta[1] = 0xFF; break;
            case 5: id[0] = id[1] = id[2] = 0x00; break;
            case 6: ver[2] = 0x03; break;
            case 7: n = 0; break;
            case 8: sta[1] = 0x80; sta[2] = 0x01; break;
            default: break;
            }
            printf("2 %u\n", (unsigned)slot_sig_cogs_samples(id, ver, sta, n));
        } else if (kind == 3) {
            char buf[128];
            int len = 0;
            if (p0) {
                len += sprintf(buf + len, "internal 80-column ROM (not scanned)");
                if (p3) len += sprintf(buf + len, " + A2CoGS");
                if (p4) len += sprintf(buf + len, " + Uthernet II (W5100)");
            } else {
                if (p3) len += sprintf(buf + len, "A2CoGS");
                else if (p4) len += sprintf(buf + len, "Uthernet II (W5100)");
                else if (p5) len += sprintf(buf + len, "Mockingboard");
                else len += sprintf(buf + len, "%s", lss_name(p1));
                if (p2) len += sprintf(buf + len, " (A2Pico softSP)");
                else if (p6) len += sprintf(buf + len, " (A2Pico2)");
            }
            printf("3 ");
            hexs(buf);
            printf("\n");
        } else if (kind == 4) {
            const char *nm = top_slot_class_name(p0);
            printf("4 ");
            hexs(nm ? nm : "-");
            printf("\n");
        } else if (kind == 5) {
            printf("5 %u %u\n", (unsigned)slot_sig_nsc_valid(nsc_tab[p0]),
                   (unsigned)slot_sig_bcd(nsc_tab[p0][1]));
        } else if (kind == 6) {
            unsigned char page[256];
            crc_page(page, p0);
            printf("6 %04x %u\n", lss_crc16(page, 256), (unsigned)lss_a2pico2(page));
        } else if (kind == 7) {
            unsigned mask = 0;
            int cogs_probe = p0 || (p1 == SLOT_SIG_SMARTPORT && !p2);
            int pico2_probe = p1 == SLOT_SIG_SMARTPORT && !p2 && !p3;
            int w5100_probe = p1 == SLOT_SIG_NONE && !p3;
            int via_probe = lss_wants_via(p1, w5100_probe && p4, p0);
            if (cogs_probe) mask |= 1;
            if (pico2_probe) mask |= 2;
            if (w5100_probe) mask |= 4;
            if (via_probe) mask |= 8;
            printf("7 %u\n", mask);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

struct LscBuild {
    apps: PathBuf,
    lsslot_src: PathBuf,
    c_bin: PathBuf,
}

fn build_check(mode: LscMut) -> Result<LscBuild, String> {
    let tree = lsc_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel))
        .map_err(|e| format!("read {rel}: {e}"));
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-lsc-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    let apps = dir.join("apps");
    let sdk = dir.join("sdk");
    for d in [&apps, &sdk] {
        std::fs::create_dir_all(d).map_err(|e| format!("mkdir {}: {e}", d.display()))?;
    }
    let w = |d: &Path, name: &str, s: &str| -> Result<PathBuf, String> {
        let p = d.join(name);
        std::fs::write(&p, s).map_err(|e| format!("write {}: {e}", p.display()))?;
        Ok(p)
    };
    w(&apps, "slot_sig.h", &patched_sig(&rd(REL_SIG)?, mode)?)?;
    w(&apps, "lsslot_core.h", &patched_core(&rd(REL_CORE)?, mode)?)?;
    w(&apps, "top_core.h", &patched_top(&rd(REL_TOP)?, mode)?)?;
    let lsslot_src = w(&apps, "lsslot.c", &patched_lsslot(&rd(REL_LSSLOT)?, mode)?)?;
    let driver_src = w(&apps, "driver.c", LSC_DRIVER)?;
    w(&sdk, "kstat.h", &rd(REL_KSTAT)?)?;
    w(&sdk, "cogs.h", &rd(REL_COGS)?)?;
    let cc = std::env::var("CC").unwrap_or_else(|_| "cc".to_string());
    let c_bin = dir.join("driver");
    let out = Command::new(&cc)
        .args(["-std=c99", "-O1", "-I"])
        .arg(&apps)
        .arg("-idirafter")
        .arg(&sdk)
        .arg(&driver_src)
        .arg("-o")
        .arg(&c_bin)
        .env("CCACHE_DISABLE", "1")
        .output()
        .map_err(|e| format!("spawn {cc}: {e}"))?;
    if !out.status.success() {
        return Err(format!("cc driver: {}", String::from_utf8_lossy(&out.stderr)));
    }
    Ok(LscBuild { apps, lsslot_src, c_bin })
}

fn build_dir(mode: LscMut) -> Result<&'static LscBuild, String> {
    static S: [OnceLock<Result<LscBuild, String>>; 9] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_check(mode)).as_ref().map_err(|e| e.clone())
}

// ---- the Rust model --------------------------------------------------------

fn hexs(s: &str) -> String {
    s.bytes().map(|b| format!("{b:02x}")).collect()
}

fn sig_name(id: u32) -> &'static str {
    match id {
        1 => "SmartPort",
        2 => "Disk II",
        3 => "ProDOS block",
        4 => "Super Serial Card",
        5 => "mouse",
        6 => "printer",
        7 => "Pascal firmware",
        8 => "A2Pico softSP",
        9 => "A2CoGS",
        10 => "Uthernet II (W5100)",
        11 => "Mockingboard",
        12 => "No-Slot Clock (DS1216E)",
        _ => "none",
    }
}

fn model_classify(inp: &crate::case::LscInput) -> u32 {
    let (b01, b03, b05, b07, b0b, b0c) = (inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5);
    if b05 == 0x38 && b07 == 0x18 && b0b == 0x01 {
        return match b0c {
            0x31 => 4,
            0x20 => 5,
            0x10 | 0x11 => 6,
            _ => 7,
        };
    }
    if b05 == 0x03 && b03 == 0x00 && b01 == 0x20 {
        if b07 == 0x00 || b07 == 0x03 {
            return 1;
        }
        if b07 == 0x3C {
            return 2;
        }
        return 3;
    }
    0
}

fn embed(page: &mut [u8; 256], at: usize, s: &str) {
    for (i, b) in s.bytes().enumerate() {
        if at + i < 256 {
            page[at + i] = b;
        }
    }
}

fn softsp_page(pat: u32) -> [u8; 256] {
    let mut page = [0u8; 256];
    match pat {
        1 => embed(&mut page, 250, "SoftSP"),
        2 => embed(&mut page, 100, "SofSoftSP"),
        3 => embed(&mut page, 251, "SoftS"),
        4 => embed(&mut page, 100, "softsp"),
        5 => embed(&mut page, 100, "SSoftSP"),
        6 => embed(&mut page, 7, "SoftSP"),
        7 => embed(&mut page, 100, "6ASoftSP"),
        _ => {}
    }
    page
}

fn model_softsp(pat: u32) -> u32 {
    let page = softsp_page(pat);
    let tag = b"SoftSP";
    let mut k = 0usize;
    for i in 8..256 {
        let c = page[i];
        if c == tag[k] {
            k += 1;
            if k == 6 {
                return 1;
            }
        } else {
            k = if c == tag[0] { 1 } else { 0 };
        }
    }
    0
}

fn model_cogs(var: u32) -> u32 {
    match var {
        0 | 8 => 1,
        _ => 0,
    }
}

fn model_label(inp: &crate::case::LscInput) -> String {
    if inp.p0 == 1 {
        let mut s = "internal 80-column ROM (not scanned)".to_string();
        if inp.p3 == 1 {
            s.push_str(" + A2CoGS");
        }
        if inp.p4 == 1 {
            s.push_str(" + Uthernet II (W5100)");
        }
        return s;
    }
    let mut s = if inp.p3 == 1 {
        "A2CoGS".to_string()
    } else if inp.p4 == 1 {
        "Uthernet II (W5100)".to_string()
    } else if inp.p5 == 1 {
        "Mockingboard".to_string()
    } else {
        sig_name(inp.p1).to_string()
    };
    if inp.p2 == 1 {
        s.push_str(" (A2Pico softSP)");
    } else if inp.p6 == 1 {
        s.push_str(" (A2Pico2)");
    }
    s
}

fn model_top_name(cls: u32) -> &'static str {
    match cls {
        1 => "A2CoGS",
        2 => "W5100",
        3 => "NSClock",
        _ => "-",
    }
}

const NSC_TAB: [[u8; 8]; 10] = [
    [0x00, 0x59, 0x59, 0x23, 7, 0x31, 0x12, 0x26],
    [0x50, 0x05, 0x30, 0x91, 3, 0x15, 0x06, 0x26],
    [0x00, 0x60, 0x00, 0x12, 3, 0x15, 0x06, 0x26],
    [0x00, 0x00, 0x00, 0x24, 3, 0x15, 0x06, 0x26],
    [0x00, 0x00, 0x00, 0x12, 0, 0x15, 0x06, 0x26],
    [0x00, 0x00, 0x00, 0x12, 8, 0x15, 0x06, 0x26],
    [0x00, 0x00, 0x00, 0x12, 3, 0x00, 0x06, 0x26],
    [0x00, 0x00, 0x00, 0x12, 3, 0x15, 0x13, 0x26],
    [0x1A, 0x00, 0x00, 0x12, 3, 0x15, 0x06, 0x26],
    [0x00, 0x00, 0x00, 0x80, 3, 0x15, 0x06, 0x26],
];

fn bcd_ok(v: u8) -> bool {
    (v >> 4) <= 9 && (v & 0x0F) <= 9
}

fn bcd(v: u8) -> u32 {
    ((v >> 4) * 10 + (v & 0x0F)) as u32
}

fn model_nsc_valid(r: &[u8; 8]) -> bool {
    if !bcd_ok(r[0]) || !bcd_ok(r[1]) || !bcd_ok(r[2]) {
        return false;
    }
    if bcd(r[1]) > 59 || bcd(r[2]) > 59 {
        return false;
    }
    if r[3] & 0x80 != 0 {
        if !bcd_ok(r[3] & 0x1F) {
            return false;
        }
        let h = bcd(r[3] & 0x1F);
        if h < 1 || h > 12 {
            return false;
        }
    } else {
        if !bcd_ok(r[3]) {
            return false;
        }
        if bcd(r[3]) > 23 {
            return false;
        }
    }
    if !(1..=7).contains(&r[4]) {
        return false;
    }
    if !bcd_ok(r[5]) || !(1..=31).contains(&bcd(r[5])) {
        return false;
    }
    if !bcd_ok(r[6]) || !(1..=12).contains(&bcd(r[6])) {
        return false;
    }
    bcd_ok(r[7])
}

fn crc_page(pat: u32) -> [u8; 256] {
    let mut page = if pat == 3 { [0xFFu8; 256] } else { [0u8; 256] };
    match pat {
        1 => embed(&mut page, 8, "123456789"),
        2 => embed(&mut page, 200, "A2Pico"),
        3 => embed(&mut page, 10, "A2retro"),
        4 => embed(&mut page, 255, "A"),
        _ => {}
    }
    page
}

fn model_crc(page: &[u8; 256]) -> u32 {
    let mut crc: u32 = 0xFFFF;
    for &b in page.iter() {
        let mut x = (crc >> 8) ^ b as u32;
        x ^= x >> 4;
        crc = ((crc << 8) ^ (x << 12) ^ (x << 5) ^ x) & 0xFFFF;
    }
    crc
}

fn model_pico2(page: &[u8; 256]) -> u32 {
    if model_crc(page) == 0xB67E {
        return 1;
    }
    for tag in ["A2Pico", "A2retro"] {
        let t = tag.as_bytes();
        if page.windows(t.len()).any(|w| w == t) {
            return 1;
        }
    }
    0
}

fn model_gates(inp: &crate::case::LscInput) -> u32 {
    let internal = inp.p0 == 1;
    let smartport = inp.p1 == 1;
    let none = inp.p1 == 0;
    let mut mask = 0u32;
    if internal || (smartport && inp.p2 == 0) {
        mask |= 1;
    }
    if smartport && inp.p2 == 0 && inp.p3 == 0 {
        mask |= 2;
    }
    let w5100_probe = none && inp.p3 == 0;
    if w5100_probe {
        mask |= 4;
    }
    if none && !(w5100_probe && inp.p4 == 1) && !internal {
        mask |= 8;
    }
    mask
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct LscRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_lsc(case: &crate::case::LscCase, mode: LscMut) -> Result<LscRun, String> {
    if !pins_ok() {
        return Err("lsslot_cleanroom_sigs: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_lsc_clean(case: &crate::case::LscCase, _mutate: bool) -> Result<LscRun, String> {
    run_case(case, LscMut::Clean)
}

fn fmt_inp(inp: &crate::case::LscInput) -> String {
    format!("{} {} {} {} {} {} {} {} {}", inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, inp.p4, inp.p5, inp.p6, inp.p7)
}

fn run_case(case: &crate::case::LscCase, mode: LscMut) -> Result<LscRun, String> {
    if !case.in_support() {
        return Err("lsslot_cleanroom_sigs: case out of support".into());
    }
    let build = build_dir(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut transcript = String::new();
    let lsslot_src = std::fs::read_to_string(&build.lsslot_src).unwrap_or_default();
    for anchor in ["tf_puts(1, lss_name(type));"] {
        if !lsslot_src.contains(anchor) {
            failures.push(format!("lsc:lsslot_c:anchor_missing:{anchor}"));
            transcript.push_str(&format!("lsslot.c anchor {anchor} FAIL\n"));
        }
    }
    if failures.is_empty() {
        transcript.push_str("lsslot.c anchors ok\n");
    }
    let lines: Vec<String> = case.inputs.iter().map(fmt_inp).collect();
    let mut child = Command::new(&build.c_bin)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn driver: {e}"))?;
    {
        let stdin = child.stdin.as_mut().ok_or("driver stdin")?;
        for l in &lines {
            writeln!(stdin, "{l}").map_err(|e| format!("write driver stdin: {e}"))?;
        }
    }
    let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "driver exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    let stdout_s = String::from_utf8_lossy(&out.stdout).into_owned();
    let got_lines: Vec<&str> = stdout_s.lines().collect();
    if got_lines.len() != case.inputs.len() {
        return Err(format!(
            "lsslot_cleanroom_sigs: driver returned {} lines for {} inputs",
            got_lines.len(),
            case.inputs.len()
        ));
    }
    for (inp, line) in case.inputs.iter().zip(got_lines.iter()) {
        let (ok, exp_desc) = match inp.kind {
            0 => {
                let id = model_classify(inp);
                let e = format!("0 {id} {}", hexs(sig_name(id)));
                (*line == e, e)
            }
            1 => {
                let e = format!("1 {}", model_softsp(inp.p0));
                (*line == e, e)
            }
            2 => {
                let e = format!("2 {}", model_cogs(inp.p0));
                (*line == e, e)
            }
            3 => {
                let e = format!("3 {}", hexs(&model_label(inp)));
                (*line == e, e)
            }
            4 => {
                let e = format!("4 {}", hexs(model_top_name(inp.p0)));
                (*line == e, e)
            }
            5 => {
                let r = &NSC_TAB[inp.p0 as usize];
                let e = format!("5 {} {}", model_nsc_valid(r) as u32, bcd(r[1]));
                (*line == e, e)
            }
            6 => {
                let page = crc_page(inp.p0);
                let e = format!("6 {:04x} {}", model_crc(&page), model_pico2(&page));
                (*line == e, e)
            }
            _ => {
                let e = format!("7 {}", model_gates(inp));
                (*line == e, e)
            }
        };
        transcript.push_str(&format!(
            "kind{} p0={} p1={} p2={} p3={} exp={} got={} {}\n",
            inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, exp_desc, line,
            if ok { "ok" } else { "FAIL" }
        ));
        if !ok {
            failures.push(format!(
                "lsc:kind{}:p0={}:p1={}:p2={}:p3={}:exp={}:got={}",
                inp.kind, inp.p0, inp.p1, inp.p2, inp.p3, exp_desc, line
            ));
        }
    }
    Ok(LscRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `LSC_MUTATIONS`.
pub fn lsc_witness_case() -> crate::case::LscCase {
    crate::case::LscCase { inputs: crate::case::lsc_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = lsc_witness_case();
        assert!(case.in_support());
        let r = run_lsc(&case, LscMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = lsc_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in LSC_MUTATIONS {
            let r = run_lsc(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}
