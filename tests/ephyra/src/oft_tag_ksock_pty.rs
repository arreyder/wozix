//! ROCK Slice 97 `oft_tag_ksock_pty_contract` (A2-1511): pin the
//! A2-1498 (`4a22fb1c`) `OFT_*` tag-collision fix.
//!
//! A2-1381 gave `OFT_PTYM` the value 6, which is `OFT_SOCK` (A2-982).
//! On a machine with a W5100 every chip socket was then dispatched
//! through the PTY master arms (the PTY compares precede the socket
//! fallthrough in PRC_READ/PRC_WRITE): reads/writes never reached
//! the driver, close never freed the OFT entry (EMFILE after four
//! sockets), and a dup/spawn fd-action bumped PTY_MREF for the chip
//! pair (the inetd `spawn()` wedge). The fix is immediates only:
//! `OFT_PTYM=7`, `OFT_PTYS=8`, `OFT_SOCK=6`.
//!
//! This slice is a text/dispatch model over the pinned sources (the
//! kernel itself is 65C02 assembly; its behavioural proof lives in
//! the pinned `check-direct-ksock-abi.py` a2emu65 harness, whose
//! expectations are pinned here): it parses every `OFT_* equ` in the
//! pinned 0039 patch's `mm.annex2.equ` section and asserts strict
//! uniqueness, extracts the ordered `cmp #OFT_*` dispatch compares
//! for read/write/poll/inc-obj/pty-dec from the patch hunks, and
//! simulates value routing — a socket fd (`OFT_TYPE == value(OFT_SOCK)`)
//! must reach the socket arm on every operation, PTY ends must reach
//! only their PTY arms. Thirteen faithful mutants (tag collisions,
//! swapped/missing dispatch arms, wrong-direction dec, restaged abi
//! socket tag) must all be killed.

use crate::case::{OtCase, OtInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const OT_REV: &str = "4a22fb1c8606a4f7e8318d706484774b9230cf46";

pub const OT_PATCH_SHA: &str = "3071ca0966056304857641f56a06552b8657376a6241f7ca44b50f1ca52cae5e";
pub const OT_KSOCKT_SHA: &str = "7552a51b2fb601f6bae7177af383c87dd86ed6d816258b57fdb0a9e7f42d682f";
pub const OT_ABI_SHA: &str = "2b666e68e06d41c6af04502010a9e8292e1f9494d2265a5f811bb65beec070f1";
pub const OT_KSOCK_SHA: &str = "8991c1d514a032d0ca22406f6b840dc885719a0343cb7abd905c99b1ab047a6f";
pub const OT_MINIX_SHA: &str = "b8571b6fad5bfca7a47a4155e53b6b3de38e2e9517aaeaa2caaa3389a79f0405";

const REL_PATCH: &str = "os/maux/direct/kernel/0039-A2-1381-kernel-ptys.patch";
const REL_KSOCKT: &str = "os/maux/direct/test/ksockt.c";
const REL_ABI: &str = "scripts/check-direct-ksock-abi.py";
const REL_KSOCK: &str = "scripts/check-direct-ksock.py";
const REL_MINIX: &str = "scripts/test-direct-minix.sh";

fn ot_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PATCH, sha: OT_PATCH_SHA },
        PinFile { rel: REL_KSOCKT, sha: OT_KSOCKT_SHA },
        PinFile { rel: REL_ABI, sha: OT_ABI_SHA },
        PinFile { rel: REL_KSOCK, sha: OT_KSOCK_SHA },
        PinFile { rel: REL_MINIX, sha: OT_MINIX_SHA },
    ]
}

fn ot_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_OFT_TAG_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1498"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1498 tree (env, sibling, root, git objects).
pub fn ot_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&ot_candidates(), OT_REV, &ot_files())
}

fn text_pins(patch: &str, ksockt: &str, abi: &str, ksock: &str, minix: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("patch ptym 7", patch.contains("+OFT_PTYM    equ   7")),
        ("patch ptys 8", patch.contains("+OFT_PTYS    equ   8")),
        ("patch sock 6", patch.contains(" OFT_SOCK    equ   6")),
        ("patch blk 4", patch.contains(" OFT_BLK     equ   4")),
        ("patch 1498 note", patch.contains("A2-1498: 6 is OFT_SOCK")),
        ("patch read ptym arm", patch.contains("cmp   #OFT_PTYM\n+            beq   :ptymr")),
        ("patch read ptys arm", patch.contains("cmp   #OFT_PTYS\n+            beq   :ptysr")),
        ("patch read sock fallthrough", patch.contains(":issock     clc\n             jmp   SK_IO")),
        ("patch write ptys arm", patch.contains("cmp   #OFT_PTYS\n+            beq   :ptysw")),
        ("patch write ptym arm", patch.contains("cmp   #OFT_PTYM\n+            beq   :ptymw")),
        ("patch poll pty arms", patch.contains("cmp   #OFT_PTYS\n+            beq   :pty") && patch.contains("cmp   #OFT_PTYM\n+            beq   :pty")),
        ("patch poll pty body", patch.contains("PRC_POLL_PTY")),
        ("patch inc pty arms", patch.contains("beq   :ptyinc")),
        ("patch dec body", patch.contains("PRC_PTY_DEC") && patch.contains("beq   :slv")),
        ("abi stages sock 6", abi.contains("lda #6") && abi.contains("; OFT_SOCK (A2-982)")),
        ("abi read hook check", abi.contains("socket READ reaches the hook")),
        ("abi write hook check", abi.contains("socket WRITE reaches the hook")),
        ("abi close frees entry", abi.contains("close frees the OFT entry")),
        ("abi close frees fd bit", abi.contains("close frees the fd bit")),
        ("abi close hook check", abi.contains("close reaches the hook")),
        ("abi sock inc leaves pty refs", abi.contains("socket INC_OBJ_A leaves PTY refs alone")),
        ("abi master moves mref", abi.contains("the master end still moves PTY_MREF")),
        ("abi skop doc", abi.contains("SKOP_READ")),
        ("ksockt wedge shape", ksockt.contains("static void t_wedge(void)") && ksockt.contains("MAUX_FDACT_DUP")),
        ("ksockt wedge frees sockets", ksockt.contains("sockets free after the spawns")),
        ("ksockt wedge arg", ksockt.contains("\"wedge\"")),
        ("ksock wedge run", ksock.contains("'ksockt wedge'")),
        ("minix wires abi check", minix.contains("check-direct-ksock-abi.py")),
    ]
}

pub fn ot_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("0039 patch sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == OT_PATCH_SHA),
        ("ksockt.c sha", crate::sha256::sha256_hex(&rd(REL_KSOCKT)) == OT_KSOCKT_SHA),
        ("check-direct-ksock-abi.py sha", crate::sha256::sha256_hex(&rd(REL_ABI)) == OT_ABI_SHA),
        ("check-direct-ksock.py sha", crate::sha256::sha256_hex(&rd(REL_KSOCK)) == OT_KSOCK_SHA),
        ("test-direct-minix.sh sha", crate::sha256::sha256_hex(&rd(REL_MINIX)) == OT_MINIX_SHA),
    ];
    v.extend(text_pins(&txt(REL_PATCH), &txt(REL_KSOCKT), &txt(REL_ABI), &txt(REL_KSOCK), &txt(REL_MINIX)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match ot_tree() {
        Ok(t) => ot_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OtMut {
    Clean,
    OtPtymEqSock,
    OtPtysEqSock,
    OtPtymEqPtys,
    OtPtysEqPtym,
    OtSockEqPtym,
    OtBlkEqPtym,
    OtReadSwapArms,
    OtReadNoPtymArm,
    OtWriteSwapArms,
    OtPollNoPtymArm,
    OtIncNoPtysArm,
    OtDecSwapDir,
    OtAbiStageTag,
}

pub const OT_MUTATIONS: [OtMut; 13] = [
    OtMut::OtPtymEqSock,
    OtMut::OtPtysEqSock,
    OtMut::OtPtymEqPtys,
    OtMut::OtPtysEqPtym,
    OtMut::OtSockEqPtym,
    OtMut::OtBlkEqPtym,
    OtMut::OtReadSwapArms,
    OtMut::OtReadNoPtymArm,
    OtMut::OtWriteSwapArms,
    OtMut::OtPollNoPtymArm,
    OtMut::OtIncNoPtysArm,
    OtMut::OtDecSwapDir,
    OtMut::OtAbiStageTag,
];

impl OtMut {
    pub fn tag(self) -> &'static str {
        match self {
            OtMut::Clean => "clean",
            OtMut::OtPtymEqSock => "OtPtymEqSock",
            OtMut::OtPtysEqSock => "OtPtysEqSock",
            OtMut::OtPtymEqPtys => "OtPtymEqPtys",
            OtMut::OtPtysEqPtym => "OtPtysEqPtym",
            OtMut::OtSockEqPtym => "OtSockEqPtym",
            OtMut::OtBlkEqPtym => "OtBlkEqPtym",
            OtMut::OtReadSwapArms => "OtReadSwapArms",
            OtMut::OtReadNoPtymArm => "OtReadNoPtymArm",
            OtMut::OtWriteSwapArms => "OtWriteSwapArms",
            OtMut::OtPollNoPtymArm => "OtPollNoPtymArm",
            OtMut::OtIncNoPtysArm => "OtIncNoPtysArm",
            OtMut::OtDecSwapDir => "OtDecSwapDir",
            OtMut::OtAbiStageTag => "OtAbiStageTag",
        }
    }
    fn family(self) -> &'static str {
        match self {
            OtMut::Clean => "clean",
            OtMut::OtPtymEqSock | OtMut::OtPtysEqSock | OtMut::OtPtymEqPtys
            | OtMut::OtPtysEqPtym | OtMut::OtSockEqPtym | OtMut::OtBlkEqPtym => "tags",
            OtMut::OtReadSwapArms | OtMut::OtReadNoPtymArm | OtMut::OtWriteSwapArms => "rw_dispatch",
            OtMut::OtPollNoPtymArm => "poll_dispatch",
            OtMut::OtIncNoPtysArm | OtMut::OtDecSwapDir => "inc_dec",
            OtMut::OtAbiStageTag => "abi_script",
        }
    }
    fn index(self) -> usize {
        if self == OtMut::Clean {
            return 0;
        }
        OT_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: OtMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (OtMut::Clean, _) => Ok(src.to_string()),
        (OtMut::OtPtymEqSock, REL_PATCH) =>
            one(src, "+OFT_PTYM    equ   7", "+OFT_PTYM    equ   6"),
        (OtMut::OtPtysEqSock, REL_PATCH) =>
            one(src, "+OFT_PTYS    equ   8", "+OFT_PTYS    equ   6"),
        (OtMut::OtPtymEqPtys, REL_PATCH) =>
            one(src, "+OFT_PTYM    equ   7", "+OFT_PTYM    equ   8"),
        (OtMut::OtPtysEqPtym, REL_PATCH) =>
            one(src, "+OFT_PTYS    equ   8", "+OFT_PTYS    equ   7"),
        (OtMut::OtSockEqPtym, REL_PATCH) =>
            one(src, " OFT_SOCK    equ   6", " OFT_SOCK    equ   7"),
        (OtMut::OtBlkEqPtym, REL_PATCH) =>
            one(src, " OFT_BLK     equ   4", " OFT_BLK     equ   7"),
        (OtMut::OtReadSwapArms, REL_PATCH) =>
            one(src,
                "+            cmp   #OFT_PTYM\n+            beq   :ptymr\n+            cmp   #OFT_PTYS\n+            beq   :ptysr",
                "+            cmp   #OFT_PTYM\n+            beq   :ptysr\n+            cmp   #OFT_PTYS\n+            beq   :ptymr"),
        (OtMut::OtReadNoPtymArm, REL_PATCH) =>
            one(src, "+            cmp   #OFT_PTYM\n+            beq   :ptymr\n", ""),
        (OtMut::OtWriteSwapArms, REL_PATCH) =>
            one(src,
                "+            cmp   #OFT_PTYS\n+            beq   :ptysw\n+            cmp   #OFT_PTYM\n+            beq   :ptymw",
                "+            cmp   #OFT_PTYS\n+            beq   :ptymw\n+            cmp   #OFT_PTYM\n+            beq   :ptysw"),
        (OtMut::OtPollNoPtymArm, REL_PATCH) =>
            one(src, "+            cmp   #OFT_PTYM\n+            beq   :pty\n", ""),
        (OtMut::OtIncNoPtysArm, REL_PATCH) =>
            one(src, "+            cmp   #OFT_PTYS\n+            beq   :ptyinc\n", ""),
        (OtMut::OtDecSwapDir, REL_PATCH) =>
            one(src, "+            cmp   #OFT_PTYS\n+            beq   :slv", "+            cmp   #OFT_PTYM\n+            beq   :slv"),
        (OtMut::OtAbiStageTag, REL_ABI) => {
            if !src.contains("lda #6") {
                return Err("abi stage anchor missing".into());
            }
            Ok(src.replace("lda #6", "lda #7"))
        }
        _ => Ok(src.to_string()),
    }
}

// ---- parsing the pinned patch: tags + dispatch compares ----------------------

fn section_of<'a>(patch: &'a str, file: &str) -> Option<&'a str> {
    let marker = format!("diff --git a/{file}");
    let start = patch.find(&marker)?;
    let rest = &patch[start + marker.len()..];
    let end = rest.find("\ndiff --git ").map(|i| start + marker.len() + i).unwrap_or(patch.len());
    Some(&patch[start..end])
}

fn window<'a>(text: &'a str, start_anchor: &str, end_anchor: &str) -> &'a str {
    let s = text.find(start_anchor).unwrap_or(0);
    let tail = &text[s..];
    let e = tail.find(end_anchor).map(|i| s + i).unwrap_or(text.len());
    &text[s..e]
}

/// Ordered `(tag-name, branch-label)` pairs from `cmp #OFT_*` / `beq :label`
/// line pairs in a patch window (added lines carry a leading `+`).
fn compares_in(text: &str) -> Vec<(String, String)> {
    let lines: Vec<&str> = text.lines().collect();
    let mut out = Vec::new();
    for (i, raw) in lines.iter().enumerate() {
        let line = raw.strip_prefix('+').unwrap_or(raw).trim_start();
        if !line.starts_with("cmp") {
            continue;
        }
        let Some(hash) = line.find("#OFT_") else { continue };
        let name: String = line[hash + 1..].chars().take_while(|c| c.is_ascii_alphanumeric() || *c == '_').collect();
        let mut label = String::new();
        if let Some(next) = lines.get(i + 1) {
            let next = next.strip_prefix('+').unwrap_or(next);
            if let Some(b) = next.find("beq") {
                label = next[b + 3..].trim().trim_start_matches(':').to_string();
            }
        }
        out.push((name, label));
    }
    out
}

/// Every `OFT_* equ N` in the patch's `mm.annex2.equ` section (context and
/// added lines alike — both are post-patch definitions).
fn parse_tags(patch: &str) -> BTreeMap<String, u32> {
    let mut tags = BTreeMap::new();
    let Some(sec) = section_of(patch, "inc/mm.annex2.equ") else { return tags };
    for raw in sec.lines() {
        let line = raw.strip_prefix('+').unwrap_or(raw).trim_start();
        if !line.starts_with("OFT_") {
            continue;
        }
        let toks: Vec<&str> = line.split_whitespace().collect();
        if toks.len() >= 3 && toks[1] == "equ" {
            if let Ok(v) = toks[2].parse::<u32>() {
                tags.insert(toks[0].to_string(), v);
            }
        }
    }
    tags
}

#[derive(Clone, Debug)]
struct OtModel {
    tags: BTreeMap<String, u32>,
    read_cmp: Vec<(String, String)>,
    write_cmp: Vec<(String, String)>,
    poll_cmp: Vec<(String, String)>,
    inc_cmp: Vec<(String, String)>,
    dec_cmp: Vec<(String, String)>,
    read_fallthrough_sock: bool,
}

impl OtModel {
    fn build(patch: &str) -> OtModel {
        let sec = |f: &str| section_of(patch, f).unwrap_or("");
        let read_win = window(sec("src/kernel/procmli.s"), "cmp   #OFT_PTYM", "cmp   #OFT_PIPE_R");
        let write_win = window(sec("src/kernel/procmli3.s"), "cmp   #OFT_PTYS", "cmp   #OFT_PIPE_W");
        let poll_win = window(sec("src/kernel/procpoll.s"), "POLL_SYSCALL", "+PRC_POLL_PTY");
        let inc_win = window(sec("src/kernel/procfd2.s"), "cmp   #OFT_PTYM", ":ptyok");
        let dec_win = window(sec("src/kernel/procfd2.s"), "PRC_PTY_DEC", ":sync");
        OtModel {
            tags: parse_tags(patch),
            read_cmp: compares_in(read_win),
            write_cmp: compares_in(write_win),
            poll_cmp: compares_in(poll_win),
            inc_cmp: compares_in(inc_win),
            dec_cmp: compares_in(dec_win),
            read_fallthrough_sock: sec("src/kernel/procmli.s").contains(":issock"),
        }
    }

    fn val(&self, name: &str) -> u32 {
        self.tags.get(name).copied().unwrap_or(999)
    }

    fn route(&self, cmps: &[(String, String)], v: u32, fallthrough: &str) -> String {
        for (name, label) in cmps {
            if self.val(name) == v {
                return label.clone();
            }
        }
        fallthrough.to_string()
    }

    fn handler(&self, op: u32, tag_name: &str) -> String {
        let v = self.val(tag_name);
        match op {
            0 => self.route(&self.read_cmp, v, if self.read_fallthrough_sock { "sock" } else { "none" }),
            1 => self.route(&self.write_cmp, v, "sock"),
            2 => self.route(&self.poll_cmp, v, "pipe_poll"),
            3 => self.route(&self.inc_cmp, v, "generic"),
            _ => {
                if v == self.val("OFT_PTYM") || v == self.val("OFT_PTYS") {
                    self.route(&self.dec_cmp, v, "mref")
                } else {
                    "sock_close".to_string()
                }
            }
        }
    }

    fn line(&self, inp: &OtInput, abi: &str) -> String {
        const TAG_NAMES: [&str; 4] = ["OFT_BLK", "OFT_SOCK", "OFT_PTYM", "OFT_PTYS"];
        const ROUTE_TAGS: [&str; 3] = ["OFT_SOCK", "OFT_PTYM", "OFT_PTYS"];
        match inp.kind {
            0 => format!("0 {}", self.val(TAG_NAMES[inp.p0 as usize])),
            1 => format!("1 {}", self.handler(inp.p0, ROUTE_TAGS[inp.p1 as usize])),
            2 => {
                let vals: std::collections::BTreeSet<u32> = TAG_NAMES.iter().map(|n| self.val(n)).collect();
                format!("2 {} {}", TAG_NAMES.len(), vals.len())
            }
            _ => {
                // The staged socket tag is the immediate on the comment-tagged
                // line; earlier `lda #` immediates in the harness are unrelated.
                let mut v = 999u32;
                for line in abi.lines() {
                    if line.contains("lda #") && line.contains("OFT_SOCK") {
                        if let Some(i) = line.find("lda #") {
                            v = line[i + 5..].chars().take_while(|c| c.is_ascii_digit()).collect::<String>().parse().unwrap_or(999);
                        }
                        break;
                    }
                }
                format!("3 {}", v)
            }
        }
    }
}

fn expected_line(inp: &OtInput) -> String {
    match inp.kind {
        0 => format!("0 {}", [4, 6, 7, 8][inp.p0 as usize]),
        1 => {
            const EXP: [[&str; 3]; 5] = [
                ["sock", "ptymr", "ptysr"],
                ["sock", "ptymw", "ptysw"],
                ["pipe_poll", "pty", "pty"],
                ["generic", "ptyinc", "ptyinc"],
                ["sock_close", "mref", "slv"],
            ];
            format!("1 {}", EXP[inp.p0 as usize][inp.p1 as usize])
        }
        2 => "2 4 4".into(),
        _ => "3 6".into(),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct OtRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

struct OtBuild {
    model: OtModel,
    abi: String,
    patch: String,
    ksockt: String,
    ksock: String,
    minix: String,
}

fn build_for(mode: OtMut) -> Result<&'static OtBuild, String> {
    static B: [OnceLock<Result<OtBuild, String>>; 14] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: OtMut) -> Result<OtBuild, String> {
    let tree = ot_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let patch = mutated(mode, REL_PATCH, &rd(REL_PATCH)?)?;
    let abi = mutated(mode, REL_ABI, &rd(REL_ABI)?)?;
    let model = OtModel::build(&patch);
    Ok(OtBuild {
        model,
        abi,
        patch,
        ksockt: rd(REL_KSOCKT)?,
        ksock: rd(REL_KSOCK)?,
        minix: rd(REL_MINIX)?,
    })
}

pub fn run_ot(case: &OtCase, mode: OtMut) -> Result<OtRun, String> {
    if !pins_ok() {
        return Err("oft_tag_ksock_pty_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("oft_tag_ksock_pty_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| build.model.line(i, &build.abi)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("ot:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.patch, &build.ksockt, &build.abi, &build.ksock, &build.minix) {
        if !ok {
            failures.push(format!("ot:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(OtRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_ot_clean(case: &OtCase, _mutate: bool) -> Result<OtRun, String> {
    run_ot(case, OtMut::Clean)
}

/// One tripwire per `OT_MUTATIONS` family.
pub fn ot_witness_case() -> OtCase {
    OtCase { inputs: crate::case::ot_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct OtMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

/// Per-mutant audit: replay the witness against the mutant's texts;
/// 100% killed is the slice contract.
pub fn ot_mutation_audit() -> Vec<OtMutantAudit> {
    static A: OnceLock<Vec<OtMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = ot_witness_case();
        let mut v = Vec::new();
        for m in OT_MUTATIONS {
            let (killed, by) = match run_ot(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".into()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(OtMutantAudit {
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
pub fn write_audit_json(audit: &[OtMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = ot_witness_case();
        assert!(case.in_support());
        let r = run_ot(&case, OtMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = ot_mutation_audit();
        assert_eq!(audit.len(), OT_MUTATIONS.len());
        for a in &audit {
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "mutation {} killed by build error, not behaviour: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("ot:struct:"), "mutation {} killed by struct pin only: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = OtCase {
            inputs: vec![
                OtInput { kind: 1, p0: 4, p1: 2, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                OtInput { kind: 0, p0: 3, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::ot_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = ot_witness_case();
        for cand in crate::case::ot_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
