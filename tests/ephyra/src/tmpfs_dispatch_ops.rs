//! ROCK Slice 41 `tmpfs_dispatch_ops` (A2-1273): pin the production
//! Bank-58 flat tmpfs (`os/maux/direct/tmpfs/dispatch.c` +
//! `pages.inc`, read-only a2-1258 `b9ff06e` / a2-1263 `4773466`)
//! HOST-side by host-compiling the real sources unchanged (the
//! `tmpfs_host_test.c` shim shape) and driving `names()`/`by_handle()`
//! over a line-oriented op protocol. An independent Rust reference
//! model (`Sim`) predicts the exact transcript: per-op return code,
//! page-pool `free_count`, per-mount file counts, read hashes and a
//! final dump (slot, mount, size, mode, chain length).
//!
//! Pinned contracts:
//! * 32-entry inode table shared by both mounts; 33rd create ->
//!   FULL (0x48), duplicate -> DUP (0x47), 31-char name -> PARAM
//!   (0x53), nested/other-mount paths -> MISSING/ROOT_FS. The
//!   namespace is flat: there is no mkdir/rmdir, a "directory" is a
//!   regular file and only the two synthetic roots are directories.
//! * 137-page pool (pages 0x33..0xBB); grow preflights
//!   (`count-old > free` refuses FULL with nothing allocated),
//!   shrink/truncate/unlink/rename-replace return every page
//!   (no leaks), newly exposed bytes (fresh pages and the tail of
//!   a partially-filled last page) read back zero.
//! * Byte-exact write/read across page boundaries, seek, EOF read
//!   (0x4c, clamped), truncate clamps handle position, open-file
//!   unlink and rename-onto-open are ACCESS, 8-handle table
//!   (9th open -> 0x42), stat (0xc4) block counts, and the synthetic
//!   directory blocks served by reading `/tmp`.

use crate::case::{TdoCase, TDO_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// Revision markers for the fail-closed source pin.
const TDO_MARKERS: [(&str, &str); 4] = [
    ("os/maux/direct/tmpfs/dispatch.c", "static uint8_t names("),
    ("os/maux/direct/tmpfs/dispatch.c", "static uint8_t by_handle("),
    ("os/maux/direct/tmpfs/pages.inc", "first_free, free_count"),
    ("os/maux/direct/tmpfs/tmpfs_host_test.c", "tmpfs host test"),
];

/// Resolve the pinned tree (`$A2_TMPFS_TREE`, sibling `a2-1258`,
/// then sibling `a2-1263`).
const TDO_DISPATCH_C_SHA: &str = "8765f283ade849d60942e0e00653eaaaf497c7a840dbf98365942e53c671c07a";
const TDO_PAGES_INC_SHA: &str = "1646f7c10fa6f61f0f249b20a18dbf3b40a31d37a51b8576e11a7f0e1f91d033";
const TDO_HOST_TEST_C_SHA: &str = "e0d18d02d43eda175a03a5791463270b9178102fceddfcc4ce95a7bf455a8f35";
const TDO_KBIND_H_SHA: &str = "31c25584a5c771fa2a45523c44d5b06fb7e620c533eeb8d7d245e859584c1b36";
pub fn tdo_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_per_file(Some("A2_TMPFS_TREE"), &["a2-1258", "a2-1263"], &[crate::pin_tree::PinFile { rel: "os/maux/direct/tmpfs/dispatch.c", sha: TDO_DISPATCH_C_SHA }, crate::pin_tree::PinFile { rel: "os/maux/direct/tmpfs/pages.inc", sha: TDO_PAGES_INC_SHA }, crate::pin_tree::PinFile { rel: "os/maux/direct/tmpfs/tmpfs_host_test.c", sha: TDO_HOST_TEST_C_SHA }, crate::pin_tree::PinFile { rel: "os/maux/direct/test/kbind.h", sha: TDO_KBIND_H_SHA }])
}

/// Fail-closed source pins against the pinned tmpfs sources.
pub fn tdo_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let d = std::fs::read_to_string(tree.join("os/maux/direct/tmpfs/dispatch.c")).unwrap_or_default();
    let p = std::fs::read_to_string(tree.join("os/maux/direct/tmpfs/pages.inc")).unwrap_or_default();
    vec![
        ("inode_table", d.contains("struct entry {\n    char name[31];") && d.contains("} files[32];") && d.contains("if (!vacant)\n            return FULL;")),
        ("page_pool", p.contains("static uint8_t link[0xbc];") && p.contains("free_count = 0xbc - page;") && p.contains("count - old > free_count")),
        ("shrink_frees", p.contains("link[released] = first_free;") && p.contains("++free_count;")),
        ("grow_zeroes_tail", p.contains("if (size > entry->size && (uint8_t)entry->size) {")),
        ("handles8", d.contains("} handles[8];") && d.contains("return 0x42;")),
        ("flat_namespace", d.contains("if (strchr(name, '/'))\n            return MISSING;") && d.contains("static struct entry roots[2]")),
        ("read_clamp_eof", d.contains("else if (len > size - h->pos)") && d.contains("EOF_CODE = 0x4c")),
        ("unlink_frees", d.contains("if (cmd == 0xc1) {") && d.contains("resize(entry, 0);")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| tdo_tree().map(|t| tdo_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the pinned tmpfs sources (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum TdoMut {
    Clean,
    /// Shrink path forgets `++free_count`: truncated/unlinked pages leak.
    ShrinkLeak,
    /// ENOSPC preflight off by one: one page too many is granted.
    EnospcPlusOne,
    /// Unlink (0xc1) drops its `resize(entry, 0)`: chain never freed.
    UnlinkNoFree,
    /// Grow no longer zeroes the tail of the partial last page.
    GrowTailNoZero,
    /// Full inode table overwrites slot 0 instead of returning FULL.
    InodeFullOverwrite,
    /// Read clamp to size removed: reads run past EOF.
    ReadNoClamp,
}

pub const TDO_MUTATIONS: [TdoMut; 6] = [
    TdoMut::ShrinkLeak,
    TdoMut::EnospcPlusOne,
    TdoMut::UnlinkNoFree,
    TdoMut::GrowTailNoZero,
    TdoMut::InodeFullOverwrite,
    TdoMut::ReadNoClamp,
];

impl TdoMut {
    fn tag(self) -> &'static str {
        match self {
            TdoMut::Clean => "clean",
            TdoMut::ShrinkLeak => "shrink-leak",
            TdoMut::EnospcPlusOne => "enospc-plus-one",
            TdoMut::UnlinkNoFree => "unlink-no-free",
            TdoMut::GrowTailNoZero => "grow-tail-no-zero",
            TdoMut::InodeFullOverwrite => "inode-full-overwrite",
            TdoMut::ReadNoClamp => "read-no-clamp",
        }
    }
    fn index(self) -> usize {
        match self {
            TdoMut::Clean => 0,
            TdoMut::ShrinkLeak => 1,
            TdoMut::EnospcPlusOne => 2,
            TdoMut::UnlinkNoFree => 3,
            TdoMut::GrowTailNoZero => 4,
            TdoMut::InodeFullOverwrite => 5,
            TdoMut::ReadNoClamp => 6,
        }
    }
}

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

const DRIVER_C: &str = r##"
/* a2-ephyra tmpfs_dispatch_ops driver: host-compiles the real
 * dispatch.c+pages.inc (memset shim as in tmpfs_host_test.c) and
 * executes ops from stdin, one transcript line per op:
 *   OP <op> <rc> <free> <fc0> <fc1> [extra...]
 *   DUMP <free> then F <slot> <name|-> <mount> <size> <mode> <chain>
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t mainm[0x10000];
static uint8_t bankm[0x10000];
static uint8_t *bank_at(uintptr_t p){ return p < 0x10000 ? bankm + p : (uint8_t *)p; }
int b59_copy_in(void *ctx, void *dst, uint16_t src, uint16_t len){
    (void)ctx; if ((uint32_t)src + len > 0xC000) return -1;
    memcpy(bank_at((uintptr_t)dst), mainm + src, len); return 0; }
int b59_copy_out(void *ctx, uint16_t dst, const void *src, uint16_t len){
    (void)ctx; if ((uint32_t)dst + len > 0xC000) return -1;
    memcpy(mainm + dst, bank_at((uintptr_t)src), len); return 0; }
void mx_irq_gap(void) {}
static void *host_memset(void *p, int c, size_t n){ return memset(bank_at((uintptr_t)p), c, n); }
#ifdef memset
#undef memset
#endif
#define memset host_memset
#include "dispatch.c"
#undef memset
#define LIST 0x1000
#define PATH1 0x1100
#define PATH2 0x1180
#define BUF 0x4000
#define BUF2 0x6000
static void put16(uint16_t at, uint16_t v){ mainm[at]=(uint8_t)v; mainm[at+1]=(uint8_t)(v>>8); }
static uint16_t at_str(uint16_t at, const char *s){ size_t n=strlen(s); mainm[at]=(uint8_t)n; memcpy(mainm+at+1,s,n); return at; }
static void set_paths(const char *p, const char *s){
    if (p) put16(LIST+1, at_str(PATH1,p));
    if (s) put16(LIST+3, at_str(PATH2,s)); }
static void reset_store(void){
    memset(files,0,sizeof files); memset(handles,0,sizeof handles);
    memset(mainm,0,sizeof mainm); memset(bankm,0,sizeof bankm);
    uid=gid=0; init_pages(); }
static unsigned chain_len(uint8_t head){ unsigned n=0; while(head && n<0x100){ ++n; head=link[head]; } return n; }
static uint32_t fnv(const uint8_t *p, unsigned n){ uint32_t h=2166136261u; for(unsigned i=0;i<n;++i){ h^=p[i]; h*=16777619u; } return h; }
static void counts(unsigned *a, unsigned *b){ *a=file_count(0); *b=file_count(1); }
static void emit(const char *op, uint8_t rc){
    unsigned a,b; counts(&a,&b);
    printf("OP %s %u %u %u %u", op, rc, free_count, a, b); }
static uint8_t cmd_create(const char *path, uint8_t prot, uint8_t kind){
    set_paths(path,0); mainm[LIST+3]=prot; mainm[LIST+4]=kind; mainm[LIST+7]=0;
    return names(0xc0, LIST); }
static uint8_t cmd_open(const char *path){
    set_paths(path,0); uint8_t r=names(0xc8, LIST);
    return r; }
static uint8_t cmd_unlink(const char *path){ set_paths(path,0); return names(0xc1, LIST); }
static uint8_t cmd_rename(const char *f, const char *t){ set_paths(f,t); return names(0xc2, LIST); }
static uint8_t cmd_info(const char *path){ set_paths(path,0); return names(0xc4, LIST); }
static void set_args(uint8_t ref, uint32_t v1, uint32_t v2){
    memset(args,0,sizeof args); args[1]=(uint8_t)(ref+0x10);
    args[2]=(uint8_t)v1; args[3]=(uint8_t)(v1>>8); args[4]=(uint8_t)(v1>>16);
    args[5]=(uint8_t)v2; args[6]=(uint8_t)(v2>>8); }
static uint16_t list_count(void){ return mainm[LIST+6] | ((uint16_t)mainm[LIST+7]<<8); }
static void set_rw(uint8_t ref, uint16_t buffer, uint16_t len){
    memset(args,0,sizeof args); args[1]=(uint8_t)(ref+0x10);
    args[2]=(uint8_t)buffer; args[3]=(uint8_t)(buffer>>8);
    args[4]=(uint8_t)len; args[5]=(uint8_t)(len>>8); }
int main(void){
    char line[256];
    reset_store();
    while (fgets(line, sizeof line, stdin)) {
        char op[8]={0}, p1[128]={0}, p2[128]={0};
        unsigned a=0,b=0,c=0;
        if (sscanf(line, "%7s", op) != 1) continue;
        uint8_t rc=0;
        if (!strcmp(op,"RESET")) { reset_store(); emit(op,0); printf("\n"); }
        else if (!strcmp(op,"C")) {
            sscanf(line,"%*s %127s %u %u", p1,&a,&b); rc=cmd_create(p1,(uint8_t)a,(uint8_t)b); emit(op,rc); printf("\n"); }
        else if (!strcmp(op,"O")) {
            sscanf(line,"%*s %127s", p1); rc=cmd_open(p1); emit(op,rc);
            printf(" %u", rc==0 ? (unsigned)(mainm[LIST+5]-0x10) : 255u); printf("\n"); }
        else if (!strcmp(op,"U")) {
            sscanf(line,"%*s %127s", p1); rc=cmd_unlink(p1); emit(op,rc); printf("\n"); }
        else if (!strcmp(op,"N")) {
            sscanf(line,"%*s %127s %127s", p1,p2); rc=cmd_rename(p1,p2); emit(op,rc); printf("\n"); }
        else if (!strcmp(op,"I")) {
            sscanf(line,"%*s %127s", p1); rc=cmd_info(p1); emit(op,rc);
            if (rc==0) printf(" %u %u %u %u %u", mainm[LIST+3],mainm[LIST+4],mainm[LIST+7],mainm[LIST+8],mainm[LIST+9]);
            else printf(" 0 0 0 0 0");
            printf("\n"); }
        else if (!strcmp(op,"S")) {
            sscanf(line,"%*s %u %u",&a,&b); set_args((uint8_t)a,b,0); rc=by_handle(0xce,LIST); emit(op,rc); printf("\n"); }
        else if (!strcmp(op,"T")) {
            sscanf(line,"%*s %u %u",&a,&b); set_args((uint8_t)a,b,0); rc=by_handle(0xd0,LIST); emit(op,rc); printf("\n"); }
        else if (!strcmp(op,"X")) {
            sscanf(line,"%*s %u",&a); set_args((uint8_t)a,0,0); rc=by_handle(0xcc,LIST); emit(op,rc); printf("\n"); }
        else if (!strcmp(op,"W")) {
            sscanf(line,"%*s %u %u %u",&a,&b,&c);
            for (unsigned i=0;i<b;++i) mainm[BUF+i]=(uint8_t)(i*7 + c);
            set_rw((uint8_t)a,BUF,(uint16_t)b); rc=by_handle(0xcb,LIST); emit(op,rc);
            printf(" %u", rc==0 ? (unsigned)list_count() : 9999u); printf("\n"); }
        else if (!strcmp(op,"R")) {
            sscanf(line,"%*s %u %u",&a,&b);
            memset(mainm+BUF2,0xEE,b<0x9000?b:0x9000);
            set_rw((uint8_t)a,BUF2,(uint16_t)b); rc=by_handle(0xca,LIST); emit(op,rc);
            unsigned cnt = (rc==0 || rc==0x4c) ? (unsigned)list_count() : 9999u;
            unsigned shown = (rc==0 || rc==0x4c) && cnt<0x9000 ? cnt : 0;
            printf(" %u %u", cnt, (unsigned)fnv(mainm+BUF2, shown)); printf("\n"); }
        else if (!strcmp(op,"END")) {
            printf("DUMP %u %u\n", free_count, first_free);
            for (unsigned i=0;i<32;++i) {
                if (files[i].name[0])
                    printf("F %u %s %u %u %u %u\n", i, files[i].name, files[i].mount, files[i].size, files[i].mode, chain_len(files[i].head));
                else
                    printf("F %u - 0 0 0 0\n", i);
            }
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_dir(mode: TdoMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-tdo-build-{}-{}", std::process::id(), mode.tag())))
}

fn build_exe(mode: TdoMut) -> Result<PathBuf, String> {
    let tree = tdo_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let dpath = tree.join("os/maux/direct/tmpfs/dispatch.c");
    let ppath = tree.join("os/maux/direct/tmpfs/pages.inc");
    let mut dispatch = std::fs::read_to_string(&dpath).map_err(|e| format!("read {}: {e}", dpath.display()))?;
    let mut pages = std::fs::read_to_string(&ppath).map_err(|e| format!("read {}: {e}", ppath.display()))?;
    match mode {
        TdoMut::Clean => {}
        TdoMut::ShrinkLeak => {
            pages = patch(&pages, "            ++free_count;", "            /* A2-1273 mutation: leak */", "ShrinkLeak")?;
        }
        TdoMut::EnospcPlusOne => {
            pages = patch(&pages, "if (count > old && count - old > free_count)", "if (count > old && count - old > free_count + 1) /* A2-1273 mutation */", "EnospcPlusOne")?;
        }
        TdoMut::GrowTailNoZero => {
            pages = patch(&pages, "    if (size > entry->size && (uint8_t)entry->size) {", "    if (0) { /* A2-1273 mutation */", "GrowTailNoZero")?;
        }
        TdoMut::UnlinkNoFree => {
            dispatch = patch(&dispatch, "        resize(entry, 0);\n        entry->name[0] = 0;\n        return 0;\n    }\n    if (cmd == 0xc4) {", "        entry->name[0] = 0;\n        return 0;\n    }\n    if (cmd == 0xc4) { /* A2-1273 mutation */", "UnlinkNoFree")?;
        }
        TdoMut::InodeFullOverwrite => {
            dispatch = patch(&dispatch, "        if (!vacant)\n            return FULL;", "        if (!vacant)\n            vacant = &files[0]; /* A2-1273 mutation */", "InodeFullOverwrite")?;
        }
        TdoMut::ReadNoClamp => {
            dispatch = patch(&dispatch, "        else if (len > size - h->pos)\n            len = size - h->pos;", "        /* A2-1273 mutation: no clamp */", "ReadNoClamp")?;
        }
    }
    std::fs::write(dir.join("dispatch.c"), &dispatch).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("pages.inc"), &pages).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    // kbind.h from the pinned tree's host-test include dir, else a minimal copy.
    let kbind_src = tree.join("os/maux/direct/test/kbind.h");
    let kbind = std::fs::read_to_string(&kbind_src).unwrap_or_else(|_| {
        "#define KB_SUID 0x7ED2U\n#define KB_ROI 0x2D88U\n#define KB_LOADER 0x2E83U\n#define KB_OFTF_RO 0x80U\n#define KB_OFTF_AP 0x20U\n#define KB_XGFI 0x7ED6U\n#define KB_TICKS 0x7EE0U\n".to_string()
    });
    std::fs::write(dir.join("kbind.h"), kbind).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("tdo_driver");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-no-pie", "-Wl,--defsym=__file_pages=0x1003300"])
        .arg("-I").arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc tmpfs_dispatch_ops ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: TdoMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 7] = [OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new()];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

/// One driver operation. `slot` is a resolved handle slot (99 = wild).
#[derive(Clone, Debug, PartialEq)]
enum Op {
    Reset,
    Create { path: String, prot: u32, kind: u32 },
    Open { path: String, logical: usize },
    Seek { slot: usize, pos: u32 },
    Write { slot: usize, len: u32, seed: u32 },
    Read { slot: usize, len: u32 },
    Trunc { slot: usize, size: u32 },
    Close { slot: usize },
    Unlink { path: String },
    Rename { from: String, to: String },
    Info { path: String },
    End,
}

impl Op {
    fn text(&self) -> String {
        match self {
            Op::Reset => "RESET".into(),
            Op::Create { path, prot, kind } => format!("C {path} {prot} {kind}"),
            Op::Open { path, .. } => format!("O {path}"),
            Op::Seek { slot, pos } => format!("S {slot} {pos}"),
            Op::Write { slot, len, seed } => format!("W {slot} {len} {seed}"),
            Op::Read { slot, len } => format!("R {slot} {len}"),
            Op::Trunc { slot, size } => format!("T {slot} {size}"),
            Op::Close { slot } => format!("X {slot}"),
            Op::Unlink { path } => format!("U {path}"),
            Op::Rename { from, to } => format!("N {from} {to}"),
            Op::Info { path } => format!("I {path}"),
            Op::End => "END".into(),
        }
    }
    fn group(&self) -> &'static str {
        match self {
            Op::Create { .. } => "create",
            Op::Open { .. } => "open",
            Op::Seek { .. } => "seek",
            Op::Write { .. } => "write",
            Op::Read { .. } => "read",
            Op::Trunc { .. } => "truncate",
            Op::Close { .. } => "close",
            Op::Unlink { .. } => "unlink",
            Op::Rename { .. } => "rename",
            Op::Info { .. } => "stat",
            Op::Reset | Op::End => "accounting",
        }
    }
}

fn pattern(seed: u32, i: u32) -> u8 {
    (i.wrapping_mul(7).wrapping_add(seed)) as u8
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 2166136261;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(16777619);
    }
    h
}

#[derive(Clone, Debug)]
struct FileEnt {
    name: String,
    mount: u8,
    size: u32,
    mode: u32,
    data: Vec<u8>,
    pages: Vec<u8>,
}

#[derive(Clone)]
struct Handle {
    file: Option<usize>, // None=root dir; Some(slot idx); root_mount marks dir
    dir: bool,
    mount: u8,
    pos: u32,
}

#[derive(Clone)]
struct Sim {
    files: Vec<Option<FileEnt>>,
    handles: Vec<Option<Handle>>,
    free_list: Vec<u8>, // front = first_free
    logical: std::collections::HashMap<usize, usize>,
}

const ROOT_FS: u32 = 0x01;
const BAD_REF: u32 = 0x43;
const MISSING: u32 = 0x46;
const DUP: u32 = 0x47;
const FULL: u32 = 0x48;
const EOF_CODE: u32 = 0x4c;
const ACCESS: u32 = 0x4e;
const PARAM: u32 = 0x53;
const ENFILE: u32 = 0x42;

fn span(size: u32) -> u32 {
    (size >> 8) + if size as u8 != 0 { 1 } else { 0 }
}

impl Sim {
    fn new() -> Self {
        let mut free_list: Vec<u8> = (0x33u8..=0xbb).collect();
        Sim { files: (0..32).map(|_| None).collect(), handles: (0..8).map(|_| None).collect(), free_list: std::mem::take(&mut free_list), logical: Default::default() }
    }
    fn reset(&mut self) {
        *self = Sim::new();
    }
    fn fc(&self, mount: u8) -> u32 {
        self.files.iter().flatten().filter(|f| f.mount == mount).count() as u32
    }
    fn dir_size(&self, mount: u8) -> u32 {
        (self.fc(mount) + 13) / 13 * 512
    }
    fn find(&self, mount: u8, name: &str) -> Option<usize> {
        self.files.iter().position(|f| f.as_ref().map_or(false, |e| e.mount == mount && e.name == name))
    }
    fn resize(&mut self, idx: usize, new_size: u32) -> bool {
        let (old_size, old_pages) = {
            let f = self.files[idx].as_ref().unwrap();
            (f.size, f.pages.len() as u32)
        };
        let want = span(new_size);
        if want > old_pages && want - old_pages > self.free_list.len() as u32 {
            return false;
        }
        let f = self.files[idx].as_mut().unwrap();
        if want < old_pages {
            let freed: Vec<u8> = f.pages.drain(want as usize..).collect();
            for p in freed {
                self.free_list.insert(0, p);
            }
        } else if want > old_pages {
            for _ in old_pages..want {
                let p = self.free_list.remove(0);
                f.pages.push(p);
            }
        }
        if new_size > old_size {
            f.data.resize(new_size as usize, 0);
        } else {
            f.data.truncate(new_size as usize);
        }
        f.size = new_size;
        true
    }
    fn mount_of(path: &str) -> Option<(u8, &str)> {
        if let Some(rest) = path.strip_prefix("/tmp") {
            if rest.is_empty() || rest.starts_with('/') {
                return Some((0, rest.strip_prefix('/').unwrap_or(rest)));
            }
            return None;
        }
        if let Some(rest) = path.strip_prefix("/var/run") {
            if rest.is_empty() || rest.starts_with('/') {
                return Some((1, rest.strip_prefix('/').unwrap_or(rest)));
            }
            return None;
        }
        None
    }
    fn access_of(mode: u32) -> u32 {
        if mode & 0o222 != 0 { 0xe3 } else { 0x21 }
    }
    fn dir_block(&self, mount: u8, block: u32) -> [u8; 512] {
        let mut blk = [0u8; 512];
        blk[0] = block as u8;
        if (block + 1) * 512 < self.dir_size(mount) {
            blk[2] = (block + 2) as u8;
        }
        let mut slot = 0usize;
        let mut skip = if block == 0 { 0 } else { 13 * block as usize - 1 };
        if block == 0 {
            // DIR header record at slot 0 (offset 4)
            let root_mode = if mount == 0 { 0o1777 } else { 0o755 };
            let item = 4usize;
            blk[item] = 0x0e << 4 | 3;
            blk[item + 1] = b'D';
            blk[item + 2] = b'I';
            blk[item + 3] = b'R';
            blk[item + 0x1e] = Sim::access_of(root_mode) as u8;
            blk[item + 0x1f] = 39;
            blk[item + 0x20] = 13;
            blk[item + 0x21] = self.fc(mount) as u8;
            slot = 1;
        }
        for (i, fe) in self.files.iter().enumerate() {
            let Some(f) = fe else { continue };
            if f.mount != mount {
                continue;
            }
            if skip > 0 {
                skip -= 1;
                continue;
            }
            if slot >= 13 {
                break;
            }
            let item = 4 + 39 * slot;
            slot += 1;
            let nameb = f.name.as_bytes();
            let n = nameb.len().min(15);
            for (j, &ch) in nameb[..n].iter().enumerate() {
                blk[item + 1 + j] = ch;
            }
            let typ: u8 = if f.size <= 512 { 1 } else { 2 };
            blk[item] = typ << 4 | n as u8;
            blk[item + 0x10] = if f.mode & 0o111 != 0 { 6 } else { 4 };
            blk[item + 0x11] = (i + 3) as u8;
            blk[item + 0x13] = (span(f.size)) as u8;
            blk[item + 0x15] = f.size as u8;
            blk[item + 0x16] = (f.size >> 8) as u8;
            blk[item + 0x17] = (f.size >> 16) as u8;
            blk[item + 0x1d] = 0x80;
            blk[item + 0x1e] = Sim::access_of(f.mode) as u8;
        }
        blk
    }
    /// Execute one op; returns transcript lines for it.
    fn exec(&mut self, op: &Op) -> Vec<String> {
        let mut extra = String::new();
        let rc: u32 = match op {
            Op::Reset => {
                self.reset();
                0
            }
            Op::Create { path, prot, kind } => self.do_create(path, *prot, *kind),
            Op::Open { path, logical } => {
                let (r, slot) = self.do_open(path);
                if r == 0 {
                    self.logical.insert(*logical, slot.unwrap());
                    extra = format!(" {}", slot.unwrap());
                } else {
                    extra = " 255".into();
                }
                r
            }
            Op::Unlink { path } => self.do_unlink(path),
            Op::Rename { from, to } => self.do_rename(from, to),
            Op::Info { path } => {
                let (r, ex) = self.do_info(path);
                extra = ex;
                r
            }
            Op::Seek { slot, pos } => match self.handle_mut(*slot) {
                None => BAD_REF,
                Some(h) => {
                    h.pos = *pos;
                    0
                }
            },
            Op::Close { slot } => match self.handles.get_mut(*slot) {
                Some(h) if h.is_some() => {
                    *h = None;
                    0
                }
                _ => BAD_REF,
            },
            Op::Write { slot, len, seed } => {
                let (r, cnt) = self.do_write(*slot, *len, *seed);
                extra = format!(" {}", if r == 0 { cnt } else { 9999 });
                r
            }
            Op::Read { slot, len } => {
                let (r, cnt, hash) = self.do_read(*slot, *len);
                extra = format!(" {} {}", if r == 0 || r == EOF_CODE { cnt } else { 9999 }, hash);
                r
            }
            Op::Trunc { slot, size } => self.do_trunc(*slot, *size),
            Op::End => {
                let mut lines = vec![format!("DUMP {} {}", self.free_list.len(), self.free_list.first().copied().unwrap_or(0))];
                for (i, fe) in self.files.iter().enumerate() {
                    match fe {
                        Some(f) => lines.push(format!("F {} {} {} {} {} {}", i, f.name, f.mount, f.size, f.mode, f.pages.len())),
                        None => lines.push(format!("F {} - 0 0 0 0", i)),
                    }
                }
                return lines;
            }
        };
        vec![format!("OP {} {} {} {} {}{}", op_char(op), rc, self.free_list.len(), self.fc(0), self.fc(1), extra)]
    }
    fn handle_mut(&mut self, slot: usize) -> Option<&mut Handle> {
        self.handles.get_mut(slot).and_then(|h| h.as_mut())
    }
    fn do_create(&mut self, path: &str, prot: u32, kind: u32) -> u32 {
        let Some((mount, name)) = Sim::mount_of(path) else { return ROOT_FS };
        let dir = name.is_empty() || name == ".";
        if dir {
            return DUP;
        }
        if name.contains('/') {
            return MISSING;
        }
        if self.find(mount, name).is_some() {
            return DUP;
        }
        if name.len() >= 31 {
            return PARAM;
        }
        let Some(vacant) = self.files.iter().position(|f| f.is_none()) else { return FULL };
        if kind == 0x0f {
            return ACCESS;
        }
        let mut mode = if prot & 2 != 0 { 0o644 } else { 0o444 };
        if kind == 6 || kind == 0xff {
            mode |= 0o111;
        }
        self.files[vacant] = Some(FileEnt { name: name.to_string(), mount, size: 0, mode, data: Vec::new(), pages: Vec::new() });
        0
    }
    fn do_open(&mut self, path: &str) -> (u32, Option<usize>) {
        let Some((mount, name)) = Sim::mount_of(path) else { return (ROOT_FS, None) };
        let dir = name.is_empty() || name == ".";
        let file_idx = if dir {
            None
        } else {
            if name.contains('/') {
                return (MISSING, None);
            }
            match self.find(mount, name) {
                Some(i) => Some(i),
                None => return (MISSING, None),
            }
        };
        if dir && file_idx.is_none() {
            // root open: file=None encodes dir handle (mount distinguishes)
            let _ = mount;
        }
        let Some(slot) = self.handles.iter().position(|h| h.is_none()) else { return (ENFILE, None) };
        self.handles[slot] = Some(Handle { file: file_idx, dir, mount, pos: 0 });
        (0, Some(slot))
    }
    fn do_unlink(&mut self, path: &str) -> u32 {
        let Some((mount, name)) = Sim::mount_of(path) else { return ROOT_FS };
        if name.is_empty() || name == "." {
            return ACCESS;
        }
        if name.contains('/') {
            return MISSING;
        }
        let Some(idx) = self.find(mount, name) else { return MISSING };
        if self.handles.iter().flatten().any(|h| h.file == Some(idx) && !h.dir) {
            return ACCESS;
        }
        self.resize(idx, 0);
        self.files[idx] = None;
        0
    }
    fn do_rename(&mut self, from: &str, to: &str) -> u32 {
        let Some((mount, name)) = Sim::mount_of(from) else { return ACCESS };
        let dm = Sim::mount_of(to);
        let dest_mount = dm.map(|x| x.0);
        if dest_mount != Some(mount) {
            return ACCESS;
        }
        let target = dm.unwrap().1;
        if name.is_empty() || name == "." {
            return ACCESS;
        }
        if name.contains('/') {
            return MISSING;
        }
        let Some(idx) = self.find(mount, name) else { return MISSING };
        if target.is_empty() || target == "." || target == ".." || target.contains('/') || target.len() >= 31 {
            return PARAM;
        }
        if name == target {
            return 0;
        }
        if let Some(tidx) = self.find(mount, target) {
            if self.handles.iter().flatten().any(|h| h.file == Some(tidx)) {
                return ACCESS;
            }
            self.resize(tidx, 0);
            self.files[tidx] = None;
        }
        if let Some(f) = &mut self.files[idx] {
            f.name = target.to_string();
        }
        0
    }
    fn do_info(&self, path: &str) -> (u32, String) {
        let Some((mount, name)) = Sim::mount_of(path) else { return (ROOT_FS, " 0 0 0 0 0".into()) };
        let dir = name.is_empty() || name == ".";
        if dir {
            let root_mode = if mount == 0 { 0o1777 } else { 0o755 };
            let blocks = self.dir_size(mount) >> 9;
            return (0, format!(" {} 15 13 {} 0", Sim::access_of(root_mode), blocks));
        }
        if name.contains('/') {
            return (MISSING, " 0 0 0 0 0".into());
        }
        let Some(idx) = self.find(mount, name) else { return (MISSING, " 0 0 0 0 0".into()) };
        let f = self.files[idx].as_ref().unwrap();
        let ty = if f.mode & 0o111 != 0 { 6 } else { 4 };
        let blocks = span(f.size);
        (0, format!(" {} {} 1 {} {}", Sim::access_of(f.mode), ty, blocks, blocks >> 8))
    }
    fn do_write(&mut self, slot: usize, len: u32, seed: u32) -> (u32, u32) {
        let Some(h) = self.handles.get(slot).and_then(|x| x.as_ref()) else { return (BAD_REF, 0) };
        if h.dir {
            return (ACCESS, 0);
        }
        let idx = h.file.unwrap();
        let pos = h.pos;
        let end = pos + len;
        if end > 0xffff {
            return (FULL, 0);
        }
        let size = self.files[idx].as_ref().unwrap().size;
        if end > size && !self.resize(idx, end) {
            return (FULL, 0);
        }
        let f = self.files[idx].as_mut().unwrap();
        if (pos as usize) < f.data.len() {
            for i in 0..len as usize {
                f.data[pos as usize + i] = pattern(seed, i as u32);
            }
        }
        if let Some(h) = self.handle_mut(slot) {
            h.pos += len;
        }
        (0, len)
    }
    fn do_read(&mut self, slot: usize, len: u32) -> (u32, u32, u32) {
        let Some(h) = self.handles.get(slot).and_then(|x| x.as_ref()) else { return (BAD_REF, 0, fnv(&[])) };
        let (dir, idx, mount, pos) = (h.dir, h.file, h.mount, h.pos);
        if dir {
            let size = self.dir_size(mount);
            let mut n = len;
            if pos >= size {
                n = 0;
            } else if n > size - pos {
                n = size - pos;
            }
            let off = pos & 511;
            if n > 512 - off {
                n = 512 - off;
            }
            let blk = if n == 0 { [0u8; 512] } else { self.dir_block(mount, pos >> 9) };
            let bytes = &blk[off as usize..off as usize + n as usize];
            let hash = fnv(bytes);
            if let Some(h) = self.handle_mut(slot) {
                h.pos += n;
            }
            return (if n == 0 { EOF_CODE } else { 0 }, n, hash);
        }
        let f = self.files[idx.unwrap()].as_ref().unwrap();
        let size = f.size;
        let mut n = len;
        if pos >= size {
            n = 0;
        } else if n > size - pos {
            n = size - pos;
        }
        let bytes: &[u8] = if n == 0 { &[] } else { &f.data[pos as usize..pos as usize + n as usize] };
        let hash = fnv(bytes);
        if let Some(h) = self.handle_mut(slot) {
            h.pos += n;
        }
        (if n == 0 { EOF_CODE } else { 0 }, n, hash)
    }
    fn do_trunc(&mut self, slot: usize, size: u32) -> u32 {
        let Some(h) = self.handles.get(slot).and_then(|x| x.as_ref()) else { return BAD_REF };
        if h.dir {
            return ACCESS;
        }
        let idx = h.file.unwrap();
        if size > 0xffff || !self.resize(idx, size) {
            return FULL;
        }
        if let Some(h) = self.handle_mut(slot) {
            if h.pos > size {
                h.pos = size;
            }
        }
        0
    }
}

fn op_char(op: &Op) -> &'static str {
    match op {
        Op::Reset => "RESET",
        Op::Create { .. } => "C",
        Op::Open { .. } => "O",
        Op::Seek { .. } => "S",
        Op::Write { .. } => "W",
        Op::Read { .. } => "R",
        Op::Trunc { .. } => "T",
        Op::Close { .. } => "X",
        Op::Unlink { .. } => "U",
        Op::Rename { .. } => "N",
        Op::Info { .. } => "I",
        Op::End => "END",
    }
}

/// Resolve logical handle ids in raw ops to real slots by stepping a Sim.
fn resolve_slots(raw: &[Op]) -> Vec<Op> {
    let mut sim = Sim::new();
    let mut out = Vec::with_capacity(raw.len());
    for op in raw {
        let resolved = match op {
            Op::Seek { slot, pos } => Op::Seek { slot: sim.logical.get(slot).copied().unwrap_or(99), pos: *pos },
            Op::Write { slot, len, seed } => Op::Write { slot: sim.logical.get(slot).copied().unwrap_or(99), len: *len, seed: *seed },
            Op::Read { slot, len } => Op::Read { slot: sim.logical.get(slot).copied().unwrap_or(99), len: *len },
            Op::Trunc { slot, size } => Op::Trunc { slot: sim.logical.get(slot).copied().unwrap_or(99), size: *size },
            Op::Close { slot } => {
                let s = sim.logical.get(slot).copied().unwrap_or(99);
                sim.logical.remove(slot);
                Op::Close { slot: s }
            }
            other => other.clone(),
        };
        sim.exec(&resolved);
        out.push(resolved);
    }
    out
}

fn basic_rw(a: u8, b: u8, c: u8, _d: u8) -> Vec<Op> {
    let (len, seed) = [(300u32, 1u32), (2048, 3), (511, 5), (513, 7), (8192, 2)][a as usize % 5];
    let mut ops = vec![
        Op::Create { path: "/tmp/rw.bin".into(), prot: 2, kind: 1 },
        Op::Open { path: "/tmp/rw.bin".into(), logical: 0 },
        Op::Write { slot: 0, len, seed },
        Op::Seek { slot: 0, pos: 0 },
        Op::Read { slot: 0, len },
    ];
    if b == 1 && len >= 350 {
        ops.push(Op::Seek { slot: 0, pos: 250 });
        ops.push(Op::Write { slot: 0, len: 100, seed: 9 });
        ops.push(Op::Seek { slot: 0, pos: 0 });
        ops.push(Op::Read { slot: 0, len });
    }
    if c == 1 {
        // Sparse gap write past EOF: gap must read back zero.
        let gap_pos = len + 40;
        ops.push(Op::Seek { slot: 0, pos: gap_pos });
        ops.push(Op::Write { slot: 0, len: 11, seed: 4 });
        ops.push(Op::Seek { slot: 0, pos: len });
        ops.push(Op::Read { slot: 0, len: 51 });
    }
    // Partial read past EOF (clamped) + EOF read + wild-ref read.
    if len >= 20 {
        ops.push(Op::Seek { slot: 0, pos: len - 10 });
        ops.push(Op::Read { slot: 0, len: 100 });
    }
    ops.push(Op::Seek { slot: 0, pos: len });
    ops.push(Op::Read { slot: 0, len: 16 });
    ops.push(Op::Read { slot: 77, len: 16 });
    ops.push(Op::Close { slot: 0 });
    ops
}

fn trunc_free(_a: u8, _b: u8, _c: u8, _d: u8) -> Vec<Op> {
    vec![
        Op::Create { path: "/tmp/t.bin".into(), prot: 2, kind: 1 },
        Op::Open { path: "/tmp/t.bin".into(), logical: 0 },
        Op::Write { slot: 0, len: 768, seed: 4 },
        Op::Trunc { slot: 0, size: 256 },
        Op::Read { slot: 0, len: 16 },
        Op::Seek { slot: 0, pos: 256 },
        Op::Write { slot: 0, len: 100, seed: 6 },
        Op::Trunc { slot: 0, size: 0 },
        Op::Trunc { slot: 0, size: 300 },
        Op::Seek { slot: 0, pos: 0 },
        Op::Read { slot: 0, len: 300 },
        Op::Seek { slot: 0, pos: 0 },
        Op::Write { slot: 0, len: 100, seed: 7 },
        Op::Trunc { slot: 0, size: 10 },
        Op::Trunc { slot: 0, size: 100 },
        Op::Seek { slot: 0, pos: 0 },
        Op::Read { slot: 0, len: 100 },
        Op::Trunc { slot: 0, size: 0xFFFF },
        Op::Close { slot: 0 },
        Op::Unlink { path: "/tmp/t.bin".into() },
    ]
}

fn unlink_rename(_a: u8, _b: u8, _c: u8, _d: u8) -> Vec<Op> {
    vec![
        Op::Create { path: "/tmp/a.bin".into(), prot: 2, kind: 1 },
        Op::Create { path: "/tmp/b.bin".into(), prot: 2, kind: 1 },
        Op::Open { path: "/tmp/a.bin".into(), logical: 0 },
        Op::Open { path: "/tmp/b.bin".into(), logical: 1 },
        Op::Write { slot: 1, len: 512, seed: 6 },
        Op::Rename { from: "/tmp/a.bin".into(), to: "/tmp/b.bin".into() },
        Op::Close { slot: 1 },
        Op::Rename { from: "/tmp/a.bin".into(), to: "/tmp/b.bin".into() },
        Op::Info { path: "/tmp/b.bin".into() },
        Op::Rename { from: "/tmp/b.bin".into(), to: "/tmp/x/y".into() },
        Op::Rename { from: "/tmp/nope.bin".into(), to: "/tmp/z.bin".into() },
        Op::Create { path: "/tmp/c.bin".into(), prot: 2, kind: 1 },
        Op::Open { path: "/tmp/c.bin".into(), logical: 2 },
        Op::Write { slot: 2, len: 256, seed: 2 },
        Op::Unlink { path: "/tmp/c.bin".into() },
        Op::Close { slot: 2 },
        Op::Unlink { path: "/tmp/c.bin".into() },
        Op::Close { slot: 0 },
        Op::Unlink { path: "/tmp/b.bin".into() },
    ]
}

fn inode_exhaust(_a: u8, _b: u8, _c: u8, _d: u8) -> Vec<Op> {
    let mut ops = vec![
        Op::Create { path: "/var/run/v0".into(), prot: 2, kind: 1 },
        Op::Create { path: "/tmp".into(), prot: 2, kind: 1 },
        Op::Create { path: "/other/x".into(), prot: 2, kind: 1 },
        Op::Create { path: "/tmpx".into(), prot: 2, kind: 1 },
        Op::Create { path: "/tmp/a/b".into(), prot: 2, kind: 1 },
    ];
    for i in 0..31 {
        ops.push(Op::Create { path: format!("/tmp/g{i:02}"), prot: 2, kind: 1 });
    }
    ops.push(Op::Create { path: "/tmp/g00".into(), prot: 2, kind: 1 }); // DUP before FULL
    ops.push(Op::Create { path: "/tmp/overflow".into(), prot: 2, kind: 1 }); // FULL
    ops.push(Op::Create { path: format!("/tmp/{}", "x".repeat(31)), prot: 2, kind: 1 }); // PARAM before FULL
    ops.push(Op::Unlink { path: "/tmp/g05".into() });
    ops.push(Op::Create { path: "/tmp/g05".into(), prot: 2, kind: 1 });
    ops.push(Op::Create { path: "/tmp/overflow".into(), prot: 2, kind: 1 }); // FULL again
    ops.push(Op::Info { path: "/var/run/v0".into() });
    ops
}

fn page_exhaust(_a: u8, _b: u8, _c: u8, _d: u8) -> Vec<Op> {
    let mut ops = vec![
        Op::Create { path: "/tmp/big.bin".into(), prot: 2, kind: 1 },
        Op::Open { path: "/tmp/big.bin".into(), logical: 0 },
        Op::Write { slot: 0, len: 8192, seed: 1 },
        Op::Write { slot: 0, len: 8192, seed: 2 },
        Op::Write { slot: 0, len: 8192, seed: 3 },
        Op::Write { slot: 0, len: 8192, seed: 4 },
        Op::Write { slot: 0, len: 2304, seed: 5 },
        Op::Write { slot: 0, len: 16, seed: 6 },
        Op::Create { path: "/tmp/late.bin".into(), prot: 2, kind: 1 },
        Op::Open { path: "/tmp/late.bin".into(), logical: 1 },
        Op::Write { slot: 1, len: 16, seed: 7 },
        Op::Trunc { slot: 0, size: 256 },
        Op::Write { slot: 1, len: 512, seed: 8 },
        Op::Trunc { slot: 1, size: 0xFFFF },
        Op::Seek { slot: 1, pos: 0xFF00 },
        Op::Write { slot: 1, len: 512, seed: 9 },
        Op::Seek { slot: 0, pos: 0 },
        Op::Read { slot: 0, len: 256 },
        Op::Close { slot: 0 },
        Op::Close { slot: 1 },
    ];
    ops
}

fn stat_dir(a: u8, _b: u8, _c: u8, _d: u8) -> Vec<Op> {
    let n = [1u8, 13, 14, 14, 27][a as usize % 5];
    let mut ops = Vec::new();
    for i in 0..n {
        ops.push(Op::Create { path: format!("/tmp/d{i:02}"), prot: 2, kind: 1 });
    }
    ops.push(Op::Info { path: "/tmp".into() });
    ops.push(Op::Info { path: "/tmp/d00".into() });
    ops.push(Op::Info { path: "/tmp/missing".into() });
    ops.push(Op::Open { path: "/tmp/d01".into(), logical: 0 });
    ops.push(Op::Write { slot: 0, len: 100, seed: 3 });
    ops.push(Op::Seek { slot: 0, pos: 0 });
    ops.push(Op::Read { slot: 0, len: 100 });
    ops.push(Op::Close { slot: 0 });
    ops.push(Op::Info { path: "/tmp/d01".into() });
    ops.push(Op::Open { path: "/tmp".into(), logical: 1 });
    ops.push(Op::Read { slot: 1, len: 512 });
    ops.push(Op::Read { slot: 1, len: 512 });
    ops.push(Op::Close { slot: 1 });
    ops
}

fn flat_and_gap(_a: u8, b: u8, _c: u8, _d: u8) -> Vec<Op> {
    let mut ops = vec![
        Op::Create { path: "/tmp/seq.bin".into(), prot: 2, kind: 1 },
        Op::Create { path: "/tmp/seq.bin/sub".into(), prot: 2, kind: 1 },
        Op::Open { path: "/tmp/seq.bin".into(), logical: 0 },
        Op::Write { slot: 0, len: 10, seed: 4 },
        Op::Close { slot: 0 },
        Op::Unlink { path: "/tmp/seq.bin".into() },
        Op::Create { path: "/tmp/new.bin".into(), prot: 2, kind: 1 },
        Op::Open { path: "/tmp/new.bin".into(), logical: 1 },
        Op::Write { slot: 1, len: 10, seed: 8 },
        Op::Seek { slot: 1, pos: 50 },
        Op::Write { slot: 1, len: 1, seed: 1 },
        Op::Seek { slot: 1, pos: 0 },
        Op::Read { slot: 1, len: 51 },
        Op::Unlink { path: "/tmp".into() },
        Op::Rename { from: "/tmp".into(), to: "/tmp/x".into() },
        Op::Info { path: "/tmp/seq.bin".into() },
        Op::Close { slot: 1 },
    ];
    if b == 1 {
        // Read-only+exec mode bits; uid 0 bypasses permission gates.
        ops.push(Op::Create { path: "/tmp/ro.bin".into(), prot: 0, kind: 6 });
        ops.push(Op::Info { path: "/tmp/ro.bin".into() });
        ops.push(Op::Open { path: "/tmp/ro.bin".into(), logical: 2 });
        ops.push(Op::Write { slot: 2, len: 4, seed: 2 });
        ops.push(Op::Seek { slot: 2, pos: 0 });
        ops.push(Op::Read { slot: 2, len: 4 });
        ops.push(Op::Close { slot: 2 });
    }
    ops
}

fn mixed(a: u8, b: u8, c: u8, d: u8) -> Vec<Op> {
    // Deterministic LCG-driven valid-ish sequence over a small name pool.
    let mut state: u64 = 0xA2_1273 ^ ((a as u64) << 24) ^ ((b as u64) << 16) ^ ((c as u64) << 8) ^ d as u64;
    let mut next = move || {
        state = state.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (state >> 33) as u32
    };
    let names = ["/tmp/m0", "/tmp/m1", "/tmp/m2", "/tmp/m3"];
    let mut ops: Vec<Op> = Vec::new();
    let mut logical_next = 0usize;
    let mut open: Vec<(usize, String)> = Vec::new();
    for _ in 0..(10 + a as usize % 10) {
        let r = next() % 8;
        let name = names[(next() % 4) as usize].to_string();
        match r {
            0 => ops.push(Op::Create { path: name, prot: 2, kind: 1 }),
            1 => {
                if open.len() < 4 {
                    ops.push(Op::Open { path: name.clone(), logical: logical_next });
                    open.push((logical_next, name));
                    logical_next += 1;
                }
            }
            2 if !open.is_empty() => {
                let (l, _) = open[(next() as usize) % open.len()];
                ops.push(Op::Write { slot: l, len: 1 + next() % 600, seed: next() % 251 });
            }
            3 if !open.is_empty() => {
                let (l, _) = open[(next() as usize) % open.len()];
                ops.push(Op::Seek { slot: l, pos: next() % 700 });
                ops.push(Op::Read { slot: l, len: 1 + next() % 300 });
            }
            4 if !open.is_empty() => {
                let (l, _) = open[(next() as usize) % open.len()];
                ops.push(Op::Trunc { slot: l, size: next() % 800 });
            }
            5 if !open.is_empty() => {
                let i = (next() as usize) % open.len();
                let (l, _) = open.remove(i);
                ops.push(Op::Close { slot: l });
            }
            6 => ops.push(Op::Unlink { path: name }),
            _ => ops.push(Op::Info { path: name }),
        }
    }
    for (l, _) in open {
        ops.push(Op::Close { slot: l });
    }
    ops
}

fn scenario_ops(input_kind: u8, a: u8, b: u8, c: u8, d: u8) -> Vec<Op> {
    let raw = match input_kind {
        0 => basic_rw(a, b, c, d),
        1 => trunc_free(a, b, c, d),
        2 => unlink_rename(a, b, c, d),
        3 => inode_exhaust(a, b, c, d),
        4 => page_exhaust(a, b, c, d),
        5 => stat_dir(a, b, c, d),
        6 => flat_and_gap(a, b, c, d),
        _ => mixed(a, b, c, d),
    };
    let mut ops = vec![Op::Reset];
    ops.extend(resolve_slots(&raw));
    ops.push(Op::End);
    ops
}

/// Public run result for the campaign harness.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct TdoRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &TdoCase, mode: TdoMut) -> Result<TdoRun, String> {
    if !pins_ok() {
        return Ok(TdoRun { passed: false, failure_signature: Some("tdo:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    // Build driver input + expected transcript.
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    let mut line_op: Vec<(u8, &'static str, u32)> = Vec::new(); // (kind, group, expected rc)
    for inp in &case.inputs {
        let ops = scenario_ops(inp.kind, inp.a, inp.b, inp.c, inp.d);
        let mut sim = Sim::new();
        sim.reset();
        for op in &ops {
            input.push_str(&op.text());
            input.push('\n');
            let lines = sim.exec(op);
            // expected rc from first line
            let rc: u32 = lines[0].split_whitespace().nth(2).and_then(|s| s.parse().ok()).unwrap_or(0);
            for l in lines {
                expected.push(l);
                line_op.push((inp.kind, op.group(), rc));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-tdo-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(TdoRun { passed: false, failure_signature: Some("tdo:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_TDO_DEBUG").is_some() {
                eprintln!("TDO MISMATCH line {i}: expected {e:?} actual {a:?}");
            }
            let (_kind, group, erc) = line_op.get(i).copied().unwrap_or((0, "accounting", 0));
            let sig = match group {
                "create" if erc == FULL => "tdo:inode_exhaust",
                "write" if erc == FULL => "tdo:exhaust",
                "truncate" if erc == FULL => "tdo:exhaust",
                "read" if erc == EOF_CODE => "tdo:read",
                "read" => "tdo:data",
                "unlink" => "tdo:unlink",
                "truncate" => "tdo:truncate",
                other => {
                    // leak surfaces as accounting/free mismatch on the op that failed to free
                    let _ = other;
                    match group {
                        "create" => "tdo:create",
                        "open" => "tdo:open",
                        "seek" => "tdo:seek",
                        "close" => "tdo:close",
                        "rename" => "tdo:rename",
                        "stat" => "tdo:stat",
                        "accounting" => "tdo:accounting",
                        _ => "tdo:mismatch",
                    }
                }
            };
            failure = Some(sig.to_string());
            break;
        }
    }
    // replay_2x handled by campaign harness comparing runs; transcript sha = hash of actual
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if mode == TdoMut::Clean && failure.is_some() {
        // Clean mismatch is a real failure (model/driver divergence).
    }
    Ok(TdoRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_tdo(case: &TdoCase, mode: TdoMut) -> Result<TdoRun, String> {
    run_case(case, mode)
}

pub fn run_tdo_clean(case: &TdoCase, _mutate: bool) -> Result<TdoRun, String> {
    run_case(case, TdoMut::Clean)
}

pub fn tdo_witness_case() -> TdoCase {
    TdoCase {
        inputs: vec![
            crate::case::TdoInput { kind: 0, a: 1, b: 0, c: 0, d: 0 },
            crate::case::TdoInput { kind: 1, a: 0, b: 0, c: 0, d: 0 },
            crate::case::TdoInput { kind: 2, a: 0, b: 0, c: 0, d: 0 },
            crate::case::TdoInput { kind: 3, a: 0, b: 0, c: 0, d: 0 },
            crate::case::TdoInput { kind: 4, a: 0, b: 0, c: 0, d: 0 },
            crate::case::TdoInput { kind: 6, a: 0, b: 0, c: 0, d: 0 },
        ],
    }
}

pub const TDO_MAX: usize = TDO_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = tdo_witness_case();
        assert!(case.in_support());
        let r = run_tdo(&case, TdoMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = tdo_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in TDO_MUTATIONS {
            let r = run_tdo(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            let sig = r.failure_signature.expect("signature");
            sigs.insert(sig);
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}
