//! `/tmp` lifecycle and core-dump guards for the ROCK host harnesses (A2-1999).
//!
//! Every harness scratch path is registered with a process-exit cleanup list
//! and RAII `TempDir`/`TempFile` guards remove scoped scratch immediately.
//! `suppress_core_dump` sets `RLIMIT_CORE=(0, 0)` in a child via `pre_exec`,
//! and the process-wide constructor/helper sets it for direct driver children
//! too, so crash-testing mutants never leave core dumps behind.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Mutex, OnceLock};

static ADOPTED: Mutex<Vec<PathBuf>> = Mutex::new(Vec::new());
static ARMED: OnceLock<()> = OnceLock::new();

extern "C" {
    fn atexit(callback: extern "C" fn()) -> i32;
    fn setrlimit(resource: i32, rlim: *const RLimit) -> i32;
}

#[repr(C)]
struct RLimit {
    rlim_cur: u64,
    rlim_max: u64,
}

#[cfg(any(target_os = "linux", target_os = "macos"))]
const RLIMIT_CORE: i32 = 4;

extern "C" fn cleanup_adopted() {
    if let Ok(mut guard) = ADOPTED.lock() {
        for path in guard.drain(..) {
            if path.is_dir() {
                let _ = std::fs::remove_dir_all(&path);
            } else {
                let _ = std::fs::remove_file(&path);
            }
        }
    }
}

fn arm_exit_cleanup() {
    ARMED.get_or_init(|| unsafe {
        atexit(cleanup_adopted);
    });
}

fn register(path: &Path) {
    arm_exit_cleanup();
    if let Ok(mut guard) = ADOPTED.lock() {
        if !guard.iter().any(|p| p == path) {
            guard.push(path.to_path_buf());
        }
    }
}

fn unregister(path: &Path) {
    if let Ok(mut guard) = ADOPTED.lock() {
        guard.retain(|p| p != path);
    }
}

/// Register a derived `/tmp` path (file or directory) for cleanup at normal
/// process exit. Used for `OnceLock`-cached build dirs whose static guards
/// never run `Drop`.
pub fn track_path(path: PathBuf) -> PathBuf {
    register(&path);
    path
}

/// RAII temporary directory. Drop removes the tree immediately; `into_path`
/// keeps it until process exit through the cleanup registry (for build caches).
pub struct TempDir {
    path: PathBuf,
}

impl TempDir {
    pub fn new(path: PathBuf) -> Result<TempDir, String> {
        std::fs::create_dir_all(&path)
            .map_err(|e| format!("mkdir {}: {e}", path.display()))?;
        register(&path);
        Ok(TempDir { path })
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    pub fn into_path(self) -> PathBuf {
        let path = self.path.clone();
        std::mem::forget(self);
        path
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.path);
        unregister(&self.path);
    }
}

/// RAII temporary file. Drop removes it; early returns are still covered by
/// the process-exit registry.
pub struct TempFile {
    path: PathBuf,
}

impl TempFile {
    pub fn new(path: PathBuf) -> TempFile {
        register(&path);
        TempFile { path }
    }

    pub fn path(&self) -> &Path {
        &self.path
    }
}

impl Drop for TempFile {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.path);
        unregister(&self.path);
    }
}

/// Suppress core dumps in a child process via `pre_exec`
/// `setrlimit(RLIMIT_CORE, (0, 0))`.
#[cfg(unix)]
pub fn suppress_core_dump(cmd: &mut Command) {
    use std::os::unix::process::CommandExt;
    unsafe {
        cmd.pre_exec(|| {
            let lim = RLimit { rlim_cur: 0, rlim_max: 0 };
            if setrlimit(RLIMIT_CORE, &lim) != 0 {
                return Err(std::io::Error::last_os_error());
            }
            Ok(())
        });
    }
}

#[cfg(not(unix))]
pub fn suppress_core_dump(_cmd: &mut Command) {}

/// Best-effort process-wide `RLIMIT_CORE=0` (children inherit it).
pub fn disable_core_dumps_self() {
    #[cfg(any(target_os = "linux", target_os = "macos"))]
    unsafe {
        let lim = RLimit { rlim_cur: 0, rlim_max: 0 };
        let _ = setrlimit(RLIMIT_CORE, &lim);
    }
}

#[cfg(target_os = "linux")]
#[used]
#[link_section = ".init_array"]
static INIT_CORE_LIMIT: extern "C" fn() = {
    extern "C" fn init() {
        disable_core_dumps_self();
    }
    init
};
