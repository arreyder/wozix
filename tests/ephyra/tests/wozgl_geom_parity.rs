//! A2-4106 (gh#101): ROCK/Ephyra fast reference slice for the WozGL facade.
//!
//! Builds `apps/maux/wozgl_host_test.c` on host with the real
//! `firmware/wpu-runtime` `wpu_rt_host` (exact 0xA2C3 module) and drives it
//! with a small seeded deterministic case set (48 cases, all four meshes and
//! viewports). Every case must give byte-identical CPU and WPU projected
//! records AND agree with the independent double-precision oracle; the
//! deliberate wrong-order control must be detected. On failure the seed, the
//! first divergent case/byte and a repro command are printed.
//!
//! Plain `cargo test` integration test (no campaign registration, no
//! a2emu65, < 1 s of cases) so it never OOMs or slows CI.

use std::io::Write;
use std::path::PathBuf;
use std::process::{Command, Stdio};

const SEED: u32 = 0x4106;
const CASES: usize = 48;
const VPS: [(u32, u32); 4] = [(80, 24), (40, 48), (280, 192), (560, 192)];

fn root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..").canonicalize().unwrap()
}

fn xs(s: &mut u32) -> u32 {
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    *s
}

fn build() -> (PathBuf, PathBuf) {
    let r = root();
    let dir = std::env::temp_dir().join(format!("a2-4106-wozgl-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let exe = dir.join("wozgl_host_test");
    let rt = r.join("firmware/wpu-runtime");
    let st = Command::new("cc")
        .args(["-std=gnu99", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
               "-DWOZCUBE_HOST_WPU=1"])
        .arg("-I").arg(r.join("apps/maux"))
        .arg("-I").arg(rt.join("include"))
        .arg(r.join("apps/maux/wozgl_host_test.c"))
        .arg(rt.join("src/wpu_verify.c"))
        .arg(rt.join("src/wpu_vm.c"))
        .arg(rt.join("src/wpu_rt_host.c"))
        .arg("-lm").arg("-o").arg(&exe)
        .status()
        .expect("cc");
    assert!(st.success(), "compile wozgl_host_test failed");
    (dir, exe)
}

#[test]
fn wozgl_cpu_wpu_oracle_parity() {
    let (dir, exe) = build();
    let mut s = SEED;
    let mut cases = Vec::new();
    for _ in 0..CASES {
        let m = xs(&mut s) % 4;
        let (w, h) = VPS[(xs(&mut s) % 4) as usize];
        cases.push(format!("{} {} {} {} {} {} 1 1", m, xs(&mut s) & 255, xs(&mut s) & 255,
                           xs(&mut s) & 255, w, h));
    }
    let mut child = Command::new(&exe).arg("--cases")
        .stdin(Stdio::piped()).stdout(Stdio::piped()).spawn().unwrap();
    child.stdin.take().unwrap().write_all((cases.join("\n") + "\n").as_bytes()).unwrap();
    let out = child.wait_with_output().unwrap();
    let text = String::from_utf8_lossy(&out.stdout);
    let lines: Vec<&str> = text.lines().collect();
    assert_eq!(lines.len(), CASES, "harness answered {} of {} cases", lines.len(), CASES);
    for (i, l) in lines.iter().enumerate() {
        let f: Vec<&str> = l.split(' ').collect();
        let first = f[0].bytes().zip(f[1].bytes()).position(|(a, b)| a != b);
        assert!(f.len() == 3 && f[0] != "ERR" && first.is_none() && f[2] == "1",
                "seed=0x{SEED:x} case {i} [{}] cpu/wpu first divergent hex char {:?} oracle_ok={}\n\
                 repro: echo '{}' | wozgl_host_test --cases",
                cases[i], first, f.get(2).unwrap_or(&"?"), cases[i]);
    }
    let neg = Command::new(&exe).arg("--negative").output().unwrap();
    assert!(neg.status.success() && String::from_utf8_lossy(&neg.stdout).contains("DETECTED"),
            "wrong-order negative control was not detected");
    let _ = std::fs::remove_dir_all(dir);
}
