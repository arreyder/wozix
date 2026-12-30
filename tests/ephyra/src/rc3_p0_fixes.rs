//! ROCK Slice 94 `rc3_p0_fixes` (A2-1496): pin the four A2-1492
//! (`6b16c194`) physical RC3 P0 fixes.
//!
//!   * `cogs_open.c` zeroes the session struct on entry, so a
//!     garbage stack `struct cogs_aq` opens cleanly instead of a false
//!     EBUSY; `cogs_port.c` leases with an `O_CREAT|O_EXCL` file and
//!     releases/breaks with `unlink`.
//!   * `0043-A2-1492-mount-cmd-byte.patch` stores the MLI command byte
//!     to `:cmd` (never `:cmd+1`) and copies Main to user aux on the
//!     MNTROW success path.
//!   * `inetd.c`/`inetd_conf.h` grow the whole-conf read buffer to
//!     `INETD_CONF_TEXT_MAX` 4096 so a service past byte 1200 is seen.
//!   * `direct.s` prints `[ OK ] CPU 65C02` with no enhanced-branch
//!     suffix.
//!
//! The cogs engine/lease drivers are generated from the pinned sources
//! (lease statements extracted verbatim) and compiled on the host; the
//! inetd driver includes the pinned header and reads the window size
//! from the pinned `main()`; the patch/banner are text-model checks.
//! Eleven mutations must all be killed with a per-mutant audit JSON.

use crate::case::Rc3Case;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const RC3_REV: &str = "6b16c194bd00a884e161c27799f5ededb28f0516";

pub const RC3_OPEN_SHA: &str = "305f08003fd14990bb18176a8fdc63df2b0206d0e6c4cbf583899be0e5c7a0dd";
pub const RC3_ASYNC_SHA: &str = "b96d57c7587e076f2491d7781d4a5edc9e5609abb1458c40314c014ac5a9f606";
pub const RC3_PORT_SHA: &str = "dc71aefbabd9c079712a1c34a7a65f4b5fb4b9aa9ee634356798ff2084f8215c";
pub const RC3_COGS_H_SHA: &str = "18816f8bb0f2054be67ad83618db46734aef033d8311ea323dd313027147bbec";
pub const RC3_COGS_PORT_H_SHA: &str = "351f1d0b596c24b52240ee16c4da99f58f03a7245f1edeafd875f978800885d0";
pub const RC3_KSTAT_H_SHA: &str = "6c433c8b5b02d99498d8f8007c495d3ebb633870c0093e69598e0a58224749e4";
pub const RC3_MAUX_H_SHA: &str = "f60a54a30c3833c931920be98e1e58bd5c63661fd26cce35c83826b61f2d978f";
pub const RC3_PATCH_SHA: &str = "47abc813626fe7ca99d7a3cefa538b0d3f2bf893e3818fbbf87b12df420e958a";
pub const RC3_INETD_SHA: &str = "839eaf6ec3f131113021a0c94b00f1d41092b8f7a264ca953abdc5980f8b6835";
pub const RC3_INETD_CONF_SHA: &str = "8f270376970c6f035a5e56de48ba1898252d76924030356c3b7c7899053887fc";
pub const RC3_DIRECT_SHA: &str = "e81389222fe4c654e3eab21b8475e6ed986a70b404007a71c8369297fd84b4d6";

const REL_OPEN: &str = "sdk/maux/common/cogs_open.c";
const REL_ASYNC: &str = "sdk/maux/common/cogs_async.c";
const REL_PORT: &str = "sdk/maux/common/cogs_port.c";
const REL_COGS_H: &str = "sdk/maux/include/cogs.h";
const REL_COGS_PORT_H: &str = "sdk/maux/include/cogs_port.h";
const REL_KSTAT_H: &str = "sdk/maux/include/kstat.h";
const REL_MAUX_H: &str = "sdk/maux/include/maux.h";
const REL_PATCH: &str = "os/maux/direct/kernel/0043-A2-1492-mount-cmd-byte.patch";
const REL_INETD: &str = "apps/maux/inetd.c";
const REL_INETD_CONF: &str = "apps/maux/inetd_conf.h";
const REL_DIRECT: &str = "os/maux/direct/direct.s";

const EBUSY: i32 = 16; // Linux errno, the host of every driver here
const ENOENT: i32 = 2;

fn rc3_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_OPEN, sha: RC3_OPEN_SHA },
        PinFile { rel: REL_ASYNC, sha: RC3_ASYNC_SHA },
        PinFile { rel: REL_PORT, sha: RC3_PORT_SHA },
        PinFile { rel: REL_COGS_H, sha: RC3_COGS_H_SHA },
        PinFile { rel: REL_COGS_PORT_H, sha: RC3_COGS_PORT_H_SHA },
        PinFile { rel: REL_KSTAT_H, sha: RC3_KSTAT_H_SHA },
        PinFile { rel: REL_MAUX_H, sha: RC3_MAUX_H_SHA },
        PinFile { rel: REL_PATCH, sha: RC3_PATCH_SHA },
        PinFile { rel: REL_INETD, sha: RC3_INETD_SHA },
        PinFile { rel: REL_INETD_CONF, sha: RC3_INETD_CONF_SHA },
        PinFile { rel: REL_DIRECT, sha: RC3_DIRECT_SHA },
    ]
}

fn rc3_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_RC3_P0_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1492"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1492 tree (env, sibling, root, git objects).
pub fn rc3_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&rc3_candidates(), RC3_REV, &rc3_files())
}

pub fn rc3_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let open = txt(REL_OPEN);
    let port = txt(REL_PORT);
    let patch = txt(REL_PATCH);
    let inetd = txt(REL_INETD);
    let conf = txt(REL_INETD_CONF);
    let direct = txt(REL_DIRECT);
    vec![
        ("cogs_open.c sha", crate::sha256::sha256_hex(&rd(REL_OPEN)) == RC3_OPEN_SHA),
        ("cogs_async.c sha", crate::sha256::sha256_hex(&rd(REL_ASYNC)) == RC3_ASYNC_SHA),
        ("cogs_port.c sha", crate::sha256::sha256_hex(&rd(REL_PORT)) == RC3_PORT_SHA),
        ("cogs.h sha", crate::sha256::sha256_hex(&rd(REL_COGS_H)) == RC3_COGS_H_SHA),
        ("cogs_port.h sha", crate::sha256::sha256_hex(&rd(REL_COGS_PORT_H)) == RC3_COGS_PORT_H_SHA),
        ("kstat.h sha", crate::sha256::sha256_hex(&rd(REL_KSTAT_H)) == RC3_KSTAT_H_SHA),
        ("maux.h sha", crate::sha256::sha256_hex(&rd(REL_MAUX_H)) == RC3_MAUX_H_SHA),
        ("0043 patch sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == RC3_PATCH_SHA),
        ("inetd.c sha", crate::sha256::sha256_hex(&rd(REL_INETD)) == RC3_INETD_SHA),
        ("inetd_conf.h sha", crate::sha256::sha256_hex(&rd(REL_INETD_CONF)) == RC3_INETD_CONF_SHA),
        ("direct.s sha", crate::sha256::sha256_hex(&rd(REL_DIRECT)) == RC3_DIRECT_SHA),
        ("open zeroes session", open.contains("memset(aq, 0, sizeof *aq);") && open.contains("A2-1492")),
        ("port excl lease", port.contains("open(path, O_WRONLY | O_CREAT | O_EXCL, 0644)")),
        ("port unlink release", port.contains("unlink(p->lease ? p->lease : COGS_PORT_LEASE);")),
        ("port no mkdir lease", !port.contains("mkdir(path") && !port.contains("rmdir(p->lease")),
        ("patch cmd target", patch.contains("+:send       sta   :cmd\n")),
        ("patch cmd+1 deletion", patch.contains("-:send       sta   :cmd+1") && !patch.contains("+:send       sta   :cmd+1")),
        ("patch copyback", patch.contains("+            jsr   COPYOUT_ENTRY") && patch.contains("+            sta   K_CPY_MAIN")),
        ("inetd static window", inetd.contains("static char text[INETD_CONF_TEXT_MAX];")),
        ("inetd conf max 4096", conf.contains("#define INETD_CONF_TEXT_MAX 4096")),
        ("banner cpu string", direct.contains("m_cpu:    .byte \"CPU 65C02\", 0")),
        ("banner no enhanced", !direct.contains("enhanced") && !direct.contains("m_enh")),
        ("banner no machine branch", !direct.contains("lda bi+BI_MACHINE")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match rc3_tree() {
        Ok(t) => rc3_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Rc3Mut {
    Clean,
    Rc3OpenNoMemset,
    Rc3LeaseNoExcl,
    Rc3LeaseErrnoPassthrough,
    Rc3LeaseRmdir,
    Rc3LeaseMkdir,
    Rc3PatchCmdPlus1,
    Rc3PatchNoCopyout,
    Rc3InetdTextMax,
    Rc3InetdStackWindow,
    Rc3BannerEnhanced,
    Rc3BannerMenh,
}

pub const RC3_MUTATIONS: [Rc3Mut; 11] = [
    Rc3Mut::Rc3OpenNoMemset,
    Rc3Mut::Rc3LeaseNoExcl,
    Rc3Mut::Rc3LeaseErrnoPassthrough,
    Rc3Mut::Rc3LeaseRmdir,
    Rc3Mut::Rc3LeaseMkdir,
    Rc3Mut::Rc3PatchCmdPlus1,
    Rc3Mut::Rc3PatchNoCopyout,
    Rc3Mut::Rc3InetdTextMax,
    Rc3Mut::Rc3InetdStackWindow,
    Rc3Mut::Rc3BannerEnhanced,
    Rc3Mut::Rc3BannerMenh,
];

impl Rc3Mut {
    pub fn tag(self) -> &'static str {
        match self {
            Rc3Mut::Clean => "clean",
            Rc3Mut::Rc3OpenNoMemset => "Rc3OpenNoMemset",
            Rc3Mut::Rc3LeaseNoExcl => "Rc3LeaseNoExcl",
            Rc3Mut::Rc3LeaseErrnoPassthrough => "Rc3LeaseErrnoPassthrough",
            Rc3Mut::Rc3LeaseRmdir => "Rc3LeaseRmdir",
            Rc3Mut::Rc3LeaseMkdir => "Rc3LeaseMkdir",
            Rc3Mut::Rc3PatchCmdPlus1 => "Rc3PatchCmdPlus1",
            Rc3Mut::Rc3PatchNoCopyout => "Rc3PatchNoCopyout",
            Rc3Mut::Rc3InetdTextMax => "Rc3InetdTextMax",
            Rc3Mut::Rc3InetdStackWindow => "Rc3InetdStackWindow",
            Rc3Mut::Rc3BannerEnhanced => "Rc3BannerEnhanced",
            Rc3Mut::Rc3BannerMenh => "Rc3BannerMenh",
        }
    }
    fn family(self) -> &'static str {
        match self {
            Rc3Mut::Clean => "clean",
            Rc3Mut::Rc3OpenNoMemset => "cogs_open",
            Rc3Mut::Rc3LeaseNoExcl | Rc3Mut::Rc3LeaseErrnoPassthrough | Rc3Mut::Rc3LeaseRmdir | Rc3Mut::Rc3LeaseMkdir => "cogs_lease",
            Rc3Mut::Rc3PatchCmdPlus1 | Rc3Mut::Rc3PatchNoCopyout => "mount_patch",
            Rc3Mut::Rc3InetdTextMax | Rc3Mut::Rc3InetdStackWindow => "inetd_conf",
            Rc3Mut::Rc3BannerEnhanced | Rc3Mut::Rc3BannerMenh => "banner",
        }
    }
    fn index(self) -> usize {
        if self == Rc3Mut::Clean {
            return 0;
        }
        RC3_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

/// The mode's copy of one pinned file (mutated where the mode says so).
fn mutated(mode: Rc3Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (Rc3Mut::Clean, _) => Ok(src.to_string()),
        (Rc3Mut::Rc3OpenNoMemset, REL_OPEN) =>
            one(src, "    memset(aq, 0, sizeof *aq);\n", ""),
        (Rc3Mut::Rc3LeaseNoExcl, REL_PORT) =>
            one(src, "open(path, O_WRONLY | O_CREAT | O_EXCL, 0644)", "open(path, O_WRONLY | O_CREAT, 0644)"),
        (Rc3Mut::Rc3LeaseErrnoPassthrough, REL_PORT) =>
            one(src,
                "            if (errno == EEXIST)\n                errno = EBUSY;",
                "            if (0 && errno == EEXIST)\n                errno = EBUSY;"),
        (Rc3Mut::Rc3LeaseRmdir, REL_PORT) =>
            one(src,
                "ctx;\n    unlink(p->lease ? p->lease : COGS_PORT_LEASE);",
                "ctx;\n    rmdir(p->lease ? p->lease : COGS_PORT_LEASE);"),
        (Rc3Mut::Rc3LeaseMkdir, REL_PORT) =>
            one(src, "open(path, O_WRONLY | O_CREAT | O_EXCL, 0644)", "mkdir(path, 0755)"),
        (Rc3Mut::Rc3PatchCmdPlus1, REL_PATCH) =>
            one(src, "+:send       sta   :cmd\n", "+:send       sta   :cmd+1\n"),
        (Rc3Mut::Rc3PatchNoCopyout, REL_PATCH) =>
            one(src, "+            jsr   COPYOUT_ENTRY", "+            nop                ; mutated: no copyback"),
        (Rc3Mut::Rc3InetdTextMax, REL_INETD_CONF) =>
            one(src, "#define INETD_CONF_TEXT_MAX 4096", "#define INETD_CONF_TEXT_MAX 1200"),
        (Rc3Mut::Rc3InetdStackWindow, REL_INETD) =>
            one(src,
                "    static char text[INETD_CONF_TEXT_MAX];",
                "    char text[INETD_LINE_MAX * (INETD_MAX_SERVICES + 2)];"),
        (Rc3Mut::Rc3BannerEnhanced, REL_DIRECT) =>
            one(src,
                "m_cpu:    .byte \"CPU 65C02\", 0",
                "m_cpu:    .byte \"CPU 65C02, Apple //e\", 0"),
        (Rc3Mut::Rc3BannerMenh, REL_DIRECT) =>
            one(src,
                "m_cpu:    .byte \"CPU 65C02\", 0",
                "m_cpu:    .byte \"CPU 65C02\", 0\nm_enh:    .byte \" enhanced\", 0"),
        _ => Ok(src.to_string()),
    }
}

// ---- verbatim extraction from cogs_port.c ----------------------------------

fn extract_acquire_block(port: &str) -> Result<String, String> {
    let stmt = port.find("int fd = ").ok_or("no lease fd statement")?;
    let line_start = port[..stmt].rfind('\n').map(|x| x + 1).unwrap_or(0);
    let block_open = port[..line_start].rfind("    {\n").ok_or("no lease block open")?;
    let end = port[block_open..]
        .find("\n    }\n")
        .ok_or("no lease block close")?
        + block_open
        + "\n    }\n".len();
    Ok(port[block_open..end].to_string())
}

fn extract_stmt_after(func: &str, port: &str, anchor: &str) -> Result<String, String> {
    let i = port.find(func).ok_or_else(|| format!("no {func}"))?;
    let body = &port[i..];
    let j = body.find(anchor).ok_or_else(|| format!("no anchor in {func}"))? + anchor.len();
    let line = body[j..].split('\n').next().unwrap_or("");
    if line.trim().is_empty() {
        return Err(format!("empty statement in {func}"));
    }
    Ok(line.to_string())
}

fn extract_release_stmt(port: &str) -> Result<String, String> {
    extract_stmt_after("static void port_release(void *ctx)", port, "ctx;\n")
}

fn extract_break_stmt(port: &str) -> Result<String, String> {
    extract_stmt_after("int cogs_port_break_lease(struct cogs_port *p)", port, "{\n")
}

fn extract_cap_expr(inetd: &str) -> Result<String, String> {
    let i = inetd.find("char text[").ok_or("no text[] declaration")? + "char text[".len();
    let j = inetd[i..].find(']').ok_or("no ] after text[")?;
    Ok(inetd[i..i + j].to_string())
}

// ---- the generated drivers -------------------------------------------------

const ENGINE_DRIVER: &str = r##"/* ROCK-94 generated cogs engine driver (A2-1496). */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>

int _errno;
static int lease_held;

static int fx_acquire(void *ctx)
{
    (void)ctx;
    if (lease_held) {
        errno = EBUSY;
        return -1;
    }
    lease_held = 1;
    return 0;
}

static void fx_release(void *ctx)
{
    (void)ctx;
    lease_held = 0;
}

static int fx_send(void *ctx, const unsigned char *f, unsigned n)
{
    (void)ctx; (void)f; (void)n;
    return 0;
}

static int fx_recv(void *ctx, unsigned char *p, unsigned cap, unsigned *len,
                   unsigned char *op)
{
    (void)ctx; (void)p; (void)cap; (void)len; (void)op;
    return 0;
}

static unsigned long fx_now(void *ctx)
{
    (void)ctx;
    return 0;
}

int maux_kstat_hw(struct maux_kstat_hw *out)
{
    (void)out;
    errno = ENOSYS;
    return -1;
}

int maux_hw_has(const struct maux_kstat_hw *hw, unsigned cap)
{
    (void)hw; (void)cap;
    return 0;
}

int maux_hw_slot_of(const struct maux_kstat_hw *hw, unsigned cls)
{
    (void)hw; (void)cls;
    return 0;
}

int cogs_port_bind(struct cogs_port *p, unsigned char slot)
{
    if (!p || slot < 1 || slot > 7) {
        errno = EINVAL;
        return -1;
    }
    p->slot = slot;
    p->clean = 0;
    return slot == 6 ? 0 : (errno = ENODEV, -1);
}

static const struct cogs_aq_xport a2_xport = {
    fx_acquire, fx_release, fx_send, fx_recv, fx_now
};

int cogs_port_xport(struct cogs_aq_xport *x, struct cogs_port *p)
{
    if (!x || !p) {
        errno = EINVAL;
        return -1;
    }
    *x = a2_xport;
    return 0;
}

int main(void)
{
    struct cogs_aq aq, aq2;
    struct cogs_port port, port2;
    unsigned op;

    memset(&aq, 0, sizeof aq);
    memset(&aq2, 0, sizeof aq2);
    memset(&port, 0, sizeof port);
    memset(&port2, 0, sizeof port2);
    while (scanf("%u", &op) == 1) {
        int rc = 0;
        errno = 0;
        switch (op) {
        case 0: case 5:
            memset(&aq, 0xFF, sizeof aq);
            rc = cogs_open_default(&aq, &port, 0);
            aq.x = &a2_xport;
            break;
        case 1:
            memset(&aq, 0, sizeof aq);
            rc = cogs_open_default(&aq, &port, 0);
            aq.x = &a2_xport;
            break;
        case 2: aq.x = &a2_xport; cogs_aq_close(&aq); break;
        case 3:
            memset(&aq2, 0xFF, sizeof aq2);
            rc = cogs_open_default(&aq2, &port2, 0);
            aq2.x = &a2_xport;
            break;
        case 4: aq2.x = &a2_xport; cogs_aq_close(&aq2); break;
        }
        printf("%d %d %u %u %d\n", rc, errno, (unsigned)aq.state,
               (unsigned)aq2.state, lease_held);
        fflush(stdout);
    }
    return 0;
}
"##;

const LEASE_DRIVER: &str = r##"/* ROCK-94 generated lease driver (A2-1496): the pinned cogs_port.c
 * lease statements extracted verbatim. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include <cogs.h>
#include <cogs_port.h>

int _errno;

static int a2_acquire(const char *path)
{
/*ACQUIRE_BLOCK*/
    return 0;
}

static int a2_release(const char *path)
{
    struct cogs_port port;
    struct cogs_port *p = &port;
    memset(&port, 0, sizeof port);
    p->lease = path;
    p->slot = 6;
    p->clean = 0;
/*RELEASE_STMT*/
    return 0;
}

static int a2_break(const char *path)
{
    struct cogs_port port;
    struct cogs_port *p = &port;
    memset(&port, 0, sizeof port);
    p->lease = path;
    p->slot = 6;
    p->clean = 0;
/*BREAK_STMT*/
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/tmp/wozix-rc3-lease.lck";
    unsigned op;

    unlink(path);
    while (scanf("%u", &op) == 1) {
        int rc = 0;
        errno = 0;
        switch (op) {
        case 0: case 1: case 4: rc = a2_acquire(path); break;
        case 2: case 6: a2_release(path); break;
        case 3: case 5: rc = a2_break(path); break;
        }
        {
            struct stat st;
            int saved = errno;   /* the stat probe below clobbers errno */
            int kind = stat(path, &st) == 0 ? (S_ISREG(st.st_mode) ? 1 : 2) : 0;
            printf("%d %d %d\n", rc, saved, kind);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

const INETD_DRIVER: &str = r##"/* ROCK-94 generated inetd main() window driver (A2-1496): reads the
 * whole conf into the same buffer declaration the pinned main() uses. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "inetd_conf.h"

static char text[/*CAP*/];

int main(void)
{
    static char buf[16384];
    size_t n = fread(buf, 1, sizeof buf - 1, stdin);
    size_t cap = sizeof text - 1;
    struct inetd_conf cfg;
    const char *err = 0;
    int rc, i;

    buf[n] = '\0';
    if (n > cap)
        n = cap;
    memcpy(text, buf, n);
    text[n] = '\0';
    rc = inetd_parse(text, &cfg, &err);
    printf("%d %d %s\n", rc, cfg.n, rc ? (err ? err : "?") : "-");
    for (i = 0; i < cfg.n; ++i)
        printf("%u %s\n", cfg.svc[i].port, cfg.svc[i].prog);
    fflush(stdout);
    return 0;
}
"##;

struct Rc3Build {
    engine: PathBuf,
    lease: PathBuf,
    inetd: PathBuf,
    patch: String,
    directs: String,
    dir: PathBuf,
}

fn build_for(mode: Rc3Mut) -> Result<&'static Rc3Build, String> {
    static B: [OnceLock<Result<Rc3Build, String>>; 12] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: Rc3Mut) -> Result<Rc3Build, String> {
    let tree = rc3_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel))
        .map_err(|e| format!("read {rel}: {e}"));
    let open = mutated(mode, REL_OPEN, &rd(REL_OPEN)?)?;
    let async_c = rd(REL_ASYNC)?;
    let port = mutated(mode, REL_PORT, &rd(REL_PORT)?)?;
    let patch = mutated(mode, REL_PATCH, &rd(REL_PATCH)?)?;
    let inetd = mutated(mode, REL_INETD, &rd(REL_INETD)?)?;
    let conf = mutated(mode, REL_INETD_CONF, &rd(REL_INETD_CONF)?)?;
    let directs = mutated(mode, REL_DIRECT, &rd(REL_DIRECT)?)?;

    let acquire = extract_acquire_block(&port)?;
    let release = extract_release_stmt(&port)?;
    let brk = extract_break_stmt(&port)?;
    let cap = extract_cap_expr(&inetd)?;

    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-rc3-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("cogs_open.c"), &open).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("cogs_async.c"), &async_c).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("cogs_port.c"), &port).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("inetd_conf.h"), &conf).map_err(|e| e.to_string())?;
    let engine_src = dir.join("driver_engine.c");
    std::fs::write(&engine_src, ENGINE_DRIVER).map_err(|e| e.to_string())?;
    let lease_src = dir.join("driver_lease.c");
    std::fs::write(&lease_src, LEASE_DRIVER
        .replace("/*ACQUIRE_BLOCK*/", &acquire)
        .replace("/*RELEASE_STMT*/", &release)
        .replace("/*BREAK_STMT*/", &brk)).map_err(|e| e.to_string())?;
    let inetd_src = dir.join("driver_inetd.c");
    std::fs::write(&inetd_src, INETD_DRIVER.replace("/*CAP*/", &cap)).map_err(|e| e.to_string())?;

    let inc = tree.join("sdk/maux/include");
    let cc = std::env::var("CC").unwrap_or_else(|_| "cc".to_string());
    let compile = |args: &[&str], out: &Path| -> Result<(), String> {
        let o = Command::new(&cc)
            .args(args)
            .arg("-o")
            .arg(out)
            .env("CCACHE_DISABLE", "1")
            .output()
            .map_err(|e| format!("spawn {cc}: {e}"))?;
        if !o.status.success() {
            return Err(format!("cc {:?}: {}", out.file_name(), String::from_utf8_lossy(&o.stderr)));
        }
        Ok(())
    };
    let engine = dir.join("engine");
    compile(&[
        "-std=c99", "-O1", "-Wall", "-Wextra",
        "-idirafter", &inc.to_string_lossy(),
        "-I", &dir.to_string_lossy(),
        &dir.join("cogs_async.c").to_string_lossy(),
        &dir.join("cogs_open.c").to_string_lossy(),
        &engine_src.to_string_lossy(),
    ], &engine)?;
    let lease = dir.join("lease");
    compile(&[
        "-std=c99", "-O1", "-Wall", "-Wextra",
        "-idirafter", &inc.to_string_lossy(),
        "-I", &dir.to_string_lossy(),
        &lease_src.to_string_lossy(),
    ], &lease)?;
    let inetd_bin = dir.join("inetd");
    compile(&[
        "-std=c99", "-O1", "-Wall", "-Wextra",
        "-I", &dir.to_string_lossy(),
        &inetd_src.to_string_lossy(),
    ], &inetd_bin)?;
    Ok(Rc3Build { engine, lease, inetd: inetd_bin, patch, directs, dir })
}

// ---- the Rust model --------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct EngineOut {
    pub rc: i32,
    pub errno: i32,
    pub aq: u32,
    pub aq2: u32,
    pub lease: i32,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct LeaseOut {
    pub rc: i32,
    pub errno: i32,
    pub exists: i32,
}

fn model_engine(ops: &[u8]) -> Vec<EngineOut> {
    // The fixed sources zero the session struct on entry, so every open
    // starts from COGS_AQ_CLOSED; the lease is the only EBUSY source.
    let (mut aq, mut aq2) = (0u32, 0u32);
    let mut lease = 0i32;
    let mut out = Vec::new();
    for op in ops {
        let mut rc = 0;
        let mut errno = 0;
        match op {
            0 | 1 | 5 => {
                aq = 0; // the fix zeroes the session struct before the lease
                if lease != 0 {
                    rc = -1;
                    errno = EBUSY;
                } else {
                    lease = 1;
                    aq = 1; // COGS_AQ_IDLE
                }
            }
            2 => {
                if aq != 0 {
                    lease = 0;
                    aq = 0;
                }
            }
            3 => {
                aq2 = 0;
                if lease != 0 {
                    rc = -1;
                    errno = EBUSY;
                } else {
                    lease = 1;
                    aq2 = 1;
                }
            }
            4 => {
                if aq2 != 0 {
                    lease = 0;
                    aq2 = 0;
                }
            }
            _ => {}
        }
        out.push(EngineOut { rc, errno, aq, aq2, lease });
    }
    out
}

fn model_lease(ops: &[u8]) -> Vec<LeaseOut> {
    let mut exists = false;
    let mut out = Vec::new();
    for op in ops {
        let (mut rc, mut errno) = (0, 0);
        match op {
            0 | 1 | 4 => {
                if exists {
                    rc = -1;
                    errno = EBUSY;
                } else {
                    exists = true;
                }
            }
            2 | 6 => {
                if (!exists) {
                    errno = ENOENT;
                }
                exists = false;
            }
            3 | 5 => {
                if exists {
                    exists = false;
                } else {
                    rc = -1;
                    errno = ENOENT;
                }
            }
            _ => {}
        }
        out.push(LeaseOut { rc, errno, exists: exists as i32 });
    }
    out
}

/// Render the generated /etc/inetd.conf text for one case input.
pub fn render_config(inp: &crate::case::Rc3Input) -> Vec<u8> {
    let mut text = String::new();
    let mut left = inp.p0 as usize;
    while left > 0 {
        let n = left.min(120);
        text.push('#');
        for _ in 0..n {
            text.push('h');
        }
        text.push('\n');
        left = left.saturating_sub(n + 1);
    }
    for k in 0..inp.p1 {
        text.push_str(&format!("{} tcp /bin/svc{k}", inp.p5 + k));
        for a in 1..inp.p6 {
            text.push_str(&format!(" -a{a}"));
        }
        if inp.p4 == 1 {
            text.push_str(" # inline");
        }
        text.push_str(match inp.p3 {
            0 => "\n",
            1 => "\r\n",
            _ => "\r",
        });
    }
    let mut left = inp.p7 as usize;
    while left > 0 {
        let n = left.min(120);
        text.push('#');
        for _ in 0..n {
            text.push('t');
        }
        text.push('\n');
        left = left.saturating_sub(n + 1);
    }
    let mut bytes = text.into_bytes();
    if inp.p2 == 1 {
        for b in bytes.iter_mut() {
            *b |= 0x80;
        }
    }
    bytes
}

/// The documented parser model on the generated (valid) configs.
pub fn model_parse(text: &[u8]) -> (usize, Vec<(u32, String)>) {
    let mut services: Vec<(u32, String)> = Vec::new();
    let mut i = 0;
    while i < text.len() {
        let mut line = String::new();
        while i < text.len() {
            let ch = text[i] & 0x7F;
            if ch == b'\n' || ch == b'\r' {
                break;
            }
            line.push(ch as char);
            i += 1;
        }
        if i < text.len() {
            let ch = text[i] & 0x7F;
            i += 1;
            if ch == b'\r' && i < text.len() && (text[i] & 0x7F) == b'\n' {
                i += 1;
            }
        }
        if let Some(h) = line.find('#') {
            line.truncate(h);
        }
        let tok: Vec<&str> = line
            .split(|c: char| c == ' ' || c == '\t')
            .filter(|s| !s.is_empty())
            .collect();
        if tok.is_empty() {
            continue;
        }
        let port: u32 = tok[0].parse().unwrap_or(0);
        services.push((port, tok[2].to_string()));
    }
    (services.len(), services)
}

fn string_of<'a>(text: &'a str, label: &str) -> Option<&'a str> {
    let i = text.find(&format!("{label}:"))? + label.len() + 1;
    let rest = &text[i..];
    let j = rest.find('"')? + 1;
    let tail = &rest[j..];
    let k = tail.find('"')?;
    Some(&tail[..k])
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Rc3Run {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_driver(cmd: &Path, args: &[&str], stdin: &[u8]) -> Result<String, String> {
    use std::io::Write;
    let mut child = Command::new(cmd)
        .args(args)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn {}: {e}", cmd.display()))?;
    child.stdin.as_mut().ok_or("stdin")?.write_all(stdin).map_err(|e| e.to_string())?;
    let out = child.wait_with_output().map_err(|e| e.to_string())?;
    if !out.status.success() {
        return Err(format!("{} exit {:?}: {}", cmd.display(), out.status.code(), String::from_utf8_lossy(&out.stderr)));
    }
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

fn parse_engine(out: &str) -> Vec<EngineOut> {
    out.lines()
        .filter_map(|l| {
            let f: Vec<&str> = l.split_whitespace().collect();
            if f.len() != 5 {
                return None;
            }
            Some(EngineOut {
                rc: f[0].parse().ok()?,
                errno: f[1].parse().ok()?,
                aq: f[2].parse().ok()?,
                aq2: f[3].parse().ok()?,
                lease: f[4].parse().ok()?,
            })
        })
        .collect()
}

fn parse_lease(out: &str) -> Vec<LeaseOut> {
    out.lines()
        .filter_map(|l| {
            let f: Vec<&str> = l.split_whitespace().collect();
            if f.len() != 3 {
                return None;
            }
            Some(LeaseOut { rc: f[0].parse().ok()?, errno: f[1].parse().ok()?, exists: f[2].parse().ok()? })
        })
        .collect()
}

fn parse_inetd(out: &str) -> (i32, usize, String, Vec<(u32, String)>) {
    let mut lines = out.lines();
    let head = lines.next().unwrap_or("");
    let f: Vec<&str> = head.split_whitespace().collect();
    let rc = f.first().and_then(|x| x.parse().ok()).unwrap_or(-99);
    let n = f.get(1).and_then(|x| x.parse().ok()).unwrap_or(0);
    let err = f.get(2).unwrap_or(&"?").to_string();
    let svc = lines
        .filter_map(|l| {
            let mut it = l.split_whitespace();
            let port = it.next()?.parse().ok()?;
            let prog = it.next()?.to_string();
            Some((port, prog))
        })
        .collect();
    (rc, n, err, svc)
}

fn struct_checks(build: &Rc3Build) -> Vec<(&'static str, bool)> {
    let p = &build.patch;
    let d = &build.directs;
    vec![
        ("patch_cmd_target", p.contains("+:send       sta   :cmd\n")),
        ("patch_cmd1_deleted", p.contains("-:send       sta   :cmd+1") && !p.contains("+:send       sta   :cmd+1")),
        ("patch_copyback", p.contains("+            sta   K_CPY_PROC") && p.contains("+            sta   K_CPY_MAIN") && p.contains("+            jsr   COPYOUT_ENTRY")),
        ("banner_cpu_string", string_of(d, "m_cpu") == Some("CPU 65C02")),
        ("banner_head_string", string_of(d, "m_head") == Some("Wozix 1.0 (maux 65C02)") && d.contains("m_head:   .byte \"Wozix 1.0 (maux 65C02)\", $0D, 0")),
        ("banner_ok_string", string_of(d, "m_ok") == Some("[ OK ] ")),
        ("banner_no_enhanced", !d.contains("enhanced") && !d.contains("m_enh")),
        ("banner_no_machine_branch", !d.contains("lda bi+BI_MACHINE")),
    ]
}

pub fn run_rc3(case: &Rc3Case, mode: Rc3Mut) -> Result<Rc3Run, String> {
    if !pins_ok() {
        return Err("rc3_p0_fixes: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("rc3_p0_fixes: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut transcript = String::new();
    transcript.push_str(&format!("mode={}\n", mode.tag()));

    // cogs engine op sequence
    let opts: Vec<u8> = case.inputs.iter().filter(|i| i.kind == 0).map(|i| i.p0 as u8).collect();
    if !opts.is_empty() {
        let input: String = opts.iter().map(|o| format!("{o}\n")).collect();
        let raw = run_driver(&build.engine, &[], input.as_bytes())?;
        let got = parse_engine(&raw);
        let exp = model_engine(&opts);
        if got.len() != exp.len() {
            failures.push(format!("rc3:engine:lines exp={} got={}", exp.len(), got.len()));
        }
        for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
            let mut g = g.clone();
            if e.rc == 0 {
                g.errno = 0; // stale ENOSYS from the kstat probe is not an error
            }
            if *e != g {
                failures.push(format!("rc3:engine:{i}:exp={e:?}:got={g:?}"));
            }
        }
        transcript.push_str(&format!("engine ops={opts:?} exp={} got={}\n", exp.len(), got.len()));
    }
    // lease op sequence on a real file
    let lopts: Vec<u8> = case.inputs.iter().filter(|i| i.kind == 1).map(|i| i.p0 as u8).collect();
    if !lopts.is_empty() {
        static N: AtomicU64 = AtomicU64::new(0);
        let path = build.dir.join(format!("lease-{}-{}.lck", std::process::id(), N.fetch_add(1, Ordering::Relaxed)));
        let input: String = lopts.iter().map(|o| format!("{o}\n")).collect();
        let raw = run_driver(&build.lease, &[&path.to_string_lossy()], input.as_bytes())?;
        let got = parse_lease(&raw);
        let exp = model_lease(&lopts);
        if got.len() != exp.len() {
            failures.push(format!("rc3:lease:lines exp={} got={}", exp.len(), got.len()));
        }
        for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
            if e != g {
                failures.push(format!("rc3:lease:{i}:exp={e:?}:got={g:?}"));
            }
        }
        transcript.push_str(&format!("lease ops={lopts:?} exp={} got={}\n", exp.len(), got.len()));
        let _ = std::fs::remove_file(&path);
    }
    // inetd configs
    for inp in case.inputs.iter().filter(|i| i.kind == 2) {
        let cfg = render_config(inp);
        let raw = run_driver(&build.inetd, &[], &cfg)?;
        let (rc, n, _err, svc) = parse_inetd(&raw);
        let (en, esvc) = model_parse(&cfg);
        if rc != 0 || n != en || svc != esvc {
            failures.push(format!(
                "rc3:inetd:h={}:s={}:exp=rc0 n={en} {esvc:?}:got=rc{rc} n={n} {svc:?}",
                inp.p0, inp.p1
            ));
        }
        transcript.push_str(&format!("inetd header={} services={} exp_n={en} got_n={n}\n", inp.p0, inp.p1));
    }
    // structural pins (patch + banner) on the mode's copies
    for (name, ok) in struct_checks(build) {
        if !ok {
            failures.push(format!("rc3:struct:{name}"));
        }
    }
    Ok(Rc3Run {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_rc3_clean(case: &Rc3Case, _mutate: bool) -> Result<Rc3Run, String> {
    run_rc3(case, Rc3Mut::Clean)
}

/// One tripwire per `RC3_MUTATIONS` family.
pub fn rc3_witness_case() -> Rc3Case {
    Rc3Case { inputs: crate::case::rc3_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Rc3MutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

/// Per-mutant audit: build the mutant (possibly mutated extracts) and
/// replay the witness; 100% killed is the slice contract. The audit
/// JSON is written outside any `/tmp/wozix-ephyra-*` path by the caller.
pub fn rc3_mutation_audit() -> Vec<Rc3MutantAudit> {
    static A: OnceLock<Vec<Rc3MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = rc3_witness_case();
        let mut v = Vec::new();
        for m in RC3_MUTATIONS {
            let (killed, by) = match run_rc3(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".into()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(Rc3MutantAudit {
                mutant: m.tag().to_string(),
                family: m.family().to_string(),
                killed,
                killed_by: by,
            });
        }
        v
    })
    .clone()
}

/// The generated drivers live under a per-process build dir; the audit
/// JSON must not use the reserved `a2-ephyra-` /tmp prefix.
pub fn write_audit_json(audit: &[Rc3MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = rc3_witness_case();
        assert!(case.in_support());
        let r = run_rc3(&case, Rc3Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = rc3_mutation_audit();
        assert_eq!(audit.len(), RC3_MUTATIONS.len());
        for a in &audit {
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = Rc3Case {
            inputs: vec![
                crate::case::Rc3Input { kind: 0, p0: 3, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                crate::case::Rc3Input { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::rc3_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = rc3_witness_case();
        for cand in crate::case::rc3_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
