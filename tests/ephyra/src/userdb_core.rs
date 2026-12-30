//! ROCK Slice 61 `userdb_core` (A2-1339): pin the
//! `/etc/passwd` editing core from the read-only a2-1314 tree
//! (`317ed85b`, sibling default for `$A2_USERDB_TREE`) by
//! compiling the real `apps/maux/userdb_core.h` (plus `pwdb.h`,
//! `pwhash.h`, and the host `maux.h` shim) on host from a temp
//! copy, mirroring the `fsck_core`/`cron_core` slices.
//! Invariants: user-name shape (1..16, `[a-z_][a-z0-9_-]*`),
//! passwd line parsing with comment/blank/malformed rejection
//! and fixed-field truncation, leading-digit UID/GID parsing,
//! `udb_uid_used`/`udb_next_uid` (1000..60000 window), bounded
//! `udb_line` serialization, and `udb_insert`/`udb_remove`
//! buffer edits. Independent Rust models predict every result.

use crate::case::{UdbCase, UdbInput, UDB_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const USERDB_CORE_H_SHA: &str = "22f386de564acdce63998e1e9adf5f0eeedefaad36d870b4d2703d982da7e4c4";
const USERDB_HOST_TEST_SHA: &str = "904d56598f7b4bdb0bfd7720fe17b0f276fd10af57e35c6ac80914568f4f363e";
const PWDB_H_SHA: &str = "ceef63d651d7d993e6f5306ed1e637521d8ba59f2b36e8271d51379e75a3980e";
const PWHASH_H_SHA: &str = "700fbc671e0dadd28bb07d6fb6da52f6dafe2f8e6ecd3dae6c0cd05a47ff84c0";
const MAUX_SHIM_SHA: &str = "cfe7d29fcb6b0753f02b5d7d73dca6d740038db58d27b7358d9907fe94d4cdeb";

/// Resolve the pinned a2-1314 tree (`$A2_USERDB_TREE`, sibling
/// `a2-1314`, then root) by the `userdb_core.h` pin.
pub fn udb_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_USERDB_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1314"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if crate::sha256::sha256_hex(&std::fs::read(p.join("apps/maux/userdb_core.h")).unwrap_or_default()) == USERDB_CORE_H_SHA {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned userdb tree ({}); set A2_USERDB_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned a2-1314 bytes.
pub fn udb_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let (ch, ht, pw, ph, mx) = (
        rd("apps/maux/userdb_core.h"),
        rd("apps/maux/userdb_host_test.c"),
        rd("apps/maux/pwdb.h"),
        rd("apps/maux/pwhash.h"),
        rd("apps/maux/test/hostinc/maux.h"),
    );
    let cs = String::from_utf8_lossy(&ch).into_owned();
    let ps = String::from_utf8_lossy(&pw).into_owned();
    vec![
        ("userdb_core_h_sha", crate::sha256::sha256_hex(&ch) == USERDB_CORE_H_SHA),
        ("userdb_host_test_sha", crate::sha256::sha256_hex(&ht) == USERDB_HOST_TEST_SHA),
        ("pwdb_h_sha", crate::sha256::sha256_hex(&pw) == PWDB_H_SHA),
        ("pwhash_h_sha", crate::sha256::sha256_hex(&ph) == PWHASH_H_SHA),
        ("maux_shim_sha", crate::sha256::sha256_hex(&mx) == MAUX_SHIM_SHA),
        ("uid_window", cs.contains("#define UDB_UID_MAX 60000")),
        ("name_len_16", cs.contains("if (i >= 16)")),
        ("name_first_class", cs.contains("if (!((c >= 'a' && c <= 'z') || c == '_'))")),
        ("name_tail_class", cs.contains("} else if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||")),
        ("next_init_min_minus1", cs.contains("unsigned max = UDB_UID_MIN - 1;")),
        ("next_cap_zero", cs.contains("return max >= UDB_UID_MAX ? 0 : max + 1;")),
        ("insert_fit", cs.contains("if (pwdb_len + (int)n + 2 > PWDB_MAX)")),
        ("insert_lead_nl", cs.contains("if (pwdb_len > 0 && pwdb_buf[pwdb_len - 1] != '\\n')")),
        ("cat_bound", cs.contains("if (*n + 1 >= cap)")),
        ("cat_u_zero", cs.contains("if (v == 0)")),
        ("line_uid_then_gid", cs.contains("udb_cat_u(out, &n, cap, uid)")),
        ("remove_keep_newline", cs.contains("if (end < pwdb_len)\n        end++;")),
        ("pwdb_max_2000", ps.contains("#define PWDB_MAX  2000")),
        ("pwdb_num_leading_digits", ps.contains("for (i = 0; i < len && p[i] >= '0' && p[i] <= '9'; i++)")),
        ("pwdb_seven_fields", ps.contains("if (nf >= 7)")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| udb_tree().map(|t| udb_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation (temp copy of the real header).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum UdbMut {
    Clean,
    NameLen17,
    NameFirstDigit,
    NameUpperTail,
    NextUidCapSkip,
    NextUidInitOff,
    InsertEmptySkip,
    InsertLeadNlSkip,
    LineBoundOff,
    CatUZeroSkip,
    RemoveKeepNl,
    LineUidGidSwap,
}

pub const UDB_MUTATIONS: [UdbMut; 11] = [
    UdbMut::NameLen17,
    UdbMut::NameFirstDigit,
    UdbMut::NameUpperTail,
    UdbMut::NextUidCapSkip,
    UdbMut::NextUidInitOff,
    UdbMut::InsertEmptySkip,
    UdbMut::InsertLeadNlSkip,
    UdbMut::LineBoundOff,
    UdbMut::CatUZeroSkip,
    UdbMut::RemoveKeepNl,
    UdbMut::LineUidGidSwap,
];

impl UdbMut {
    fn tag(self) -> &'static str {
        match self {
            UdbMut::Clean => "clean",
            UdbMut::NameLen17 => "name-len17",
            UdbMut::NameFirstDigit => "name-first-digit",
            UdbMut::NameUpperTail => "name-upper-tail",
            UdbMut::NextUidCapSkip => "next-cap-skip",
            UdbMut::NextUidInitOff => "next-init-off",
            UdbMut::InsertEmptySkip => "insert-empty-skip",
            UdbMut::InsertLeadNlSkip => "insert-lead-nl-skip",
            UdbMut::LineBoundOff => "line-bound-off",
            UdbMut::CatUZeroSkip => "catu-zero-skip",
            UdbMut::RemoveKeepNl => "remove-keep-nl",
            UdbMut::LineUidGidSwap => "line-uid-gid-swap",
        }
    }
    fn index(self) -> usize {
        match self {
            UdbMut::Clean => 0,
            UdbMut::NameLen17 => 1,
            UdbMut::NameFirstDigit => 2,
            UdbMut::NameUpperTail => 3,
            UdbMut::NextUidCapSkip => 4,
            UdbMut::NextUidInitOff => 5,
            UdbMut::InsertEmptySkip => 6,
            UdbMut::InsertLeadNlSkip => 7,
            UdbMut::LineBoundOff => 8,
            UdbMut::CatUZeroSkip => 9,
            UdbMut::RemoveKeepNl => 10,
            UdbMut::LineUidGidSwap => 11,
        }
    }
}

fn patch1(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

/// Host driver: compiles the REAL userdb_core.h (+ pwdb.h,
/// pwhash.h, maux shim) from the pinned tree (temp copies).
/// Ops on stdin (file scenarios are written to argv[1]/passwd
/// and loaded with pwdb_load first):
///   V <name_idx>            -> R <udb_valid_name>
///   F <scen> P              -> R <ok_count> <fnv(fields)>
///   F <scen> N              -> R <udb_next_uid>
///   F <scen> U <uid_idx>    -> R <udb_uid_used>
///   F <scen> L <find_idx>   -> R <rc> <uid> <gid> <fnv>
///   F <scen> I <ins_idx>    -> R <rc> <len> <fnv(buf)>
///   F <scen> X <find_idx>   -> R <found> <len> <fnv(buf)>
///   S <variant>             -> R <len or -1> <fnv(out)>
const DRIVER_C: &str = r##"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char pwfile[512], pwlock[520], pwnew[520];
#define PWDB_FILE pwfile
#define PWDB_LOCK pwlock
#define PWDB_NEW pwnew
#include "userdb_core.h"
static const char *NAMES[16] = {
    "apple", "_svc", "a1-b_2", "", "Apple", "1apple", "-apple",
    "app le", "a:pple", "averyverylongname", "averylongname123",
    "_", "a", "Z", "abC", "abcdefghijklmnop"
};
static const char *FINDN[12] = {
    "root", "bin", "apple", "carol", "dup", "low", "missing",
    "okuser", "bad", "", "x", "averyverylongname1234567890"
};
static const unsigned UIDS[8] = {0, 1, 1000, 1001, 60000, 60001, 999, 42};
static unsigned h32(const unsigned char *p, unsigned n){
    unsigned h = 2166136261u;
    for (unsigned i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}
static unsigned ent_hash(const struct pwdb_ent *e){
    unsigned h = 2166136261u;
    const char *parts[4] = {e->name, e->hash, e->dir, e->shell};
    for (int k = 0; k < 4; k++) {
        for (const char *s = parts[k]; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
        h ^= 0xffu; h *= 16777619u;
    }
    h ^= e->uid; h *= 16777619u;
    h ^= e->gid; h *= 16777619u;
    return h;
}
static void put_text(const char *t){
    FILE *f = fopen(pwfile, "w");
    if (f) { fputs(t, f); fclose(f); }
}
static char longbuf[512];
static const char *scen_text(int idx){
    switch (idx % 8) {
    case 0: return "root:$aaaa:0:0:Super User:/root:/bin/msh\n"
        "bin:*:1:1:System Binaries:/bin:/bin/false\n"
        "apple:$bbbb:1000:100:Apple User:/home/apple:/bin/msh\n"
        "# a comment\n";
    case 1: return "root:$aaaa:0:0:Super User:/root:/bin/msh\n"
        "apple:$bbbb:1000:100:Apple User:/home/apple:/bin/msh\n"
        "bin:*:1:1:System Binaries:/bin:/bin/false";
    case 2: return "# only a comment\n\n# another\n";
    case 3: return "short:line\n"
        "okuser:x:1005:100:G:/h:/bin/msh\n\n"
        "bad:*:99999999999999:2:G:/h:/bin/sh\n"
        ":*:7:7::/h:/bin/sh\n";
    case 4: strcpy(longbuf,
        "averyverylongname1234567890:hashhashhashhashhashhashh:12x9:-3:Gecos:"
        "/home/averyverylongdirectorynamethatexceedsfortyeightcharsxx"
        ":/bin/verylongshellpaththatexceedsthirtyonecharsxx:extra\n");
        return longbuf;
    case 5: return "maxu:*:60000:100::/h:/bin/sh\n"
        "near:*:59999:100::/h:/bin/sh\n";
    case 6: return "";
    default: return "dup:*:500:5::/h:/bin/sh\n"
        "dup:*:501:6::/h2:/bin/sh\n"
        "low:*:42:42::/h:/bin/sh\n";
    }
}
static const char *INS[5];
static const char *ins_line(int idx){
    switch (idx % 5) {
    case 0: return "carol:*:1002:100::/home/carol:/bin/msh\n";
    case 1: return "carol:*:1002:100::/home/carol:/bin/msh";
    case 2: return "";
    case 3: return "x";
    default: memset(longbuf, 'y', 100); longbuf[100] = '\n'; longbuf[101] = 0;
        return longbuf;
    }
}
static char outbuf[512];
static void op_line(int idx){
    const char *name, *hash, *gecos, *dir, *shell;
    unsigned uid, gid, cap;
    switch (idx % 6) {
    case 0: name="carol"; hash="*"; uid=1002; gid=100; gecos="";
        dir="/home/carol"; shell="/bin/msh"; cap=160; break;
    case 1: name="root"; hash="$aaaa"; uid=0; gid=0; gecos="Super User";
        dir="/root"; shell="/bin/msh"; cap=160; break;
    case 2: name="carol"; hash="*"; uid=1002; gid=100; gecos="";
        dir="/home/carol"; shell="/bin/msh"; cap=40; break;
    case 3: name="carol"; hash="*"; uid=1002; gid=100; gecos="";
        dir="/home/carol"; shell="/bin/msh"; cap=39; break;
    case 4: name="a"; hash="b"; uid=7; gid=8; gecos="c";
        dir="d"; shell="e"; cap=2; break;
    default: name="averyverylongusername"; hash="longhashvalueindeed";
        uid=60000; gid=60001; gecos="Some Gecos Text Here";
        dir="/home/averyverylongdirectory"; shell="/bin/verylongshell"; cap=40; break;
    }
    int len = udb_line(outbuf, cap, name, hash, uid, gid, gecos, dir, shell);
    if (len < 0) printf("R -1 0\n");
    else printf("R %d %u\n", len, h32((const unsigned char *)outbuf, (unsigned)len));
}
int main(int argc, char **argv){
    if (argc != 2) return 2;
    snprintf(pwfile, sizeof pwfile, "%s/passwd", argv[1]);
    snprintf(pwlock, sizeof pwlock, "%s.lock", pwfile);
    snprintf(pwnew, sizeof pwnew, "%s.new", pwfile);
    static char linebuf[4096];
    struct pwdb_ent e;
    while (fgets(linebuf, sizeof linebuf, stdin)) {
        char op[8]={0};
        if (sscanf(linebuf, "%7s", op) != 1) continue;
        if (!strcmp(op, "V")) {
            int a = 0; sscanf(linebuf, "%*s %d", &a);
            printf("R %d\n", udb_valid_name(NAMES[a % 16]));
        } else if (!strcmp(op, "S")) {
            int a = 0; sscanf(linebuf, "%*s %d", &a);
            op_line(a);
        } else if (!strcmp(op, "F")) {
            int scen = 0; char sub[8]={0};
            sscanf(linebuf, "%*s %d %7s", &scen, sub);
            put_text(scen_text(scen));
            int rc = pwdb_load();
            if (rc != 0) { printf("R loadfail\n"); fflush(stdout); continue; }
            if (!strcmp(sub, "P")) {
                unsigned cnt = 0, h = 2166136261u;
                int off = 0, ok;
                struct pwdb_ent t;
                while (off >= 0 && off < pwdb_len) {
                    off = pwdb_line(off, &t, &ok);
                    if (ok) { cnt++; h ^= ent_hash(&t); h *= 16777619u; }
                }
                printf("R %u %u\n", cnt, h);
            } else if (!strcmp(sub, "N")) {
                printf("R %u\n", udb_next_uid());
            } else if (!strcmp(sub, "U")) {
                int a = 0; sscanf(linebuf, "%*s %*d %*s %d", &a);
                printf("R %d\n", udb_uid_used(UIDS[a % 8]));
            } else if (!strcmp(sub, "L")) {
                int a = 0; sscanf(linebuf, "%*s %*d %*s %d", &a);
                int r = pwdb_find(FINDN[a % 12], &e);
                if (r == 0) printf("R 0 %u %u %u\n", e.uid, e.gid, ent_hash(&e));
                else printf("R -1 0 0 0\n");
            } else if (!strcmp(sub, "I")) {
                int a = 0; sscanf(linebuf, "%*s %*d %*s %d", &a);
                int r = udb_insert(ins_line(a));
                printf("R %d %d %u\n", r, pwdb_len,
                       h32((const unsigned char *)pwdb_buf, (unsigned)pwdb_len));
            } else if (!strcmp(sub, "X")) {
                int a = 0; sscanf(linebuf, "%*s %*d %*s %d", &a);
                int r = pwdb_find(FINDN[a % 12], &e);
                if (r == 0) udb_remove(&e);
                printf("R %d %d %u\n", r == 0, pwdb_len,
                       h32((const unsigned char *)pwdb_buf, (unsigned)pwdb_len));
            }
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: UdbMut) -> Result<PathBuf, String> {
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-udb-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let tree = udb_tree()?;
    let rd = |rel: &str| -> Result<String, String> {
        Ok(String::from_utf8_lossy(&std::fs::read(tree.join(rel)).map_err(|e| e.to_string())?).into_owned())
    };
    let mut hdr = rd("apps/maux/userdb_core.h")?;
    match mode {
        UdbMut::NameLen17 => hdr = patch1(&hdr, "        if (i >= 16)",
            "        if (i >= 17) /* A2-1339 mutation */", "NameLen17")?,
        UdbMut::NameFirstDigit => hdr = patch1(&hdr,
            "if (!((c >= 'a' && c <= 'z') || c == '_'))",
            "if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) /* A2-1339 mutation */", "NameFirstDigit")?,
        UdbMut::NameUpperTail => hdr = patch1(&hdr,
            "} else if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||",
            "} else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || /* A2-1339 mutation */", "NameUpperTail")?,
        UdbMut::NextUidCapSkip => hdr = patch1(&hdr, "return max >= UDB_UID_MAX ? 0 : max + 1;",
            "return max + 1; /* A2-1339 mutation */", "NextUidCapSkip")?,
        UdbMut::NextUidInitOff => hdr = patch1(&hdr, "unsigned max = UDB_UID_MIN - 1;",
            "unsigned max = UDB_UID_MIN; /* A2-1339 mutation */", "NextUidInitOff")?,
        UdbMut::InsertEmptySkip => hdr = patch1(&hdr, "    if (!n)\n        return -1;",
            "    if (0) /* A2-1339 mutation */", "InsertEmptySkip")?,
        UdbMut::InsertLeadNlSkip => hdr = patch1(&hdr,
            "if (pwdb_len > 0 && pwdb_buf[pwdb_len - 1] != '\\n')",
            "if (0) /* A2-1339 mutation */", "InsertLeadNlSkip")?,
        UdbMut::LineBoundOff => hdr = patch1(&hdr,
            "        if (*n + 1 >= cap)\n            return -1;\n        out[(*n)++] = *s++;",
            "        if (*n + 1 > cap) /* A2-1339 mutation */\n            return -1;\n        out[(*n)++] = *s++;", "LineBoundOff")?,
        UdbMut::CatUZeroSkip => hdr = patch1(&hdr, "    if (v == 0)\n        b[i++] = '0';",
            "    if (0) /* A2-1339 mutation */\n        b[i++] = '0';", "CatUZeroSkip")?,
        UdbMut::RemoveKeepNl => hdr = patch1(&hdr, "    if (end < pwdb_len)\n        end++;",
            "    if (0) /* A2-1339 mutation */\n        end++;", "RemoveKeepNl")?,
        UdbMut::LineUidGidSwap => hdr = patch1(&hdr, "udb_cat_u(out, &n, cap, uid)",
            "udb_cat_u(out, &n, cap, gid) /* A2-1339 mutation */", "LineUidGidSwap")?,
        UdbMut::Clean => {}
    }
    for (rel, name) in [("apps/maux/pwdb.h", "pwdb.h"), ("apps/maux/pwhash.h", "pwhash.h"), ("apps/maux/test/hostinc/maux.h", "maux.h")] {
        std::fs::write(dir.join(name), rd(rel)?).map_err(|e| e.to_string())?;
    }
    std::fs::write(dir.join("userdb_core.h"), &hdr).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("udb_driver");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-unused-variable", "-no-pie"])
        .arg(format!("-I{}", dir.display()))
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc userdb_core ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: UdbMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 12] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the a2-1314 spec) ----

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

const NAMES: [&str; 16] = [
    "apple", "_svc", "a1-b_2", "", "Apple", "1apple", "-apple",
    "app le", "a:pple", "averyverylongname", "averylongname123",
    "_", "a", "Z", "abC", "abcdefghijklmnop",
];
const FINDN: [&str; 12] = [
    "root", "bin", "apple", "carol", "dup", "low", "missing",
    "okuser", "bad", "", "x", "averyverylongname1234567890",
];
const UIDS: [u32; 8] = [0, 1, 1000, 1001, 60000, 60001, 999, 42];
const PWDB_MAX: usize = 2000;

fn valid_name(n: &[u8]) -> i32 {
    if n.is_empty() {
        return 0;
    }
    for (i, &c) in n.iter().enumerate() {
        if i >= 16 {
            return 0;
        }
        let ok = if i == 0 {
            c.is_ascii_lowercase() || c == b'_'
        } else {
            c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'_' || c == b'-'
        };
        if !ok {
            return 0;
        }
    }
    1
}

#[derive(Clone, Default)]
struct Ent {
    name: Vec<u8>,
    hash: Vec<u8>,
    uid: u32,
    gid: u32,
    dir: Vec<u8>,
    shell: Vec<u8>,
    hash_at: usize,
}

fn trunc(s: &[u8], cap: usize) -> Vec<u8> {
    s.iter().take(cap - 1).copied().collect()
}

fn pwdb_num(s: &[u8]) -> u32 {
    let mut v: u32 = 0;
    for &c in s {
        if !c.is_ascii_digit() {
            break;
        }
        v = v.wrapping_mul(10).wrapping_add((c - b'0') as u32);
    }
    v
}

/// Mirror of pwdb_line over `buf`: (ok entries, next offsets).
fn parse_entries(buf: &[u8]) -> Vec<Ent> {
    let mut out = Vec::new();
    let mut off = 0usize;
    while off < buf.len() {
        let end = buf[off..].iter().position(|&c| c == b'\n').map(|i| off + i).unwrap_or(buf.len());
        if buf[off] != b'#' && end > off {
            let mut f: Vec<usize> = vec![off];
            for i in off..end {
                if f.len() >= 8 {
                    break;
                }
                if buf[i] == b':' {
                    f.push(i + 1);
                }
            }
            if f.len() >= 7 {
                f.push(end + 1);
                let fld = |k: usize| -> &[u8] { &buf[f[k]..f[k + 1] - 1] };
                out.push(Ent {
                    name: trunc(fld(0), 24),
                    hash: trunc(fld(1), 20),
                    uid: pwdb_num(fld(2)),
                    gid: pwdb_num(fld(3)),
                    dir: trunc(fld(5), 48),
                    shell: trunc(&buf[f[6]..end], 32),
                    hash_at: f[1],
                });
            }
        }
        if end >= buf.len() {
            break;
        }
        off = end + 1;
    }
    out
}

fn ent_hash(e: &Ent) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for part in [&e.name, &e.hash, &e.dir, &e.shell] {
        for &b in part.iter() {
            h ^= b as u32;
            h = h.wrapping_mul(0x01000193);
        }
        h ^= 0xff;
        h = h.wrapping_mul(0x01000193);
    }
    h ^= e.uid;
    h = h.wrapping_mul(0x01000193);
    h ^= e.gid;
    h = h.wrapping_mul(0x01000193);
    h
}

fn scen_text(idx: usize) -> Vec<u8> {
    match idx % 8 {
        0 => b"root:$aaaa:0:0:Super User:/root:/bin/msh\nbin:*:1:1:System Binaries:/bin:/bin/false\napple:$bbbb:1000:100:Apple User:/home/apple:/bin/msh\n# a comment\n".to_vec(),
        1 => b"root:$aaaa:0:0:Super User:/root:/bin/msh\napple:$bbbb:1000:100:Apple User:/home/apple:/bin/msh\nbin:*:1:1:System Binaries:/bin:/bin/false".to_vec(),
        2 => b"# only a comment\n\n# another\n".to_vec(),
        3 => b"short:line\nokuser:x:1005:100:G:/h:/bin/msh\n\nbad:*:99999999999999:2:G:/h:/bin/sh\n:*:7:7::/h:/bin/sh\n".to_vec(),
        4 => b"averyverylongname1234567890:hashhashhashhashhashhashh:12x9:-3:Gecos:/home/averyverylongdirectorynamethatexceedsfortyeightcharsxx:/bin/verylongshellpaththatexceedsthirtyonecharsxx:extra\n".to_vec(),
        5 => b"maxu:*:60000:100::/h:/bin/sh\nnear:*:59999:100::/h:/bin/sh\n".to_vec(),
        6 => Vec::new(),
        _ => b"dup:*:500:5::/h:/bin/sh\ndup:*:501:6::/h2:/bin/sh\nlow:*:42:42::/h:/bin/sh\n".to_vec(),
    }
}

fn ins_line(idx: usize) -> Vec<u8> {
    match idx % 5 {
        0 => b"carol:*:1002:100::/home/carol:/bin/msh\n".to_vec(),
        1 => b"carol:*:1002:100::/home/carol:/bin/msh".to_vec(),
        2 => Vec::new(),
        3 => b"x".to_vec(),
        _ => {
            let mut v = vec![b'y'; 100];
            v.push(b'\n');
            v
        }
    }
}

fn next_uid(entries: &[Ent]) -> u32 {
    let mut max: u32 = 999;
    for e in entries {
        if e.uid > max {
            max = e.uid;
        }
    }
    if max >= 60000 {
        0
    } else {
        max + 1
    }
}

fn insert_model(buf: &[u8], line: &[u8]) -> (i32, Vec<u8>) {
    let mut b = buf.to_vec();
    if line.is_empty() {
        return (-1, b);
    }
    if b.len() + line.len() + 2 > PWDB_MAX {
        return (-1, b);
    }
    if !b.is_empty() && *b.last().unwrap() != b'\n' {
        b.push(b'\n');
    }
    b.extend_from_slice(line);
    if *b.last().unwrap() != b'\n' {
        b.push(b'\n');
    }
    (0, b)
}

fn remove_model(buf: &[u8], e: &Ent) -> Vec<u8> {
    let mut start = e.hash_at;
    while start > 0 && buf[start - 1] != b'\n' {
        start -= 1;
    }
    let mut end = e.hash_at;
    while end < buf.len() && buf[end] != b'\n' {
        end += 1;
    }
    if end < buf.len() {
        end += 1;
    }
    let mut b = buf.to_vec();
    b.drain(start..end);
    b
}

struct LineVar {
    name: &'static str,
    hash: &'static str,
    uid: u32,
    gid: u32,
    gecos: &'static str,
    dir: &'static str,
    shell: &'static str,
    cap: usize,
}

const LINE_VARS: [LineVar; 6] = [
    LineVar { name: "carol", hash: "*", uid: 1002, gid: 100, gecos: "", dir: "/home/carol", shell: "/bin/msh", cap: 160 },
    LineVar { name: "root", hash: "$aaaa", uid: 0, gid: 0, gecos: "Super User", dir: "/root", shell: "/bin/msh", cap: 160 },
    LineVar { name: "carol", hash: "*", uid: 1002, gid: 100, gecos: "", dir: "/home/carol", shell: "/bin/msh", cap: 40 },
    LineVar { name: "carol", hash: "*", uid: 1002, gid: 100, gecos: "", dir: "/home/carol", shell: "/bin/msh", cap: 39 },
    LineVar { name: "a", hash: "b", uid: 7, gid: 8, gecos: "c", dir: "d", shell: "e", cap: 2 },
    LineVar { name: "averyverylongusername", hash: "longhashvalueindeed", uid: 60000, gid: 60001, gecos: "Some Gecos Text Here", dir: "/home/averyverylongdirectory", shell: "/bin/verylongshell", cap: 40 },
];

fn line_model(v: &LineVar) -> (i32, Vec<u8>) {
    let s = format!("{}:{}:{}:{}:{}:{}:{}\n", v.name, v.hash, v.uid, v.gid, v.gecos, v.dir, v.shell);
    let b = s.as_bytes();
    // udb_cat accepts a char only while n+1 < cap: max length cap-1 (cap>=1).
    if v.cap == 0 || b.len() > v.cap - 1 {
        (-1, Vec::new())
    } else {
        (b.len() as i32, b.to_vec())
    }
}

fn signature_for(inp: &UdbInput, _expected: &str, _actual: &str) -> &'static str {
    match inp.kind {
        0 => match inp.a {
            9 => "udb:name-len",
            5 => "udb:name-first",
            14 => "udb:name-upper",
            _ => "udb:valid-name",
        },
        1 => "udb:parse",
        2 => match inp.a {
            5 => "udb:next-cap",
            _ => "udb:next-init",
        },
        3 => "udb:uid-used",
        4 => "udb:find",
        5 => match inp.a {
            0 => "udb:line-uidgid",
            1 => "udb:catu-zero",
            2 | 3 => "udb:line-bound",
            _ => "udb:line-build",
        },
        6 => match (inp.b, inp.a) {
            (2, _) => "udb:insert-empty",
            (_, 1) => "udb:insert-lead-nl",
            _ => "udb:insert",
        },
        _ => "udb:remove",
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct UdbRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &UdbCase, mode: UdbMut) -> Result<UdbRun, String> {
    if !pins_ok() {
        return Ok(UdbRun { passed: false, failure_signature: Some("udb:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    for inp in &case.inputs {
        match inp.kind {
            0 => {
                let idx = (inp.a % 16) as usize;
                input.push_str(&format!("V {idx}\n"));
                expected.push(format!("R {}", valid_name(NAMES[idx].as_bytes())));
            }
            1 => {
                let s = (inp.a % 8) as usize;
                input.push_str(&format!("F {s} P\n"));
                let ents = parse_entries(&scen_text(s));
                let mut h: u32 = 0x811c9dc5;
                for e in &ents {
                    h ^= ent_hash(e);
                    h = h.wrapping_mul(0x01000193);
                }
                expected.push(format!("R {} {h}", ents.len()));
            }
            2 => {
                let s = (inp.a % 8) as usize;
                input.push_str(&format!("F {s} N\n"));
                expected.push(format!("R {}", next_uid(&parse_entries(&scen_text(s)))));
            }
            3 => {
                let s = (inp.a % 8) as usize;
                let u = UIDS[(inp.b % 8) as usize];
                input.push_str(&format!("F {s} U {}\n", inp.b % 8));
                let used = i32::from(parse_entries(&scen_text(s)).iter().any(|e| e.uid == u));
                expected.push(format!("R {used}"));
            }
            4 => {
                let s = (inp.a % 8) as usize;
                let nm = FINDN[(inp.b % 12) as usize];
                input.push_str(&format!("F {s} L {}\n", inp.b % 12));
                let ents = parse_entries(&scen_text(s));
                match ents.iter().find(|e| e.name == nm.as_bytes()) {
                    Some(e) => expected.push(format!("R 0 {} {} {}", e.uid, e.gid, ent_hash(e))),
                    None => expected.push("R -1 0 0 0".into()),
                }
            }
            5 => {
                let v = &LINE_VARS[(inp.a % 6) as usize];
                input.push_str(&format!("S {}\n", inp.a % 6));
                let (len, b) = line_model(v);
                if len < 0 {
                    expected.push("R -1 0".into());
                } else {
                    expected.push(format!("R {len} {}", fnv(&b)));
                }
            }
            6 => {
                let s = (inp.a % 8) as usize;
                input.push_str(&format!("F {s} I {}\n", inp.b % 5));
                let (rc, b) = insert_model(&scen_text(s), &ins_line((inp.b % 5) as usize));
                expected.push(format!("R {rc} {} {}", b.len(), fnv(&b)));
            }
            _ => {
                let s = (inp.a % 8) as usize;
                let nm = FINDN[(inp.b % 12) as usize];
                input.push_str(&format!("F {s} X {}\n", inp.b % 12));
                let text = scen_text(s);
                let ents = parse_entries(&text);
                let (found, b) = match ents.iter().find(|e| e.name == nm.as_bytes()) {
                    Some(e) => (1, remove_model(&text, e)),
                    None => (0, text),
                };
                expected.push(format!("R {found} {} {}", b.len(), fnv(&b)));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let dir_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-udb-{sp}")));
    std::fs::create_dir_all(&dir_path).map_err(|e| e.to_string())?;
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-udb-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).arg(&dir_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    let _ = std::fs::remove_dir_all(&dir_path);
    if !out.status.success() {
        return Ok(UdbRun { passed: false, failure_signature: Some("udb:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_UDB_DEBUG").is_some() {
                let inp_txt = input.lines().nth(i).unwrap_or("");
                eprintln!("UDB MISMATCH line {i} ({inp_txt}): expected {e:?} actual {a:?}");
            }
            let inp = &case.inputs[i.min(case.inputs.len().saturating_sub(1))];
            failure = Some(signature_for(inp, e, a).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("udb:parse".into());
    }
    Ok(UdbRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_udb(case: &UdbCase, mode: UdbMut) -> Result<UdbRun, String> {
    run_case(case, mode)
}

pub fn run_udb_clean(case: &UdbCase, _mutate: bool) -> Result<UdbRun, String> {
    run_case(case, UdbMut::Clean)
}

pub fn udb_witness_case() -> UdbCase {
    let raw: &[(u8, u8, u8, u8, u8)] = &[
        (0, 9, 0, 0, 0),   // 17-char name
        (0, 5, 0, 0, 0),   // digit-first name
        (0, 14, 0, 0, 0),  // upper tail
        (5, 0, 0, 0, 0),   // line build uid/gid
        (5, 1, 0, 0, 0),   // line build zero uid/gid
        (5, 2, 0, 0, 0),   // line build exact-fit cap
        (2, 5, 0, 0, 0),   // next uid at cap -> 0
        (2, 7, 0, 0, 0),   // next uid init (all below min)
        (6, 0, 2, 0, 0),   // insert empty
        (6, 1, 0, 0, 0),   // insert after no-trailing-newline
        (7, 0, 1, 0, 0),   // remove bin
        (1, 4, 0, 0, 0),   // parse long/truncated scenario
        (5, 3, 0, 0, 0),   // line build one-short cap
    ];
    UdbCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| UdbInput { kind, a, b, c, d }).collect(),
    }
}

pub const UDB_MAX: usize = UDB_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = udb_witness_case();
        assert!(case.in_support());
        let r = run_udb(&case, UdbMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = udb_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in UDB_MUTATIONS {
            let r = run_udb(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 8, "distinct signatures: {sigs:?}");
    }
}
