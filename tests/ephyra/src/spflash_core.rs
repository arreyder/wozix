//! ROCK Slice 51 `spflash_core` (A2-1300): pin the production
//! SmartPort-flash protocol/guard core (`apps/maux/spflash_core.h`,
//! read-only a2-1296 `f22e5c9`) HOST-side by host-compiling the real
//! header unchanged and driving CRC, framing, the fail-closed
//! root-unit guard, `spflash_match_root_volume`, START, full DATA
//! and chunked (`FL_CHUNK`, 128 B) reassembly over a numeric op
//! protocol. Independent Rust reference models reimplement each
//! contract from the header's wire spec and predict exact outputs.
//!
//! Pinned contracts: CRC-16/CCITT-FALSE (poly $1021, init $FFFF);
//! frame `AF kind 0 seq<LE16 len<LE16 body crc<LE16`, parse rejects
//! bad magic/version byte, length mismatch and (when checked) CRC;
//! guard refuses range/root/root-unknown (`SP_GUARD_ROOT_UNKNOWN`
//! when the root unit cannot be determined); volume match is
//! case-insensitive exact (prefix/suffix/empty reject); START
//! folds guard refusals to `E_UNIT`, bounds by unit_blocks and the
//! 16383-block chunk cap; DATA/chunk ahead answers `E_SEQ` naming
//! the wanted seq, duplicates re-ACK unappended, short/out-of-order
//! chunked blocks never finish.

use crate::case::{SpfCase, SpfInput, SPF_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

const SPF_MARKERS: [(&str, &str); 2] = [
    ("apps/maux/spflash_core.h", "static inline int spflash_match_root_volume("),
    ("apps/maux/spflash_core.h", "static inline int spflash_data_chunk("),
];
/// Exact SHA-256 of the pinned header at a2-1296 `f22e5c9`.
const SPF_SHA: &str = "8b9708609105db6fe8877ae621586a683ce93d434bc52d1afa1ba1fc242360b9";

/// Resolve the pinned tree (`$A2_SPFLASH_TREE`, sibling `a2-1296`, then root).
pub fn spf_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_SPFLASH_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1296"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if SPF_MARKERS.iter().all(|(f, needle)| {
            std::fs::read_to_string(p.join(f)).map(|t| t.contains(needle)).unwrap_or(false)
        }) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!("no pinned spflash tree ({}); set A2_SPFLASH_TREE", tried.join(", ")))
}

/// Fail-closed source pins against the pinned header.
pub fn spf_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let b = std::fs::read(tree.join("apps/maux/spflash_core.h")).unwrap_or_default();
    let t = String::from_utf8_lossy(&b).into_owned();
    vec![
        ("sha", crate::sha256::sha256_hex(&b) == SPF_SHA),
        ("chunk128", t.contains("#define SP_CHUNK      128")),
        ("data_max", t.contains("#define SP_DATA_MAX   1024")),
        ("crc_poly", t.contains("(crc << 1) ^ 0x1021")),
        ("guard_unknown", t.contains("return SP_GUARD_ROOT_UNKNOWN;")),
        ("match_vol", t.contains("static inline int spflash_match_root_volume(")),
        ("chunk_fn", t.contains("static inline int spflash_data_chunk(")),
        ("start_cap", t.contains("nblk > (0xFFFF / (SP_BLOCK / SP_CHUNK))")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| spf_tree().map(|t| spf_pins(&t).iter().all(|(_, ok)| *ok)).unwrap_or(false))
}

/// One mutation of the pinned header (temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SpfMut {
    Clean,
    CrcInit,
    CrcPoly,
    MagicParse,
    FrameLen,
    GuardUnknown,
    GuardRoot,
    UnitMax,
    ChunkSize,
    ChunkCap,
    MatchCase,
    MatchExact,
    SeqDup,
}

pub const SPF_MUTATIONS: [SpfMut; 12] = [
    SpfMut::CrcInit,
    SpfMut::CrcPoly,
    SpfMut::MagicParse,
    SpfMut::FrameLen,
    SpfMut::GuardUnknown,
    SpfMut::GuardRoot,
    SpfMut::UnitMax,
    SpfMut::ChunkSize,
    SpfMut::ChunkCap,
    SpfMut::MatchCase,
    SpfMut::MatchExact,
    SpfMut::SeqDup,
];

impl SpfMut {
    fn tag(self) -> &'static str {
        match self {
            SpfMut::Clean => "clean",
            SpfMut::CrcInit => "crc-init",
            SpfMut::CrcPoly => "crc-poly",
            SpfMut::MagicParse => "magic-parse",
            SpfMut::FrameLen => "frame-len",
            SpfMut::GuardUnknown => "guard-unknown",
            SpfMut::GuardRoot => "guard-root",
            SpfMut::UnitMax => "unit-max",
            SpfMut::ChunkSize => "chunk-size",
            SpfMut::ChunkCap => "chunk-cap",
            SpfMut::MatchCase => "match-case",
            SpfMut::MatchExact => "match-exact",
            SpfMut::SeqDup => "seq-dup",
        }
    }
    fn index(self) -> usize {
        match self {
            SpfMut::Clean => 0,
            SpfMut::CrcInit => 1,
            SpfMut::CrcPoly => 2,
            SpfMut::MagicParse => 3,
            SpfMut::FrameLen => 4,
            SpfMut::GuardUnknown => 5,
            SpfMut::GuardRoot => 6,
            SpfMut::UnitMax => 7,
            SpfMut::ChunkSize => 8,
            SpfMut::ChunkCap => 9,
            SpfMut::MatchCase => 10,
            SpfMut::MatchExact => 11,
            SpfMut::SeqDup => 12,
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

fn patch_all(text: &str, needle: &str, repl: &str, want: usize, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != want {
        return Err(format!("{what} mutation site count {hits} != {want}"));
    }
    Ok(text.replace(needle, repl))
}

const DRIVER_C: &str = r##"
/* a2-ephyra spflash_core driver: host-compiles the real spflash_core.h
 * and executes numeric ops from stdin:
 *   C <len> <seed> -> R <crc>
 *   F <kind> <seq> <len> <corrupt> <checkcrc>
 *     -> R <built_total> <trailer> <ret> <kind> <seq> <len> <bodyhex|->
 *   G <target> <root> -> R <verdict>
 *   M <volhex|-> <n1hex|-> <n2hex|-> -> R <ret>
 *   S <unit> <root> <flags> <fblk> <nblk> <writable> <ub>
 *     -> R <ret> <state> <unit> <flags> <first> <blocks> <npkts>
 *        <expected> <written> <assembled> <ackhex|->
 *   K <nblk> <mode> -> R <startret> <v0,v1,...> <assembled> <expected>
 *        <written> <lastblock_crc>     (chunk err verdicts as 3/<err>)
 *   D <mode> -> R <startret> <v0,...> <finishret> <written> <expected>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spflash_core.h"
static void hexout_n(const unsigned char *p, unsigned n){
    if (!n) { printf("-"); return; }
    for (unsigned i=0;i<n;i++) printf("%02x", p[i]);
}
static void unhex(const char *s, unsigned char *out, unsigned cap){
    unsigned n=0;
    if (!strcmp(s,"-")) { out[0]=0; return; }
    while (s[0] && s[1] && n<cap-1) {
        unsigned v=0;
        for (int k=0;k<2;++k) {
            char c=s[k]; v<<=4;
            if (c>='0'&&c<='9') v|=(unsigned)(c-'0');
            else if (c>='a'&&c<='f') v|=(unsigned)(c-'a'+10);
            else if (c>='A'&&c<='F') v|=(unsigned)(c-'A'+10);
        }
        out[n++]=(unsigned char)v; s+=2;
    }
    out[n]=0;
}
static void chunk_body(unsigned char *b, unsigned chunk, unsigned len){
    for (unsigned i=0;i<len;i++) b[i]=(unsigned char)(chunk*31u+i);
}
static void verdicts_chunk(struct spflash_session *s, unsigned seq,
                           const unsigned char *b, unsigned len,
                           unsigned *last_crc, int *verdict, int *err){
    unsigned char out[SP_FRAME_MAX]; int e=0;
    int v = spflash_data_chunk(s, (unsigned short)seq, b, (unsigned short)len,
                               out, sizeof out, &e);
    *verdict = v; *err = e;
    if (v == SP_CHUNK_BLOCK_READY) {
        *last_crc = spflash_crc16(s->blockbuf, SP_BLOCK);
        spflash_chunk_block_done(s);
    }
}
int main(void){
    static char line[4096];
    static unsigned char body[2048], frame[4096], outb[4096];
    while (fgets(line, sizeof line, stdin)) {
        char op[8]={0};
        if (sscanf(line, "%7s", op) != 1) continue;
        if (!strcmp(op,"C")) {
            unsigned len=0, seed=0; sscanf(line, "%*s %u %u", &len, &seed);
            if (len > sizeof body) len = sizeof body;
            for (unsigned i=0;i<len;i++) body[i]=(unsigned char)(seed+i*7u);
            printf("R %u\n", spflash_crc16(body, len));
        } else if (!strcmp(op,"F")) {
            char ks[8]={0}; unsigned seq=0,len=0,corrupt=0,chk=0;
            sscanf(line, "%*s %7s %u %u %u %u", ks, &seq, &len, &corrupt, &chk);
            if (len > sizeof body) len = sizeof body;
            for (unsigned i=0;i<len;i++) body[i]=(unsigned char)(0x41u+i);
            unsigned total = spflash_build((unsigned char)ks[0], (unsigned short)seq,
                                           body, (unsigned short)len, frame, sizeof frame);
            unsigned trailer = total>=2 ? sp_rd16(frame+total-2) : 0;
            unsigned n = total;
            if (corrupt==1 && total>SP_HDR) frame[SP_HDR]^=0xFF;
            else if (corrupt==1 && total>2) frame[2]^=(unsigned char)'x';
            else if (corrupt==2 && total>0) frame[0]='B';
            else if (corrupt==3 && n>0) n=total-1;
            else if (corrupt==4 && total>=2) frame[total-2]^=0xFF;
            struct spflash_frame fr; memset(&fr,0,sizeof fr);
            int r = total ? spflash_parse(frame, n, (int)chk, &fr) : -99;
            printf("R %u %u %d %u %u %u ", total, trailer, r,
                   r==0?(unsigned)fr.kind:0, r==0?(unsigned)fr.seq:0, r==0?(unsigned)fr.len:0);
            if (r==0) hexout_n(fr.body, fr.len); else printf("-");
            printf("\n");
        } else if (!strcmp(op,"G")) {
            int t=0,r=0; sscanf(line, "%*s %d %d", &t, &r);
            printf("R %d\n", spflash_guard_write(t, r));
        } else if (!strcmp(op,"M")) {
            char vh[256]={0},w1[256]={0},w2[256]={0};
            sscanf(line, "%*s %255s %255s %255s", vh, w1, w2);
            static unsigned char vb[128],b1[128],b2[128];
            unhex(vh, vb, sizeof vb); unhex(w1, b1, sizeof b1); unhex(w2, b2, sizeof b2);
            printf("R %d\n", spflash_match_root_volume((const char*)vb,(const char*)b1,(const char*)b2));
        } else if (!strcmp(op,"S")) {
            unsigned unit=0,flags=0,fblk=0,nblk=0,wr=0; long root=0; unsigned long ub=0;
            sscanf(line, "%*s %u %ld %u %u %u %u %lu", &unit, &root, &flags, &fblk, &nblk, &wr, &ub);
            unsigned char sb[6]; sb[0]=(unsigned char)unit; sb[1]=(unsigned char)flags;
            sp_wr16(sb+2,(unsigned short)fblk); sp_wr16(sb+4,(unsigned short)nblk);
            struct spflash_session s; spflash_session_init(&s);
            memset(outb,0,sizeof outb);
            int r = spflash_start(&s, sb, 6, (int)root, ub, (int)wr, outb, sizeof outb);
            printf("R %d %u %u %u %u %u %u %u %u %u ", r, s.state, s.unit,
                   (unsigned)s.flags, s.first_block, s.blocks, s.npkts,
                   s.expected, s.written, s.assembled);
            if (r==0) hexout_n(outb, SP_OVERHEAD+5); else printf("-");
            printf("\n");
        } else if (!strcmp(op,"K")) {
            unsigned nblk=0, mode=0; sscanf(line, "%*s %u %u", &nblk, &mode);
            unsigned char sb[6]; sb[0]=3; sb[1]=SP_FL_CHUNK;
            sp_wr16(sb+2,0); sp_wr16(sb+4,(unsigned short)nblk);
            struct spflash_session s; spflash_session_init(&s);
            int sr = spflash_start(&s, sb, 6, 1, 0, 1, outb, sizeof outb);
            printf("R %d ", sr);
            unsigned last_crc=0; int first=1;
            if (sr==0) {
                unsigned nch = nblk * (SP_BLOCK/SP_CHUNK);
                static const unsigned order0[] = {0};
                (void)order0;
                /* build seq list per mode into a small static array */
                unsigned seqs[64]; unsigned ns=0;
                if (mode==1) { seqs[ns++]=0; seqs[ns++]=0; for (unsigned c=1;c<nch;c++) seqs[ns++]=c; }
                else if (mode==2) { if (nch>1) seqs[ns++]=1; for (unsigned c=0;c<nch;c++) seqs[ns++]=c; }
                else if (mode==3) { seqs[ns++]=0; }
                else { for (unsigned c=0;c<nch;c++) seqs[ns++]=c; }
                for (unsigned i=0;i<ns && i<64;i++) {
                    unsigned c=seqs[i]; unsigned len=SP_CHUNK;
                    if (mode==3) len=64;
                    chunk_body(body, c, len>sizeof body?sizeof body:len);
                    int v=0,e=0; verdicts_chunk(&s, c, body, len, &last_crc, &v, &e);
                    if (!first) printf(","); first=0;
                    if (v==SP_DATA_ERR) printf("%d/%d", v, e); else printf("%d", v);
                }
            }
            printf(" %u %u %u %u\n", s.assembled, s.expected, s.written, last_crc);
        } else if (!strcmp(op,"D")) {
            unsigned mode=0; sscanf(line, "%*s %u", &mode);
            unsigned char sb[6]; sb[0]=3; sb[1]=0;
            sp_wr16(sb+2,0); sp_wr16(sb+4,3);
            struct spflash_session s; spflash_session_init(&s);
            int sr = spflash_start(&s, sb, 6, 1, 0, 1, outb, sizeof outb);
            printf("R %d ", sr);
            int first=1;
            /* seq,len sequence per mode */
            unsigned sq[4]={0,1,0,1}, ln[4]={1024,512,1024,512}; unsigned ns=2;
            if (mode==1) { sq[0]=0;ln[0]=1024; sq[1]=0;ln[1]=1024; sq[2]=1;ln[2]=512; ns=3; }
            else if (mode==2) { sq[0]=1;ln[0]=1024; sq[1]=0;ln[1]=1024; sq[2]=1;ln[2]=512; ns=3; }
            else if (mode==3) { ln[0]=512; ns=1; }
            if (sr==0) for (unsigned i=0;i<ns;i++) {
                int e=0;
                int v = spflash_data(&s, (unsigned short)sq[i], body, (unsigned short)ln[i], outb, sizeof outb, &e);
                if (v==SP_DATA_ACCEPT) spflash_wrote(&s);
                if (!first) printf(","); first=0;
                if (v==SP_DATA_ERR) printf("%d/%d", v, e); else printf("%d", v);
            }
            int fr = (sr==0) ? spflash_finish(&s, outb, sizeof outb) : -99;
            printf(" %d %u %u\n", fr, s.written, s.expected);
        }
        fflush(stdout);
    }
    return 0;
}
"##;

fn build_exe(mode: SpfMut) -> Result<PathBuf, String> {
    let tree = spf_tree()?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-spf-build-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let hpath = tree.join("apps/maux/spflash_core.h");
    let mut h = std::fs::read_to_string(&hpath).map_err(|e| format!("read {}: {e}", hpath.display()))?;
    match mode {
        SpfMut::Clean => {}
        SpfMut::CrcInit => {
            h = patch(&h, "unsigned short crc = 0xFFFF;", "unsigned short crc = 0x0000; /* A2-1300 mutation */", "CrcInit")?;
        }
        SpfMut::CrcPoly => {
            h = patch(&h, "(crc << 1) ^ 0x1021", "(crc << 1) ^ 0x1022 /* A2-1300 mutation */", "CrcPoly")?;
        }
        SpfMut::MagicParse => {
            h = patch(&h, "f[0] != 'A'", "f[0] != 'B' /* A2-1300 mutation */", "MagicParse")?;
        }
        SpfMut::FrameLen => {
            h = patch(&h, "(unsigned)len + SP_OVERHEAD != n", "(unsigned)len + SP_OVERHEAD != n - 1 /* A2-1300 mutation */", "FrameLen")?;
        }
        SpfMut::GuardUnknown => {
            h = patch(&h, "return SP_GUARD_ROOT_UNKNOWN;", "return SP_GUARD_OK; /* A2-1300 mutation */", "GuardUnknown")?;
        }
        SpfMut::GuardRoot => {
            h = patch(&h, "if (target_unit == root_unit)", "if (target_unit == root_unit + 100) /* A2-1300 mutation */", "GuardRoot")?;
        }
        SpfMut::UnitMax => {
            h = patch(&h, "unit >= 1 && unit <= 8", "unit >= 1 && unit <= 7 /* A2-1300 mutation */", "UnitMax")?;
        }
        SpfMut::ChunkSize => {
            h = patch(&h, "#define SP_CHUNK      128", "#define SP_CHUNK      64 /* A2-1300 mutation */", "ChunkSize")?;
        }
        SpfMut::ChunkCap => {
            h = patch(&h, "nblk > (0xFFFF / (SP_BLOCK / SP_CHUNK))", "nblk > 0xFFFF /* A2-1300 mutation */", "ChunkCap")?;
        }
        SpfMut::MatchCase => {
            h = patch(&h, "ca = (char)(ca - 'a' + 'A');", "ca = (char)ca; /* A2-1300 mutation */", "MatchCase")?;
        }
        SpfMut::MatchExact => {
            h = patch(&h, "if (!*a && !*b)", "if (!*a) /* A2-1300 mutation */", "MatchExact")?;
        }
        SpfMut::SeqDup => {
            h = patch_all(&h, "if (seq < s->expected)", "if (seq < s->expected - 1) /* A2-1300 mutation */", 2, "SeqDup")?;
        }
    }
    std::fs::write(dir.join("spflash_core.h"), &h).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("driver.c"), DRIVER_C).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("spf_driver");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-no-pie"])
        .arg("-I").arg(&dir)
        .arg(dir.join("driver.c"))
        .arg("-o").arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc spflash_core ({}) failed: {}", mode.tag(), String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: SpfMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 13] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- independent Rust reference models (from the wire spec) ----

fn crc16(bytes: &[u8]) -> u16 {
    let mut crc: u16 = 0xFFFF;
    for &b in bytes {
        crc ^= (b as u16) << 8;
        for _ in 0..8 {
            crc = if crc & 0x8000 != 0 { (crc << 1) ^ 0x1021 } else { crc << 1 };
        }
    }
    crc
}

fn hexs(bytes: &[u8]) -> String {
    if bytes.is_empty() { "-".to_string() } else { bytes.iter().map(|b| format!("{b:02x}")).collect() }
}

fn fnv(bytes: &[u8]) -> u32 {
    let mut h: u32 = 0x811c9dc5;
    for &b in bytes {
        h ^= b as u32;
        h = h.wrapping_mul(0x01000193);
    }
    h
}

fn build_frame(kind: u8, seq: u16, body: &[u8]) -> Vec<u8> {
    let mut f = vec![b'A', b'F', kind, 0];
    f.extend_from_slice(&seq.to_le_bytes());
    f.extend_from_slice(&(body.len() as u16).to_le_bytes());
    f.extend_from_slice(body);
    let c = crc16(&f);
    f.extend_from_slice(&c.to_le_bytes());
    f
}

/// Model parse of possibly-corrupted/truncated frame bytes.
fn model_parse(f: &[u8], check_crc: bool) -> (i32, u8, u16, u16, Vec<u8>) {
    if f.len() < 10 || f[0] != b'A' || f[1] != b'F' || f[3] != 0 {
        return (-1, 0, 0, 0, Vec::new());
    }
    let len = u16::from_le_bytes([f[6], f[7]]) as usize;
    if len + 10 != f.len() {
        return (-1, 0, 0, 0, Vec::new());
    }
    if check_crc {
        let want = u16::from_le_bytes([f[f.len() - 2], f[f.len() - 1]]);
        if crc16(&f[..f.len() - 2]) != want {
            return (-2, 0, 0, 0, Vec::new());
        }
    }
    (0, f[2], u16::from_le_bytes([f[4], f[5]]), len as u16, f[8..8 + len].to_vec())
}

fn unit_valid(u: i32) -> bool {
    (1..=8).contains(&u)
}

/// 0 ok, 1 range, 2 root, 3 root-unknown.
fn guard_model(target: i32, root: i32) -> i32 {
    if !unit_valid(target) {
        1
    } else if !unit_valid(root) {
        3
    } else if target == root {
        2
    } else {
        0
    }
}

fn match_model(vol: &str, n1: Option<&str>, n2: Option<&str>) -> i32 {
    if vol.is_empty() {
        return -1;
    }
    for (idx, name) in [n1, n2].iter().enumerate() {
        let Some(name) = name else { continue };
        if name.is_empty() {
            continue;
        }
        let up = |s: &str| s.bytes().map(|b| b.to_ascii_uppercase()).collect::<Vec<u8>>();
        if up(vol) == up(name) {
            return idx as i32 + 1;
        }
    }
    -1
}

const VOL_T: [&str; 8] = ["", "MAUX", "maux", "MAU", "MAUX2", "MINIX", "PARTIAL", "X"];
const KIND_T: [u8; 4] = [b'S', b'D', b'F', b'A'];
const SEQ_T: [u16; 4] = [0, 1, 7, 0x1234];
const LEN_T: [usize; 5] = [0, 1, 4, 6, 16];
const FLAGS_T: [u32; 5] = [0, 1, 2, 4, 5];
const BLOCKS_T: [u32; 6] = [0, 1, 2, 4, 16383, 16384];
/// idx -> unit value (idx0 = -1 unknown, idx1 = 0, ..., idx9 = 8).
fn guard_val(idx: u8) -> i32 {
    idx as i32 - 1
}

/// START params per (unit_idx, flags_idx, blocks_idx): fblk=10*flags-ish
/// fixed table, writable=1 except flags_idx==4 sub-case, ub=0 except
/// blocks_idx==1 (ub=1 forces E_SIZE for nblk=1,fblk=0? see below).
fn start_params(inp: &SpfInput) -> (i32, i32, u32, u32, u32, i32, u32) {
    let unit = guard_val(inp.a);
    let root = guard_val(inp.b);
    let flags = FLAGS_T[(inp.c % 5) as usize];
    let nblk = BLOCKS_T[(inp.d % 6) as usize];
    let fblk: u32 = [0, 10, 0, 3, 0][(inp.c % 5) as usize];
    let writable: i32 = if inp.c == 4 { 0 } else { 1 };
    let ub: u32 = if inp.d == 1 { 3 } else { 0 };
    (unit, root, flags, fblk, nblk, writable, ub)
}

struct Sess {
    state: u32,
    unit: u32,
    flags: u32,
    first: u32,
    blocks: u32,
    npkts: u32,
    expected: u32,
    written: u32,
    assembled: u32,
}

impl Sess {
    fn new() -> Self {
        Sess { state: 0, unit: 0, flags: 0, first: 0, blocks: 0, npkts: 0, expected: 0, written: 0, assembled: 0 }
    }
}

/// Model START. Returns (wire_ret, session, ack_frame).
fn start_model(s: &mut Sess, unit: i32, root: i32, flags: u32, fblk: u32, nblk: u32, writable: i32, ub: u32) -> (i32, Vec<u8>) {
    if guard_model(unit, root) != 0 {
        return (2, Vec::new()); // E_UNIT
    }
    if writable == 0 {
        return (8, Vec::new()); // E_PROT
    }
    let end = fblk as u64 + nblk as u64;
    if ub != 0 && end > ub as u64 {
        return (4, Vec::new());
    }
    if end > 0xFF_FFFF {
        return (4, Vec::new());
    }
    if flags & 4 != 0 && nblk > 0xFFFF / 4 {
        return (4, Vec::new());
    }
    s.unit = unit as u32;
    s.flags = flags;
    s.first = fblk;
    s.blocks = nblk;
    s.npkts = if flags & 4 != 0 { nblk * 4 } else { (nblk + 1) / 2 };
    s.expected = 0;
    s.written = 0;
    s.assembled = 0;
    s.state = 1;
    let ack_body = [0u8, (ub & 0xFF) as u8, ((ub >> 8) & 0xFF) as u8, ((ub >> 16) & 0xFF) as u8, 1];
    (0, build_frame(b'A', 0, &ack_body))
}

fn chunk_body(chunk: u32, len: usize) -> Vec<u8> {
    (0..len).map(|i| (chunk * 31 + i as u32) as u8).collect()
}

/// Model one chunked session (kind 5). Returns driver-line suffix.
fn chunk_model(nblk: u32, mode: u8) -> String {
    let mut s = Sess::new();
    let (sr, _) = start_model(&mut s, 3, 1, 4, 0, nblk, 1, 0);
    let mut verdicts: Vec<String> = Vec::new();
    let mut last_crc: u32 = 0;
    if sr == 0 {
        let nch = nblk * 4;
        let mut seqs: Vec<u32> = Vec::new();
        match mode {
            1 => { seqs.push(0); seqs.push(0); seqs.extend(1..nch); }
            2 => { if nch > 1 { seqs.push(1); } seqs.extend(0..nch); }
            3 => seqs.push(0),
            _ => seqs.extend(0..nch),
        }
        let mut blockbuf = vec![0u8; 512];
        for &c in &seqs {
            let len: usize = if mode == 3 { 64 } else { 128 };
            let body = chunk_body(c, len);
            // spflash_data_chunk verdict logic (state/sticky always clear here)
            let v: String = if c < s.expected {
                "1".to_string()
            } else if c > s.expected {
                "2".to_string()
            } else {
                let image = nblk as usize * 512;
                let offset = c as usize * 128;
                let mut want = 128usize;
                if offset + want > image {
                    want = image - offset;
                }
                if len != want || s.assembled as usize + len > 512 {
                    "3/1".to_string() // E_FRAME
                } else {
                    blockbuf[s.assembled as usize..s.assembled as usize + len].copy_from_slice(&body);
                    s.assembled += len as u32;
                    s.expected += 1;
                    if s.assembled == 512 {
                        last_crc = crc16(&blockbuf) as u32;
                        s.written += 1;
                        s.assembled = 0;
                        "4".to_string()
                    } else {
                        "0".to_string()
                    }
                }
            };
            verdicts.push(v);
        }
    }
    format!("R {sr} {} {} {} {} {}", verdicts.join(","), s.assembled, s.expected, s.written, last_crc)
}

/// Model one full-DATA session (kind 6, blocks=3).
fn data_model(mode: u8) -> String {
    let mut s = Sess::new();
    let (sr, _) = start_model(&mut s, 3, 1, 0, 0, 3, 1, 0);
    let mut verdicts: Vec<String> = Vec::new();
    let seqs: [(u32, usize); 3] = match mode {
        1 => [(0, 1024), (0, 1024), (1, 512)],
        2 => [(1, 1024), (0, 1024), (1, 512)],
        3 => [(0, 512), (0, 0), (0, 0)],
        _ => [(0, 1024), (1, 512), (0, 0)],
    };
    let ns = match mode { 1 | 2 => 3, 3 => 1, _ => 2 };
    if sr == 0 {
        for &(seq, len) in &seqs[..ns] {
            let v: String = if seq < s.expected {
                "1".to_string()
            } else if seq > s.expected {
                "2".to_string()
            } else {
                let remain = s.blocks - s.written;
                let want = if remain <= 1 { 512 } else { 1024 };
                if len != want {
                    "3/1".to_string()
                } else {
                    s.written += if remain <= 1 { 1 } else { 2 };
                    s.expected += 1;
                    "0".to_string()
                }
            };
            verdicts.push(v);
        }
    }
    // finish: 0 iff expected == npkts && assembled == 0 (npkts=2 for 3 blocks)
    let fr = if sr != 0 {
        -99
    } else if s.state == 2 {
        0
    } else if s.expected != s.npkts || s.assembled != 0 {
        6 // E_SEQ
    } else {
        s.state = 2;
        0
    };
    format!("R {sr} {} {fr} {} {}", verdicts.join(","), s.written, s.expected)
}

fn signature_for(kind: u8) -> &'static str {
    match kind {
        0 => "spf:crc",
        1 => "spf:frame",
        2 => "spf:guard",
        3 => "spf:match",
        4 => "spf:start",
        5 => "spf:chunk",
        _ => "spf:data",
    }
}

/// Public run result for the campaign harness.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct SpfRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn run_case(case: &SpfCase, mode: SpfMut) -> Result<SpfRun, String> {
    if !pins_ok() {
        return Ok(SpfRun { passed: false, failure_signature: Some("spf:pin".into()), transcript_sha: String::new() });
    }
    let exe_path = exe(mode)?;
    let mut input = String::new();
    let mut expected: Vec<String> = Vec::new();
    let mut groups: Vec<u8> = Vec::new();
    for inp in &case.inputs {
        groups.push(inp.kind);
        match inp.kind {
            0 => {
                let len = inp.a as usize;
                let seed = inp.b as u32;
                let bytes: Vec<u8> = (0..len).map(|i| (seed + (i as u32) * 7) as u8).collect();
                input.push_str(&format!("C {len} {seed}\n"));
                expected.push(format!("R {}", crc16(&bytes)));
            }
            1 => {
                let kind = KIND_T[(inp.a % 4) as usize];
                let seq = SEQ_T[(inp.b % 4) as usize];
                let len = LEN_T[(inp.c % 5) as usize];
                let corrupt = inp.d;
                let check_crc: bool = corrupt != 4;
                let body: Vec<u8> = (0..len).map(|i| 0x41u8 + i as u8).collect();
                let mut frame = build_frame(kind, seq, &body);
                let total = frame.len();
                let trailer = u16::from_le_bytes([frame[total - 2], frame[total - 1]]) as u32;
                let mut n = total;
                match corrupt {
                    1 => {
                        if total > 8 { frame[8] ^= 0xFF; } else if total > 2 { frame[2] ^= b'x'; }
                    }
                    2 => frame[0] = b'B',
                    3 => n = total - 1,
                    4 => frame[total - 2] ^= 0xFF,
                    _ => {}
                }
                let (ret, okind, oseq, olen, obody) = model_parse(&frame[..n], check_crc);
                input.push_str(&format!("F {} {seq} {len} {corrupt} {}\n", kind as char, check_crc as u32));
                expected.push(format!(
                    "R {total} {trailer} {ret} {} {} {} {}",
                    if ret == 0 { okind as u32 } else { 0 },
                    if ret == 0 { oseq } else { 0 },
                    if ret == 0 { olen } else { 0 },
                    if ret == 0 { hexs(&obody) } else { "-".to_string() }
                ));
            }
            2 => {
                let t = guard_val(inp.a);
                let r = guard_val(inp.b);
                input.push_str(&format!("G {t} {r}\n"));
                expected.push(format!("R {}", guard_model(t, r)));
            }
            3 => {
                let vol = VOL_T[(inp.a % 8) as usize];
                let n1 = VOL_T[(inp.b % 8) as usize];
                let n2 = VOL_T[(inp.c % 8) as usize];
                let hx = |s: &str| -> String {
                    if s.is_empty() { "-".to_string() } else { s.bytes().map(|b| format!("{b:02x}")).collect() }
                };
                input.push_str(&format!("M {} {} {}\n", hx(vol), hx(n1), hx(n2)));
                expected.push(format!("R {}", match_model(vol, Some(n1), Some(n2))));
            }
            4 => {
                let (unit, root, flags, fblk, nblk, writable, ub) = start_params(inp);
                let mut s = Sess::new();
                let (ret, ack) = start_model(&mut s, unit, root, flags, fblk, nblk, writable, ub);
                input.push_str(&format!("S {unit} {root} {flags} {fblk} {nblk} {writable} {ub}\n"));
                expected.push(format!(
                    "R {ret} {} {} {} {} {} {} {} {} {} {}",
                    s.state, s.unit, s.flags, s.first, s.blocks, s.npkts,
                    s.expected, s.written, s.assembled,
                    if ret == 0 { hexs(&ack) } else { "-".to_string() }
                ));
            }
            5 => {
                let nblk = [1u32, 2, 4][(inp.a % 3) as usize];
                input.push_str(&format!("K {nblk} {}\n", inp.b));
                expected.push(chunk_model(nblk, inp.b));
            }
            _ => {
                input.push_str(&format!("D {}\n", inp.a));
                expected.push(data_model(inp.a));
            }
        }
    }
    static CTR: AtomicU64 = AtomicU64::new(0);
    let sp = std::process::id() as u64 * 1_000_000 + CTR.fetch_add(1, Ordering::Relaxed);
    let in_path = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-spf-{sp}.in")));
    std::fs::write(&in_path, &input).map_err(|e| e.to_string())?;
    let fin = std::fs::File::open(&in_path).map_err(|e| e.to_string())?;
    let out = Command::new(exe_path).stdin(Stdio::from(fin)).output().map_err(|e| format!("spawn driver: {e}"))?;
    let _ = std::fs::remove_file(&in_path);
    if !out.status.success() {
        return Ok(SpfRun { passed: false, failure_signature: Some("spf:driver_crash".into()), transcript_sha: String::new() });
    }
    let stdout = String::from_utf8_lossy(&out.stdout);
    let actual: Vec<&str> = stdout.lines().collect();
    let mut failure: Option<String> = None;
    for i in 0..expected.len().max(actual.len()) {
        let e = expected.get(i).map(|s| s.as_str()).unwrap_or("");
        let a = actual.get(i).copied().unwrap_or("");
        if e != a {
            if std::env::var_os("A2_SPF_DEBUG").is_some() {
                eprintln!("SPF MISMATCH line {i}: expected {e:?} actual {a:?}");
            }
            let g = groups.get(i).copied().unwrap_or(9);
            failure = Some(signature_for(g).to_string());
            break;
        }
    }
    let sha = format!("{:x}", fnv(stdout.as_bytes()));
    if failure.is_none() && actual.len() != expected.len() {
        failure = Some("spf:frame".into());
    }
    Ok(SpfRun { passed: failure.is_none(), failure_signature: failure, transcript_sha: sha })
}

pub fn run_spf(case: &SpfCase, mode: SpfMut) -> Result<SpfRun, String> {
    run_case(case, mode)
}

pub fn run_spf_clean(case: &SpfCase, _mutate: bool) -> Result<SpfRun, String> {
    run_case(case, SpfMut::Clean)
}

pub fn spf_witness_case() -> SpfCase {
    let raw: [(u8, u8, u8, u8, u8); 12] = [
        (0, 5, 3, 0, 0),
        (1, 1, 2, 2, 0),
        (2, 9, 2, 0, 0),
        (2, 2, 0, 0, 0),
        (2, 2, 2, 0, 0),
        (3, 2, 1, 0, 0),
        (3, 3, 1, 0, 0),
        (4, 3, 2, 3, 5),
        (5, 1, 1, 0, 0),
        (5, 1, 0, 0, 0),
        (6, 0, 0, 0, 0),
        (1, 1, 1, 1, 1),
    ];
    SpfCase {
        inputs: raw.iter().map(|&(kind, a, b, c, d)| SpfInput { kind, a, b, c, d }).collect(),
    }
}

pub const SPF_MAX: usize = SPF_MAX_INPUTS;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = spf_witness_case();
        assert!(case.in_support());
        let r = run_spf(&case, SpfMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = spf_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in SPF_MUTATIONS {
            let r = run_spf(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            let sig = r.failure_signature.expect("signature");
            sigs.insert(sig);
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}

