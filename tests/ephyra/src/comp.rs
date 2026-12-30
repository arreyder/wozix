//! Typed-C AST differential slice (A2-1137, ROCK-P2a `#6`): a generated
//! program over signed/unsigned 8/16-bit variables, an array, a struct
//! and a pointer, executed by three oracles at once:
//!   * the Rust interpreter of the same AST (`expected`),
//!   * host gcc `-O1` (native C semantics),
//!   * LLVM-MOS `mos-sim-clang -Os` under `mos-sim` (pinned 65C02 ABI).
//!
//! The deliberate codegen/ABI mutation is a `-DA2COMP_MUTATE` build in
//! which `A2ADD(t,a,b)` truncates the sum through `uint8_t` (an 8-bit
//! ABI leak on 16-bit adds); cases that carry a wide add then diverge
//! from the interpreter and shrink to the minimal statement prefix.

use crate::bank1::run_tool;
use crate::case::{CExpr, CStmt, CTy, CompCase};
use crate::diff::llvm_mos_bin;
use crate::driver::TempCase;
use serde::{Deserialize, Serialize};
use std::path::Path;
use std::process::Command;
use std::sync::OnceLock;
use std::time::{Duration, Instant};

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct CompChecks {
    pub host_ok: bool,
    pub mos_ok: bool,
    pub cross_ok: bool,
    /// Mutated build diverged from the interpreter (negative control).
    pub mutation_bites: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CompResult {
    pub expected: (u16, u16),
    pub host: Option<(u16, u16)>,
    pub mos: Option<(u16, u16)>,
    pub checks: CompChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
}

fn wrap(ty: CTy, v: i32) -> i32 {
    ty.wrap(v)
}

/// Mirror of the generated C macros exactly: every arithmetic node casts
/// its operands to `uint16_t` (defined wrap, no signed overflow), applies
/// the op in 16-bit space and casts the result back to the node's type.
fn eval(types: &[CTy; 4], vm: &mut Vm, e: &CExpr, ty: CTy) -> i32 {
    let v = match e {
        CExpr::Var { v } => vm.vars[*v as usize],
        CExpr::Const { c } => *c as i32,
        CExpr::Add { a, b } => {
            let x = eval(types, vm, a, ty);
            let y = eval(types, vm, b, ty);
            wrap(ty, (x as u16).wrapping_add(y as u16) as i32)
        }
        CExpr::Sub { a, b } => {
            let x = eval(types, vm, a, ty);
            let y = eval(types, vm, b, ty);
            wrap(ty, (x as u16).wrapping_sub(y as u16) as i32)
        }
        CExpr::Mul { a, b } => {
            let x = eval(types, vm, a, ty) as u16 as u32;
            let y = eval(types, vm, b, ty) as u16 as u32;
            wrap(ty, (x.wrapping_mul(y) & 0xFFFF) as i32)
        }
        CExpr::And { a, b } => {
            let x = eval(types, vm, a, ty) as u16;
            let y = eval(types, vm, b, ty) as u16;
            wrap(ty, (x & y) as i32)
        }
        CExpr::Or { a, b } => {
            let x = eval(types, vm, a, ty) as u16;
            let y = eval(types, vm, b, ty) as u16;
            wrap(ty, (x | y) as i32)
        }
        CExpr::Xor { a, b } => {
            let x = eval(types, vm, a, ty) as u16;
            let y = eval(types, vm, b, ty) as u16;
            wrap(ty, (x ^ y) as i32)
        }
        CExpr::Shl { a, n } => {
            let x = eval(types, vm, a, ty) as u16 as u32;
            wrap(ty, ((x << n) & 0xFFFF) as i32)
        }
        CExpr::Rsh { a, n } => {
            let x = eval(types, vm, a, ty) as u16;
            wrap(ty, (x >> n) as i32)
        }
        CExpr::Neg { a } => {
            let x = eval(types, vm, a, ty) as u16;
            wrap(ty, 0u16.wrapping_sub(x) as i32)
        }
        CExpr::Lt { a, b } => {
            let x = eval(types, vm, a, CTy::U16) as u16;
            let y = eval(types, vm, b, CTy::U16) as u16;
            i32::from(x < y)
        }
        CExpr::Array { i } => vm.a[*i as usize] as i32,
        CExpr::ArrayV { i } => {
            let idx = eval(types, vm, i, CTy::U16) as u16;
            vm.a[(idx & 3) as usize] as i32
        }
        CExpr::FieldY => vm.y as i32,
        CExpr::FieldZ => vm.z as i32,
        CExpr::Deref => vm.a[1] as i32,
    };
    let _ = types;
    v
}

struct Vm {
    vars: [i32; 4],
    a: [u8; 4],
    y: i16,
    z: u8,
}

fn run_stmt(types: &[CTy; 4], vm: &mut Vm, s: &CStmt) {
    match s {
        CStmt::Set { v, e } => {
            let ty = types[*v as usize];
            vm.vars[*v as usize] = wrap(ty, eval(types, vm, e, ty));
        }
        CStmt::Store { i, e } => vm.a[*i as usize] = eval(types, vm, e, CTy::U8) as u8,
        CStmt::StoreV { i, e } => {
            let idx = eval(types, vm, i, CTy::U16) as u16;
            vm.a[(idx & 3) as usize] = eval(types, vm, e, CTy::U8) as u8;
        }
        CStmt::StoreP { e } => vm.a[1] = eval(types, vm, e, CTy::U8) as u8,
        CStmt::SetFieldY { e } => vm.y = eval(types, vm, e, CTy::I16) as i16,
        CStmt::SetFieldZ { e } => vm.z = eval(types, vm, e, CTy::U8) as u8,
        CStmt::If { cond, t, e } => {
            if eval(types, vm, cond, CTy::I16) > 0 {
                for s in t {
                    run_stmt(types, vm, s);
                }
            } else {
                for s in e {
                    run_stmt(types, vm, s);
                }
            }
        }
        CStmt::Loop { n, body } => {
            for _ in 0..*n {
                for s in body {
                    run_stmt(types, vm, s);
                }
            }
        }
    }
}

/// Rust interpreter of the AST; returns (sum, xor) as printed below.
pub fn interpret(case: &CompCase) -> (u16, u16) {
    let mut vm = Vm { vars: [0; 4], a: [0; 4], y: 0, z: 0 };
    for s in &case.body {
        run_stmt(&case.types, &mut vm, s);
    }
    let mut sum: u16 = 0;
    let mut xor: u16 = 0;
    let mut mix = |v: u16| {
        sum = sum.wrapping_add(v);
        xor ^= v;
    };
    for v in vm.vars {
        mix(v as u16);
        mix((v >> 8) as u16);
    }
    for b in vm.a {
        mix(b as u16);
    }
    mix(vm.y as u16);
    mix(vm.z as u16);
    (sum, xor)
}

fn expr_c(e: &CExpr, ty: &str) -> String {
    match e {
        CExpr::Var { v } => format!("v{v}"),
        CExpr::Const { c } => format!("({ty})({c})"),
        CExpr::Add { a, b } => format!("A2ADD({ty},{},{})", expr_c(a, ty), expr_c(b, ty)),
        CExpr::Sub { a, b } => format!("A2SUB({ty},{},{})", expr_c(a, ty), expr_c(b, ty)),
        CExpr::Mul { a, b } => format!("A2MUL({ty},{},{})", expr_c(a, ty), expr_c(b, ty)),
        CExpr::And { a, b } => format!("A2AND({ty},{},{})", expr_c(a, ty), expr_c(b, ty)),
        CExpr::Or { a, b } => format!("A2OR({ty},{},{})", expr_c(a, ty), expr_c(b, ty)),
        CExpr::Xor { a, b } => format!("A2XOR({ty},{},{})", expr_c(a, ty), expr_c(b, ty)),
        CExpr::Shl { a, n } => format!("A2SHL({ty},{},{n})", expr_c(a, ty)),
        CExpr::Rsh { a, n } => format!("A2RSH({ty},{},{n})", expr_c(a, ty)),
        CExpr::Neg { a } => format!("A2NEG({ty},{})", expr_c(a, ty)),
        CExpr::Lt { a, b } => format!("A2LT({},{})", expr_c(a, "uint16_t"), expr_c(b, "uint16_t")),
        CExpr::Array { i } => format!("a[{i}]"),
        CExpr::ArrayV { i } => format!("a[A2IDX({})]", expr_c(i, "uint16_t")),
        CExpr::FieldY => "s.y".into(),
        CExpr::FieldZ => "s.z".into(),
        CExpr::Deref => "(*p)".into(),
    }
}

fn stmt_c(s: &CStmt, ind: &str, out: &mut String) {
    match s {
        CStmt::Set { v, e } => {
            let ty = ""; // filled by caller wrapper below
            let _ = ty;
            out.push_str(&format!("{ind}v{v} = ({});\n", expr_c(e, &format!("T{v}"))));
        }
        CStmt::Store { i, e } => out.push_str(&format!("{ind}a[{i}] = (uint8_t)({});\n", expr_c(e, "uint8_t"))),
        CStmt::StoreV { i, e } => out.push_str(&format!("{ind}a[A2IDX({})] = (uint8_t)({});\n", expr_c(i, "uint16_t"), expr_c(e, "uint8_t"))),
        CStmt::StoreP { e } => out.push_str(&format!("{ind}(*p) = (uint8_t)({});\n", expr_c(e, "uint8_t"))),
        CStmt::SetFieldY { e } => out.push_str(&format!("{ind}s.y = (int16_t)({});\n", expr_c(e, "int16_t"))),
        CStmt::SetFieldZ { e } => out.push_str(&format!("{ind}s.z = (uint8_t)({});\n", expr_c(e, "uint8_t"))),
        CStmt::If { cond, t, e } => {
            out.push_str(&format!("{ind}if ((int16_t)({}) > 0) {{\n", expr_c(cond, "int16_t")));
            for s in t {
                stmt_c(s, &format!("{ind}  "), out);
            }
            out.push_str(&format!("{ind}}} else {{\n"));
            for s in e {
                stmt_c(s, &format!("{ind}  "), out);
            }
            out.push_str(&format!("{ind}}}\n"));
        }
        CStmt::Loop { n, body } => {
            out.push_str(&format!("{ind}for (uint8_t i_{n} = 0; i_{n} < {n}; i_{n}++) {{\n"));
            for s in body {
                stmt_c(s, &format!("{ind}  "), out);
            }
            out.push_str(&format!("{ind}}}\n"));
        }
    }
}

/// Generate the C translation unit for one AST.
pub fn source(case: &CompCase) -> String {
    let mut s = String::new();
    s.push_str("#include <stdio.h>\n#include <stdint.h>\n");
    s.push_str("/* Every op is defined: operands go through uint16_t (and\n");
    s.push_str("   32 bits for the left shift) before the result is cast back,\n");
    s.push_str("   so no signed overflow or over-wide shift is UB. */\n");
    s.push_str("#ifdef A2COMP_MUTATE\n");
    s.push_str("/* Negative control: the same ops truncate through uint8_t. */\n");
    s.push_str("#define A2ADD(t,a,b) ((t)((uint8_t)((uint16_t)(a) + (uint16_t)(b))))\n");
    s.push_str("#define A2SUB(t,a,b) ((t)((uint8_t)((uint16_t)(a) - (uint16_t)(b))))\n");
    s.push_str("#define A2MUL(t,a,b) ((t)((uint8_t)((uint16_t)(a) * (uint16_t)(b))))\n");
    s.push_str("#define A2AND(t,a,b) ((t)((uint8_t)((uint16_t)(a) & (uint16_t)(b))))\n");
    s.push_str("#define A2OR(t,a,b) ((t)((uint8_t)((uint16_t)(a) | (uint16_t)(b))))\n");
    s.push_str("#define A2XOR(t,a,b) ((t)((uint8_t)((uint16_t)(a) ^ (uint16_t)(b))))\n");
    s.push_str("#define A2SHL(t,a,n) ((t)((uint8_t)((uint32_t)(uint16_t)(a) << (n))))\n");
    s.push_str("#define A2RSH(t,a,n) ((t)((uint8_t)((uint16_t)(a) >> (n))))\n");
    s.push_str("#define A2NEG(t,a) ((t)((uint8_t)(0u - (uint16_t)(a))))\n");
    s.push_str("#else\n");
    s.push_str("#define A2ADD(t,a,b) ((t)((uint16_t)(a) + (uint16_t)(b)))\n");
    s.push_str("#define A2SUB(t,a,b) ((t)((uint16_t)(a) - (uint16_t)(b)))\n");
    s.push_str("#define A2MUL(t,a,b) ((t)((uint16_t)((uint16_t)(a) * (uint16_t)(b))))\n");
    s.push_str("#define A2AND(t,a,b) ((t)((uint16_t)(a) & (uint16_t)(b)))\n");
    s.push_str("#define A2OR(t,a,b) ((t)((uint16_t)(a) | (uint16_t)(b)))\n");
    s.push_str("#define A2XOR(t,a,b) ((t)((uint16_t)(a) ^ (uint16_t)(b)))\n");
    s.push_str("#define A2SHL(t,a,n) ((t)((uint32_t)(uint16_t)(a) << (n)))\n");
    s.push_str("#define A2RSH(t,a,n) ((t)((uint16_t)(a) >> (n)))\n");
    s.push_str("#define A2NEG(t,a) ((t)(0u - (uint16_t)(a)))\n");
    s.push_str("#endif\n");
    s.push_str("#define A2LT(a,b) ((uint16_t)((uint16_t)(a) < (uint16_t)(b)))\n");
    s.push_str("#define A2IDX(v) ((uint16_t)(v) & 3u)\n");
    s.push_str("typedef struct { int16_t y; uint8_t z; } S;\n");
    s.push_str("int main(void) {\n");
    for i in 0..4 {
        s.push_str(&format!("  {} v{i} = 0;\n", case.types[i].c()));
    }
    s.push_str("  uint8_t a[4] = {0,0,0,0};\n");
    s.push_str("  S s = {0,0};\n  uint8_t *p = &a[1];\n");
    let mut body = String::new();
    for st in &case.body {
        stmt_c(st, "  ", &mut body);
    }
    // The T{n} aliases let assignments keep their declared type.
    for i in 0..4 {
        s.push_str(&format!("#define T{i} {}\n", case.types[i].c()));
    }
    s.push_str(&body);
    s.push_str("  uint16_t sum = 0, x = 0;\n");
    s.push_str("  uint16_t t;\n");
    for i in 0..4 {
        s.push_str(&format!("  t = (uint16_t)v{i}; sum = (uint16_t)(sum + t); x ^= t;\n"));
        s.push_str(&format!("  t = (uint16_t)(v{i} >> 8); sum = (uint16_t)(sum + t); x ^= t;\n"));
    }
    for i in 0..4 {
        s.push_str(&format!("  t = (uint16_t)a[{i}]; sum = (uint16_t)(sum + t); x ^= t;\n"));
    }
    s.push_str("  t = (uint16_t)s.y; sum = (uint16_t)(sum + t); x ^= t;\n");
    s.push_str("  t = (uint16_t)s.z; sum = (uint16_t)(sum + t); x ^= t;\n");
    s.push_str("  printf(\"SUM %04x XOR %04x\\n\", (unsigned)sum, (unsigned)x);\n");
    s.push_str("  return 0;\n}\n");
    s
}

struct Toolchain {
    dir: std::path::PathBuf,
    mos_clang: std::path::PathBuf,
    mos_sim: String,
}

fn toolchain() -> Result<&'static Toolchain, String> {
    static CACHE: OnceLock<Result<Toolchain, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let llvm = llvm_mos_bin()?;
            let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-comp-{}", std::process::id())));
            std::fs::create_dir_all(&dir).map_err(|e| format!("comp build dir: {e}"))?;
            Ok(Toolchain {
                dir,
                mos_clang: llvm.join("mos-sim-clang"),
                mos_sim: std::env::var("A2_MOS_SIM").unwrap_or_else(|_| "mos-sim".to_string()),
            })
        })
        .as_ref()
        .map_err(|e| e.clone())
}

fn parse_out(text: &str) -> Option<(u16, u16)> {
    for line in text.lines() {
        let mut it = line.split_whitespace();
        if it.next() == Some("SUM") {
            let s = u16::from_str_radix(it.next()?, 16).ok()?;
            if it.next() != Some("XOR") {
                return None;
            }
            let x = u16::from_str_radix(it.next()?, 16).ok()?;
            return Some((s, x));
        }
    }
    None
}

fn run_guest(exe: &Path, mos: bool, tc: &Toolchain) -> Result<String, String> {
    use std::io::Read as _;
    let mut cmd = Command::new(if mos { &tc.mos_sim } else { exe.to_str().unwrap() });
    if mos {
        cmd.arg("--cmos").arg(exe);
    }
    let mut child = cmd
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn comp guest: {e}"))?;
    let deadline = Instant::now() + Duration::from_secs(20);
    loop {
        if child.try_wait().map_err(|e| format!("wait comp guest: {e}"))?.is_some() {
            break;
        }
        if Instant::now() > deadline {
            let _ = child.kill();
            return Err("comp guest timeout".into());
        }
        std::thread::sleep(Duration::from_millis(2));
    }
    let mut out = String::new();
    if let Some(mut s) = child.stdout.take() {
        let _ = s.read_to_string(&mut out);
    }
    Ok(out)
}

/// Build+run host gcc and LLVM-MOS for one AST; with `mutate` also build
/// the `-DA2COMP_MUTATE` target and require it to diverge.
pub fn run_comp(case: &CompCase, mutate: bool) -> Result<CompResult, String> {
    if !case.in_support() {
        return Err("comp case out of support".into());
    }
    let tc = toolchain()?;
    let tmp = TempCase::new("comp")?;
    let src = tmp.write("case.c", source(case).as_bytes())?;
    let (sum, xor) = interpret(case);
    let host_exe = tmp.write("host", b"")?;
    run_tool(
        Command::new("gcc").args(["-std=c99", "-O1"]).arg(&src).arg("-o").arg(&host_exe),
        "comp gcc build",
    )?;
    let mos_exe = tmp.write("mos", b"")?;
    run_tool(
        Command::new(&tc.mos_clang)
            .args(["-mcpu=mos65c02", "-Os"])
            .arg(&src)
            .arg("-o")
            .arg(&mos_exe),
        "comp mos build",
    )?;
    let host = parse_out(&run_guest(&host_exe, false, tc)?);
    let mos = parse_out(&run_guest(&mos_exe, true, tc)?);
    let mut checks = CompChecks {
        host_ok: host == Some((sum, xor)),
        mos_ok: mos == Some((sum, xor)),
        cross_ok: host.is_some() && host == mos,
        mutation_bites: false,
    };
    let mut sig = if !checks.host_ok {
        Some("comp:host".to_string())
    } else if !checks.mos_ok {
        Some("comp:mos".to_string())
    } else if !checks.cross_ok {
        Some("comp:cross".to_string())
    } else {
        None
    };
    if mutate {
        let mut_exe = tmp.write("mos-mut", b"")?;
        run_tool(
            Command::new(&tc.mos_clang)
                .args(["-mcpu=mos65c02", "-Os", "-DA2COMP_MUTATE"])
                .arg(&src)
                .arg("-o")
                .arg(&mut_exe),
            "comp mos-mut build",
        )?;
        let m = parse_out(&run_guest(&mut_exe, true, tc)?);
        checks.mutation_bites = m != Some((sum, xor));
        if sig.is_none() {
            sig = Some(if checks.mutation_bites {
                "comp:abi_mutation".to_string()
            } else {
                "comp:mutate_unreachable".to_string()
            });
        }
    }
    let passed = sig.is_none();
    Ok(CompResult {
        expected: (sum, xor),
        host,
        mos,
        checks,
        passed,
        failure_signature: sig,
    })
}
