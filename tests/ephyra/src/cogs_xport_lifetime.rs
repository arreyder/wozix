//! ROCK Slice 96 `cogs_xport_lifetime_contract` (A2-1504): pin the
//! A2-1499 (`2dac8dea`) dangling-stack-transport UB fix.
//!
//! Pre-fix, `cogs_open_default()` filled a function-local
//! `struct cogs_aq_xport` and handed its address to `cogs_aq_open()`,
//! which stores the pointer in `aq->x`; after the opener returned the
//! pointer dangled into the popped frame (ASan
//! stack-use-after-return in the next poll/close). `cogsfetch.c` had
//! the same pattern. The fix: `cogs_port.c` owns one file-scope
//! `static const struct cogs_aq_xport default_xport` and exposes
//! `cogs_port_xport_default()`; `cogs_open_default()` and `cogsfetch`
//! bind that program-lifetime instance, and `cogs_port_xport()`
//! copies from the same instance.
//!
//! This slice compiles the pinned `cogs_async.c` + `cogs_open.c`
//! verbatim with the `default_xport` block and both port-xport
//! functions extracted verbatim from the pinned `cogs_port.c`
//! (the real file is LLVM-MOS-only inline asm, so its five static
//! `port_*` operations are faked with the same names/signatures in
//! the driver — the same fake-port idiom as ROCK-94). The driver
//! opens sessions from sibling frames, clobbers the popped stack,
//! and checks pointer identity, ops-table integrity, poll/submit
//! after the opener returned, and lease release; it is built with
//! clang ASan+UBSan `use-after-return` detection when available
//! (plain cc fallback — the clobber/identity checks are the
//! deterministic oracle either way). `cogsfetch.c` call sites and
//! the `cogs_port.h` declaration are SHA-256 + text pinned.
//! Twelve targeted mutations must all be killed.

use crate::case::{XtCase, XtInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const XT_REV: &str = "2dac8deae0474cbc45ed3f1a6fa28e5c9edb9554";

pub const XT_OPEN_SHA: &str = "fcf68fd3c1eeff585056f4a36202fa97e2e69d66cb29a006af808c9f912d5f22";
pub const XT_ASYNC_SHA: &str = "a6716ef7a0c454d92a6025f6b2eeed24d38fe49606b9e00ecd209bd24d58acee";
pub const XT_PORT_SHA: &str = "7a72af8e8f9746e20c08ba9f146c06dfc0d44b48b035592afe6e7ac499a09d68";
pub const XT_PORT_H_SHA: &str = "02794205d4621e75f3234551dde9bc0ccacbdc959a49b02576a5add236beb86a";
pub const XT_COGS_H_SHA: &str = "b704f95744966b36d7447bc2dffbf7e96ac43243b423158662419a369278b379";
pub const XT_KSTAT_H_SHA: &str = "9ee0b0141e405f4508e1476732a33073d1b1fb1667616762a420f0f9c6518a1f";
pub const XT_MAUX_H_SHA: &str = "dcc62315359ac0298208ed5e58d53b15d01169b9f2f4f4c2af17889ff542d084";
pub const XT_FETCH_SHA: &str = "d6297cc23724d2a510aebb35463fdbbddda7a3707225263c794baff7532e14ec";

const REL_OPEN: &str = "sdk/maux/common/cogs_open.c";
const REL_ASYNC: &str = "sdk/maux/common/cogs_async.c";
const REL_PORT: &str = "sdk/maux/common/cogs_port.c";
const REL_PORT_H: &str = "sdk/maux/include/cogs_port.h";
const REL_COGS_H: &str = "sdk/maux/include/cogs.h";
const REL_KSTAT_H: &str = "sdk/maux/include/kstat.h";
const REL_MAUX_H: &str = "sdk/maux/include/maux.h";
const REL_FETCH: &str = "apps/maux/cogsfetch.c";

fn xt_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_OPEN, sha: XT_OPEN_SHA },
        PinFile { rel: REL_ASYNC, sha: XT_ASYNC_SHA },
        PinFile { rel: REL_PORT, sha: XT_PORT_SHA },
        PinFile { rel: REL_PORT_H, sha: XT_PORT_H_SHA },
        PinFile { rel: REL_COGS_H, sha: XT_COGS_H_SHA },
        PinFile { rel: REL_KSTAT_H, sha: XT_KSTAT_H_SHA },
        PinFile { rel: REL_MAUX_H, sha: XT_MAUX_H_SHA },
        PinFile { rel: REL_FETCH, sha: XT_FETCH_SHA },
    ]
}

fn xt_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_COGS_XPORT_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1499"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1499 tree (env, sibling, root, git objects).
pub fn xt_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&xt_candidates(), XT_REV, &xt_files())
}


/// Shared ROCK-96/ROCK-98 production text pins (A2-1518): the
/// `cogs_port.c` static default transport, its `cogs_port.h`
/// declaration, and the `cogs_open_default`/`cogsfetch` bind sites.
/// Both slices consume this one helper so the production invariants
/// cannot drift apart; each slice adds its own pins around it
/// (ROCK-96: async store + session zeroing; ROCK-98: harness pins).
pub fn xport_production_text_pins(port: &str, port_h: &str, open: &str, fetch: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("port file-scope static const", port.contains("static const struct cogs_aq_xport default_xport = {")),
        ("port default ops order", port.contains("port_acquire, port_release, port_send, port_recv, port_now")),
        ("port default returns instance", port.contains("const struct cogs_aq_xport *cogs_port_xport_default(void)\n{\n    return &default_xport;\n}")),
        ("port xport copies instance", port.contains("*x = default_xport;")),
        ("port xport null guard", port.contains("if (!x || !p) {")),
        ("open binds default", open.contains("return cogs_aq_open(aq, cogs_port_xport_default(), port);")),
        ("open no local xport", !open.contains("struct cogs_aq_xport x;")),
        ("port_h declares default", port_h.contains("const struct cogs_aq_xport *cogs_port_xport_default(void);")),
        ("fetch const ptr xport", fetch.contains("const struct cogs_aq_xport *xport;")),
        ("fetch binds default", fetch.contains("xport = cogs_port_xport_default();")),
        ("fetch no local xport", !fetch.contains("struct cogs_aq_xport xport;")),
    ]
}

fn text_pins(open: &str, async_c: &str, port: &str, port_h: &str, fetch: &str) -> Vec<(&'static str, bool)> {
    // Shared production pins first (helper order), with this slice's
    // extras inserted at their historical positions so the pin order
    // (and therefore every struct-failure signature) is unchanged.
    let mut v = xport_production_text_pins(port, port_h, open, fetch);
    fn pos(v: &[(&'static str, bool)], name: &str) -> usize {
        v.iter().position(|(n, _)| *n == name).expect(name)
    }
    let at = pos(&v, "open no local xport");
    v.insert(at, ("open zero session", open.contains("memset(aq, 0, sizeof *aq);")));
    let at = pos(&v, "open no local xport") + 1;
    v.insert(at, ("async stores pointer", async_c.contains("    aq->x = x;")));
    v.insert(at + 1, ("async acquires via xport", async_c.contains("if (x->acquire(ctx) != 0)")));
    let at = pos(&v, "fetch no local xport");
    v.insert(at, ("fetch aq_open stored ptr", fetch.contains("cogs_aq_open(&aq, xport, &port)")));
    v.push(("fetch 1499 note", fetch.contains("A2-1499: program-lifetime xport")));
    v
}

pub fn xt_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("cogs_open.c sha", crate::sha256::sha256_hex(&rd(REL_OPEN)) == XT_OPEN_SHA),
        ("cogs_async.c sha", crate::sha256::sha256_hex(&rd(REL_ASYNC)) == XT_ASYNC_SHA),
        ("cogs_port.c sha", crate::sha256::sha256_hex(&rd(REL_PORT)) == XT_PORT_SHA),
        ("cogs_port.h sha", crate::sha256::sha256_hex(&rd(REL_PORT_H)) == XT_PORT_H_SHA),
        ("cogs.h sha", crate::sha256::sha256_hex(&rd(REL_COGS_H)) == XT_COGS_H_SHA),
        ("kstat.h sha", crate::sha256::sha256_hex(&rd(REL_KSTAT_H)) == XT_KSTAT_H_SHA),
        ("maux.h sha", crate::sha256::sha256_hex(&rd(REL_MAUX_H)) == XT_MAUX_H_SHA),
        ("cogsfetch.c sha", crate::sha256::sha256_hex(&rd(REL_FETCH)) == XT_FETCH_SHA),
    ];
    v.extend(text_pins(&txt(REL_OPEN), &txt(REL_ASYNC), &txt(REL_PORT), &txt(REL_PORT_H), &txt(REL_FETCH)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match xt_tree() {
        Ok(t) => xt_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum XtMut {
    Clean,
    XtDefaultStackLocal,
    XtOpsSwap,
    XtDefaultFunctionLocal,
    XtDefaultNotConst,
    XtPortXportNoFill,
    XtPortXportSwapSend,
    XtOpenStackCopy,
    XtOpenNullXport,
    XtAqOpenStoresNull,
    XtAqOpenStackCopy,
    XtFetchStackLocal,
    XtFetchAddrOfLocal,
}

pub const XT_MUTATIONS: [XtMut; 12] = [
    XtMut::XtDefaultStackLocal,
    XtMut::XtOpsSwap,
    XtMut::XtDefaultFunctionLocal,
    XtMut::XtDefaultNotConst,
    XtMut::XtPortXportNoFill,
    XtMut::XtPortXportSwapSend,
    XtMut::XtOpenStackCopy,
    XtMut::XtOpenNullXport,
    XtMut::XtAqOpenStoresNull,
    XtMut::XtAqOpenStackCopy,
    XtMut::XtFetchStackLocal,
    XtMut::XtFetchAddrOfLocal,
];

impl XtMut {
    pub fn tag(self) -> &'static str {
        match self {
            XtMut::Clean => "clean",
            XtMut::XtDefaultStackLocal => "XtDefaultStackLocal",
            XtMut::XtOpsSwap => "XtOpsSwap",
            XtMut::XtDefaultFunctionLocal => "XtDefaultFunctionLocal",
            XtMut::XtDefaultNotConst => "XtDefaultNotConst",
            XtMut::XtPortXportNoFill => "XtPortXportNoFill",
            XtMut::XtPortXportSwapSend => "XtPortXportSwapSend",
            XtMut::XtOpenStackCopy => "XtOpenStackCopy",
            XtMut::XtOpenNullXport => "XtOpenNullXport",
            XtMut::XtAqOpenStoresNull => "XtAqOpenStoresNull",
            XtMut::XtAqOpenStackCopy => "XtAqOpenStackCopy",
            XtMut::XtFetchStackLocal => "XtFetchStackLocal",
            XtMut::XtFetchAddrOfLocal => "XtFetchAddrOfLocal",
        }
    }
    fn family(self) -> &'static str {
        match self {
            XtMut::Clean => "clean",
            XtMut::XtDefaultStackLocal | XtMut::XtOpsSwap | XtMut::XtDefaultFunctionLocal
            | XtMut::XtDefaultNotConst => "default_xport",
            XtMut::XtPortXportNoFill | XtMut::XtPortXportSwapSend => "port_xport",
            XtMut::XtOpenStackCopy | XtMut::XtOpenNullXport => "open_default",
            XtMut::XtAqOpenStoresNull | XtMut::XtAqOpenStackCopy => "aq_open",
            XtMut::XtFetchStackLocal | XtMut::XtFetchAddrOfLocal => "cogsfetch",
        }
    }
    fn index(self) -> usize {
        if self == XtMut::Clean {
            return 0;
        }
        XT_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: XtMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (XtMut::Clean, _) => Ok(src.to_string()),
        (XtMut::XtDefaultStackLocal, REL_PORT) =>
            one(src, "{\n    return &default_xport;\n}", "{\n    struct cogs_aq_xport local = default_xport;\n    return &local;\n}"),
        (XtMut::XtOpsSwap, REL_PORT) =>
            one(src, "    port_acquire, port_release, port_send, port_recv, port_now", "    port_acquire, port_release, (int (*)(void *, const unsigned char *, unsigned))port_recv, (int (*)(void *, unsigned char *, unsigned, unsigned *, unsigned char *))port_send, port_now"),
        (XtMut::XtDefaultFunctionLocal, REL_PORT) => {
            let s = one(src,
                "static const struct cogs_aq_xport default_xport = {\n    port_acquire, port_release, port_send, port_recv, port_now\n};\n\nconst struct cogs_aq_xport *cogs_port_xport_default(void)\n{\n    return &default_xport;\n}",
                "const struct cogs_aq_xport *cogs_port_xport_default(void)\n{\n    static const struct cogs_aq_xport default_xport = {\n        port_acquire, port_release, port_send, port_recv, port_now\n    };\n    return &default_xport;\n}")?;
            // Faithful variant: the copy-out helper dereferences the getter.
            one(&s, "    *x = default_xport;", "    *x = *cogs_port_xport_default();")
        }
        (XtMut::XtDefaultNotConst, REL_PORT) =>
            one(src, "static const struct cogs_aq_xport default_xport = {", "static struct cogs_aq_xport default_xport = {"),
        (XtMut::XtPortXportNoFill, REL_PORT) =>
            one(src, "    *x = default_xport;", "    (void)x; /* mutated: no fill */"),
        (XtMut::XtPortXportSwapSend, REL_PORT) =>
            one(src, "    *x = default_xport;", "    *x = default_xport;\n    x->send = port_recv;\n    x->recv = port_send;"),
        (XtMut::XtOpenStackCopy, REL_OPEN) =>
            one(src,
                "    return cogs_aq_open(aq, cogs_port_xport_default(), port);",
                "    {\n        struct cogs_aq_xport x;\n        if (cogs_port_xport(&x, port) != 0)\n            return -1;\n        return cogs_aq_open(aq, &x, port);\n    }"),
        (XtMut::XtOpenNullXport, REL_OPEN) =>
            one(src, "cogs_aq_open(aq, cogs_port_xport_default(), port)", "cogs_aq_open(aq, 0, port)"),
        (XtMut::XtAqOpenStoresNull, REL_ASYNC) =>
            one(src, "    aq->x = x;", "    aq->x = 0;"),
        (XtMut::XtAqOpenStackCopy, REL_ASYNC) =>
            one(src, "    aq->x = x;", "    { struct cogs_aq_xport lx = *x; aq->x = &lx; }"),
        (XtMut::XtFetchStackLocal, REL_FETCH) =>
            one(src, "    const struct cogs_aq_xport *xport;", "    struct cogs_aq_xport xport;"),
        (XtMut::XtFetchAddrOfLocal, REL_FETCH) =>
            one(src, "cogs_aq_open(&aq, xport, &port)", "cogs_aq_open(&aq, &xport, &port)"),
        _ => Ok(src.to_string()),
    }
}

// ---- verbatim extraction from cogs_port.c ------------------------------------

fn braced_from(src: &str, anchor: &str) -> Result<String, String> {
    let start = src.find(anchor).ok_or_else(|| format!("anchor {anchor:?} not found"))?;
    let open = src[start..].find('{').ok_or("no opening brace")? + start;
    let mut depth = 0i32;
    for (i, ch) in src[open..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(src[start..open + i + 1].to_string());
                }
            }
            _ => {}
        }
    }
    Err("unbalanced braces".into())
}

fn extract_port_snippet(port: &str) -> Result<String, String> {
    let func = braced_from(port, "const struct cogs_aq_xport *cogs_port_xport_default(void)")?;
    let func_start = port.find("const struct cogs_aq_xport *cogs_port_xport_default(void)").unwrap();
    let decl_anchor = "struct cogs_aq_xport default_xport = {";
    let decl_start = port.find(decl_anchor).ok_or("default_xport decl not found")?;
    let snippet = if decl_start >= func_start && decl_start < func_start + func.len() {
        // XtDefaultFunctionLocal mutant: decl lives inside the function;
        // the function text already carries it.
        func
    } else {
        let decl_end = port[decl_start..].find("};").ok_or("decl end")? + decl_start + 2;
        // Widen to include the `static const` prefix when present.
        let line_start = port[..decl_start].rfind('\n').map(|x| x + 1).unwrap_or(0);
        format!("{}\n\n{}", &port[line_start..decl_end], func)
    };
    let xport_fn = braced_from(port, "int cogs_port_xport(struct cogs_aq_xport *x, struct cogs_port *p)")?;
    Ok(format!("{snippet}\n\n{xport_fn}\n"))
}

// ---- the generated driver ----------------------------------------------------

const DRIVER: &str = r##"/* ROCK-96 generated xport lifetime driver (A2-1504). */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>

int _errno;
static int fake_lease;
static unsigned fake_send_len;
static unsigned char fake_send_op;

static int port_acquire(void *ctx) { (void)ctx; if (fake_lease) { errno = EBUSY; return -1; } fake_lease = 1; return 0; }
static void port_release(void *ctx) { (void)ctx; fake_lease = 0; }
static int port_send(void *ctx, const unsigned char *frame, unsigned len) { (void)ctx; fake_send_len = len; fake_send_op = len ? frame[0] : 0; return 0; }
static int port_recv(void *ctx, unsigned char *p, unsigned cap, unsigned *len, unsigned char *op) { (void)ctx; (void)p; (void)cap; *len = 0; *op = 0; return 0; }
static unsigned long port_now(void *ctx) { (void)ctx; return 42UL; }

int cogs_port_bind(struct cogs_port *p, unsigned char slot) {
    if (!p) { errno = EINVAL; return -1; }
    p->slot = slot; p->clean = 0;
    return slot == 6 ? 0 : (errno = ENODEV, -1);
}
int maux_kstat_hw(struct maux_kstat_hw *out) { (void)out; errno = ENOSYS; return -1; }
int maux_hw_has(const struct maux_kstat_hw *hw, unsigned cap) { (void)hw; (void)cap; return 0; }
int maux_hw_slot_of(const struct maux_kstat_hw *hw, unsigned cls) { (void)hw; (void)cls; return -1; }

/*PORT_SNIPPET*/

static int ops_ok(const struct cogs_aq_xport *x) {
    return x && x->acquire == port_acquire && x->release == port_release &&
           x->send == port_send && x->recv == port_recv && x->now == port_now;
}
static void clobber_stack(void) {
    volatile unsigned char buf[1024];
    unsigned i;
    for (i = 0; i < sizeof buf; ++i) buf[i] = (unsigned char)(i * 31u + 7u);
    (void)buf[0];
}
static const struct cogs_aq_xport *call_default_nested(void) {
    const struct cogs_aq_xport *p = cogs_port_xport_default();
    clobber_stack();
    return p;
}
static int open_in_sibling(struct cogs_aq *aq, struct cogs_port *port, unsigned char hint) {
    return cogs_open_default(aq, port, hint);
}

int main(void) {
#ifdef __linux__
    /* A2-1999: the crash mutants must not leave even a `coredumpctl ... none`
       record; RLIMIT_CORE=0 is also set by the Rust pre_exec guard. */
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
#endif
    unsigned kind, p0, p1, p2, p3, p4, p5, p6, p7;
    while (scanf("%u %u %u %u %u %u %u %u %u", &kind, &p0, &p1, &p2, &p3, &p4, &p5, &p6, &p7) == 9) {
        (void)p1; (void)p2; (void)p3; (void)p4; (void)p5; (void)p6; (void)p7;
        switch (kind) {
        case 0:
            if (p0 == 0) {
                const struct cogs_aq_xport *a = cogs_port_xport_default();
                const struct cogs_aq_xport *b = cogs_port_xport_default();
                printf("0 %d %d %d\n", a == b, a != 0, ops_ok(a));
            } else {
                const struct cogs_aq_xport *a = cogs_port_xport_default();
                const struct cogs_aq_xport *b = call_default_nested();
                printf("0 %d %d %d\n", a == b, b != 0, ops_ok(b));
            }
            break;
        case 1:
            if (p0 == 0) {
                struct cogs_aq aq; struct cogs_port port; struct cogs_aq_event ev;
                int rc, pollrc = -77;
                fake_lease = 0;
                memset(&aq, 0xFF, sizeof aq); memset(&port, 0, sizeof port);
                rc = open_in_sibling(&aq, &port, 6);
                clobber_stack();
                if (rc == 0 && aq.x == cogs_port_xport_default() && ops_ok(aq.x))
                    pollrc = cogs_aq_poll(&aq, &ev);
                printf("1 %d %d %d %d %d\n", rc, aq.x == cogs_port_xport_default(), ops_ok(aq.x), pollrc, fake_lease ? 0 : 1);
                if (rc == 0 && aq.x == cogs_port_xport_default() && ops_ok(aq.x)) cogs_aq_close(&aq);
            } else if (p0 == 1) {
                struct cogs_aq aq; struct cogs_port port;
                int rc1, rc2;
                fake_lease = 0;
                memset(&aq, 0, sizeof aq); memset(&port, 0, sizeof port);
                rc1 = open_in_sibling(&aq, &port, 6);
                clobber_stack();
                errno = 0;
                rc2 = cogs_open_default(&aq, &port, 6);
                printf("1 %d %d %d\n", rc1, rc2, errno);
            } else {
                struct cogs_aq aq; struct cogs_port port; int rc;
                fake_lease = 0;
                memset(&aq, 0xFF, sizeof aq); memset(&port, 0, sizeof port);
                errno = 0;
                rc = open_in_sibling(&aq, &port, 3);
                printf("1 %d %d %d\n", rc, errno, aq.x == 0);
            }
            break;
        case 2:
            if (p0 == 0) {
                struct cogs_aq_xport x; struct cogs_port port; int rc;
                memset(&x, 0, sizeof x); memset(&port, 0, sizeof port);
                rc = cogs_port_xport(&x, &port);
                printf("2 %d %d\n", rc, rc == 0 && memcmp(&x, cogs_port_xport_default(), sizeof x) == 0);
            } else if (p0 == 1) {
                struct cogs_port port; int rc;
                memset(&port, 0, sizeof port); errno = 0;
                rc = cogs_port_xport(0, &port);
                printf("2 %d %d\n", rc, errno);
            } else {
                struct cogs_aq_xport x; int rc;
                memset(&x, 0, sizeof x); errno = 0;
                rc = cogs_port_xport(&x, 0);
                printf("2 %d %d\n", rc, errno);
            }
            break;
        case 3:
            if (p0 == 0) {
                struct cogs_aq aq; struct cogs_port port; int rc;
                fake_lease = 0;
                memset(&aq, 0, sizeof aq); memset(&port, 0, sizeof port);
                rc = cogs_aq_open(&aq, cogs_port_xport_default(), &port);
                printf("3 %d %d %d %d\n", rc, aq.x == cogs_port_xport_default(), (int)aq.state, fake_lease ? 1 : 0);
                if (rc == 0) cogs_aq_close(&aq);
            } else if (p0 == 1) {
                struct cogs_aq aq; struct cogs_port port; int rc;
                memset(&aq, 0, sizeof aq); memset(&port, 0, sizeof port); errno = 0;
                rc = cogs_aq_open(&aq, 0, &port);
                printf("3 %d %d %d\n", rc, errno, (int)aq.state);
            } else {
                struct cogs_aq aq; struct cogs_port port; int rc1, rc2;
                fake_lease = 0;
                memset(&aq, 0, sizeof aq); memset(&port, 0, sizeof port);
                rc1 = cogs_aq_open(&aq, cogs_port_xport_default(), &port);
                errno = 0;
                rc2 = cogs_aq_open(&aq, cogs_port_xport_default(), &port);
                printf("3 %d %d %d\n", rc1, rc2, errno);
                if (rc1 == 0) cogs_aq_close(&aq);
            }
            break;
        default: {
            struct cogs_aq aq; struct cogs_port port; struct cogs_aq_event ev;
            int rc, subrc = -77, pollrc = -77;
            fake_lease = 0; fake_send_len = 0; fake_send_op = 0;
            memset(&aq, 0, sizeof aq); memset(&port, 0, sizeof port);
            rc = open_in_sibling(&aq, &port, 6);
            clobber_stack();
            if (rc == 0 && aq.x == cogs_port_xport_default() && ops_ok(aq.x)) {
                subrc = cogs_aq_submit(&aq, 0x10, 0x95, (const unsigned char *)"AB", 2, 0);
                pollrc = cogs_aq_poll(&aq, &ev);
            }
            printf("4 %d %d %u %u %d\n", rc, subrc, fake_send_len, (unsigned)fake_send_op, pollrc);
            if (rc == 0) cogs_aq_close(&aq);
            break;
        }
        }
        fflush(stdout);
    }
    return 0;
}
"##;

struct XtBuild {
    bin: PathBuf,
    asan: bool,
    open: String,
    async_c: String,
    port: String,
    port_h: String,
    fetch: String,
    dir: PathBuf,
}

fn build_for(mode: XtMut) -> Result<&'static XtBuild, String> {
    static B: [OnceLock<Result<XtBuild, String>>; 13] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: XtMut) -> Result<XtBuild, String> {
    let tree = xt_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let open = mutated(mode, REL_OPEN, &rd(REL_OPEN)?)?;
    let async_c = mutated(mode, REL_ASYNC, &rd(REL_ASYNC)?)?;
    let port = mutated(mode, REL_PORT, &rd(REL_PORT)?)?;
    let port_h = rd(REL_PORT_H)?;
    let fetch = mutated(mode, REL_FETCH, &rd(REL_FETCH)?)?;
    let snippet = extract_port_snippet(&port)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-xt-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("cogs_open.c"), &open).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("cogs_async.c"), &async_c).map_err(|e| e.to_string())?;
    let src = dir.join("driver.c");
    std::fs::write(&src, DRIVER.replace("/*PORT_SNIPPET*/", &snippet)).map_err(|e| e.to_string())?;
    let bin = dir.join("driver");
    let inc = tree.join("sdk/maux/include");
    let try_cc = |cc: &str, extra: &[&str]| -> bool {
        let out = Command::new(cc)
            .args(["-std=c99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-I"])
            .arg(&inc).arg("-I").arg(&dir)
            .args(extra)
            .arg("-o").arg(&bin)
            .arg(dir.join("cogs_async.c")).arg(dir.join("cogs_open.c")).arg(&src)
            .env("CCACHE_DISABLE", "1")
            .output();
        matches!(out, Ok(o) if o.status.success())
    };
    // ASan reserves ~15 TiB of shadow VA, which the campaign's 4 GiB
    // address-space cap (ulimit -v) refuses; only attempt the sanitized
    // build when this process runs uncapped. Under the cap the driver's
    // sibling-frame clobber + pointer-identity checks are the oracle.
    let asan_flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fsanitize-address-use-after-return=always"];
    let asan = !address_space_capped() && try_cc("clang", &asan_flags);
    if !asan {
        let cc = std::env::var("CC").unwrap_or_else(|_| "cc".to_string());
        if !try_cc(&cc, &[]) {
            return Err("host compile failed (clang ASan and plain cc both)".into());
        }
    }
    Ok(XtBuild { bin, asan, open, async_c, port, port_h, fetch, dir })
}


/// True when RLIMIT_AS is finite (the ROCK campaign runs under
/// `ulimit -v 4194304`); ASan's shadow reservation cannot fit under it.
fn address_space_capped() -> bool {
    let limits = match std::fs::read_to_string("/proc/self/limits") {
        Ok(l) => l,
        Err(_) => return false,
    };
    for line in limits.lines() {
        if let Some(rest) = line.strip_prefix("Max address space") {
            let fields: Vec<&str> = rest.split_whitespace().collect();
            if let Some(first) = fields.first() {
                return *first != "unlimited";
            }
        }
    }
    false
}

// ---- the Rust oracle -----------------------------------------------------------

fn model_line(inp: &XtInput) -> String {
    match (inp.kind, inp.p0) {
        (0, _) => "0 1 1 1".into(),
        (1, 0) => "1 0 1 1 0 0".into(), // last digit: lease held at poll time (close runs after the print)
        (1, 1) => "1 0 -1 16".into(),
        (1, _) => "1 -1 19 1".into(),
        (2, 0) => "2 0 1".into(),
        (2, _) => "2 -1 22".into(),
        (3, 0) => "3 0 1 1 1".into(),
        (3, 1) => "3 -1 22 0".into(),
        (3, _) => "3 0 -1 16".into(),
        (5, _) => "5 1".into(),
        _ => "4 0 0 5 16 0".into(),
    }
}

/// Decl-scope probes over the (possibly mutated) port text.
fn probe_xt(build: &XtBuild, inp: &XtInput) -> bool {
    let port = &build.port;
    match inp.p0 {
        0 => {
            let decl = port.find("struct cogs_aq_xport default_xport = {");
            let getter = port.find("const struct cogs_aq_xport *cogs_port_xport_default(void)");
            matches!((decl, getter), (Some(d), Some(g)) if d < g)
        }
        1 => port.contains("return &default_xport;"),
        2 => port.contains("*x = default_xport;"),
        3 => {
            // File-scope `static const` decl before the getter.
            let decl = port.find("struct cogs_aq_xport default_xport = {");
            let getter = port.find("const struct cogs_aq_xport *cogs_port_xport_default(void)");
            match (decl, getter) {
                (Some(d), Some(g)) if d < g => {
                    let line_start = port[..d].rfind('\n').map(|x| x + 1).unwrap_or(0);
                    port[line_start..d].contains("static const")
                }
                _ => false,
            }
        }
        4 => build.fetch.contains("const struct cogs_aq_xport *xport;"),
        _ => build.fetch.contains("cogs_aq_open(&aq, xport, &port)"),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct XtRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_driver(build: &XtBuild, stdin: &[u8]) -> Result<String, String> {
    use std::io::Write;
    let mut cmd = Command::new(&build.bin);
    crate::tmp::suppress_core_dump(&mut cmd);
    cmd.stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped());
    if build.asan {
        cmd.env("ASAN_OPTIONS", "detect_stack_use_after_return=1:detect_leaks=0"); // leaks are not this slice's contract; LSan also cannot run under every sandbox ptrace policy
    }
    let mut child = cmd.spawn().map_err(|e| format!("spawn {}: {e}", build.bin.display()))?;
    child.stdin.as_mut().ok_or("stdin")?.write_all(stdin).map_err(|e| e.to_string())?;
    let out = child.wait_with_output().map_err(|e| e.to_string())?;
    if !out.status.success() {
        return Err(format!("driver exit {:?}: {}", out.status.code(), String::from_utf8_lossy(&out.stderr)));
    }
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

fn struct_checks(build: &XtBuild) -> Vec<(&'static str, bool)> {
    text_pins(&build.open, &build.async_c, &build.port, &build.port_h, &build.fetch)
}

pub fn run_xt(case: &XtCase, mode: XtMut) -> Result<XtRun, String> {
    if !pins_ok() {
        return Err("cogs_xport_lifetime_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("cogs_xport_lifetime_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    // Kind-5 inputs are decl-scope probes over the port text (the
    // function-local-default mutant is only observable there); kinds
    // 0..=4 go to the compiled driver.
    let driver_inputs: Vec<&XtInput> = case.inputs.iter().filter(|i| i.kind < 5).collect();
    let input: String = driver_inputs.iter()
        .map(|i| format!("{} {} {} {} {} {} {} {} {}\n", i.kind, i.p0, i.p1, i.p2, i.p3, i.p4, i.p5, i.p6, i.p7))
        .collect();
    let raw = run_driver(build, input.as_bytes())?;
    let mut driver_lines = raw.lines().map(|l| l.to_string());
    let mut got: Vec<String> = Vec::new();
    for i in &case.inputs {
        if i.kind < 5 {
            got.push(driver_lines.next().unwrap_or_default());
        } else {
            got.push(format!("5 {}", if probe_xt(build, i) { 1 } else { 0 }));
        }
    }
    let exp: Vec<String> = case.inputs.iter().map(model_line).collect();
    if got.len() != exp.len() {
        failures.push(format!("xt:lines exp={} got={}", exp.len(), got.len()));
    }
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("xt:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in struct_checks(build) {
        if !ok {
            failures.push(format!("xt:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(XtRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_xt_clean(case: &XtCase, _mutate: bool) -> Result<XtRun, String> {
    run_xt(case, XtMut::Clean)
}

/// One tripwire per `XT_MUTATIONS` family.
pub fn xt_witness_case() -> XtCase {
    XtCase { inputs: crate::case::xt_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct XtMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

/// Per-mutant audit: build the mutant and replay the witness; 100%
/// killed is the slice contract. The audit JSON is written outside any
/// `/tmp/wozix-ephyra-*` path by the caller.
pub fn xt_mutation_audit() -> Vec<XtMutantAudit> {
    static A: OnceLock<Vec<XtMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = xt_witness_case();
        let mut v = Vec::new();
        for m in XT_MUTATIONS {
            let (killed, by) = match run_xt(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".into()),
                Err(e) => (true, format!("run-error:{e}")),
            };
            v.push(XtMutantAudit {
                mutant: m.tag().to_string(),
                family: m.family().to_string(),
                killed,
                killed_by: by,
            });
        }
        v
    }).clone()
}

/// Audit JSON must not use the reserved `a2-ephyra-` /tmp prefix.
pub fn write_audit_json(audit: &[XtMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = xt_witness_case();
        assert!(case.in_support());
        let r = run_xt(&case, XtMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = xt_mutation_audit();
        assert_eq!(audit.len(), XT_MUTATIONS.len());
        for a in &audit {
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("xt:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = XtCase {
            inputs: vec![
                XtInput { kind: 1, p0: 2, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                XtInput { kind: 4, p0: 0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::xt_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = xt_witness_case();
        for cand in crate::case::xt_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
