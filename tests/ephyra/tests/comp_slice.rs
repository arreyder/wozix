//! A2-1137 #6 (deepened by A2-1143): typed-C AST differential (host gcc
//! vs LLVM-MOS vs the Rust interpreter) with promotions, bitwise ops,
//! shifts, compare, variable indexing and nested control flow; 8-bit ABI
//! mutation negative control, shrinker and 2x identical replay.

use a2_ephyra_adapter::case::{CExpr, CStmt, CTy, CompCase, comp_gen};
use a2_ephyra_adapter::comp::{interpret, run_comp};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn config(name: &str) -> Config {
    Config::default()
        .name(name.to_string())
        .seed(0xA21137)
        .tests(12)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions()
}

#[test]
fn comp_property() {
    let report = check(&config("comp_props"), comp_gen(), |case: CompCase| {
        let r = run_comp(&case, false).expect("comp run");
        assert!(r.passed, "case failed: {case:?} -> {r:?}");
    });
    assert!(report.passed(), "comp property failed:\n{report}");
}

#[test]
fn comp_mutation_negative_control() {
    // A wide add (i16) that must diverge under the 8-bit ABI mutation.
    let case = CompCase {
        types: [CTy::U8, CTy::U8, CTy::I16, CTy::U16],
        body: vec![
            CStmt::Set { v: 2, e: CExpr::Add { a: Box::new(CExpr::Var { v: 0 }), b: Box::new(CExpr::Const { c: 1000 }) } },
            CStmt::Set { v: 2, e: CExpr::Add { a: Box::new(CExpr::Var { v: 2 }), b: Box::new(CExpr::Var { v: 0 }) } },
        ],
    };
    let expected = interpret(&case);
    let clean = run_comp(&case, false).expect("clean");
    assert!(clean.passed && clean.host == Some(expected) && clean.mos == Some(expected), "{clean:?}");
    let mutated = run_comp(&case, true).expect("mutated");
    assert!(!mutated.passed, "mutated build must fail: {mutated:?}");
    assert_eq!(mutated.failure_signature.as_deref(), Some("comp:abi_mutation"));
    assert!(mutated.checks.mutation_bites);
    let r1 = run_comp(&case, true).expect("replay1");
    let r2 = run_comp(&case, true).expect("replay2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
}

#[test]
fn comp_promotions_bitwise_and_index() {
    // Exercises the A2-1143 expression set: 16-bit mul, logical right
    // shift, bitwise and/or/xor, negate, unsigned compare, variable
    // array index (read + store) and nested bounded loops. All three
    // oracles must agree, and the clean macros are UB-free.
    let case = CompCase {
        types: [CTy::U8, CTy::I8, CTy::I16, CTy::U16],
        body: vec![
            CStmt::Set {
                v: 2,
                e: CExpr::Add { a: Box::new(CExpr::Var { v: 0 }), b: Box::new(CExpr::Const { c: 1000 }) },
            },
            CStmt::Set {
                v: 3,
                e: CExpr::Mul { a: Box::new(CExpr::Var { v: 2 }), b: Box::new(CExpr::Const { c: 300 }) },
            },
            CStmt::Set {
                v: 1,
                e: CExpr::Rsh { a: Box::new(CExpr::Var { v: 3 }), n: 5 },
            },
            CStmt::Set {
                v: 0,
                e: CExpr::Xor { a: Box::new(CExpr::Var { v: 0 }), b: Box::new(CExpr::Var { v: 1 }) },
            },
            CStmt::Set {
                v: 2,
                e: CExpr::Or {
                    a: Box::new(CExpr::And {
                        a: Box::new(CExpr::Var { v: 2 }),
                        b: Box::new(CExpr::Const { c: 0x00FF }),
                    }),
                    b: Box::new(CExpr::Shl { a: Box::new(CExpr::Var { v: 0 }), n: 2 }),
                },
            },
            CStmt::Set {
                v: 3,
                e: CExpr::Neg { a: Box::new(CExpr::Var { v: 3 }) },
            },
            CStmt::StoreV {
                i: CExpr::Add { a: Box::new(CExpr::Var { v: 3 }), b: Box::new(CExpr::Const { c: 1 }) },
                e: CExpr::Var { v: 2 },
            },
            CStmt::Store { i: 3, e: CExpr::ArrayV { i: Box::new(CExpr::Var { v: 3 }) } },
            CStmt::If {
                cond: CExpr::Lt { a: Box::new(CExpr::Var { v: 1 }), b: Box::new(CExpr::Const { c: 200 }) },
                t: vec![CStmt::Set { v: 1, e: CExpr::Const { c: 7 } }],
                e: vec![CStmt::Set { v: 1, e: CExpr::Const { c: 9 } }],
            },
            CStmt::Loop {
                n: 3,
                body: vec![CStmt::Loop {
                    n: 2,
                    body: vec![CStmt::Set {
                        v: 2,
                        e: CExpr::Add { a: Box::new(CExpr::Var { v: 2 }), b: Box::new(CExpr::Const { c: 1 }) },
                    }],
                }],
            },
        ],
    };
    let expected = interpret(&case);
    let r = run_comp(&case, false).expect("run");
    assert!(r.passed, "clean case: {r:?}");
    assert_eq!(r.host, Some(expected));
    assert_eq!(r.mos, Some(expected));
    assert!(r.checks.cross_ok);
}

#[test]
fn comp_mutation_wide_mul_and_shift() {
    // The A2-1143 mutation truncates every wide op through uint8_t, so a
    // 16-bit multiply/shift must diverge; the clean result is defined.
    let case = CompCase {
        types: [CTy::U16, CTy::U8, CTy::I16, CTy::U16],
        body: vec![
            CStmt::Set {
                v: 2,
                e: CExpr::Add { a: Box::new(CExpr::Const { c: 1000 }), b: Box::new(CExpr::Const { c: 1000 }) },
            },
            CStmt::Set {
                v: 2,
                e: CExpr::Mul { a: Box::new(CExpr::Var { v: 2 }), b: Box::new(CExpr::Const { c: 7 }) },
            },
            CStmt::Set {
                v: 3,
                e: CExpr::Shl { a: Box::new(CExpr::Var { v: 2 }), n: 2 },
            },
        ],
    };
    let expected = interpret(&case);
    let clean = run_comp(&case, false).expect("clean");
    assert!(clean.passed && clean.host == Some(expected) && clean.mos == Some(expected), "{clean:?}");
    let mutated = run_comp(&case, true).expect("mutated");
    assert!(!mutated.passed, "mutated build must fail: {mutated:?}");
    assert_eq!(mutated.failure_signature.as_deref(), Some("comp:abi_mutation"));
    assert!(mutated.checks.mutation_bites);
    let r1 = run_comp(&case, true).expect("replay1");
    let r2 = run_comp(&case, true).expect("replay2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
}

#[test]
fn comp_shrinker_and_mutator_verified() {
    let shrunk = check_shrinker(
        &config("comp_shrink"),
        comp_gen(),
        |c: &CompCase| c.in_support(),
        |c: &CompCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&config("comp_mutate"), comp_gen(), |c: &CompCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}
