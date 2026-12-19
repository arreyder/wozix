//! ROCK-P2 `nfscp_xdr` slice (A2-1163): RFC 1057 SunRPC v2 / RFC 1094
//! NFSv2 framing and reply oracle, differential against the **real**
//! `apps/maux/nfscp.c` from the read-only A2-1156 worktree (`$A2_NFSCP_C`
//! overrides; sibling `a2-1156/apps/maux/nfscp.c` is the default, the
//! in-repo `apps/maux/nfscp.c` the merged-tree fallback).
//!
//! The host harness (`-DNFSCP_HOST`) interposes the POSIX UDP transport
//! (`send`/`recv`/`poll`/`socket`/`connect`/`close`) so a scripted
//! datagram sequence drives the real `rpc_begin`/`rpc_check`/`rpc_finish`
//! and the op decoders without a socket. A Rust transcription of the same
//! wire contract materializes every scripted packet (so both sides see
//! byte-identical input) and predicts the exact request bytes, xid
//! handling (stale replies are skipped and retransmitted), malformed/
//! truncated rejection, 512 B datagram bounds, and per-op results.
//!
//! Named mutations patch a temp copy of the source: `Xid` drops the
//! `if (v != xid)` check (a stale reply is accepted as the answer);
//! `Trunc` clamps a short READ instead of failing `short read data`
//! (truncated XDR accepted). Both must fail and shrink.

use crate::case::{NFSCP_BUF, NFSCP_FH_LEN, NFSCP_IO, NfsCase, NfsOp, NfsReply};
use serde::{Deserialize, Serialize};
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// First xid the client hands out after `RESET` (the source seeds
/// `rpc_xid` with this and `rpc_begin` pre-increments).
pub const XID0: u32 = 0x4e465343;
pub const NFSCP_RETRY: u32 = 2;

pub const ETIMEDOUT: i32 = 110;
pub const EIO: i32 = 5;
pub const E2BIG: i32 = 7;
pub const ENOENT: i32 = 2;
pub const EACCES: i32 = 13;

/// `apps/maux/nfscp.c` from the read-only A2-1156 worktree.
pub const NFX_REV: &str = "2e489bc35f6d2c09447928953b8b541601773f46";
fn nfx_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "apps/maux/nfscp.c", sha: "1926dbaafd677f8a16e180c68a8dfa98f4f8298286383eea291482df85d06c0c" },
    ]
}
pub fn nfx_tree() -> Result<PathBuf, String> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_NFX_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1156")); }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, NFX_REV, &nfx_files())
}
pub fn nfx_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("apps/maux/nfscp.c sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("apps/maux/nfscp.c")).unwrap_or_default()) == "1926dbaafd677f8a16e180c68a8dfa98f4f8298286383eea291482df85d06c0c"),
    ]
}
pub fn nfscp_c_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_NFSCP_C") {
        let p = PathBuf::from(p);
        if p.exists() { return Ok(p); }
        return Err(format!("A2_NFSCP_C={} does not exist", p.display()));
    }
    Ok(nfx_tree()?.join("apps/maux/nfscp.c"))
}

/// One mutation of the client under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum NfsMut {
    Clean,
    /// `rpc_check` no longer compares the reply xid.
    Xid,
    /// `nfs_read` clamps a short count instead of failing closed.
    Trunc,
}

const HARNESS_C: &str = r#"/* A2-1163 nfscp_xdr harness: scripted, symbol-interposed UDP transport
 * driving the real nfscp.c wire layer (see src/nfscp_xdr.rs). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <poll.h>

#define NREP 64
#define NBUF 4096

static unsigned char rep[NREP][NBUF];
static int replen[NREP];
static int rep_n, rep_i;
static unsigned char lastreq[NBUF];
static int lastreq_n, nsent, nused;

ssize_t send(int fd, const void *buf, size_t n, int flags)
{
    (void)fd; (void)flags;
    lastreq_n = n < NBUF ? (int)n : NBUF;
    memcpy(lastreq, buf, (size_t)lastreq_n);
    nsent++;
    return (ssize_t)n;
}

ssize_t recv(int fd, void *buf, size_t n, int flags)
{
    int len;

    (void)fd; (void)flags;
    nused++;
    if (rep_i >= rep_n) {
        errno = ETIMEDOUT;
        return -1;
    }
    len = replen[rep_i];
    if (len < 0) {
        rep_i++;
        errno = ETIMEDOUT;
        return -1;
    }
    rep_i++;
    if ((size_t)len > n)
        len = (int)n;
    memcpy(buf, rep[rep_i - 1], (size_t)len);
    return len;
}

int poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
    (void)fds; (void)nfds; (void)timeout;
    return 1;
}

int socket(int domain, int type, int protocol)
{
    (void)domain; (void)type; (void)protocol;
    return 42;
}

int connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    (void)fd; (void)addr; (void)len;
    return 0;
}

int close(int fd)
{
    (void)fd;
    return 0;
}

#define main nfscp_cli_main
#include A2_NFSCP_C
#undef main

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int unhex(const char *s, unsigned char *out, int cap)
{
    int n = 0;

    while (s[0] && s[1] && n < cap) {
        int hi = hexval(s[0]), lo = hexval(s[1]);
        if (hi < 0 || lo < 0)
            break;
        out[n++] = (unsigned char)(hi * 16 + lo);
        s += 2;
    }
    return n;
}

static int untext(const char *s, char *out, int cap)
{
    int n = unhex(s, (unsigned char *)out, cap - 1);
    out[n] = 0;
    return n;
}

static void puthex(const unsigned char *b, int n)
{
    int i;

    if (n <= 0) {
        printf("-");
        return;
    }
    for (i = 0; i < n; ++i)
        printf("%02x", b[i]);
}

static void parse_replies(char **a, int from, int n)
{
    int i;

    rep_n = 0;
    rep_i = 0;
    for (i = from; i < n && rep_n < NREP; ++i) {
        int len;

        if (strcmp(a[i], "T") == 0) {
            replen[rep_n] = -1;
            rep_n++;
            continue;
        }
        len = unhex(a[i], rep[rep_n], NBUF);
        replen[rep_n] = len;
        rep_n++;
    }
}

static void begin_call(void)
{
    errno = 0;
    proto_why = 0;
    nfs_status = 0;
    rpc_accept = 0;
    lastreq_n = 0;
    nsent = 0;
    nused = 0;
}

static void cmd_frame(char **a, int n)
{
    const char *op = a[1];
    char text[1024];
    unsigned char fh[NFSCP_FH];
    unsigned char data[NBUF];

    rpc_xid = 0x4e465343ul;
    auth_unix = atoi(a[2]);
    begin_call();
    if (strcmp(op, "portmap") == 0) {
        rpc_begin(PROG_PORTMAP, VERS_PORTMAP, PROC_GETPORT);
        xb_u32(&rpc, (uint32_t)strtoul(a[3], 0, 10));
        xb_u32(&rpc, (uint32_t)strtoul(a[4], 0, 10));
        xb_u32(&rpc, 17);
        xb_u32(&rpc, 0);
    } else if (strcmp(op, "mount") == 0) {
        untext(a[3], text, (int)sizeof text);
        rpc_begin(PROG_MOUNT, VERS_MOUNT, PROC_MNT);
        xb_str(&rpc, text);
    } else if (strcmp(op, "getattr") == 0) {
        unhex(a[3], fh, NFSCP_FH);
        rpc_begin(PROG_NFS, VERS_NFS, PROC_GETATTR);
        xb_fh(&rpc, fh);
    } else if (strcmp(op, "lookup") == 0) {
        unhex(a[3], fh, NFSCP_FH);
        untext(a[4], text, (int)sizeof text);
        rpc_begin(PROG_NFS, VERS_NFS, PROC_LOOKUP);
        xb_fh(&rpc, fh);
        xb_str(&rpc, text);
    } else if (strcmp(op, "read") == 0) {
        unhex(a[3], fh, NFSCP_FH);
        rpc_begin(PROG_NFS, VERS_NFS, PROC_READ);
        xb_fh(&rpc, fh);
        xb_u32(&rpc, (uint32_t)strtoul(a[4], 0, 10));
        xb_u32(&rpc, NFSCP_IO);
        xb_u32(&rpc, 0);
    } else if (strcmp(op, "write") == 0) {
        int dn;
        unhex(a[3], fh, NFSCP_FH);
        dn = unhex(a[5], data, NBUF);
        rpc_begin(PROG_NFS, VERS_NFS, PROC_WRITE);
        xb_fh(&rpc, fh);
        xb_u32(&rpc, (uint32_t)strtoul(a[4], 0, 10));
        xb_u32(&rpc, (uint32_t)dn);
        xb_put(&rpc, data, (unsigned)dn);
    } else if (strcmp(op, "create") == 0) {
        unhex(a[3], fh, NFSCP_FH);
        untext(a[4], text, (int)sizeof text);
        rpc_begin(PROG_NFS, VERS_NFS, PROC_CREATE);
        xb_fh(&rpc, fh);
        xb_str(&rpc, text);
        xb_u32(&rpc, 0644);
        xb_u32(&rpc, 0xfffffffful);
        xb_u32(&rpc, 0xfffffffful);
        xb_u32(&rpc, 0);
    } else {
        printf("E unknown-frame-op\n");
        return;
    }
    (void)n;
    printf("REQ %d %u ", rpc.err, rpc.n);
    puthex(wbuf, (int)rpc.n);
    printf("\n");
}

static void cmd_op(char **a, int n)
{
    const char *op = a[1];
    int rc = -1, base = 2;
    unsigned char ip[4], fh[NFSCP_FH], out[NBUF], data[NBUF];
    int outn = 0;
    char text[1024];

    if (strcmp(op, "portmap") == 0 || strcmp(op, "mount") == 0 || strcmp(op, "write") == 0)
        base = 5;
    else if (strcmp(op, "getattr") == 0)
        base = 3;
    else if (strcmp(op, "lookup") == 0 || strcmp(op, "create") == 0 || strcmp(op, "read") == 0)
        base = 4;
    parse_replies(a, base, n);
    begin_call();
    if (strcmp(op, "portmap") == 0) {
        unsigned port = 0;
        unhex(a[2], ip, 4);
        rc = pmap_getport(ip, (uint32_t)strtoul(a[3], 0, 10),
                          (uint32_t)strtoul(a[4], 0, 10), &port);
        if (rc == 0) {
            out[0] = (unsigned char)(port >> 24); out[1] = (unsigned char)(port >> 16);
            out[2] = (unsigned char)(port >> 8); out[3] = (unsigned char)port;
            outn = 4;
        }
    } else if (strcmp(op, "mount") == 0) {
        unhex(a[2], ip, 4);
        untext(a[4], text, (int)sizeof text);
        rc = mount_mnt(ip, (unsigned)strtoul(a[3], 0, 10), text, fh);
        if (rc == 0) { memcpy(out, fh, NFSCP_FH); outn = NFSCP_FH; }
    } else if (strcmp(op, "getattr") == 0) {
        uint32_t type = 0;
        unhex(a[2], fh, NFSCP_FH);
        rc = nfs_getattr(fh, &type);
        if (rc == 0) {
            out[0] = (unsigned char)(type >> 24); out[1] = (unsigned char)(type >> 16);
            out[2] = (unsigned char)(type >> 8); out[3] = (unsigned char)type;
            outn = 4;
        }
    } else if (strcmp(op, "lookup") == 0) {
        unhex(a[2], fh, NFSCP_FH);
        untext(a[3], text, (int)sizeof text);
        rc = nfs_lookup(fh, text, out);
        if (rc == 0) outn = NFSCP_FH;
    } else if (strcmp(op, "read") == 0) {
        unsigned rn = 0;
        unhex(a[2], fh, NFSCP_FH);
        rc = nfs_read(fh, (uint32_t)strtoul(a[3], 0, 10), out, &rn);
        if (rc == 0) outn = (int)rn;
    } else if (strcmp(op, "write") == 0) {
        int dn;
        unhex(a[2], fh, NFSCP_FH);
        dn = unhex(a[4], data, NBUF);
        rc = nfs_write(fh, (uint32_t)strtoul(a[3], 0, 10), data, (unsigned)dn);
    } else if (strcmp(op, "create") == 0) {
        unhex(a[2], fh, NFSCP_FH);
        untext(a[3], text, (int)sizeof text);
        rc = nfs_create(fh, text, out);
        if (rc == 0) outn = NFSCP_FH;
    } else {
        printf("E unknown-op\n");
        return;
    }
    printf("RES %d %d ", rc, errno);
    {
        const char *w = proto_why;

        if (!w)
            printf("-");
        for (; w && *w; ++w)
            putchar(*w == ' ' ? '_' : *w);
    }
    printf(" %u %u %d %d ", nfs_status, rpc_accept, nsent, nused);
    puthex(lastreq, lastreq_n);
    printf(" ");
    puthex(out, outn);
    printf("\n");
}

int main(void)
{
    char line[131072];

    while (fgets(line, (int)sizeof line, stdin)) {
        char *sv[32], *save = 0, *tok;
        int ns = 0;

        for (tok = strtok_r(line, " \t\r\n", &save); tok && ns < 32;
             tok = strtok_r(0, " \t\r\n", &save))
            sv[ns++] = tok;
        if (ns == 0)
            continue;
        if (strcmp(sv[0], "RESET") == 0) {
            rpc_xid = 0x4e465343ul;
            auth_unix = ns > 1 ? atoi(sv[1]) : 0;
            tmo_ticks = NFSCP_TMO;
            begin_call();
            printf("RS %lx\n", (unsigned long)(rpc_xid + 1));
        } else if (strcmp(sv[0], "FRAME") == 0 && ns >= 3) {
            cmd_frame(sv, ns);
        } else if (strcmp(sv[0], "OP") == 0 && ns >= 2) {
            cmd_op(sv, ns);
        } else {
            printf("E proto\n");
        }
        fflush(stdout);
    }
    return 0;
}
"#;

fn patch(source: &Path, mode: NfsMut) -> Result<PathBuf, String> {
    match mode {
        NfsMut::Clean => Ok(source.to_path_buf()),
        NfsMut::Xid => {
            let text = std::fs::read_to_string(source).map_err(|e| format!("read {}: {e}", source.display()))?;
            let needle = "if (v != xid)\n        return 1;";
            if text.matches(needle).count() != 1 {
                return Err("xid mutation site not unique".into());
            }
            let out = text.replace(needle, "if (0)\n        return 1;");
            write_temp(source, "nfscp-xid.c", &out)
        }
        NfsMut::Trunc => {
            let text = std::fs::read_to_string(source).map_err(|e| format!("read {}: {e}", source.display()))?;
            let needle = "    if (count > plen - r.n) {\n        proto_why = \"short read data\";\n        errno = EIO;\n        return -1;\n    }";
            if text.matches(needle).count() != 1 {
                return Err("trunc mutation site not unique".into());
            }
            let out = text.replace(needle, "    if (count > plen - r.n) {\n        count = plen - r.n;\n    }");
            write_temp(source, "nfscp-trunc.c", &out)
        }
    }
}

fn write_temp(_orig: &Path, name: &str, text: &str) -> Result<PathBuf, String> {
    let dir = build_dir();
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let p = dir.join(name);
    std::fs::write(&p, text).map_err(|e| format!("write {}: {e}", p.display()))?;
    Ok(p)
}

fn build_dir() -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-nfscp-{}", std::process::id())))
}

fn build_exe(mode: NfsMut) -> Result<PathBuf, String> {
    let source = nfscp_c_path()?;
    let src = patch(&source, mode)?;
    let dir = build_dir();
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let harness = dir.join("nfscp_harness.c");
    std::fs::write(&harness, HARNESS_C).map_err(|e| format!("write harness: {e}"))?;
    let exe = dir.join(format!("nfscp-{mode:?}"));
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let def = format!("A2_NFSCP_C=\"{}\"", src.display());
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-D_POSIX_C_SOURCE=200809L", "-DNFSCP_HOST"])
        .arg(format!("-D{def}"))
        .arg(&harness)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc failed: {}",
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: NfsMut) -> Result<&'static PathBuf, String> {
    static CLEAN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static XID: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static TRUNC: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = match mode {
        NfsMut::Clean => &CLEAN,
        NfsMut::Xid => &XID,
        NfsMut::Trunc => &TRUNC,
    };
    cell.get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

/// One request-builder simulation (`xb_*` over the 512 B request buffer).
struct Xb {
    b: Vec<u8>,
    err: bool,
    cap: usize,
}

impl Xb {
    fn new(cap: usize) -> Self {
        Xb { b: Vec::new(), err: false, cap }
    }
    fn u32(&mut self, v: u32) {
        if self.err || self.b.len() + 4 > self.cap {
            self.err = true;
            return;
        }
        self.b.extend_from_slice(&v.to_be_bytes());
    }
    fn put(&mut self, data: &[u8]) {
        let pad = (data.len() + 3) & !3;
        if self.err || self.b.len() + pad > self.cap {
            self.err = true;
            return;
        }
        self.b.extend_from_slice(data);
        self.b.resize(self.b.len() + (pad - data.len()), 0);
    }
    fn data(&mut self, data: &[u8]) {
        self.u32(data.len() as u32);
        self.put(data);
    }
    fn str(&mut self, s: &str) {
        self.data(s.as_bytes());
    }
    fn fh(&mut self, fh: &[u8]) {
        self.put(fh);
    }
}

fn prog_vers_proc(op: NfsOp) -> (u32, u32, u32) {
    match op {
        NfsOp::Portmap => (100000, 2, 3),
        NfsOp::Mount => (100005, 1, 1),
        NfsOp::Getattr => (100003, 2, 1),
        NfsOp::Lookup => (100003, 2, 4),
        NfsOp::Read => (100003, 2, 6),
        NfsOp::Write => (100003, 2, 8),
        NfsOp::Create => (100003, 2, 9),
    }
}

/// The request bytes the real `rpc_begin` + op builders produce
/// (`err` mirrors `rpc.err`; the bytes stop at the first overflow).
pub fn build_request(case: &NfsCase) -> (bool, Vec<u8>) {
    let mut xb = Xb::new(NFSCP_BUF);
    let (prog, vers, proc_) = prog_vers_proc(case.op);
    xb.u32(XID0.wrapping_add(1));
    xb.u32(0);
    xb.u32(2);
    xb.u32(prog);
    xb.u32(vers);
    xb.u32(proc_);
    if case.auth {
        xb.u32(1);
        xb.u32(24);
        xb.u32(0);
        xb.str("maux");
        xb.u32(0);
        xb.u32(0);
        xb.u32(0);
    } else {
        xb.u32(0);
        xb.u32(0);
    }
    xb.u32(0);
    xb.u32(0);
    match case.op {
        NfsOp::Portmap => {
            xb.u32(case.prog);
            xb.u32(case.vers);
            xb.u32(17);
            xb.u32(0);
        }
        NfsOp::Mount => xb.str(&case.dir),
        NfsOp::Getattr => xb.fh(&case.fh),
        NfsOp::Lookup => {
            xb.fh(&case.fh);
            xb.str(&case.name);
        }
        NfsOp::Read => {
            xb.fh(&case.fh);
            xb.u32(case.offset);
            xb.u32(NFSCP_IO as u32);
            xb.u32(0);
        }
        NfsOp::Write => {
            xb.fh(&case.fh);
            xb.u32(case.offset);
            xb.u32(case.data.len() as u32);
            xb.put(&case.data);
        }
        NfsOp::Create => {
            xb.fh(&case.fh);
            xb.str(&case.name);
            xb.u32(0o644);
            xb.u32(0xffff_ffff);
            xb.u32(0xffff_ffff);
            xb.u32(0);
        }
    }
    (xb.err, xb.b)
}

fn push_u32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_be_bytes());
}

fn attrs68() -> Vec<u8> {
    let mut v = Vec::with_capacity(68);
    push_u32(&mut v, 1);
    v.extend(std::iter::repeat(0x41).take(64));
    v
}

fn data_pattern(n: usize) -> Vec<u8> {
    (0..n).map(|i| (i % 251) as u8).collect()
}

/// Materialize one scripted datagram exactly as the harness will receive it
/// (`None` for silence). The same function feeds model and harness.
pub fn build_reply(case: &NfsCase, spec: &NfsReply) -> Option<Vec<u8>> {
    let xid = XID0.wrapping_add(1);
    let base_with = |xid: u32, status: u32, accept: u32, count: u16, present: Option<usize>| -> Vec<u8> {
        let mut p = Vec::new();
        push_u32(&mut p, xid);
        push_u32(&mut p, 1);
        push_u32(&mut p, 0);
        push_u32(&mut p, 0);
        push_u32(&mut p, 0);
        push_u32(&mut p, accept);
        match case.op {
            NfsOp::Portmap => push_u32(&mut p, status),
            NfsOp::Mount => {
                push_u32(&mut p, status);
                p.extend_from_slice(&case.fh);
            }
            NfsOp::Getattr => {
                push_u32(&mut p, status);
                push_u32(&mut p, 1);
                p.extend(std::iter::repeat(0x41).take(64));
            }
            NfsOp::Lookup => {
                push_u32(&mut p, status);
                p.extend_from_slice(&case.fh);
                p.extend(attrs68());
            }
            NfsOp::Read => {
                push_u32(&mut p, status);
                p.extend(attrs68());
                push_u32(&mut p, count as u32);
                let n = present.unwrap_or(count as usize);
                p.extend(data_pattern(n));
                let pad = (n + 3) & !3;
                p.resize(p.len() + (pad - n), 0);
            }
            NfsOp::Write => {
                push_u32(&mut p, status);
                p.extend(attrs68());
            }
            NfsOp::Create => {
                push_u32(&mut p, status);
                p.extend_from_slice(&case.fh);
                p.extend(attrs68());
            }
        }
        p
    };
    match spec {
        NfsReply::Silent => None,
        NfsReply::Valid => {
            // Portmap's "status" IS the port; every other op carries 0.
            let st = if matches!(case.op, NfsOp::Portmap) { case.port as u32 } else { 0 };
            Some(base_with(xid, st, 0, case.read_count, None))
        }
        NfsReply::NfsErr { st } => Some(base_with(xid, *st, 0, case.read_count, None)),
        NfsReply::Stale => {
            // An abandoned request's reply: foreign xid, cut off before the
            // verifier. The clean client must skip it; a client without the
            // xid check would read it as this call's malformed answer.
            let mut p = Vec::new();
            push_u32(&mut p, xid.wrapping_add(1));
            push_u32(&mut p, 1);
            push_u32(&mut p, 0);
            Some(p)
        }
        NfsReply::Denied => {
            let mut p = Vec::new();
            push_u32(&mut p, xid);
            push_u32(&mut p, 1);
            push_u32(&mut p, 1);
            Some(p)
        }
        NfsReply::AcceptErr { st } => Some(base_with(xid, 0, *st, case.read_count, None)),
        NfsReply::BadVerifier => {
            let mut p = Vec::new();
            push_u32(&mut p, xid);
            push_u32(&mut p, 1);
            push_u32(&mut p, 0);
            push_u32(&mut p, 0);
            push_u32(&mut p, 0x100);
            Some(p)
        }
        NfsReply::Trunc { at } => {
            let full = base_with(xid, 0, 0, case.read_count, None);
            let n = (*at as usize).min(full.len());
            Some(full[..n].to_vec())
        }
        NfsReply::Garbage { seed, len } => {
            let mut s = *seed as u32 ^ 0x9e37_79b9;
            let mut p = Vec::with_capacity(*len as usize);
            for _ in 0..*len {
                s ^= s << 13;
                s ^= s >> 17;
                s ^= s << 5;
                p.push(s as u8);
            }
            Some(p)
        }
        NfsReply::Oversize => {
            let mut p = base_with(xid, 0, 0, case.read_count, None);
            p.extend(std::iter::repeat(0xa5).take(200));
            if p.len() > NFSCP_BUF {
                p.truncate(NFSCP_BUF);
            }
            Some(p)
        }
        NfsReply::ShortData { count } => {
            let present = (*count as usize) / 2;
            Some(base_with(xid, 0, 0, *count, Some(present)))
        }
    }
}

#[derive(Default)]
struct Sim {
    why: Option<&'static str>,
    errno: i32,
    accept: u32,
    nfs_status: u32,
}

impl Sim {
    /// Port of `rpc_check`: `Ok(payload_offset)` for our well-formed reply,
    /// `Err(1)` to keep waiting, `Err(-1)` for a fatal malformed reply.
    fn check(&mut self, pkt: &[u8], xid: u32) -> Result<usize, i32> {
        let mut n = 0usize;
        let ru32 = |n: &mut usize| -> Option<u32> {
            if *n + 4 > pkt.len() {
                return None;
            }
            let v = u32::from_be_bytes([pkt[*n], pkt[*n + 1], pkt[*n + 2], pkt[*n + 3]]);
            *n += 4;
            Some(v)
        };
        let v = match ru32(&mut n) {
            Some(v) => v,
            None => return Err(1),
        };
        if v != xid {
            return Err(1);
        }
        match ru32(&mut n) {
            Some(1) => {}
            _ => {
                self.why = Some("not a reply");
                return Err(-1);
            }
        }
        match ru32(&mut n) {
            Some(v) if v == 1 => {
                self.errno = EACCES;
                return Err(-1);
            }
            Some(0) => {}
            Some(_) => {
                self.why = Some("unknown reply status");
                return Err(-1);
            }
            None => {
                self.why = Some("truncated reply");
                return Err(-1);
            }
        }
        if ru32(&mut n).is_none() {
            self.why = Some("truncated verifier");
            return Err(-1);
        }
        let vl = match ru32(&mut n) {
            Some(v) => v,
            None => {
                self.why = Some("truncated verifier");
                return Err(-1);
            }
        };
        let pad = (vl.wrapping_add(3)) & !3;
        if pad as usize > pkt.len() - n {
            self.why = Some("truncated verifier");
            return Err(-1);
        }
        n += pad as usize;
        let astat = match ru32(&mut n) {
            Some(v) => v,
            None => {
                self.why = Some("truncated accept status");
                return Err(-1);
            }
        };
        self.accept = astat;
        if astat != 0 {
            self.errno = EIO;
            return Err(-1);
        }
        Ok(n)
    }

    fn status(&mut self, r: &mut Xr) -> Option<u32> {
        match r.u32() {
            Some(st) => {
                if st != 0 {
                    self.nfs_status = st;
                    self.errno = EIO;
                    return None;
                }
                Some(st)
            }
            None => {
                self.why = Some("truncated status");
                self.errno = EIO;
                None
            }
        }
    }
}

struct Xr<'a> {
    b: &'a [u8],
    n: usize,
}

impl<'a> Xr<'a> {
    fn new(b: &'a [u8]) -> Self {
        Xr { b, n: 0 }
    }
    fn u32(&mut self) -> Option<u32> {
        if self.n + 4 > self.b.len() {
            return None;
        }
        let v = u32::from_be_bytes([self.b[self.n], self.b[self.n + 1], self.b[self.n + 2], self.b[self.n + 3]]);
        self.n += 4;
        Some(v)
    }
    fn skip(&mut self, k: usize) -> bool {
        let pad = (k + 3) & !3;
        if pad > self.b.len().saturating_sub(self.n) {
            return false;
        }
        self.n += pad;
        true
    }
}

/// Op decode port (`nfs_getattr`/`nfs_lookup`/`nfs_read`/...): output bytes
/// on success, `None` with `why`/`errno`/`nfs_status` set on failure.
fn decode(case: &NfsCase, pay: &[u8], sim: &mut Sim) -> Option<Vec<u8>> {
    let mut r = Xr::new(pay);
    let fail = |sim: &mut Sim, why: &'static str, errno: i32| {
        sim.why = Some(why);
        sim.errno = errno;
        None
    };
    match case.op {
        NfsOp::Portmap => {
            let v = match r.u32() {
                Some(v) => v,
                None => return fail(sim, "truncated port", EIO),
            };
            if v == 0 {
                sim.why = Some("program not registered");
                sim.errno = ENOENT;
                return None;
            }
            Some(v.to_be_bytes().to_vec())
        }
        NfsOp::Mount => {
            sim.status(&mut r)?;
            if !r.skip(NFSCP_FH_LEN) {
                return fail(sim, "short file handle", EIO);
            }
            Some(pay[4..4 + NFSCP_FH_LEN].to_vec())
        }
        NfsOp::Getattr => {
            sim.status(&mut r)?;
            let t = match r.u32() {
                Some(t) => t,
                None => return fail(sim, "truncated attributes", EIO),
            };
            if !r.skip(64) {
                return fail(sim, "truncated attributes", EIO);
            }
            Some(t.to_be_bytes().to_vec())
        }
        NfsOp::Lookup => {
            sim.status(&mut r)?;
            if !r.skip(NFSCP_FH_LEN) || !r.skip(68) {
                return fail(sim, "truncated lookup reply", EIO);
            }
            Some(pay[4..4 + NFSCP_FH_LEN].to_vec())
        }
        NfsOp::Read => {
            sim.status(&mut r)?;
            if !r.skip(68) {
                return fail(sim, "truncated read reply", EIO);
            }
            let mut count = match r.u32() {
                Some(c) => c,
                None => return fail(sim, "truncated read reply", EIO),
            };
            if count > NFSCP_IO as u32 {
                count = NFSCP_IO as u32;
            }
            if count as usize > pay.len() - r.n {
                return fail(sim, "short read data", EIO);
            }
            let out = pay[r.n..r.n + count as usize].to_vec();
            let pad = (count as usize + 3) & !3;
            if pad > pay.len() - r.n {
                return fail(sim, "short read padding", EIO);
            }
            Some(out)
        }
        NfsOp::Write => {
            sim.status(&mut r)?;
            if !r.skip(68) {
                return fail(sim, "truncated write reply", EIO);
            }
            Some(Vec::new())
        }
        NfsOp::Create => {
            sim.status(&mut r)?;
            if !r.skip(NFSCP_FH_LEN) || !r.skip(68) {
                return fail(sim, "truncated create reply", EIO);
            }
            Some(pay[4..4 + NFSCP_FH_LEN].to_vec())
        }
    }
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct NfsChecks {
    pub frame_ok: bool,
    pub req_ok: bool,
    pub verdict_ok: bool,
    pub why_ok: bool,
    pub status_ok: bool,
    pub transport_ok: bool,
    pub payload_ok: bool,
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct NfsResult {
    pub checks: NfsChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub req_len: usize,
    pub rc: i32,
    pub errno: i32,
    pub nsent: u32,
    pub nused: u32,
}

struct Expected {
    err: bool,
    req: Vec<u8>,
    rc: i32,
    errno: i32,
    why: Option<&'static str>,
    nfs_status: u32,
    accept: u32,
    nsent: u32,
    nused: u32,
    out: Vec<u8>,
}

fn simulate(case: &NfsCase) -> Expected {
    let (err, req) = build_request(case);
    let xid = XID0.wrapping_add(1);
    let mut sim = Sim::default();
    if err {
        return Expected {
            err,
            req,
            rc: -1,
            errno: E2BIG,
            why: None,
            nfs_status: 0,
            accept: 0,
            nsent: 0,
            nused: 0,
            out: Vec::new(),
        };
    }
    let mut nsent = 0u32;
    let mut nused = 0u32;
    let mut ri = 0usize;
    let mut rc = -1i32;
    let mut out = Vec::new();
    let mut finished = false;
    'attempts: for _ in 0..=NFSCP_RETRY {
        nsent += 1;
        loop {
            nused += 1;
            let spec = case.replies.get(ri).cloned();
            let pkt = match spec {
                Some(NfsReply::Silent) => {
                    ri += 1;
                    sim.errno = ETIMEDOUT;
                    break;
                }
                Some(s) => {
                    ri += 1;
                    build_reply(case, &s).unwrap_or_default()
                }
                None => {
                    sim.errno = ETIMEDOUT;
                    break;
                }
            };
            match sim.check(&pkt, xid) {
                Ok(off) => {
                    match decode(case, &pkt[off..], &mut sim) {
                        Some(o) => {
                            rc = 0;
                            out = o;
                        }
                        None => rc = -1,
                    }
                    finished = true;
                    break 'attempts;
                }
                Err(-1) => {
                    rc = -1;
                    finished = true;
                    break 'attempts;
                }
                _ => continue,
            }
        }
    }
    if !finished {
        sim.errno = ETIMEDOUT;
    }
    Expected {
        err,
        req,
        rc,
        errno: sim.errno,
        why: sim.why,
        nfs_status: sim.nfs_status,
        accept: sim.accept,
        nsent,
        nused,
        out,
    }
}

#[derive(Debug)]
struct HarnessOut {
    frame: (i32, u32, Vec<u8>),
    res: (i32, i32, Option<String>, u32, u32, u32, u32, Vec<u8>, Vec<u8>),
}

fn decode_hex(s: &str) -> Vec<u8> {
    if s == "-" || s.is_empty() {
        return Vec::new();
    }
    (0..s.len() / 2)
        .map(|i| u8::from_str_radix(&s[i * 2..i * 2 + 2], 16).unwrap_or(0))
        .collect()
}

fn hex_of(b: &[u8]) -> String {
    if b.is_empty() {
        "-".to_string()
    } else {
        b.iter().map(|x| format!("{x:02x}")).collect()
    }
}

fn frame_line(case: &NfsCase) -> String {
    let auth = if case.auth { 1 } else { 0 };
    match case.op {
        NfsOp::Portmap => format!("FRAME portmap {auth} {} {}", case.prog, case.vers),
        NfsOp::Mount => format!("FRAME mount {auth} {}", hex_of(case.dir.as_bytes())),
        NfsOp::Getattr => format!("FRAME getattr {auth} {}", hex_of(&case.fh)),
        NfsOp::Lookup => format!("FRAME lookup {auth} {} {}", hex_of(&case.fh), hex_of(case.name.as_bytes())),
        NfsOp::Read => format!("FRAME read {auth} {} {}", hex_of(&case.fh), case.offset),
        NfsOp::Write => format!("FRAME write {auth} {} {} {}", hex_of(&case.fh), case.offset, hex_of(&case.data)),
        NfsOp::Create => format!("FRAME create {auth} {} {}", hex_of(&case.fh), hex_of(case.name.as_bytes())),
    }
}

fn op_line(case: &NfsCase) -> String {
    let mut s = format!("OP {}", case.op.name());
    match case.op {
        NfsOp::Portmap => s.push_str(&format!(" 7f000001 {} {}", case.prog, case.vers)),
        NfsOp::Mount => s.push_str(&format!(" 7f000001 {} {}", case.port, hex_of(case.dir.as_bytes()))),
        NfsOp::Getattr => s.push_str(&format!(" {}", hex_of(&case.fh))),
        NfsOp::Lookup => s.push_str(&format!(" {} {}", hex_of(&case.fh), hex_of(case.name.as_bytes()))),
        NfsOp::Read => s.push_str(&format!(" {} {}", hex_of(&case.fh), case.offset)),
        NfsOp::Write => s.push_str(&format!(" {} {} {}", hex_of(&case.fh), case.offset, hex_of(&case.data))),
        NfsOp::Create => s.push_str(&format!(" {} {}", hex_of(&case.fh), hex_of(case.name.as_bytes()))),
    }
    for r in &case.replies {
        match r {
            NfsReply::Silent => s.push_str(" T"),
            other => {
                let pkt = build_reply(case, other).unwrap_or_default();
                s.push(' ');
                s.push_str(&hex_of(&pkt));
            }
        }
    }
    s
}

fn run_harness(exe: &Path, case: &NfsCase) -> Result<HarnessOut, String> {
    let auth = if case.auth { 1 } else { 0 };
    let script = format!("RESET\n{}\nRESET {auth}\n{}\n", frame_line(case), op_line(case));
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write harness: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("wait harness: {e}"))?;
    let text = String::from_utf8_lossy(&out.stdout);
    if std::env::var_os("A2E_NFSCP_DEBUG").is_some() {
        eprintln!("NFSCP script:\n{script}NFSCP out:\n{text}");
    }
    let mut frame = None;
    let mut res = None;
    for line in text.lines() {
        let f: Vec<&str> = line.split_whitespace().collect();
        match f.first().copied() {
            Some("REQ") if f.len() >= 4 => {
                frame = Some((
                    f[1].parse::<i32>().unwrap_or(-99),
                    f[2].parse::<u32>().unwrap_or(0),
                    decode_hex(f[3]),
                ));
            }
            Some("RES") if f.len() >= 10 => {
                res = Some((
                    f[1].parse::<i32>().unwrap_or(-99),
                    f[2].parse::<i32>().unwrap_or(-99),
                    if f[3] == "-" { None } else { Some(f[3].to_string()) },
                    f[4].parse::<u32>().unwrap_or(0),
                    f[5].parse::<u32>().unwrap_or(0),
                    f[6].parse::<u32>().unwrap_or(0),
                    f[7].parse::<u32>().unwrap_or(0),
                    decode_hex(f[8]),
                    decode_hex(f[9]),
                ));
            }
            _ => {}
        }
    }
    match (frame, res) {
        (Some(frame), Some(res)) => Ok(HarnessOut { frame, res }),
        _ => Err(format!("harness protocol error: {text}")),
    }
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (dropped xid check).
pub fn run_nfscp_xdr_clean(case: &NfsCase, mutate: bool) -> Result<NfsResult, String> {
    run_nfscp_xdr(case, if mutate { NfsMut::Xid } else { NfsMut::Clean })
}

/// Differential run: harness vs oracle for framing and the reply sequence.
pub fn run_nfscp_xdr(case: &NfsCase, mode: NfsMut) -> Result<NfsResult, String> {
    if !case.in_support() {
        return Err("nfscp case out of support".into());
    }
    let exe = exe(mode)?;
    let exp = simulate(case);
    let h = run_harness(exe, case)?;
    let h2 = run_harness(exe, case)?;
    let replay_identical = format!("{h:?}") == format!("{h2:?}");

    let (f_err, f_n, f_bytes) = &h.frame;
    let frame_ok = (*f_err != 0) == exp.err && *f_n as usize == exp.req.len() && *f_bytes == exp.req;
    let want_req = if exp.nsent == 0 { Vec::new() } else { exp.req.clone() };
    let req_ok = h.res.7 == want_req;
    let verdict_ok = h.res.0 == exp.rc && h.res.1 == exp.errno;
    let want_why = exp.why.map(|w| w.replace(' ', "_"));
    let why_ok = h.res.2 == want_why;
    let status_ok = h.res.3 == exp.nfs_status && h.res.4 == exp.accept;
    let transport_ok = h.res.5 == exp.nsent && h.res.6 == exp.nused;
    let payload_ok = h.res.8 == exp.out;

    let checks = NfsChecks {
        frame_ok,
        req_ok,
        verdict_ok,
        why_ok,
        status_ok,
        transport_ok,
        payload_ok,
        replay_identical,
    };
    let order: [(&'static str, bool); 8] = [
        ("frame", checks.frame_ok),
        ("req", checks.req_ok),
        ("verdict", checks.verdict_ok),
        ("why", checks.why_ok),
        ("status", checks.status_ok),
        ("transport", checks.transport_ok),
        ("payload", checks.payload_ok),
        ("replay", checks.replay_identical),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("nfscp_xdr:{n}"));
    Ok(NfsResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        req_len: exp.req.len(),
        rc: h.res.0,
        errno: h.res.1,
        nsent: h.res.5,
        nused: h.res.6,
    })
}
