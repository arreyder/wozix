//! ROCK Slice 93 `dead_code_trampolines` (A2-1493): pin the A2-1490
//! (`16886614`) dead-code gate fix and the 0043 kernel reclaim.
//!
//! The pinned `scripts/check-dead-code.py` runs under `python3 -I -B`
//! against synthetic Merlin/ca65 listings rendered from a `DctCase`
//! and its JSON report is compared against an independent Rust
//! reachability model:
//!
//!   * `jsr KSEG_CALL` / `jsr B1_CALL` followed by `da <sym>` or
//!     `da {$ADDR}` roots the operand target (the island/indirect
//!     entry cannot be seen in the flat listing), while a `nop` gap
//!     or a commented operand does not;
//!   * the allowlist keeps `VR_INS` out of findings while `LP_BYEDET`
//!     is retired (A2-1490) and must be flagged;
//!   * dead-routine detection honors the code-byte `--min-size`
//!     threshold, strict comment stripping, fall-through and the
//!     Bank-1 export roots.
//!
//! `0043-A2-1490-dead-code-reclaim.patch` is anchor-checked: all seven
//! deleted routines (`VR_SAMEVOL`, `VR_BUSY`, `LP_HBUSY`, `LP_DETACH`,
//! `LP_DET0`, `LP_CLOSE`, `LP_BYEDET`, 382 B) appear only as deletions.
//!
//! Ten targeted mutations must all be killed, with per-mutant audit
//! logging (`dct_mutation_audit`).

use crate::case::{DctCase, DctInput, DCT_NONE};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

pub const DCT_SCRIPT_SHA: &str =
    "030199ee7b4525a0620eb4f102094c382222abd725dc9c437cc91d309c162150";
pub const DCT_PATCH_SHA: &str =
    "266e0a7bd55786465c4ed87e7fb1aa2b2506636c56b37639c42faa39aef48646";
pub const DCT_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const DCT_MIN_SIZE: u32 = 16;

const REL_SCRIPT: &str = "scripts/check-dead-code.py";
const REL_PATCH: &str = "os/maux/direct/kernel/0043-A2-1490-dead-code-reclaim.patch";

/// The seven routines 0043 removes, with their byte counts.
pub const DCT_REMOVED: [(&str, u32); 7] = [
    ("VR_SAMEVOL", 50),
    ("VR_BUSY", 138),
    ("LP_HBUSY", 17),
    ("LP_DETACH", 28),
    ("LP_DET0", 74),
    ("LP_CLOSE", 19),
    ("LP_BYEDET", 56),
];
pub const DCT_REMOVED_BYTES: u32 = 382;

fn dct_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SCRIPT, sha: DCT_SCRIPT_SHA },
        PinFile { rel: REL_PATCH, sha: DCT_PATCH_SHA },
    ]
}

fn dct_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_DEAD_CODE_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1490"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1490 tree (env, sibling, root, git objects).
pub fn dct_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&dct_candidates(), DCT_REV, &dct_files())
}

pub fn dct_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let script = txt(REL_SCRIPT);
    let patch = txt(REL_PATCH);
    let mut v: Vec<(&'static str, bool)> = vec![
        ("check-dead-code.py sha", crate::sha256::sha256_hex(&rd(REL_SCRIPT)) == DCT_SCRIPT_SHA),
        ("0043 patch sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == DCT_PATCH_SHA),
        ("tramp jsr regex", script.contains(r"TRAMPOLINE_JSR_RE = re.compile(r'\bjsr\s+(KSEG_CALL|B1_CALL)\b')")),
        ("tramp da regex", script.contains("r'\\bda\\s+(?:\\{\\$([0-9A-Fa-f]{4})\\}|([A-Za-z_][A-Za-z0-9_]*))'")),
        ("tramp root add", script.contains("tramp_roots.add(tok)")),
        ("tramp roots union", script.contains("roots |= tramp_roots")),
        ("tramp root kinds", script.contains("root_kinds['trampoline'] = len(tramp_roots)")),
        ("tramp self guard", script.contains("tok != encl")),
        ("LP_BYEDET retired", !script.contains("'LP_BYEDET':")),
        ("allowlist VR_INS", script.contains("'VR_INS':")),
        ("allowlist LZ_DROPALL", script.contains("'LZ_DROPALL':")),
        ("A2-1490 note", script.contains("A2-1490") && script.contains("bank-trampoline")),
        ("patch total 382", patch.contains("Total: 382 B.")),
        ("patch 326 base", patch.contains("326 B; removing it takes LP_BYEDET too (56 B)")),
        ("patch flat delta", patch.contains("MAUXPLAY.SYSTEM  34222 -> 34034 B")),
        ("patch lseg delta", patch.contains("MAUXPLAY_LSEG     2048 ->  1792 B")),
        ("patch free delta", patch.contains("flat free         570  ->   758 B")),
        ("patch zero vfs refs", patch.contains("0 VFS-reservation references")),
    ];
    for (name, _bytes) in DCT_REMOVED {
        v.push((name, script_patch_deletes(&patch, name)));
    }
    v
}

fn script_patch_deletes(patch: &str, name: &str) -> bool {
    let del = patch.matches(&format!("\n-{name}")).count();
    let add = patch.matches(&format!("\n+{name}")).count();
    del == 1 && add == 0
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match dct_tree() {
        Ok(t) => dct_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- synthetic listing rendering -----------------------------------------

fn rlabel(id: u32) -> String {
    format!("RT_{id}")
}

fn name_of(case: &DctCase, id: u32) -> String {
    match case.inputs.iter().find(|i| i.kind == 0 && i.p0 == id) {
        Some(inp) if inp.p4 == 1 => "VR_INS".to_string(),
        Some(inp) if inp.p4 == 2 => "LP_BYEDET".to_string(),
        _ => rlabel(id),
    }
}

fn id_of_name(case: &DctCase, name: &str) -> Option<u8> {
    case.ids().into_iter().find(|id| name_of(case, *id as u32) == name)
}

/// The routine's body: (listing type, byte size, source) records.
fn body_plan(case: &DctCase, inp: &DctInput, addr_of: &dyn Fn(u8) -> u32) -> Vec<(&'static str, u32, String)> {
    let mut v: Vec<(&'static str, u32, String)> = Vec::new();
    match inp.p3 {
        0 => {
            if inp.p2 != DCT_NONE {
                v.push(("Code", 3, format!("jsr   {}", name_of(case, inp.p2))));
            }
        }
        1 | 2 => {
            let call = if inp.p3 == 2 { "B1_CALL" } else { "KSEG_CALL" };
            v.push(("Code", 3, format!("jsr   {call}")));
            v.push(("Data", 2, format!("da    {}", name_of(case, inp.p2))));
        }
        3 => {
            v.push(("Code", 3, "jsr   KSEG_CALL".into()));
            v.push(("Data", 2, format!("da    {{${:04X}}}", addr_of(inp.p2 as u8))));
        }
        4 => {
            v.push(("Code", 3, "jsr   KSEG_CALL".into()));
            v.push(("Code", 3, "nop".into()));
            if inp.p6 <= 8 {
                v.push(("Data", 2, format!("da    {}", name_of(case, inp.p6))));
            }
        }
        5 => {
            v.push(("Code", 3, "jsr   KSEG_CALL".into()));
            let t = if inp.p6 <= 8 { name_of(case, inp.p6) } else { "RT_0".to_string() };
            v.push(("Code", 3, format!("nop   ;da {t}")));
        }
        6 => {
            v.push(("Code", 3, "jsr   KSEG_CALL".into()));
            v.push(("Comment", 0, "* separator".into()));
            v.push(("Data", 2, format!("da    {}", name_of(case, inp.p2))));
        }
        _ => {}
    }
    if inp.p7 & 1 == 1 && inp.p3 == 0 {
        v.push(("Code", 3, format!("nop   ;{}", name_of(case, inp.p6))));
    }
    let code = |v: &Vec<(&str, u32, String)>| -> u32 {
        v.iter().filter(|(t, _, _)| *t == "Code").map(|(_, s, _)| *s).sum()
    };
    let term = match inp.p5 {
        0 => 1,
        _ => 0,
    };
    let target = inp.p1.max(code(&v) + term);
    let pad = (target - code(&v) - term) / 3;
    for _ in 0..pad {
        v.push(("Code", 3, "nop".into()));
    }
    if inp.p5 == 2 {
        v.push(("Code", 3, format!("jmp   {}", name_of(case, inp.p6))));
    }
    if inp.p5 == 0 {
        v.push(("Code", 1, "rts".into()));
    }
    v
}

fn code_size(case: &DctCase, inp: &DctInput) -> u32 {
    body_plan(case, inp, &|_| 0)
        .iter()
        .filter(|(t, _, _)| *t == "Code")
        .map(|(_, s, _)| *s)
        .sum()
}

struct Render {
    listing: String,
    bank1: String,
}

fn render(case: &DctCase) -> Render {
    let ids = case.ids();
    let mut recs: Vec<(String, &'static str, u32, u32, String)> = Vec::new();
    let mut addr_of: HashMap<u8, u32> = HashMap::new();
    let mut addr: u32 = 0x2000;
    let push = |file: &str, typ: &'static str, size: u32, rest: &mut Vec<(String, &'static str, u32, u32, String)>, a: &mut u32, src: String| {
        rest.push((file.to_string(), typ, size, *a, src));
        *a += size;
    };
    let kernels: [&str; 3] = ["src/kernel/ffpage.s", "src/kernel/kdisp.s", "src/kernel/cell.s"];
    for (k, kind) in [(0usize, 1u8), (1, 2), (2, 3)] {
        let targets: Vec<u32> = case.inputs.iter().filter(|i| i.kind == kind).map(|i| i.p0).collect();
        if targets.is_empty() {
            continue;
        }
        let file = kernels[k];
        let mut a = addr;
        for (t, &tgt) in targets.iter().enumerate() {
            match kind {
                1 => {
                    push(file, "Empty", 0, &mut recs, &mut a, "VEC_ROOT".into());
                    push(file, "Code", 3, &mut recs, &mut a, format!("jsr   {}", name_of(case, tgt)));
                }
                2 => {
                    push(file, "Empty", 0, &mut recs, &mut a, format!("DISP_{t}"));
                    push(file, "Directive", 0, &mut recs, &mut a, format!("dfb   <{}", name_of(case, tgt)));
                }
                _ => {
                    push(file, "Empty", 0, &mut recs, &mut a, format!("CELLX_{t}"));
                    push(file, "Code", 3, &mut recs, &mut a, format!("lda   #<{}", name_of(case, tgt)));
                    push(file, "Code", 3, &mut recs, &mut a, "sta   K_TICK_HOOK".into());
                }
            }
        }
        addr = (a + 0x3F) & !0x3F;
    }
    // Routine files in id order; ids 7+8 share the chain file (fall-through).
    // Pass 1 assigns every routine address from address-independent byte
    // sizes (`da {$ADDR}` operands must resolve in a second pass).
    let mut groups: Vec<(String, Vec<u8>)> = Vec::new();
    let mut idx = 0usize;
    while idx < ids.len() {
        let id = ids[idx];
        let chain = id == 7 && ids.contains(&8);
        let (file, group): (String, Vec<u8>) = if chain {
            ("src/kernel/gen_chain.s".to_string(), vec![7, 8])
        } else {
            (format!("src/kernel/gen_{id}.s"), vec![id])
        };
        let mut a = addr;
        for gid in &group {
            let inp = case.inputs.iter().find(|i| i.kind == 0 && i.p0 as u8 == *gid).unwrap();
            addr_of.insert(*gid, a);
            let bytes: u32 = body_plan(case, inp, &|_| 0).iter().map(|(_, s, _)| *s).sum();
            a = (a + bytes + 0x3F) & !0x3F;
        }
        addr = a;
        groups.push((file, group));
        idx += if chain { 2 } else { 1 };
    }
    for (file, group) in &groups {
        let mut a = *addr_of.get(&group[0]).unwrap();
        for gid in group {
            let inp = case.inputs.iter().find(|i| i.kind == 0 && i.p0 as u8 == *gid).unwrap();
            recs.push((file.clone(), "Empty", 0, a, name_of(case, *gid as u32)));
            for (typ, size, src) in body_plan(case, inp, &|t| *addr_of.get(&t).unwrap_or(&0)) {
                recs.push((file.clone(), typ, size, a, src));
                a += size;
            }
        }
    }
    let mut listing = String::new();
    let mut n: u32 = 0;
    for (file, typ, size, a, src) in &recs {
        n += 1;
        if *typ == "Empty" {
            listing.push_str(&format!(
                " {:>5} |  1 {:>20} {:>5} | {:<11} | 11 |         | {:>4} | 00/{:04X}               | {}\n",
                n, file, n, "Empty", 0, a, src
            ));
        } else {
            let obj = match *typ {
                "Comment" => String::new(),
                _ => vec!["EA"; *size as usize].join(" "),
            };
            listing.push_str(&format!(
                " {:>5} |  1 {:>20} {:>5} | {:<11} | 11 |         | {:>4} | 00/{:04X} : {:<12} |                 {}\n",
                n, file, n, typ, size, a, obj, src
            ));
        }
    }
    let extras: u32 = case.inputs.iter().find(|i| i.kind == 4).map(|i| i.p0).unwrap_or(0);
    let mut bank1 = String::from(
        "ca65 V2.19 - dead_code_trampolines\n\
         000000r 1                       .segment \"VEC\"\n\
         000000r 1                       .export b1_vec\n\
         000000r 1               b1_vec:\n\
         000000r 1  4C rr rr             jmp     b1_entry\n\
         000003r 1                       .segment \"CODE\"\n\
         000000r 1                       .export b1_entry, b1_helper\n\
         000000r 2               b1_entry:\n\
         000000r 2  20 rr rr             jsr     b1_helper\n\
         000003r 2  60                   rts\n\
         000004r 2               b1_helper:\n\
         000004r 2  60                   rts\n\
         000005r 2               b1_dead:\n\
         000005r 2  60                   rts\n",
    );
    for k in 0..extras {
        bank1.push_str(&format!(
            "{:06}r 2               b1_extra_{k}:\n{:06}r 2  60                   rts\n",
            6 + k, 6 + k
        ));
    }
    Render { listing, bank1 }
}

// ---- the independent Rust model ------------------------------------------

#[derive(Clone, Debug, PartialEq, Eq)]
struct DctExpect {
    findings: BTreeSet<String>,
    allowlisted: BTreeSet<String>,
    dead_small: u64,
    roots: u64,
    root_kinds: BTreeMap<&'static str, u64>,
    labels: u64,
}

fn oracle(case: &DctCase) -> DctExpect {
    let ids = case.ids();
    let routines: Vec<&DctInput> = {
        let mut v: Vec<&DctInput> = case.inputs.iter().filter(|i| i.kind == 0).collect();
        v.sort_by_key(|i| i.p0);
        v
    };
    let mut roots: BTreeSet<String> = BTreeSet::new();
    let mut kinds: BTreeMap<&'static str, u64> = BTreeMap::new();
    let vec_targets: Vec<u32> = case.inputs.iter().filter(|i| i.kind == 1).map(|i| i.p0).collect();
    let disp_targets: Vec<u32> = case.inputs.iter().filter(|i| i.kind == 2).map(|i| i.p0).collect();
    let cell_targets: Vec<u32> = case.inputs.iter().filter(|i| i.kind == 3).map(|i| i.p0).collect();
    let mut tramp: BTreeSet<u32> = BTreeSet::new();
    for r in &routines {
        match r.p3 {
            1 | 2 | 6 => {
                tramp.insert(r.p2);
            }
            3 => {
                if case.last_file_ids().contains(&(r.p2 as u8)) {
                    tramp.insert(r.p2);
                }
            }
            _ => {}
        }
    }
    if !vec_targets.is_empty() {
        add_root(&mut roots, &mut kinds, "VEC_ROOT".into(), "vectors");
    }
    for t in &disp_targets {
        add_root(&mut roots, &mut kinds, name_of(case, *t), "dispatch");
    }
    for t in &cell_targets {
        add_root(&mut roots, &mut kinds, name_of(case, *t), "cells");
    }
    for t in &tramp {
        add_root(&mut roots, &mut kinds, name_of(case, *t), "trampoline");
    }
    // Edges between routines.
    let mut edges: HashMap<u8, BTreeSet<u8>> = HashMap::new();
    for r in &routines {
        let id = r.p0 as u8;
        if r.p3 == 0 && r.p2 != DCT_NONE {
            edges.entry(id).or_default().insert(r.p2 as u8);
        }
        if r.p3 >= 1 && r.p3 <= 3 || r.p3 == 6 {
            edges.entry(id).or_default().insert(r.p2 as u8);
        }
        if r.p5 == 2 {
            edges.entry(id).or_default().insert(r.p6 as u8);
        }
    }
    if ids.contains(&7) && ids.contains(&8) {
        let r7 = routines.iter().find(|r| r.p0 == 7).unwrap();
        if r7.p5 == 1 {
            edges.entry(7).or_default().insert(8);
        }
    }
    // Reachability from label roots.
    let mut live: BTreeSet<String> = BTreeSet::new();
    let mut stack: Vec<String> = roots.iter().cloned().collect();
    while let Some(x) = stack.pop() {
        if !live.insert(x.clone()) {
            continue;
        }
        if x == "VEC_ROOT" {
            for t in &vec_targets {
                stack.push(name_of(case, *t));
            }
            continue;
        }
        if let Some(id) = id_of_name(case, &x) {
            for y in edges.get(&id).cloned().unwrap_or_default() {
                stack.push(name_of(case, y as u32));
            }
        }
    }
    let mut findings: BTreeSet<String> = BTreeSet::new();
    let mut allowlisted: BTreeSet<String> = BTreeSet::new();
    let mut dead_small: u64 = disp_targets.len() as u64 + cell_targets.len() as u64;
    for r in &routines {
        let label = name_of(case, r.p0);
        if live.contains(&label) {
            continue;
        }
        let size = code_size(case, r);
        if size < DCT_MIN_SIZE {
            dead_small += 1;
        } else if label == "VR_INS" {
            allowlisted.insert(label);
        } else {
            findings.insert(label);
        }
    }
    let extras = case.inputs.iter().find(|i| i.kind == 4).map(|i| i.p0).unwrap_or(0);
    findings.insert("b1_dead".into());
    for k in 0..extras {
        findings.insert(format!("b1_extra_{k}"));
    }
    let labels = routines.len() as u64 + vec_targets.len() as u64 + disp_targets.len() as u64 + cell_targets.len() as u64;
    DctExpect { findings, allowlisted, dead_small, roots: roots.len() as u64, root_kinds: kinds, labels }
}

fn add_root(
    roots: &mut BTreeSet<String>,
    kinds: &mut BTreeMap<&'static str, u64>,
    s: String,
    k: &'static str,
) {
    roots.insert(s);
    *kinds.entry(k).or_insert(0) += 1;
}

// ---- the pinned script driver --------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DctMut {
    Clean,
    DctTrampJsrBroken,
    DctTrampGapJoined,
    DctTrampRootsDropped,
    DctAllowReverted,
    DctAllowIgnored,
    DctMinSizeIgnored,
    DctCommentStripDisabled,
    DctReachDropped,
    DctBank1RootsDropped,
    DctSelfTestPhraseDropped,
}

pub const DCT_MUTATIONS: [DctMut; 10] = [
    DctMut::DctTrampJsrBroken,
    DctMut::DctTrampGapJoined,
    DctMut::DctTrampRootsDropped,
    DctMut::DctAllowReverted,
    DctMut::DctAllowIgnored,
    DctMut::DctMinSizeIgnored,
    DctMut::DctCommentStripDisabled,
    DctMut::DctReachDropped,
    DctMut::DctBank1RootsDropped,
    DctMut::DctSelfTestPhraseDropped,
];

impl DctMut {
    pub fn tag(self) -> &'static str {
        match self {
            DctMut::Clean => "clean",
            DctMut::DctTrampJsrBroken => "DctTrampJsrBroken",
            DctMut::DctTrampGapJoined => "DctTrampGapJoined",
            DctMut::DctTrampRootsDropped => "DctTrampRootsDropped",
            DctMut::DctAllowReverted => "DctAllowReverted",
            DctMut::DctAllowIgnored => "DctAllowIgnored",
            DctMut::DctMinSizeIgnored => "DctMinSizeIgnored",
            DctMut::DctCommentStripDisabled => "DctCommentStripDisabled",
            DctMut::DctReachDropped => "DctReachDropped",
            DctMut::DctBank1RootsDropped => "DctBank1RootsDropped",
            DctMut::DctSelfTestPhraseDropped => "DctSelfTestPhraseDropped",
        }
    }
    fn family(self) -> &'static str {
        match self {
            DctMut::Clean => "clean",
            DctMut::DctTrampJsrBroken | DctMut::DctTrampGapJoined | DctMut::DctTrampRootsDropped => "trampoline",
            DctMut::DctAllowReverted | DctMut::DctAllowIgnored => "allowlist",
            DctMut::DctSelfTestPhraseDropped => "self_test",
            _ => "dead_detection",
        }
    }
    fn index(self) -> usize {
        if self == DctMut::Clean {
            return 0;
        }
        DCT_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn patched_script(src: &str, mode: DctMut) -> Result<String, String> {
    match mode {
        DctMut::DctTrampJsrBroken => one(src,
            r"(KSEG_CALL|B1_CALL)",
            r"(B1_CALL)"),
        DctMut::DctTrampGapJoined => one(src,
            "break   # the next instruction is not the operand word",
            "continue  # mutated: keep scanning"),
        DctMut::DctTrampRootsDropped => one(src,
            "        roots |= tramp_roots",
            "        pass  # mutated: trampoline roots dropped"),
        DctMut::DctAllowReverted => one(src,
            "    'LZ_DROPALL': 'hosted bye tag drop; only caller kbye.s removed by A2-1081',",
            "    'LZ_DROPALL': 'hosted bye tag drop; only caller kbye.s removed by A2-1081',\n    'LP_BYEDET': 'reverted mutation entry',"),
        DctMut::DctAllowIgnored => one(src,
            "        if tok in ALLOWLIST:\n            allowlisted.append((tok, b, addr, size, f, ALLOWLIST[tok]))",
            "        if False and tok in ALLOWLIST:\n            allowlisted.append((tok, b, addr, size, f, ALLOWLIST[tok]))"),
        DctMut::DctMinSizeIgnored => one(src,
            "        if code_spans.get(tok, 0) < min_size:",
            "        if code_spans.get(tok, 0) < 0:"),
        DctMut::DctCommentStripDisabled => one(src,
            "    i = text.find(';')",
            "    i = -1  # mutated: comment stripping disabled"),
        DctMut::DctReachDropped => one(src,
            "        for y in edges.get(x, ()):",
            "        for y in ():"),
        DctMut::DctBank1RootsDropped => one(src,
            "    b_roots = set(b_exports) if b_exports else set(b_labels)",
            "    b_roots = set()  # mutated"),
        DctMut::DctSelfTestPhraseDropped => one(src,
            "'KSEG_CALL/B1_CALL trampoline targets rooted)'",
            "'all controls passed)'"),
        DctMut::Clean => Ok(src.to_string()),
    }
}

const SELFTEST_PHRASES: [&str; 3] = [
    "injected 32 B dead routine caught",
    "comment-only FAKE_REF stayed dead",
    "KSEG_CALL/B1_CALL trampoline targets rooted",
];

struct DctScript {
    path: PathBuf,
    selftest_ok: bool,
    selftest_missing: Option<String>,
}

fn py() -> String {
    std::env::var("A2_PYTHON").unwrap_or_else(|_| "python3".to_string())
}

fn run_selftest(path: &Path) -> (bool, Option<String>) {
    match Command::new(py()).args(["-I", "-B"]).arg(path).arg("--self-test").output() {
        Ok(out) => {
            let text = String::from_utf8_lossy(&out.stdout).to_string()
                + &String::from_utf8_lossy(&out.stderr);
            let missing = SELFTEST_PHRASES.iter().find(|p| !text.contains(**p)).map(|p| p.to_string());
            (out.status.success() && missing.is_none(), missing)
        }
        Err(e) => (false, Some(format!("spawn: {e}"))),
    }
}

fn script_for(mode: DctMut) -> Result<&'static DctScript, String> {
    static S: [OnceLock<Result<DctScript, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_script(mode)).as_ref().map_err(|e| e.clone())
}

fn build_script(mode: DctMut) -> Result<DctScript, String> {
    let tree = dct_tree()?;
    let src = std::fs::read_to_string(tree.join(REL_SCRIPT))
        .map_err(|e| format!("read {REL_SCRIPT}: {e}"))?;
    if mode == DctMut::Clean && crate::sha256::sha256_hex(src.as_bytes()) != DCT_SCRIPT_SHA {
        return Err("dead_code_trampolines: pinned script does not hash".into());
    }
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-dct-script-{}-{}", std::process::id(), mode.tag())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let path = if mode == DctMut::Clean {
        tree.join(REL_SCRIPT)
    } else {
        let patched = patched_script(&src, mode)?;
        let p = dir.join("check-dead-code.py");
        std::fs::write(&p, &patched).map_err(|e| e.to_string())?;
        p
    };
    let (ok, missing) = run_selftest(&path);
    Ok(DctScript { path, selftest_ok: ok, selftest_missing: missing })
}

struct DctReport {
    findings: BTreeSet<String>,
    allowlisted: BTreeSet<String>,
    dead_small: u64,
    roots: u64,
    root_kinds: BTreeMap<String, u64>,
    labels: u64,
}

fn analyze_case(script: &Path, case: &DctCase) -> Result<DctReport, String> {
    static RUN: AtomicU64 = AtomicU64::new(0);
    let r = render(case);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-dct-run-{}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let tag = RUN.fetch_add(1, Ordering::Relaxed);
    let listing = dir.join(format!("listing-{tag}.txt"));
    let bank1 = dir.join(format!("bank1-{tag}.lst"));
    let glue = dir.join(format!("glue-{tag}"));
    let report = dir.join(format!("report-{tag}.json"));
    std::fs::create_dir_all(&glue).map_err(|e| e.to_string())?;
    std::fs::write(&listing, &r.listing).map_err(|e| e.to_string())?;
    std::fs::write(&bank1, &r.bank1).map_err(|e| e.to_string())?;
    let out = Command::new(py())
        .args(["-I", "-B"])
        .arg(script)
        .arg("--root")
        .arg(&dir)
        .arg("--listing")
        .arg(&listing)
        .arg("--bank1")
        .arg(&bank1)
        .arg("--glue")
        .arg(&glue)
        .arg("--min-size")
        .arg(DCT_MIN_SIZE.to_string())
        .arg("--json")
        .arg(&report)
        .output()
        .map_err(|e| format!("spawn {script:?}: {e}"))?;
    use std::os::unix::process::ExitStatusExt;
    let code = out.status.code().or_else(|| out.status.signal().map(|_| -1));
    if !matches!(code, Some(0) | Some(1)) {
        return Err(format!(
            "check-dead-code exit {code:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    let text = std::fs::read_to_string(&report)
        .map_err(|e| format!("read report {}: {e}; stdout {}", report.display(), String::from_utf8_lossy(&out.stdout)))?;
    let v: serde_json::Value = serde_json::from_str(&text).map_err(|e| format!("report json: {e}"))?;
    let names = |key: &str, idx: usize| -> BTreeSet<String> {
        v[key]
            .as_array()
            .map(|a| a.iter().filter_map(|f| f.as_array()?.get(idx)?.as_str().map(|s| s.to_string())).collect())
            .unwrap_or_default()
    };
    let root_kinds = v["root_kinds"]
        .as_object()
        .map(|m| m.iter().map(|(k, x)| (k.clone(), x.as_u64().unwrap_or(0))).collect())
        .unwrap_or_default();
    Ok(DctReport {
        findings: names("findings", 1),
        allowlisted: names("allowlisted", 0),
        dead_small: v["dead_small"].as_u64().unwrap_or(0),
        roots: v["roots"].as_u64().unwrap_or(0),
        root_kinds,
        labels: v["merlin_labels"].as_u64().unwrap_or(0),
    })
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DctRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
    pub selftest: bool,
}

pub fn run_dct(case: &DctCase, mode: DctMut) -> Result<DctRun, String> {
    if !pins_ok() {
        return Err("dead_code_trampolines: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("dead_code_trampolines: case out of support".into());
    }
    let script = script_for(mode)?;
    let rep = analyze_case(&script.path, case)?;
    let exp = oracle(case);
    let mut failures: Vec<String> = Vec::new();
    let mut transcript = String::new();
    transcript.push_str(&format!("selftest={} mode={}\n", script.selftest_ok, mode.tag()));
    if !script.selftest_ok {
        let m = script.selftest_missing.clone().unwrap_or_else(|| "exit".into());
        failures.push(format!("dct:selftest:{m}"));
    }
    let got = DctExpect {
        findings: rep.findings.clone(),
        allowlisted: rep.allowlisted.clone(),
        dead_small: rep.dead_small,
        roots: rep.roots,
        root_kinds: exp.root_kinds.keys().map(|k| (*k, *rep.root_kinds.get(*k).unwrap_or(&0))).collect(),
        labels: rep.labels,
    };
    for (what, a, b) in [
        ("findings", &exp.findings, &got.findings),
        ("allowlisted", &exp.allowlisted, &got.allowlisted),
    ] {
        if a != b {
            failures.push(format!("dct:{what}:exp={a:?}:got={b:?}"));
            transcript.push_str(&format!("{what} exp={a:?} got={b:?} FAIL\n"));
        } else {
            transcript.push_str(&format!("{what} {a:?} ok\n"));
        }
    }
    for (what, e, g) in [
        ("dead_small", exp.dead_small, got.dead_small),
        ("roots", exp.roots, got.roots),
        ("labels", exp.labels, got.labels),
    ] {
        if e != g {
            failures.push(format!("dct:{what}:exp={e}:got={g}"));
            transcript.push_str(&format!("{what} exp={e} got={g} FAIL\n"));
        } else {
            transcript.push_str(&format!("{what} {e} ok\n"));
        }
    }
    for k in ["vectors", "dispatch", "cells", "trampoline"] {
        let e = *exp.root_kinds.get(k).unwrap_or(&0);
        let g = *got.root_kinds.get(k).unwrap_or(&0);
        if e != g {
            failures.push(format!("dct:root_kinds.{k}:exp={e}:got={g}"));
            transcript.push_str(&format!("root_kinds.{k} exp={e} got={g} FAIL\n"));
        }
    }
    Ok(DctRun {
        passed: script.selftest_ok && failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
        selftest: script.selftest_ok,
    })
}

pub fn run_dct_clean(case: &DctCase, _mutate: bool) -> Result<DctRun, String> {
    run_dct(case, DctMut::Clean)
}

/// One tripwire per `DCT_MUTATIONS` family.
pub fn dct_witness_case() -> DctCase {
    DctCase { inputs: crate::case::dct_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DctMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

/// Per-mutant audit log: builds each mutant script, notes a missing
/// self-test control phrase, otherwise replays the witness and records
/// the first failure signature. 100% killed is the slice contract.
pub fn dct_mutation_audit() -> Vec<DctMutantAudit> {
    static A: OnceLock<Vec<DctMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = dct_witness_case();
        let mut v = Vec::new();
        for m in DCT_MUTATIONS {
            let mut killed = false;
            let by: String;
            match script_for(m) {
                Ok(s) => {
                    if !s.selftest_ok {
                        killed = true;
                        by = format!("self-test:{}", s.selftest_missing.clone().unwrap_or_else(|| "exit".into()));
                    } else {
                        match run_dct(&case, m) {
                            Ok(r) if !r.passed => {
                                killed = true;
                                by = r.failure_signature.unwrap_or_else(|| "witness".into());
                            }
                            Ok(_) => by = "survived".into(),
                            Err(e) => {
                                killed = true;
                                by = format!("run-error:{e}");
                            }
                        }
                    }
                }
                Err(e) => {
                    killed = true;
                    by = format!("build-error:{e}");
                }
            }
            v.push(DctMutantAudit {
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = dct_witness_case();
        assert!(case.in_support());
        let r = run_dct(&case, DctMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
        assert!(r.selftest);
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        use crate::case::DctCase as C;
        let small = C {
            inputs: vec![
                DctInput { kind: 0, p0: 0, p1: 30, p2: DCT_NONE, p3: 0, p4: 0, p5: 0, p6: DCT_NONE, p7: 0 },
                DctInput { kind: 0, p0: 1, p1: 30, p2: 0, p3: 0, p4: 0, p5: 0, p6: DCT_NONE, p7: 0 },
            ],
        };
        let cands = crate::case::dct_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = dct_witness_case();
        for cand in crate::case::dct_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = dct_mutation_audit();
        assert_eq!(audit.len(), DCT_MUTATIONS.len());
        for a in &audit {
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
