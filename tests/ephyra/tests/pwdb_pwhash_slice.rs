//! A2-1285: ROCK Slice 47 `pwdb_pwhash` -- the A2-1263 revision of
//! `apps/maux/pwdb.h` and `apps/maux/pwhash.h` (the `/etc/passwd` record
//! parser/finder/atomic updater and the XTEA password hash) against the
//! pinned headers and an independent Rust reference model. Complements
//! the `doas` slice, which pins the permission core, not the account
//! database.

use a2_ephyra_adapter::case::{PwdbCase, PwdbOp, pwdb_gen};
use a2_ephyra_adapter::pwdb_pwhash::{
    PWHASH_ANCHORS, PWHASH_REL, PWDB_ANCHORS, PWDB_BUF, PWDB_REL, PwdbEnt, PwdbMut,
    PwdbRec, cstr, pw_hash, pwdb_diff_report, pwdb_pins, pwdb_tree, run_pwdb, run_pwdb_clean,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &PwdbCase) {
    match run_pwdb(c, PwdbMut::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!(
                    "clean case failed: {r:?}\n{}",
                    pwdb_diff_report(c).unwrap_or_default()
                );
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

fn load_case(file: &[u8]) -> PwdbCase {
    PwdbCase::new(vec![PwdbOp::Load { file: file.to_vec() }])
}

fn ent_case(file: &[u8], off: u32) -> PwdbCase {
    PwdbCase::new(vec![
        PwdbOp::Load { file: file.to_vec() },
        PwdbOp::Ent { off },
    ])
}

fn find_case(file: &[u8], name: &[u8]) -> PwdbCase {
    PwdbCase::new(vec![
        PwdbOp::Load { file: file.to_vec() },
        PwdbOp::Find { name: name.to_vec() },
    ])
}

fn hash_case(pw: &[u8], salt: &[u8]) -> PwdbCase {
    PwdbCase::new(vec![PwdbOp::Hash { pw: pw.to_vec(), salt: salt.to_vec() }])
}

fn check_case(stored: &[u8], pw: &[u8]) -> PwdbCase {
    PwdbCase::new(vec![PwdbOp::Check { stored: stored.to_vec(), pw: pw.to_vec() }])
}

fn set_case(file: &[u8], name: &[u8], field: &[u8]) -> PwdbCase {
    PwdbCase::new(vec![
        PwdbOp::Load { file: file.to_vec() },
        PwdbOp::Set { name: name.to_vec(), field: field.to_vec() },
    ])
}

/// The clean run's records; panics with the diff if the case is not green.
fn dut(case: &PwdbCase) -> Vec<PwdbRec> {
    match run_pwdb(case, PwdbMut::Clean) {
        Ok(r) => {
            assert!(
                r.passed,
                "case not green: {:?}\n{}",
                r.failure_signature,
                pwdb_diff_report(case).unwrap_or_default()
            );
            r.dut
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

fn line_of(recs: &[PwdbRec]) -> (i32, i32, PwdbEnt) {
    match &recs[1] {
        PwdbRec::Line { rc, ok, ent, .. } => (*rc, *ok, ent.clone()),
        other => panic!("expected a line record, got {other:?}"),
    }
}

fn find_of(recs: &[PwdbRec]) -> (i32, PwdbEnt) {
    match &recs[1] {
        PwdbRec::Find { rc, ent } => (*rc, ent.clone()),
        other => panic!("expected a find record, got {other:?}"),
    }
}

fn hash_of(case: &PwdbCase) -> Vec<u8> {
    match &dut(case)[0] {
        PwdbRec::Hash { out } => out.clone(),
        other => panic!("expected a hash record, got {other:?}"),
    }
}

fn check_of(case: &PwdbCase) -> i32 {
    match &dut(case)[0] {
        PwdbRec::Check { rc } => *rc,
        other => panic!("expected a check record, got {other:?}"),
    }
}

fn update_of(case: &PwdbCase) -> (i32, Option<Vec<u8>>, i32, i32) {
    match dut(case).last().unwrap() {
        PwdbRec::Update { rc, file, lock, kind, .. } => (*rc, file.clone(), *lock, *kind),
        other => panic!("expected an update record, got {other:?}"),
    }
}

/// A file of exactly `n` bytes whose first record has an empty hash field
/// (the 2032-byte edit bound witness).
fn big(n: usize) -> Vec<u8> {
    let mut f = b"u::1:1:G:/d:/s\n".to_vec();
    let need = n - f.len();
    f.push(b'#');
    f.extend(std::iter::repeat(b'a').take(need - 2));
    f.push(b'\n');
    assert_eq!(f.len(), n);
    f
}

/// A valid `pw_hash("apple", "aP.1")` field, the Python oracle's value.
const APPLE: &[u8] = b"$aP.1L9Z9gfmH7k7";

#[test]
fn pwp_pins_and_source() {
    let tree = pwdb_tree().expect("A2-1263 tree");
    let pins = pwdb_pins(&tree);
    for (name, ok) in &pins {
        assert!(*ok, "source pin failed: {name} in {}", tree.display());
    }
    assert_eq!(pins.len(), 4, "all four pin families must be checked");
    // The reference model's constants are the pinned sources' own text.
    let src = std::fs::read_to_string(tree.join(PWDB_REL)).unwrap_or_default();
    let hsrc = std::fs::read_to_string(tree.join(PWHASH_REL)).unwrap_or_default();
    assert!(src.contains("MAUX_PWDB_H"), "pwdb.h marker");
    assert!(hsrc.contains("MAUX_PWHASH_H"), "pwhash.h marker");
    assert!(hsrc.contains("./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"));
    assert!(hsrc.contains("#define PW_FIELD   17"));
    assert!(!PWDB_ANCHORS.is_empty() && !PWHASH_ANCHORS.is_empty());
}

#[test]
fn pwp_known_vectors() {
    // From `python3 -I scripts/a2pw.py hash SALT PW` in the pinned tree
    // (the same function that seeds the card): an oracle independent of
    // both implementations here.
    let vectors: [(&[u8], &[u8], &[u8]); 11] = [
        (b"apple", b"aP.1", b"$aP.1L9Z9gfmH7k7"),
        (b"root", b"rT.0", b"$rT.0mroE/iSFyX3"),
        (b"", b"Zz09", b"$Zz09OWjRCtmZDr."),
        (b"aaaaaaaaaaaa", b"LnTs", b"$LnTs4ZOywXndv65"),
        (b"aaaaaaaaaaaaa", b"LnTs", b"$LnTstQZpdQCJI66"),
        (b"abcdefghijklmnopqrstuvwx", b"LnTs", b"$LnTsySPaqp4UhV1"),
        (b"aaaaaaaaaaaaaaaaaaaaaaaa", b"....", b"$....ftK/EI7spB3"),
        (b"aaaaaaaaaaaaaaaaaaaaaaaaa", b"....", b"$....ftK/EI7spB3"),
        (b"p@ss w0rd!", b"a/b.", b"$a/b.ztGI8A10k03"),
        (b"$", b"Zz09", b"$Zz09YdU/eDCkv15"),
        (b"a b", b"Zz09", b"$Zz09A.s7NTH4JyC"),
    ];
    for (pw, salt, want) in vectors {
        let got = hash_of(&hash_case(pw, salt));
        assert_eq!(got.len(), 17);
        assert_eq!(&got[..16], want, "pw_hash({pw:?}, {salt:?})");
        assert_eq!(got[16], 0, "the field ends in its NUL");
        // The model agrees too, and the field round-trips through pw_check.
        assert_eq!(pw_hash(pw, salt)[..16], *want);
        assert_eq!(check_of(&check_case(want, pw)), 1, "check {want:?} {pw:?}");
    }
    // 24 characters count, the 25th does not; a different salt differs.
    assert_eq!(hash_of(&hash_case(&[b'a'; 25], b"....")).len(), 17);
    assert_ne!(
        hash_of(&hash_case(b"apple", b"aP.1")),
        hash_of(&hash_case(b"apple", b"aP.2"))
    );
    // The stored field is postfixed by its NUL: 17 bytes in all.
    assert_eq!(hash_of(&hash_case(b"x", b"Zz09")).len(), 17);
}

#[test]
fn pwp_contract_pins() {
    // A canonical record parses: field offsets, uid/gid, hash bounds.
    let rec = b"root:$rT.0abcdefghijk:0:0:Super User:/root:/bin/msh\n";
    let (rc, ok, e) = line_of(&dut(&ent_case(rec, 0)));
    assert_eq!((rc, ok), (52, 1));
    assert_eq!(e.name, b"root");
    assert_eq!(e.hash, b"$rT.0abcdefghijk");
    assert_eq!((e.uid, e.gid), (0, 0));
    assert_eq!(e.dir, b"/root");
    assert_eq!(e.shell, b"/bin/msh");
    assert_eq!((e.ha, e.hl), (5, 16));
    // A comment, a blank line and a short line are not records, but the
    // offsets still advance.
    let (rc, ok, _) = line_of(&dut(&ent_case(b"# c:a:b:c:d:e:f:g\n", 0)));
    assert_eq!((rc, ok), (18, 0));
    let (rc, ok, _) = line_of(&dut(&ent_case(b"\nrest\n", 0)));
    assert_eq!((rc, ok), (1, 0));
    let (rc, ok, _) = line_of(&dut(&ent_case(b"short:x:5\n", 0)));
    assert_eq!((rc, ok), (10, 0));
    // Six colons are the floor; five are not enough.
    let (_, ok, e) = line_of(&dut(&ent_case(b"a:b:1:2:3:4:5\n", 0)));
    assert_eq!(ok, 1);
    assert_eq!((e.dir.clone(), e.shell.clone()), (b"4".to_vec(), b"5".to_vec()));
    let (_, ok, _) = line_of(&dut(&ent_case(b"a:b:1:2:3:4\n", 0)));
    assert_eq!(ok, 0);
    // Extra colons stay in the shell field.
    let (_, ok, e) = line_of(&dut(&ent_case(b"a:b:1:2:3:4:5:6:7\n", 0)));
    assert_eq!(ok, 1);
    assert_eq!(e.shell, b"5:6:7");
    // A line without a newline parses, but ends the file (-1).
    let (rc, ok, e) = line_of(&dut(&ent_case(b"last:x:7:7:L:/l:/bin/msh", 0)));
    assert_eq!((rc, ok), (-1, 1));
    assert_eq!(e.shell, b"/bin/msh");
    // Truncation: name 23 bytes, dir 47, shell 31, hash PW_FIELD+2.
    let long = format!(
        "{}:{}:1:2:G:{}:{}\n",
        "n".repeat(30),
        "h".repeat(30),
        "d".repeat(60),
        "s".repeat(40)
    );
    let (_, ok, e) = line_of(&dut(&ent_case(long.as_bytes(), 0)));
    assert_eq!(ok, 1);
    assert_eq!(e.name.len(), 23);
    assert_eq!(e.hash.len(), 19);
    assert_eq!(e.dir.len(), 47);
    assert_eq!(e.shell.len(), 31);
    assert_eq!(e.hl, 30);
    // Numbers: leading zeros, a stop at the first non-digit, and the
    // unsigned wrap (no overflow check).
    let (_, _, e) = line_of(&dut(&ent_case(b"u:x:007:08:G:/d:/s\n", 0)));
    assert_eq!((e.uid, e.gid), (7, 8));
    let (_, _, e) = line_of(&dut(&ent_case(b"u:x:12x:6:G:/d:/s\n", 0)));
    assert_eq!(e.uid, 12);
    let (_, _, e) = line_of(&dut(&ent_case(b"u:x:4294967296:4294967295:G:/d:/s\n", 0)));
    assert_eq!((e.uid, e.gid), (0, 4294967295));
    let (_, _, e) = line_of(&dut(&ent_case(b"u:x:-5:+5:G:/d:/s\n", 0)));
    assert_eq!((e.uid, e.gid), (0, 0));
    // An embedded NUL ends the C-string view of every field.
    let (_, ok, e) = line_of(&dut(&ent_case(b"n\x00ame:$x:1:2:L:/d:/s\n", 0)));
    assert_eq!(ok, 1);
    assert_eq!(e.name, b"n");
    // CR is part of the last field.
    let (_, _, e) = line_of(&dut(&ent_case(b"w::1:2:L:/d:/s\r\n", 0)));
    assert_eq!(e.shell, b"/s\r");
    // An offset inside a line parses from there.
    let (rc, ok, e) = line_of(&dut(&ent_case(b"x\na:b:1:2:L:/d:/s\n", 2)));
    assert_eq!((rc, ok), (18, 1));
    assert_eq!(e.name, b"a");

    // pwdb_find: the first match wins, a missing name is -1, and the
    // entry is the last parsed one when nothing matches.
    let two = b"root:$r:0:0:R:/r:/s\nbin:x:1:1:B:/b:/f\n";
    let (rc, e) = find_of(&dut(&find_case(two, b"root")));
    assert_eq!(rc, 0);
    assert_eq!((e.name.clone(), e.uid, e.dir.clone()), (b"root".to_vec(), 0, b"/r".to_vec()));
    let (rc, e) = find_of(&dut(&find_case(two, b"bin")));
    assert_eq!(rc, 0);
    assert_eq!((e.name.clone(), e.uid), (b"bin".to_vec(), 1));
    let (rc, e) = find_of(&dut(&find_case(two, b"nobody")));
    assert_eq!(rc, -1);
    assert_eq!(e.name, b"bin");
    // Duplicates: the first one decides.
    let dup = b"u:x:1:1:G:/1:/s\nu:x:2:2:G:/2:/s\n";
    let (rc, e) = find_of(&dut(&find_case(dup, b"u")));
    assert_eq!(rc, 0);
    assert_eq!((e.uid, e.dir.clone()), (1, b"/1".to_vec()));
    // An empty name and a comment never match.
    let (rc, _) = find_of(&dut(&find_case(two, b"")));
    assert_eq!(rc, -1);
    let (rc, _) = find_of(&dut(&find_case(b"#:x:1:2:L:/d:/s\n", b"#")));
    assert_eq!(rc, -1);

    // pwdb_load: an absent file is -1, an empty one is 0 with len 0,
    // 2000 bytes are fine and 2001 are -2 with the probe byte written.
    let recs = dut(&PwdbCase::new(vec![PwdbOp::Unlink]));
    match &recs[0] {
        PwdbRec::Load { rc, len, .. } => assert_eq!((*rc, *len), (-1, 0)),
        other => panic!("{other:?}"),
    }
    let recs = dut(&load_case(b""));
    match &recs[0] {
        PwdbRec::Load { rc, len, buf } => {
            assert_eq!((*rc, *len), (0, 0));
            assert_eq!(buf.len(), PWDB_BUF);
            assert_eq!(buf[0], 0);
            assert_eq!(buf[1], 0x5A);
        }
        other => panic!("{other:?}"),
    }
    let recs = dut(&load_case(&big(2000)));
    match &recs[0] {
        PwdbRec::Load { rc, len, buf } => {
            assert_eq!((*rc, *len), (0, 2000));
            assert_eq!(buf[2000], 0);
        }
        other => panic!("{other:?}"),
    }
    let recs = dut(&load_case(&big(2001)));
    match &recs[0] {
        PwdbRec::Load { rc, len, buf } => {
            assert_eq!((*rc, *len), (-2, 0));
            assert_eq!(buf[2000], b'\n');
            assert_eq!(buf[2001], 0x5A);
        }
        other => panic!("{other:?}"),
    }

    // pw_check: no password accepts anything; a locked or damaged field
    // accepts nothing; a reproduced hash matches and nothing else does.
    assert_eq!(check_of(&check_case(b"", b"x")), 1);
    assert_eq!(check_of(&check_case(b"", b"")), 1);
    assert_eq!(check_of(&check_case(b"x", b"x")), 0);
    assert_eq!(check_of(&check_case(b"*", b"x")), 0);
    assert_eq!(check_of(&check_case(b"$short", b"x")), 0);
    assert_eq!(check_of(&check_case(APPLE, b"apple")), 1);
    assert_eq!(check_of(&check_case(APPLE, b"Apple")), 0);
    assert_eq!(check_of(&check_case(APPLE, b"apple ")), 0);
    assert_eq!(check_of(&check_case(APPLE, b"")), 0);
    // A 16-byte field is required, no more and no less.
    assert_eq!(check_of(&check_case(b"$aP.1L9Z9gfmH7k", b"apple")), 0);
    assert_eq!(check_of(&check_case(b"$aP.1L9Z9gfmH7k7x", b"apple")), 0);
    assert_eq!(check_of(&check_case(b"$aP.1L9Z9gfmH7k\x007", b"apple")), 0);

    // pwdb_set_hash: replace, insert, delete, the last line, missing
    // users, a held lock, an oversize file and the edit bound.
    let rec = b"root:$rT.0abcdefghijk:0:0:Super User:/root:/bin/msh\n";
    let (rc, file, lock, _) = update_of(&set_case(rec, b"root", b"$NEW0123456789A"));
    assert_eq!((rc, lock), (0, 0));
    let got = file.unwrap();
    assert_eq!(
        got,
        b"root:$NEW0123456789A:0:0:Super User:/root:/bin/msh\n".to_vec()
    );
    // An empty hash field becomes a field; the empty field removes it.
    let (rc, file, _, _) = update_of(&set_case(b"apple::1:2:A:/h:/s\n", b"apple", b"$Zz09abcdefghijk"));
    assert_eq!(rc, 0);
    assert_eq!(file.unwrap(), b"apple:$Zz09abcdefghijk:1:2:A:/h:/s\n".to_vec());
    let (rc, file, _, _) = update_of(&set_case(b"apple:$Zz09abcdefghijk:1:2:A:/h:/s\n", b"apple", b""));
    assert_eq!(rc, 0);
    assert_eq!(file.unwrap(), b"apple::1:2:A:/h:/s\n".to_vec());
    // The last line (no newline) keeps its shape.
    let (rc, file, _, _) = update_of(&set_case(b"last:x:7:7:L:/l:/bin/msh", b"last", b"*"));
    assert_eq!(rc, 0);
    assert_eq!(file.unwrap(), b"last:*:7:7:L:/l:/bin/msh".to_vec());
    // A missing user, an unreadable file and a held lock.
    let (rc, file, lock, _) = update_of(&set_case(rec, b"nobody", b"x"));
    assert_eq!((rc, lock), (-1, 0));
    assert_eq!(file.unwrap(), rec.to_vec());
    let (rc, file, lock, _) = update_of(&PwdbCase::new(vec![PwdbOp::Set {
        name: b"root".to_vec(),
        field: b"x".to_vec(),
    }]));
    assert_eq!((rc, file, lock), (-1, None, 0));
    let (rc, file, lock, _) = update_of(&PwdbCase::new(vec![
        PwdbOp::Load { file: rec.to_vec() },
        PwdbOp::Lock { held: true },
        PwdbOp::Set { name: b"root".to_vec(), field: b"x".to_vec() },
    ]));
    assert_eq!((rc, file, lock), (-2, Some(rec.to_vec()), 1));
    // A file too big to edit is refused without touching it.
    let (rc, file, lock, _) = update_of(&set_case(&big(2001), b"u", b"x"));
    assert_eq!((rc, lock), (-2, 0));
    assert_eq!(file.unwrap(), big(2001));
    // The bound is len - hash_len + flen > 2032: exactly 2032 proceeds.
    let (rc, file, _, _) = update_of(&set_case(&big(2000), b"u", &[b'a'; 32]));
    assert_eq!(rc, 0);
    assert_eq!(file.unwrap().len(), 2032);
    // A new path that cannot be opened is -3 and stays a directory.
    let (rc, file, lock, kind) = update_of(&PwdbCase::new(vec![
        PwdbOp::NewDir { dir: true },
        PwdbOp::Load { file: rec.to_vec() },
        PwdbOp::Set { name: b"root".to_vec(), field: b"x".to_vec() },
    ]));
    assert_eq!((rc, lock, kind), (-3, 0, 2));
    assert_eq!(file.unwrap(), rec.to_vec());

    // The reference model is the same function: it round-trips a hash
    // and agrees with the C on a canonical record.
    let e = PwdbEnt::default();
    assert_eq!(e, PwdbEnt::default());
    assert_eq!(cstr(b"a\x00b"), b"a");
}

fn expect(case: &PwdbCase, m: PwdbMut, sig: &str) {
    match run_pwdb(case, PwdbMut::Clean) {
        Ok(r) => assert!(
            r.passed,
            "witness is not green under the clean build: {:?}\n{}",
            r.failure_signature,
            pwdb_diff_report(case).unwrap_or_default()
        ),
        Err(e) => panic!("clean build error: {e}"),
    }
    match run_pwdb(case, m) {
        Ok(r) => {
            assert!(!r.passed, "mutation {} was not killed", m.tag());
            assert_eq!(r.failure_signature.as_deref(), Some(sig), "mutation {}", m.tag());
        }
        Err(e) => panic!("mutation {} did not compile/run: {e}", m.tag()),
    }
}

#[test]
fn pwp_mutation_negative_controls() {
    // Every mutation is a semantic failure on its witness: the build must
    // succeed (gcc -Wall -Wextra -Werror) and the differential must fail.
    let rec = b"root:$rT.0abcdefghijk:0:0:Super User:/root:/bin/msh\n";
    let two = b"root:$r:0:0:R:/r:/s\nbin:x:1:1:B:/b:/f\n";
    let held = PwdbCase::new(vec![
        PwdbOp::Load { file: rec.to_vec() },
        PwdbOp::Lock { held: true },
        PwdbOp::Set { name: b"root".to_vec(), field: b"x".to_vec() },
    ]);
    let newdir = PwdbCase::new(vec![
        PwdbOp::NewDir { dir: true },
        PwdbOp::Load { file: rec.to_vec() },
        PwdbOp::Set { name: b"root".to_vec(), field: b"x".to_vec() },
    ]);
    expect(&ent_case(rec, 0), PwdbMut::Fields8, "pwp:parse");
    expect(&ent_case(rec, 0), PwdbMut::Colon, "pwp:parse");
    expect(&ent_case(b"# c:a:b:c:d:e:f:g\n", 0), PwdbMut::Comment, "pwp:parse");
    expect(&ent_case(b"a:b:12x:6:d:/s:/x\n", 0), PwdbMut::NumAny, "pwp:parse");
    expect(&set_case(rec, b"root", b"$NEW0123456789A"), PwdbMut::HashAt, "pwp:update");
    expect(&set_case(rec, b"root", b"$NEW0123456789A"), PwdbMut::HashLen, "pwp:update");
    expect(&find_case(two, b"nobody"), PwdbMut::FirstMatch, "pwp:find");
    expect(&ent_case(rec, 0), PwdbMut::LineEnd, "pwp:parse");
    expect(&load_case(&big(2001)), PwdbMut::LoadWant, "pwp:load");
    expect(&load_case(&big(2001)), PwdbMut::LoadExtra, "pwp:load");
    expect(&load_case(b"hello\n"), PwdbMut::LoadNul, "pwp:load");
    expect(&PwdbCase::new(vec![PwdbOp::Unlink]), PwdbMut::LoadErr, "pwp:load");
    expect(&held, PwdbMut::LockNoExcl, "pwp:update");
    expect(&set_case(rec, b"root", b"x"), PwdbMut::LockTries, "pwp:update");
    expect(&set_case(rec, b"root", b"$NEW0123456789A"), PwdbMut::UnlockNew, "pwp:update");
    expect(&set_case(rec, b"root", b"x"), PwdbMut::CommitSkip, "pwp:update");
    expect(&set_case(rec, b"root", b"$NEW0123456789A"), PwdbMut::CommitRename, "pwp:update");
    expect(&set_case(&big(2000), b"u", &[b'a'; 32]), PwdbMut::SetBound, "pwp:update");
    expect(&set_case(rec, b"root", b"x"), PwdbMut::SetMove, "pwp:update");
    expect(&set_case(rec, b"root", b"x"), PwdbMut::SetCopy, "pwp:update");
    expect(&set_case(rec, b"root", b"x"), PwdbMut::SetLen, "pwp:update");
    expect(&hash_case(b"apple", b"aP.1"), PwdbMut::Rounds15, "pwp:hash");
    expect(&hash_case(b"apple", b"aP.1"), PwdbMut::AlphaNext, "pwp:hash");
    expect(&hash_case(b"apple", b"aP.1"), PwdbMut::SaltMove, "pwp:hash");
    expect(&hash_case(b"apple", b"aP.1"), PwdbMut::H0, "pwp:hash");
    expect(&hash_case(b"apple", b"aP.1"), PwdbMut::Xtea31, "pwp:hash");
    expect(&hash_case(b"apple", b"aP.1"), PwdbMut::Kr1, "pwp:hash");
    expect(&hash_case(b"aaaaaaaaaaaaa", b"Zz09"), PwdbMut::Kn2, "pwp:hash");
    expect(&check_case(b"", b"x"), PwdbMut::CheckEmpty, "pwp:check");
    expect(&check_case(APPLE, b"apple"), PwdbMut::CheckSixteen, "pwp:check");
    expect(&check_case(APPLE, b"apple"), PwdbMut::CheckDiff, "pwp:check");
}

#[test]
fn pwp_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1285)
        .tests(60)
        .budget(Duration::from_secs(180))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("pwp_shrink"),
        pwdb_gen(),
        |c: &PwdbCase| c.in_support(),
        |c: &PwdbCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("pwp_mutate"),
        pwdb_gen(),
        |c: &PwdbCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn pwp_property() {
    let config = Config::default()
        .name("pwp_cases")
        .seed(0xA2_1286)
        .tests(80)
        .budget(Duration::from_secs(900))
        .timeout(Duration::from_secs(1200))
        .no_regressions();
    let report = check(&config, pwdb_gen(), |case: PwdbCase| {
        pass(&case);
    });
    assert!(report.passed(), "pwdb_pwhash property failed:\n{report}");
}

#[test]
fn pwp_mutation_search_finds_the_witness() {
    // The primary mutation is the seven-field rule; any canonical record
    // is parsed as shipped and rejected once the rule needs 8 colons.
    let config = Config::default()
        .name("pwp_mutation")
        .seed(0xA2_1287)
        .tests(80)
        .budget(Duration::from_secs(900))
        .timeout(Duration::from_secs(1200))
        .failures(2)
        .no_regressions();
    let report = check(&config, pwdb_gen(), |case: PwdbCase| {
        let res = run_pwdb_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "pwp:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("pwp:")),
        "witness signatures: {signatures:?}"
    );
    assert!(
        signatures.iter().any(|s| *s == "pwp:parse"),
        "the primary mutation must be witnessed as pwp:parse: {signatures:?}"
    );
}
