//! ROCK-P2 Slice 29 `dirty_mount_fsck` (A2-1226): the P6.8 Minix v2 boot
//! dirty-superblock policy — `service fsck` from the read-only A2-1211
//! worktree (`rc_conf.h` parser, `cmd_fsck` from `service.c`, `fsck.c` +
//! `fsck_core.h` checker), differential against an independent Rust
//! reference specification.
//!
//! The host harness compiles the pinned headers, the pinned guest `fsck.c`
//! (its `main` renamed), and the `cmd_fsck` function text extracted
//! verbatim from `service.c`; `run_wait` is stubbed to call the pinned
//! fsck CLI over an image file, so the DUT is `rc.conf` -> `cmd_fsck` ->
//! the real checker -> the image bytes. Per run it records the spawn argv,
//! the fsck and service exit codes, the service stdout/stderr, the image
//! byte diff and the superblock fields.
//!
//! Independent invariants: the policy never spawns or writes when
//! `FSCK_ON_DIRTY=0`; a read-only run never changes a byte; an
//! unauthorized repair never happens when `FSCK_AUTO_REPAIR=0`; bad
//! magic and too-short images fail closed with zero writes; an authorized
//! repair leaves `s_state == 1`, the next check is quiet, and canary
//! bytes outside the superblock survive.
//!
//! Named mutations: `StateClean` (dirty means clean), `AlwaysPreen` (`-p`
//! even when repair is off), `UnfixDropped` (repair writes despite
//! unrepairable faults), `NoBool` (`no` becomes an invalid rc.conf bool).

use crate::case::{
    DMF_MAGIC_OFF, DMF_SB_END, DMF_STATE_OFF, DmfCase, DmfOp,
};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::OnceLock;

pub const MINIX_MAGIC: u16 = 0x2478;
pub const MINIX_VALID_FS: u16 = 1;
pub const RC_HOST_MAX: usize = 64;
pub const RC_LINE_MAX: usize = 160;

/// The pinned a2-1211 tree (`$A2_DMF_TREE` overrides; the sibling
/// `a2-1211` worktree is the default).
pub const DMF_REV: &str = "ac4afe0065f5913af925b94de2dd4eadc74b34f0";
fn dmf_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/df_core.h", sha: "ea467a8ac6203d11d0cf3e6617221b50dc9b7ca469d0173652262e3caccc1812" },
        PinFile { rel: "apps/maux/fsck_core.h", sha: "901b3006c4b1137c76e37fa88159718f02f73e20e38c5393c74a86a7074ac97a" },
        PinFile { rel: "sdk/maux/include/tinyfmt.h", sha: "67f39804f29ff8fe72afd887e5c1a6598cd5f29c1ccdabe6a9bf02990730bc1a" },
        PinFile { rel: "apps/maux/rc_conf.h", sha: "3f660ab56d61289c89363d569f9f09ee8162a8283ab015881c103209d10ce5b0" },
        PinFile { rel: "apps/maux/fsck.c", sha: "04e12ed8b7befa836fd61d26b91627024c8b882f36bef5917b979564af641bfb" },
        // A2-2670: cmd_fsck() is extracted from service.c at run time.
        PinFile { rel: "apps/maux/service.c", sha: "52adcf0907150b62eb981aad350d52397f756613e34981e02d128c01e2a2b9fb" },
        // A2-2701: the a2minix Go tree built by the dmf base fixture.
        PinFile { rel: "go.mod", sha: "0a510c61ee67ec2c3487a147d9860d8dc4af4bb20204e6ac1f800b68235ba92f" },
        PinFile { rel: "go.sum", sha: "d8fec1e0703efd343e5650277ecfca53394dfe16c56b5d973d5f56d847154958" },
        PinFile { rel: "cmd/a2minix/main.go", sha: "e8904f0cee45e97694b988c1b7b339098f8ba7fbd9d1eeb19f0ed50dac548322" },
        PinFile { rel: "cmd/a2minix/write.go", sha: "07b88817cdf342b46c2fa85892dc0059278b56ecfb7c07c54d1c23b9113a9d30" },
        PinFile { rel: "internal/a2minix/export.go", sha: "dfdd78a220ead237c1cf1e60d7552dbd7f1096f384b03c98c83dccd4f80c0195" },
        PinFile { rel: "internal/a2minix/fs.go", sha: "f2aa9bd0731b8e1db398d73d2ed50d66891956c974bca68e6bca5d4ca9128d33" },
        PinFile { rel: "internal/a2minix/fsck.go", sha: "eb856baba4023b2cdcea9dc06af584f5499498d712573cefce6b5eccb4bd4a5d" },
        PinFile { rel: "internal/a2minix/fsck_repair.go", sha: "5e1d272b0e1c421bf1ce2b5cd186817e1fe08d58b51ca1a9b1466a6e5559349f" },
        PinFile { rel: "internal/a2minix/import.go", sha: "30c0926bb27faae25ed63ad574bb0c6d3f81dade464eb1ec81582cdb8eeb845a" },
        PinFile { rel: "internal/a2minix/import_po.go", sha: "dea32dd9939fb2a2d5325cb093901933c38539bf84a6fd11f3e60caf3dbe780f" },
        PinFile { rel: "internal/a2minix/minix.go", sha: "e66268bc83b218a694cd00897c9412f00a18f53665dd7da97c06575b82542d95" },
        PinFile { rel: "internal/a2minix/populate.go", sha: "7ae850e9db95d269c1688bd6cbe34fb724311ba1b2a4880a8b59f797822a4796" },
        PinFile { rel: "internal/a2minix/writeops.go", sha: "d60584bf90088055d56b34e68cbe78903ce9b5fa1e0500e18620026803904ad7" },
        PinFile { rel: "internal/prodos/prodos.go", sha: "783fa2f669250869264e35d42652942afe6d5879e684c2e023700709b9424f0a" },
    ]
}
fn dmf_cands() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_DMF_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1211")); }
    cands.push(root);
    cands
}
pub fn dmf_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&dmf_cands(), DMF_REV, &dmf_files())
}
pub fn dmf_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/df_core.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/df_core.h")).unwrap_or_default()) == "ea467a8ac6203d11d0cf3e6617221b50dc9b7ca469d0173652262e3caccc1812"),
        ("apps/maux/fsck_core.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/fsck_core.h")).unwrap_or_default()) == "901b3006c4b1137c76e37fa88159718f02f73e20e38c5393c74a86a7074ac97a"),
        ("sdk/maux/include/tinyfmt.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("sdk/maux/include/tinyfmt.h")).unwrap_or_default()) == "67f39804f29ff8fe72afd887e5c1a6598cd5f29c1ccdabe6a9bf02990730bc1a"),
        ("apps/maux/rc_conf.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/rc_conf.h")).unwrap_or_default()) == "3f660ab56d61289c89363d569f9f09ee8162a8283ab015881c103209d10ce5b0"),
        ("apps/maux/fsck.c sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/fsck.c")).unwrap_or_default()) == "04e12ed8b7befa836fd61d26b91627024c8b882f36bef5917b979564af641bfb"),
    ]
}

/// The pinned files the harness compiles (read-only copies).
const PINNED: [&str; 5] = [
    "apps/maux/df_core.h",
    "apps/maux/fsck_core.h",
    "sdk/maux/include/tinyfmt.h",
    "apps/maux/rc_conf.h",
    "apps/maux/fsck.c",
];

// ---- the reference specification ----

fn rc_trim(s: &[u8]) -> &[u8] {
    let mut a = 0usize;
    let mut b = s.len();
    while a < b && (s[a] == b' ' || s[a] == b'\t') {
        a += 1;
    }
    while b > a && (s[b - 1] == b' ' || s[b - 1] == b'\t' || s[b - 1] == b'\r' || s[b - 1] == b'\n')
    {
        b -= 1;
    }
    &s[a..b]
}

fn rc_ieq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b.iter()).all(|(x, y)| x.eq_ignore_ascii_case(y))
}

fn rc_bool(v: &[u8]) -> i32 {
    if rc_ieq(v, b"yes") || rc_ieq(v, b"1") || rc_ieq(v, b"true") || rc_ieq(v, b"on") {
        return 1;
    }
    if rc_ieq(v, b"no") || rc_ieq(v, b"0") || rc_ieq(v, b"false") || rc_ieq(v, b"off") {
        return 0;
    }
    -1
}

/// The parsed FSCK fields of one `/etc/rc.conf` text, with the
/// `rc_conf_parse` subset the FSCK keys use (`-1` is a parse error; the
/// fields hold whatever was set before the failing line).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct RefConf {
    pub rc: i64,
    pub on_dirty: bool,
    pub auto_repair: bool,
    pub image: Vec<u8>,
}

pub fn ref_parse_conf(text: &[u8]) -> RefConf {
    let mut c = RefConf {
        rc: 0,
        on_dirty: false,
        auto_repair: false,
        image: b"/mnt/MINIX".to_vec(),
    };
    let mut p = 0usize;
    while p < text.len() {
        let nl = text[p..].iter().position(|&b| b == b'\n');
        let (line_raw, next) = match nl {
            Some(i) => (&text[p..p + i], p + i + 1),
            None => (&text[p..], text.len()),
        };
        p = next;
        if line_raw.len() >= RC_LINE_MAX {
            c.rc = -1;
            return c;
        }
        let mut line = line_raw.to_vec();
        if let Some(h) = line.iter().position(|&b| b == b'#') {
            line.truncate(h);
        }
        let line = rc_trim(&line).to_vec();
        if line.is_empty() {
            continue;
        }
        let eq = match line.iter().position(|&b| b == b'=') {
            Some(e) => e,
            None => {
                c.rc = -1;
                return c;
            }
        };
        let key = rc_trim(&line[..eq]).to_vec();
        let mut val = rc_trim(&line[eq + 1..]).to_vec();
        if val.len() >= 2
            && ((val[0] == b'"' && val[val.len() - 1] == b'"')
                || (val[0] == b'\'' && val[val.len() - 1] == b'\''))
        {
            val = val[1..val.len() - 1].to_vec();
        }
        if rc_ieq(&key, b"FSCK_ON_DIRTY") {
            let b = rc_bool(&val);
            if b < 0 {
                c.rc = -1;
                return c;
            }
            c.on_dirty = b == 1;
        } else if rc_ieq(&key, b"FSCK_AUTO_REPAIR") {
            let b = rc_bool(&val);
            if b < 0 {
                c.rc = -1;
                return c;
            }
            c.auto_repair = b == 1;
        } else if rc_ieq(&key, b"FSCK_IMAGE") {
            if val.len() >= RC_HOST_MAX {
                c.rc = -1;
                return c;
            }
            c.image = val;
        }
        // other keys: unknown for this slice, ignored as rc_conf.h does
    }
    c
}

/// The image state the reference tracks (class fields only).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RefImg {
    pub len: u32,
    pub magic: u16,
    pub state: u16,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DmfClass {
    Clean,
    Dirty,
    BadMagic,
    Short,
}

pub fn class_of(img: &RefImg) -> DmfClass {
    if img.len < DMF_SB_END {
        DmfClass::Short
    } else if img.magic != MINIX_MAGIC {
        DmfClass::BadMagic
    } else if img.state != MINIX_VALID_FS {
        DmfClass::Dirty
    } else {
        DmfClass::Clean
    }
}

fn fsck_rc(cls: DmfClass, repair: bool) -> i64 {
    match cls {
        DmfClass::Clean => 0,
        DmfClass::Dirty => {
            if repair {
                1
            } else {
                4
            }
        }
        DmfClass::BadMagic => 4,
        DmfClass::Short => 8,
    }
}

/// One predicted `service fsck` run.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RefRun {
    pub spawn: bool,
    pub argv: Vec<Vec<u8>>,
    pub fsck_rc: i64,
    pub rc: i64,
    pub out: Vec<u8>,
    pub err: Vec<u8>,
    /// Byte offsets the run may legitimately change.
    pub allowed: Vec<u32>,
    /// Expected `S` fields after the run (`None` when the image is short).
    pub magic: Option<u16>,
    pub state: Option<u16>,
    pub len: u32,
    /// This run performed the authorized dirty-state repair.
    pub repaired: bool,
}

fn ref_run(conf: &RefConf, img: &mut RefImg) -> RefRun {
    if !conf.on_dirty {
        return RefRun {
            spawn: false,
            argv: Vec::new(),
            fsck_rc: 0,
            rc: 0,
            out: Vec::new(),
            err: Vec::new(),
            allowed: Vec::new(),
            magic: if img.len >= DMF_MAGIC_OFF + 2 { Some(img.magic) } else { None },
            state: if img.len >= 1044 { Some(img.state) } else { None },
            len: img.len,
            repaired: false,
        };
    }
    if conf.image.is_empty() {
        return RefRun {
            spawn: false,
            argv: Vec::new(),
            fsck_rc: 0,
            rc: 2,
            out: Vec::new(),
            err: b"fsck: FSCK_IMAGE is not set\n".to_vec(),
            allowed: Vec::new(),
            magic: if img.len >= DMF_MAGIC_OFF + 2 { Some(img.magic) } else { None },
            state: if img.len >= 1044 { Some(img.state) } else { None },
            len: img.len,
            repaired: false,
        };
    }
    let cls = class_of(img);
    let repair = conf.auto_repair;
    let frc = fsck_rc(cls, repair);
    let (rc, out, err): (i64, Vec<u8>, Vec<u8>) = match frc {
        0 => (
            0,
            [b"fsck: ".as_ref(), &conf.image, b" is clean\n"].concat(),
            Vec::new(),
        ),
        1 => (
            0,
            [b"fsck: ".as_ref(), &conf.image, b" repaired\n"].concat(),
            Vec::new(),
        ),
        other => (
            if other == 4 { 1 } else { 2 },
            Vec::new(),
            [
                b"fsck: ".as_ref(),
                &conf.image,
                format!(": status {other}\n").as_bytes(),
            ]
            .concat(),
        ),
    };
    let repaired = repair && cls == DmfClass::Dirty;
    let allowed: Vec<u32> = if repaired {
        vec![DMF_STATE_OFF, DMF_STATE_OFF + 1]
    } else {
        Vec::new()
    };
    if repaired {
        img.state = MINIX_VALID_FS;
    }
    let mut argv = vec![b"/bin/fsck".to_vec()];
    if repair {
        argv.push(b"-p".to_vec());
    }
    argv.push(conf.image.clone());
    RefRun {
        spawn: true,
        argv,
        fsck_rc: frc,
        rc,
        out,
        err,
        allowed,
        magic: if img.len >= DMF_MAGIC_OFF + 2 { Some(img.magic) } else { None },
        state: if img.len >= 1044 { Some(img.state) } else { None },
        len: img.len,
        repaired,
    }
}

/// One reference event, in script order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum RefEvent {
    Conf(RefConf),
    Run(RefRun),
}

/// Replay the script through the reference specification. The base
/// fixture fields (magic 0x2478, state 1, length) are pinned.
pub fn ref_replay(case: &DmfCase, base_len: u32) -> Vec<RefEvent> {
    let mut img = RefImg { len: base_len, magic: MINIX_MAGIC, state: MINIX_VALID_FS };
    let mut conf = RefConf {
        rc: 0,
        on_dirty: false,
        auto_repair: false,
        image: b"/mnt/MINIX".to_vec(),
    };
    let mut ev = Vec::new();
    for op in &case.ops {
        match op {
            DmfOp::Conf { text } => {
                conf = ref_parse_conf(text.as_bytes());
                ev.push(RefEvent::Conf(conf.clone()));
            }
            DmfOp::SetState(v) => {
                if img.len >= DMF_STATE_OFF + 2 {
                    img.state = *v;
                }
            }
            DmfOp::SetMagic(v) => {
                if img.len >= DMF_MAGIC_OFF + 2 {
                    img.magic = *v;
                }
            }
            DmfOp::Truncate(l) => img.len = *l,
            DmfOp::Poke { .. } => {}
            DmfOp::Reset => {
                img.len = base_len;
                img.magic = MINIX_MAGIC;
                img.state = MINIX_VALID_FS;
            }
            DmfOp::Run => {
                let r = ref_run(&conf, &mut img);
                ev.push(RefEvent::Run(r));
            }
        }
    }
    ev
}

// ---- the fixture and the harness ----

/// Build (once per process) the pinned a2minix host tool and a minimal
/// clean Minix v2 fixture. `$A2_DMF_BASE` overrides the fixture path.
pub fn base_image() -> Result<PathBuf, String> {
    static BASE: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    BASE.get_or_init(build_base).as_ref().map(|p| p.clone()).map_err(|e| e.clone())
}

fn go_bin() -> String {
    std::env::var("A2_GO").unwrap_or_else(|_| "go".to_string())
}

fn build_base() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_DMF_BASE") {
        let p = PathBuf::from(p);
        if p.exists() {
            return Ok(p);
        }
        return Err(format!("A2_DMF_BASE={} does not exist", p.display()));
    }
    // Serialize fixture construction within this process and key the
    // fixture dir by pid: rock-parallel runs several binaries (and
    // threads) at once, and a shared fixed path races on the go-build
    // rename (A2-3629).
    static FIXTURE_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
    let _guard = FIXTURE_LOCK.lock().unwrap_or_else(|e| e.into_inner());
    let tree = dmf_tree()?;
    let dir = crate::tmp::track_path(
        std::env::temp_dir().join(format!("a2-ephyra-dmf-fixture-{}", std::process::id())),
    );
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let a2m = dir.join("a2minix");
    if !a2m.exists() {
        let tmp = dir.join(format!("a2minix.tmp.{}", std::process::id()));
        let st = Command::new(go_bin())
            .arg("build")
            .arg("-o")
            .arg(&tmp)
            .arg("./cmd/a2minix")
            .current_dir(&tree)
            .env("GOFLAGS", "-buildvcs=false")
            .env("GOPROXY", "off")
            .env("GOCACHE", dir.join("gocache"))
            .output()
            .map_err(|e| format!("spawn go: {e}"))?;
        if !st.status.success() {
            return Err(format!(
                "go build a2minix failed: {}",
                String::from_utf8_lossy(&st.stderr)
            ));
        }
        std::fs::rename(&tmp, &a2m).map_err(|e| format!("rename a2minix: {e}"))?;
    }
    let base = dir.join("base.minix");
    if !base.exists() {
        let tmp = dir.join(format!("base.tmp.{}", std::process::id()));
        let st = Command::new(&a2m)
            .args(["mkfs", "-2", "-n", "30", "-i", "16", "-z", "32"])
            .arg(&tmp)
            .output()
            .map_err(|e| format!("spawn mkfs: {e}"))?;
        if !st.status.success() {
            return Err(format!(
                "mkfs failed: {}",
                String::from_utf8_lossy(&st.stderr)
            ));
        }
        std::fs::rename(&tmp, &base).map_err(|e| format!("rename base: {e}"))?;
    }
    let len = std::fs::metadata(&base)
        .map_err(|e| format!("stat {}: {e}", base.display()))?
        .len();
    if len < DMF_SB_END as u64 {
        return Err(format!("base image is only {len} bytes"));
    }
    Ok(base)
}

/// `cmd_fsck` extracted verbatim from the pinned `service.c`.
fn extract_cmd_fsck(text: &str) -> Result<String, String> {
    let start = text
        .find("static int cmd_fsck(const struct rc_conf *c)")
        .ok_or("cmd_fsck not found in service.c")?;
    let rest = &text[start..];
    let mut depth = 0i32;
    let mut end = None;
    for (i, ch) in rest.char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    end = Some(i + 1);
                    break;
                }
            }
            _ => {}
        }
    }
    let f = &rest[..end.ok_or("unbalanced cmd_fsck braces")?];
    for anchor in [
        "run_wait(av[0], av)",
        "av[1] = (char *)\"-p\";",
        "fsck_auto_repair",
        "return st == 4 ? 1 : 2;",
    ] {
        if !f.contains(anchor) {
            return Err(format!("cmd_fsck anchor {anchor:?} missing"));
        }
    }
    Ok(f.to_string())
}

const HARNESS_C: &str = r#"/* A2-1226 dirty_mount_fsck harness: the pinned rc.conf parser, the
 * cmd_fsck() text extracted from service.c, and the pinned guest fsck.c
 * (main renamed) over an image file. run_wait() calls the fsck CLI and
 * records its exit status; the service's stdout/stderr are captured per
 * run. Records per run: F fsck-rc, A spawn argv, O service rc, P stdout,
 * E stderr, D image byte diff, S superblock fields. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rc_conf.h"

int fsck_cli_main(int argc, char **argv);

#define DMF_IMG_MAX (524288u)
static unsigned char img[DMF_IMG_MAX];
static unsigned char prev[DMF_IMG_MAX];
static unsigned img_len;
static struct rc_conf g_conf;

static int spawned, fsck_rc_last, argv_argc;
static char argv_rec[6][512];

static unsigned rd16(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static void wr16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
}

static int run_wait(const char *path, char *const argv[])
{
    int i, s1, s2, dn, argc2;
    char host_img[1024];
    char *av2[6];
    const char *env_img = getenv("A2_DMF_IMG");
    (void)path;
    argv_argc = 0;
    for (i = 0; argv[i] && i < 6; i++) {
        snprintf(argv_rec[i], sizeof argv_rec[i], "%s", argv[i]);
        av2[i] = argv_rec[i];
        argv_argc++;
    }
    av2[argv_argc] = NULL;
    /* The guest names /mnt/MINIX; this harness runs the same CLI over the
     * image file. The recorded argv keeps the policy's own path. */
    snprintf(host_img, sizeof host_img, "%s", env_img ? env_img : "/mnt/MINIX");
    argc2 = argv_argc;
    if (argc2 > 0)
        av2[argc2 - 1] = host_img;
    fflush(NULL);
    s1 = dup(1);
    s2 = dup(2);
    dn = open("/dev/null", O_WRONLY);
    if (dn >= 0) {
        dup2(dn, 1);
        dup2(dn, 2);
        close(dn);
    }
    fsck_rc_last = fsck_cli_main(argc2, av2);
    fflush(NULL);
    dup2(s1, 1);
    dup2(s2, 2);
    close(s1);
    close(s2);
    spawned = 1;
    return fsck_rc_last;
}

/* --- cmd_fsck(), extracted verbatim from apps/maux/service.c --- */
CMD_FSCK_PLACEHOLDER

static void phex(const unsigned char *b, unsigned n)
{
    unsigned i;
    if (n == 0) {
        printf("-");
        return;
    }
    for (i = 0; i < n; i++)
        printf("%02x", b[i]);
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_to_bytes(const char *s, unsigned char *out, unsigned cap)
{
    unsigned n = 0;
    while (s[0] && s[1]) {
        int hi = hexval((unsigned char)s[0]), lo = hexval((unsigned char)s[1]);
        if (hi < 0 || lo < 0 || n >= cap)
            return -1;
        out[n++] = (unsigned char)((hi << 4) | lo);
        s += 2;
    }
    return s[0] ? -1 : (int)n;
}

static FILE *cap_out, *cap_err;
static unsigned char cap_out_buf[65536], cap_err_buf[65536];
static unsigned cap_out_len, cap_err_len;

static unsigned slurp(FILE *f, unsigned char *buf, unsigned cap)
{
    long n;
    if (!f)
        return 0;
    rewind(f);
    n = (long)fread(buf, 1, cap, f);
    return n > 0 ? (unsigned)n : 0;
}

static int do_run(void)
{
    int rc, s1, s2;
    cap_out = tmpfile();
    cap_err = tmpfile();
    fflush(NULL);
    s1 = dup(1);
    s2 = dup(2);
    dup2(fileno(cap_out), 1);
    dup2(fileno(cap_err), 2);
    spawned = 0;
    argv_argc = 0;
    rc = cmd_fsck(&g_conf);
    fflush(NULL);
    dup2(s1, 1);
    dup2(s2, 2);
    close(s1);
    close(s2);
    cap_out_len = slurp(cap_out, cap_out_buf, sizeof cap_out_buf);
    cap_err_len = slurp(cap_err, cap_err_buf, sizeof cap_err_buf);
    fclose(cap_out);
    fclose(cap_err);
    return rc;
}

static void materialize(void)
{
    const char *p = getenv("A2_DMF_IMG");
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    unsigned done = 0;
    if (fd < 0) {
        printf("E img\n");
        exit(2);
    }
    while (done < img_len) {
        ssize_t w = write(fd, img + done, img_len - done);
        if (w <= 0) {
            printf("E img\n");
            exit(2);
        }
        done += (unsigned)w;
    }
    close(fd);
}

static void readback(void)
{
    const char *p = getenv("A2_DMF_IMG");
    int fd = open(p, O_RDONLY);
    ssize_t n;
    if (fd < 0) {
        printf("E img\n");
        exit(2);
    }
    n = read(fd, img, sizeof img);
    close(fd);
    if (n < 0) {
        printf("E img\n");
        exit(2);
    }
    img_len = (unsigned)n;
}

static void load_base(void)
{
    const char *p = getenv("A2_DMF_BASE");
    int fd = open(p, O_RDONLY);
    ssize_t n;
    if (fd < 0) {
        printf("E base\n");
        exit(2);
    }
    n = read(fd, img, sizeof img);
    close(fd);
    if (n <= 0) {
        printf("E base\n");
        exit(2);
    }
    img_len = (unsigned)n;
}

static void emit_run(int rc, unsigned prev_len)
{
    unsigned i, total = 0, shown = 0;
    printf("F ");
    if (spawned)
        printf("%d", fsck_rc_last);
    else
        printf("-");
    printf("\n");
    printf("A ");
    if (spawned) {
        printf("%d", argv_argc);
        for (i = 0; (int)i < argv_argc; i++) {
            printf(" ");
            phex((const unsigned char *)argv_rec[i], (unsigned)strlen(argv_rec[i]));
        }
    } else {
        printf("-");
    }
    printf("\n");
    printf("O %d\n", rc);
    printf("P ");
    phex(cap_out_buf, cap_out_len);
    printf("\n");
    printf("E ");
    phex(cap_err_buf, cap_err_len);
    printf("\n");
    for (i = 0; i < img_len && i < prev_len; i++)
        if (img[i] != prev[i])
            total++;
    if (img_len != prev_len)
        total += img_len > prev_len ? img_len - prev_len : prev_len - img_len;
    printf("D %u", total);
    for (i = 0; i < img_len && shown < 64; i++)
        if (i >= prev_len || img[i] != prev[i]) {
            printf(" %x:%02x", i, img[i]);
            shown++;
        }
    printf("\n");
    printf("S ");
    if (img_len >= 1044)
        printf("%u %u %u", rd16(img + 1040), rd16(img + 1042), img_len);
    else if (img_len >= 1042)
        printf("%u - %u", rd16(img + 1040), img_len);
    else
        printf("- - %u", img_len);
    printf("\n");
}

int main(void)
{
    static char line[65536];
    static unsigned char text[4096];

    load_base();
    rc_conf_defaults(&g_conf);
    while (fgets(line, (int)sizeof line, stdin)) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = '\0';
        if (line[0] == 'C' && line[1] == 'F') {
            int n, rc;
            if (hex_to_bytes(line + 3, text, sizeof text - 1) < 0) {
                printf("E proto\n");
                return 2;
            }
            n = hex_to_bytes(line + 3, text, sizeof text - 1);
            text[n] = '\0';
            rc = rc_conf_parse((const char *)text, &g_conf);
            printf("C %d %d %d ", rc, g_conf.fsck_on_dirty, g_conf.fsck_auto_repair);
            phex((const unsigned char *)g_conf.fsck_image, (unsigned)strlen(g_conf.fsck_image));
            printf("\n");
        } else if (line[0] == 'S' && line[1] == 'S') {
            unsigned v = (unsigned)strtoul(line + 3, NULL, 10);
            if (img_len >= 1044)
                wr16(img + 1042, v);
        } else if (line[0] == 'S' && line[1] == 'M') {
            unsigned v = (unsigned)strtoul(line + 3, NULL, 10);
            if (img_len >= 1042)
                wr16(img + 1040, v);
        } else if (line[0] == 'T' && line[1] == 'R') {
            img_len = (unsigned)strtoul(line + 3, NULL, 10);
        } else if (line[0] == 'P' && line[1] == 'K') {
            unsigned off = 0, val = 0;
            if (sscanf(line + 3, "%u %u", &off, &val) == 2 && off < img_len)
                img[off] = (unsigned char)val;
        } else if (line[0] == 'R' && line[1] == 'S') {
            load_base();
        } else if (line[0] == 'R' && line[1] == 'U') {
            unsigned prev_len = img_len;
            memcpy(prev, img, img_len);
            materialize();
            {
                int rc = do_run();
                readback();
                emit_run(rc, prev_len);
            }
        } else if (!strcmp(line, "DONE")) {
            break;
        } else {
            printf("E proto\n");
            return 2;
        }
        fflush(stdout);
    }
    return 0;
}
"#;

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum DmfMode {
    Clean,
    /// The checker no longer treats `s_state != 1` as a fault.
    StateClean,
    /// `cmd_fsck` always preens, even when `FSCK_AUTO_REPAIR=0`.
    AlwaysPreen,
    /// The repair's post-check no longer fails closed: s_state is marked
    /// clean even when unrepairable faults remain.
    UnfixDropped,
    /// `no` is no longer a recognized rc.conf boolean.
    NoBool,
}

const STATE_NEEDLE: &str = "\
    if (c->sb.state != 1)
        fc_fault(c, FSCK_F_STATE);";
const STATE_REPL: &str = "\
    if (0)
        fc_fault(c, FSCK_F_STATE); /* A2-1226 mutation: dirty means clean */";

const UNFIX_PRE_NEEDLE: &str = "\
    if (first.mask & ~(unsigned long)FSCK_REPAIRABLE_MASK)
        return FSCK_RC_UNFIX;             /* fail closed: zero writes */";
const UNFIX_PRE_REPL: &str = "\
    /* A2-1226 mutation: the pre-repair fail-closed check is disabled */";
const UNFIX_POST_NEEDLE: &str = "\
    if (again.mask & ~(unsigned long)FSCK_F_STATE) {
        *out = again;
        return FSCK_RC_UNFIX;             /* repairs applied but not clean; never mark VALID */
    }";
const UNFIX_POST_REPL: &str = "\
    /* A2-1226 mutation: the post-repair fail-closed check is disabled */";

const NOBOOL_NEEDLE: &str = "\
    if (rc_ieq(v, \"no\") || rc_ieq(v, \"0\") || rc_ieq(v, \"false\") || rc_ieq(v, \"off\"))";
const NOBOOL_REPL: &str = "\
    if (rc_ieq(v, \"0\") || rc_ieq(v, \"false\") || rc_ieq(v, \"off\"))";

const PREEN_NEEDLE: &str = "\
    if (c->fsck_auto_repair) {";
const PREEN_REPL: &str = "\
    if (1) { /* A2-1226 mutation: always preen */";

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn build_dir(mode: DmfMode) -> PathBuf {
    let tag = match mode {
        DmfMode::Clean => "clean",
        DmfMode::StateClean => "state-clean",
        DmfMode::AlwaysPreen => "always-preen",
        DmfMode::UnfixDropped => "unfix-dropped",
        DmfMode::NoBool => "no-bool",
    };
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-dmf-{}-{tag}", std::process::id())))
}

fn build_exe(mode: DmfMode) -> Result<PathBuf, String> {
    let tree = dmf_tree()?;
    let svc = std::fs::read_to_string(tree.join("apps/maux/service.c"))
        .map_err(|e| format!("read service.c: {e}"))?;
    let cmd_fsck = extract_cmd_fsck(&svc)?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    for f in PINNED {
        let text = std::fs::read_to_string(tree.join(f))
            .map_err(|e| format!("read {f}: {e}"))?;
        let text = match (mode, f) {
            (DmfMode::StateClean, "apps/maux/fsck_core.h") => {
                patch(&text, STATE_NEEDLE, STATE_REPL, "StateClean")?
            }
            (DmfMode::UnfixDropped, "apps/maux/fsck_core.h") => {
                let t = patch(&text, UNFIX_PRE_NEEDLE, UNFIX_PRE_REPL, "UnfixDropped-pre")?;
                patch(&t, UNFIX_POST_NEEDLE, UNFIX_POST_REPL, "UnfixDropped-post")?
            }
            (DmfMode::NoBool, "apps/maux/rc_conf.h") => {
                patch(&text, NOBOOL_NEEDLE, NOBOOL_REPL, "NoBool")?
            }
            _ => text,
        };
        let name = Path::new(f).file_name().ok_or("bad pinned path")?;
        std::fs::write(dir.join(name), text).map_err(|e| format!("write {f}: {e}"))?;
    }
    let cmd = match mode {
        DmfMode::AlwaysPreen => patch(&cmd_fsck, PREEN_NEEDLE, PREEN_REPL, "AlwaysPreen")?,
        _ => cmd_fsck,
    };
    let src = HARNESS_C.replace("CMD_FSCK_PLACEHOLDER", &cmd);
    std::fs::write(dir.join("dmf_harness.c"), src)
        .map_err(|e| format!("write harness: {e}"))?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let flags = [
        "-std=c99",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-O2",
        "-D_POSIX_C_SOURCE=200809L",
        "-D_DEFAULT_SOURCE",
    ];
    // rc_conf.h defines the whole registry; only the fsck path is used here.
    let harness_flags = [
        "-std=c99",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wno-unused-function",
        "-O2",
        "-D_POSIX_C_SOURCE=200809L",
        "-D_DEFAULT_SOURCE",
    ];
    let obj = dir.join("fsck_cli.o");
    let st = Command::new(&gcc)
        .args(flags)
        .arg("-I")
        .arg(&dir)
        .arg("-Dmain=fsck_cli_main")
        .arg("-c")
        .arg(dir.join("fsck.c"))
        .arg("-o")
        .arg(&obj)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc fsck.c failed: {}",
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    let exe = dir.join("dmf");
    let st = Command::new(&gcc)
        .args(harness_flags)
        .arg("-I")
        .arg(&dir)
        .arg(dir.join("dmf_harness.c"))
        .arg(&obj)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc dmf harness failed: {}",
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: DmfMode) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 5] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    let i = match mode {
        DmfMode::Clean => 0,
        DmfMode::StateClean => 1,
        DmfMode::AlwaysPreen => 2,
        DmfMode::UnfixDropped => 3,
        DmfMode::NoBool => 4,
    };
    S[i].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

fn work_dir() -> Result<PathBuf, String> {
    static SEQ: AtomicUsize = AtomicUsize::new(0);
    let n = SEQ.fetch_add(1, Ordering::Relaxed);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-dmf-work-{}-{n}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    Ok(dir)
}

fn hexs(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn render_script(case: &DmfCase) -> String {
    let mut s = String::new();
    for op in &case.ops {
        match op {
            DmfOp::Conf { text } => s.push_str(&format!("CF {}\n", hexs(text.as_bytes()))),
            DmfOp::SetState(v) => s.push_str(&format!("SS {v}\n")),
            DmfOp::SetMagic(v) => s.push_str(&format!("SM {v}\n")),
            DmfOp::Truncate(l) => s.push_str(&format!("TR {l}\n")),
            DmfOp::Poke { off, val } => s.push_str(&format!("PK {off} {val}\n")),
            DmfOp::Reset => s.push_str("RS\n"),
            DmfOp::Run => s.push_str("RUN\n"),
        }
    }
    s.push_str("DONE\n");
    s
}

fn run_script(exe: &Path, script: &str, base: &Path, img: &Path) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .env("A2_DMF_BASE", base)
        .env("A2_DMF_IMG", img)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn dmf harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write dmf harness: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("wait dmf harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "dmf harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(out.stdout)
}

fn num<T: std::str::FromStr>(s: &str) -> Result<T, String> {
    s.parse::<T>().map_err(|_| format!("bad number {s:?}"))
}

fn unhex(s: &str) -> Result<Vec<u8>, String> {
    if s == "-" {
        return Ok(Vec::new());
    }
    if s.len() % 2 != 0 {
        return Err(format!("odd hex {s:?}"));
    }
    (0..s.len() / 2)
        .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).map_err(|_| format!("bad hex {s:?}")))
        .collect()
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CCnf {
    pub rc: i64,
    pub on: bool,
    pub auto_repair: bool,
    pub image: Vec<u8>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CRun {
    pub fsck: Option<i64>,
    pub argv: Option<Vec<Vec<u8>>>,
    pub rc: i64,
    pub out: Vec<u8>,
    pub err: Vec<u8>,
    pub total: u64,
    pub changed: Vec<(u32, u8)>,
    pub magic: Option<u16>,
    pub state: Option<u16>,
    pub len: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum CEvent {
    Conf(CCnf),
    Run(CRun),
}

pub fn parse_output(text: &str) -> Result<Vec<CEvent>, String> {
    let lines: Vec<&str> = text.lines().filter(|l| !l.trim().is_empty()).collect();
    let mut i = 0usize;
    let mut ev = Vec::new();
    while i < lines.len() {
        let f: Vec<&str> = lines[i].split_whitespace().collect();
        match f.first().copied() {
            Some("C") if f.len() == 5 => {
                ev.push(CEvent::Conf(CCnf {
                    rc: num(f[1])?,
                    on: num::<i64>(f[2])? != 0,
                    auto_repair: num::<i64>(f[3])? != 0,
                    image: unhex(f[4])?,
                }));
                i += 1;
            }
            Some("F") => {
                if i + 6 >= lines.len() {
                    return Err("truncated run records".into());
                }
                let fsck = if f.len() == 2 && f[1] != "-" {
                    Some(num(f[1])?)
                } else {
                    None
                };
                let a: Vec<&str> = lines[i + 1].split_whitespace().collect();
                let argv = if a.first() == Some(&"A") && a.len() >= 2 && a[1] != "-" {
                    let n: usize = num(a[1])?;
                    let mut v = Vec::new();
                    for k in 0..n {
                        v.push(unhex(a.get(2 + k).copied().ok_or("argv short")?)?);
                    }
                    Some(v)
                } else {
                    None
                };
                let o: Vec<&str> = lines[i + 2].split_whitespace().collect();
                if o.first() != Some(&"O") || o.len() != 2 {
                    return Err(format!("bad O record {:?}", lines[i + 2]));
                }
                let p: Vec<&str> = lines[i + 3].split_whitespace().collect();
                let e: Vec<&str> = lines[i + 4].split_whitespace().collect();
                let d: Vec<&str> = lines[i + 5].split_whitespace().collect();
                let s: Vec<&str> = lines[i + 6].split_whitespace().collect();
                if p.first() != Some(&"P") || e.first() != Some(&"E") || d.first() != Some(&"D") || s.first() != Some(&"S") {
                    return Err("bad run record order".into());
                }
                let total: u64 = num(d.get(1).copied().unwrap_or("0"))?;
                let mut changed = Vec::new();
                for tok in d.iter().skip(2) {
                    let mut it = tok.split(':');
                    let off = u32::from_str_radix(it.next().ok_or("bad D offset")?, 16)
                        .map_err(|_| "bad D offset")?;
                    let val = u8::from_str_radix(it.next().ok_or("bad D val")?, 16)
                        .map_err(|_| "bad D val")?;
                    changed.push((off, val));
                }
                let magic = if s.get(1) != Some(&"-") {
                    Some(num(s.get(1).copied().ok_or("S short")?)?)
                } else {
                    None
                };
                let state = if s.get(2) != Some(&"-") {
                    Some(num(s.get(2).copied().ok_or("S short")?)?)
                } else {
                    None
                };
                let len = num(s.get(3).copied().ok_or("S short")?)?;
                ev.push(CEvent::Run(CRun {
                    fsck,
                    argv,
                    rc: num(o[1])?,
                    out: unhex(p.get(1).copied().unwrap_or("-"))?,
                    err: unhex(e.get(1).copied().unwrap_or("-"))?,
                    total,
                    changed,
                    magic,
                    state,
                    len,
                }));
                i += 7;
            }
            _ => return Err(format!("harness protocol error {:?}", lines[i])),
        }
    }
    Ok(ev)
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct DmfChecks {
    pub conf_ok: bool,
    pub argv_ok: bool,
    pub guard_ok: bool,
    pub fsckrc_ok: bool,
    pub rc_ok: bool,
    pub out_ok: bool,
    pub state_ok: bool,
    pub idem_ok: bool,
    pub replay_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct DmfResult {
    pub checks: DmfChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub runs: usize,
    pub confs: usize,
    pub records: usize,
}

/// Differential run: the pinned policy and checker vs the reference spec.
pub fn run_dmf(case: &DmfCase, mode: DmfMode) -> Result<DmfResult, String> {
    if !case.in_support() {
        return Err("dirty_mount_fsck case out of support".into());
    }
    let exe = exe(mode)?;
    let base = base_image()?;
    let base_len = std::fs::metadata(&base)
        .map_err(|e| format!("stat base: {e}"))?
        .len() as u32;
    let work = work_dir()?;
    let img = work.join("img.minix");
    let script = render_script(case);
    let out1 = run_script(exe, &script, &base, &img)?;
    let out2 = run_script(exe, &script, &base, &img)?;
    let replay_ok = out1 == out2;
    let text = String::from_utf8_lossy(&out1);
    if text.contains("E proto") || text.contains("E base") || text.contains("E img") {
        return Err("dmf harness protocol error".into());
    }
    let c_ev = parse_output(&text)?;
    let r_ev = ref_replay(case, base_len);
    let mut conf_ok = c_ev.len() == r_ev.len();
    let mut argv_ok = conf_ok;
    let mut guard_ok = conf_ok;
    let mut fsckrc_ok = conf_ok;
    let mut rc_ok = conf_ok;
    let mut out_ok = conf_ok;
    let mut state_ok = conf_ok;
    let mut idem_ok = true;
    let mut runs = 0usize;
    let mut confs = 0usize;
    if conf_ok {
        for (i, (c, r)) in c_ev.iter().zip(r_ev.iter()).enumerate() {
            match (c, r) {
                (CEvent::Conf(cc), RefEvent::Conf(rcf)) => {
                    confs += 1;
                    if cc.rc != rcf.rc
                        || cc.on != rcf.on_dirty
                        || cc.auto_repair != rcf.auto_repair
                        || cc.image != rcf.image
                    {
                        conf_ok = false;
                    }
                }
                (CEvent::Run(cr), RefEvent::Run(rr)) => {
                    runs += 1;
                    let want_argv = if rr.spawn { Some(rr.argv.clone()) } else { None };
                    if cr.argv != want_argv {
                        argv_ok = false;
                    }
                    if cr.total > rr.allowed.len() as u64
                        || cr.changed.iter().any(|(off, _)| !rr.allowed.contains(off))
                    {
                        guard_ok = false;
                    }
                    let want_fsck = if rr.spawn { Some(rr.fsck_rc) } else { None };
                    if cr.fsck != want_fsck {
                        fsckrc_ok = false;
                    }
                    if cr.rc != rr.rc {
                        rc_ok = false;
                    }
                    if cr.out != rr.out || cr.err != rr.err {
                        out_ok = false;
                    }
                    if cr.magic != rr.magic || cr.state != rr.state || cr.len != rr.len {
                        state_ok = false;
                    }
                    if rr.repaired {
                        if idem_ok {
                            match (c_ev.get(i + 1), r_ev.get(i + 1)) {
                                (Some(CEvent::Run(next)), Some(RefEvent::Run(nref))) => {
                                    if next.rc != 0
                                        || next.out != nref.out
                                        || next.total != 0
                                        || next.state != Some(MINIX_VALID_FS)
                                    {
                                        idem_ok = false;
                                    }
                                }
                                _ => idem_ok = false,
                            }
                        }
                    }
                }
                _ => {
                    conf_ok = false;
                }
            }
        }
    } else {
        argv_ok = false;
        guard_ok = false;
        fsckrc_ok = false;
        rc_ok = false;
        out_ok = false;
        state_ok = false;
        idem_ok = false;
    }
    let checks = DmfChecks {
        conf_ok,
        argv_ok,
        guard_ok,
        fsckrc_ok,
        rc_ok,
        out_ok,
        state_ok,
        idem_ok,
        replay_ok,
    };
    let order: [(&str, bool); 9] = [
        ("conf", conf_ok),
        ("argv", argv_ok),
        ("guard", guard_ok),
        ("fsckrc", fsckrc_ok),
        ("rc", rc_ok),
        ("out", out_ok),
        ("state", state_ok),
        ("idem", idem_ok),
        ("replay", replay_ok),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("dmf:{n}"));
    Ok(DmfResult {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        runs,
        confs,
        records: c_ev.len(),
    })
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn diff_report(case: &DmfCase) -> Result<String, String> {
    let exe = exe(DmfMode::Clean)?;
    let base = base_image()?;
    let base_len = std::fs::metadata(&base).map_err(|e| e.to_string())?.len() as u32;
    let work = work_dir()?;
    let img = work.join("img.minix");
    let script = render_script(case);
    let out = run_script(exe, &script, &base, &img)?;
    let text = String::from_utf8_lossy(&out);
    let c_ev = parse_output(&text)?;
    let r_ev = ref_replay(case, base_len);
    let mut rep = String::new();
    for (i, (c, r)) in c_ev.iter().zip(r_ev.iter()).enumerate() {
        match (c, r) {
            (CEvent::Conf(cc), RefEvent::Conf(rcf)) => {
                if cc.rc != rcf.rc || cc.on != rcf.on_dirty || cc.auto_repair != rcf.auto_repair || cc.image != rcf.image {
                    rep.push_str(&format!("ev[{i}] conf: C={cc:?}\n  ref={rcf:?}\n"));
                }
            }
            (CEvent::Run(cr), RefEvent::Run(rr)) => {
                let mut one = |what: &str, cd: String, rd: String| {
                    rep.push_str(&format!("ev[{i}] {what}: C={cd} ref={rd}\n"));
                };
                if cr.argv != if rr.spawn { Some(rr.argv.clone()) } else { None } {
                    one("argv", format!("{:?}", cr.argv), format!("{:?}", rr.argv));
                }
                if cr.total > rr.allowed.len() as u64
                    || cr.changed.iter().any(|(o, _)| !rr.allowed.contains(o))
                {
                    one("guard", format!("total={} {:?}", cr.total, cr.changed), format!("allowed {:?}", rr.allowed));
                }
                if cr.fsck != if rr.spawn { Some(rr.fsck_rc) } else { None } {
                    one("fsckrc", format!("{:?}", cr.fsck), format!("{:?}", rr.fsck_rc));
                }
                if cr.rc != rr.rc {
                    one("rc", format!("{}", cr.rc), format!("{}", rr.rc));
                }
                if cr.out != rr.out || cr.err != rr.err {
                    one("out", format!("{:?} {:?}", String::from_utf8_lossy(&cr.out), String::from_utf8_lossy(&cr.err)), format!("{:?} {:?}", String::from_utf8_lossy(&rr.out), String::from_utf8_lossy(&rr.err)));
                }
                if cr.magic != rr.magic || cr.state != rr.state || cr.len != rr.len {
                    one("state", format!("{:?}/{:?}/{}", cr.magic, cr.state, cr.len), format!("{:?}/{:?}/{:?}", rr.magic, rr.state, rr.len));
                }
                if rep.len() > 12000 {
                    rep.push_str("... (truncated)\n");
                    break;
                }
            }
            _ => {
                rep.push_str(&format!("ev[{i}] kind mismatch\n"));
            }
        }
    }
    if c_ev.len() != r_ev.len() {
        rep.push_str(&format!("event count: C={} ref={}\n", c_ev.len(), r_ev.len()));
    }
    if rep.is_empty() {
        rep.push_str("no differences\n");
    }
    Ok(rep)
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (dirty means clean).
pub fn run_dmf_clean(case: &DmfCase, mutate: bool) -> Result<DmfResult, String> {
    run_dmf(case, if mutate { DmfMode::StateClean } else { DmfMode::Clean })
}
