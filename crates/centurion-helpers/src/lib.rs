//! Shared plumbing for the Centurion root helpers.
//!
//! Every helper follows the same contract as the Python originals:
//! one bounded JSON request on stdin, one JSON line on stdout,
//! exit 0 on success / 1 on failure. Nothing from argv or the
//! environment is ever trusted.
#![allow(clippy::doc_lazy_continuation, clippy::doc_overindented_list_items)]  // aligned ASCII tables in module docs

use serde_json::{json, Value};
use std::io::{self, Read, Write};
use std::os::unix::fs::{DirBuilderExt, MetadataExt, OpenOptionsExt, PermissionsExt};
use std::os::unix::io::AsRawFd;
use std::path::Path;

pub mod abverify;
pub mod amdgpu;
pub mod autotune;
pub mod backup;
mod restore_guide;
pub mod distro;
pub mod tarscan;
pub mod bootguard;
pub mod boothist;
pub mod bootlogo;
pub mod dgpu;
pub mod diagreport;
pub mod display;
pub mod audio;
pub mod effects;
pub mod effects_research;
pub mod effects_tuned;
pub mod fan_table;
pub mod health;
pub mod health_diagnostics;
pub mod health_nvme;
mod testing_journal;
pub mod testing_hotkeys;
pub mod testing_knobs;
pub mod testing_presets;
pub mod testing_latency;
pub mod testing_nvme_load;
pub mod testing_sleep;
mod testing_nvme;
mod testing_pcie_trace;
pub mod aod_inventory;
pub mod memory_spd;
pub mod intel_uv;
pub mod intel_uv_daemon;
pub mod intel_uv_search;
pub mod iorate;
pub mod defaults;
pub mod calib;
pub mod calctx;
pub mod caljob;
pub mod cooling;
pub mod stability;
pub mod scx;
pub mod field;
pub mod firewall;
pub mod flight;
pub mod health_history;
pub mod bench;
pub mod runtel;
pub mod isolate;
pub mod ksnap;
pub mod legion_wmi;
pub mod lighting;
pub mod machine;
pub mod model;
pub mod par;
pub mod pmtable;
pub mod pstore;
pub mod sleepdiag;
pub mod fstabcheck;
pub mod sysadmin;
pub mod unlock;
pub mod hibernate;
pub mod netguard;
pub mod npu;
pub mod nvreg;
pub mod ocjournal;
pub mod resctrl;
pub mod overview;
pub mod power;
pub mod ryzen_mon;
pub mod smu;
pub mod stream;
pub mod child_output;
pub mod tools;
pub mod trends;
pub mod traffic;
pub mod tune;
pub mod tunerefusal;
pub mod tunerisk;
pub mod tunehistory;
pub mod tunesuspect;
pub mod wakeup;
pub mod wifi;
pub mod wlog;
pub mod wmi;
pub mod workload;

/// The first processor block of /proc/cpuinfo (vendor, family, model, name are
/// identical across CPUs), read once per process. The whole file is one
/// seq_file record per CPU and each record samples that CPU's current
/// frequency — on a 32-thread part a full read is ~40 KiB of kernel work that
/// can IPI idle cores awake. The Intel daemon used to do that on every
/// re-apply interval; now it is at most a few KiB, once.
pub fn cpuinfo_head() -> &'static str {
    static HEAD: std::sync::OnceLock<String> = std::sync::OnceLock::new();
    HEAD.get_or_init(|| {
        let Ok(mut f) = std::fs::File::open("/proc/cpuinfo") else { return String::new() };
        let mut buf = Vec::with_capacity(4096);
        let mut chunk = [0u8; 2048];
        loop {
            match f.read(&mut chunk) {
                Ok(0) => break,
                Ok(n) => buf.extend_from_slice(&chunk[..n]),
                Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                Err(_) => break,
            }
            if let Some(end) = buf.windows(2).position(|w| w == b"\n\n") { buf.truncate(end + 1); break; }
            if buf.len() >= 64 * 1024 { break; }
        }
        String::from_utf8_lossy(&buf).into_owned()
    })
}

/// Process-wide setup every root helper runs first.
///
/// pkexec passes the caller's umask through untouched: a user who runs
/// `umask 000; pkexec <helper>` would otherwise get world-writable
/// directories and files created by root (e.g. /etc/centurion),
/// which is a straight path to planting a boot profile. Also disables core
/// dumps, so a crash never leaves root memory (MSR/EC state, profiles) in a
/// file some other tool might pick up.
///
/// Reject hardware outside the supported Lenovo models (one JSON error line, exit 1).
pub fn init() {
    unsafe {
        libc::umask(0o022);
        let zero = libc::rlimit { rlim_cur: 0, rlim_max: 0 };
        libc::setrlimit(libc::RLIMIT_CORE, &zero);
    }
    if let Err(e) = machine::check() {
        emit(&json!({"ok": false, "unsupported": true, "error": e}));
        std::process::exit(1);
    }
}

/// Reads at most `max` bytes from stdin. Returns Err with a ready-made
/// JSON error payload if the input is too large, not UTF-8, or not JSON.
pub fn read_request(max: usize) -> Result<Value, Value> {
    let mut buf = Vec::with_capacity(1024);
    let stdin = io::stdin();
    let mut lock = stdin.lock().take(max as u64 + 1);
    if let Err(e) = lock.read_to_end(&mut buf) {
        return Err(json!({"ok": false, "error": format!("failed to read stdin: {e}")}));
    }
    if buf.len() > max {
        return Err(json!({"ok": false, "error": "payload too large"}));
    }
    let text = std::str::from_utf8(&buf)
        .map_err(|e| json!({"ok": false, "error": format!("invalid JSON: {e}")}))?;
    serde_json::from_str(text)
        .map_err(|e| json!({"ok": false, "error": format!("invalid JSON: {e}")}))
}

/// Writes one JSON line to stdout with bounded buffering, then flushes.
pub fn emit(v: &Value) {
    let mut out = io::BufWriter::new(io::stdout().lock());
    if serde_json::to_writer(&mut out, v).is_ok() {
        let _ = out.write_all(b"\n");
    }
    let _ = out.flush();
}

/// Emits and converts `ok` into a process exit code.
pub fn finish(mut v: Value) -> i32 {
    // Version handshake: the GUI compares this with its own version (privileged.cpp).
    if let Some(o) = v.as_object_mut() { o.insert("helper_version".into(), json!(env!("CARGO_PKG_VERSION"))); }
    emit(&v);
    if v.get("ok").and_then(Value::as_bool).unwrap_or(false) { 0 } else { 1 }
}

/// Writes `data` to a sysfs attribute with a single write() syscall.
/// sysfs store handlers parse one buffer per write and must not be fed
/// in pieces, so a short write is reported as an error instead of retried.
pub fn sysfs_write(path: &Path, data: &[u8]) -> io::Result<()> {
    let r = sysfs_write_inner(path, data);
    if wlog::interesting_sysfs(path) {
        wlog::log("sysfs", &format!("{} <- {} [{}]", path.display(), String::from_utf8_lossy(data).trim(),
                                    match &r { Ok(_) => "ok".to_string(), Err(e) => format!("err {e}") }));
    }
    r
}

fn sysfs_write_inner(path: &Path, data: &[u8]) -> io::Result<()> {
    let mut f = std::fs::OpenOptions::new()
        .write(true)
        .truncate(true)
        .custom_flags(libc::O_CLOEXEC | libc::O_NOFOLLOW)
        .open(path)?; // callers pass the canonical path; a symlink here is refused

    let n = f.write(data)?;
    if n != data.len() {
        return Err(io::Error::new(io::ErrorKind::WriteZero, "short write to sysfs"));
    }
    Ok(())
}

pub fn read_trimmed(path: &Path) -> io::Result<String> {
    Ok(std::fs::read_to_string(path)?.trim().to_owned())
}

/// Canonicalises `path` and requires the result to stay inside /sys.
/// (A changed realpath is normal: /sys/class/* entries are kernel symlinks
/// into /sys/devices/*. Only leaving sysfs is an escape.)
pub fn canonical_in_sysfs(path: &Path) -> Option<std::path::PathBuf> {
    let real = std::fs::canonicalize(path).ok()?;
    if real.starts_with("/sys") && real != Path::new("/sys") { Some(real) } else { None }
}

// ── root-owned state files ─────────────────────────────────────────────────

/// Creates (or verifies) a root-owned, non-symlink directory that is not
/// group/other-writable. Mode is set explicitly, never left to the umask.
pub fn secure_dir(p: &str) -> Result<(), String> {
    match std::fs::DirBuilder::new().mode(0o755).create(p) {
        Ok(()) => {}
        Err(e) if e.kind() == io::ErrorKind::AlreadyExists => {}
        Err(e) => return Err(format!("{p}: {e}")),
    }
    let m = std::fs::symlink_metadata(p).map_err(|e| format!("{p}: {e}"))?;
    if !m.is_dir() || m.uid() != 0 || m.mode() & 0o022 != 0 {
        return Err(format!("{p} is not a root-owned private directory; refusing to use it"));
    }
    Ok(())
}

/// Reads a root-owned, not group/other-writable regular file (no symlinks),
/// at most `max` bytes. The checks run on the opened descriptor, so the file
/// cannot be swapped between the check and the read.
pub fn read_root_file(p: &str, max: u64) -> Option<String> {
    String::from_utf8(read_root_bytes(p, max)?).ok()
}

/// For a caller about to write a fresh record: a file that is there but could not be read as one is renamed
/// to `<path>.unreadable` and logged, not overwritten.
pub(crate) fn set_aside(path: &str) {
    if std::fs::symlink_metadata(path).is_err() { return; }
    let aside = format!("{path}.unreadable");
    let moved = std::fs::rename(path, &aside);
    wlog::log("helpers", &format!("{path} could not be read; set aside as {aside}: {}", if moved.is_ok() { "ok" } else { "failed" }));
}

pub(crate) fn read_root_bytes(p: &str, max: u64) -> Option<Vec<u8>> {
    let f = std::fs::OpenOptions::new().read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK).open(p).ok()?;
    let m = f.metadata().ok()?;
    if !m.is_file() || m.uid() != 0 || m.mode() & 0o022 != 0 || m.len() > max { return None; }
    let mut bytes = Vec::new();
    (&f).take(max + 1).read_to_end(&mut bytes).ok()?;
    (bytes.len() as u64 <= max).then_some(bytes)
}

/// Atomic root-owned write: tmp (O_EXCL, no symlink, 0644) + fsync + rename
/// + fsync(dir). A reader (boot service, GUI) sees the old file or the new
///
/// one, never a truncated one — also across a power cut.
pub fn write_root_file(p: &str, body: &[u8]) -> Result<(), String> { write_root_file_mode(p, body, 0o644, None) }

/// The same with another mode, and for the group `gid`.
pub fn write_root_file_mode(p: &str, body: &[u8], mode: u32, gid: Option<u32>) -> Result<(), String> {
    let path = Path::new(p);
    let dir = path.parent().ok_or_else(|| format!("{p}: no parent directory"))?;
    // Per-process name: two helpers writing the same file at once (state.json from an apply and the
    // detached guard) used to delete each other's half-written tmp file.
    let tmp = format!("{p}.{}.tmp", std::process::id());
    let _ = std::fs::remove_file(&tmp);
    let mut f = std::fs::OpenOptions::new().write(true).create_new(true).mode(mode)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(&tmp)
        .map_err(|e| format!("{tmp}: {e}"))?;
    if let Some(g) = gid { unsafe { libc::fchown(f.as_raw_fd(), 0, g); } }
    let res = f.write_all(body)
        .and_then(|_| f.set_permissions(std::fs::Permissions::from_mode(mode)))
        .and_then(|_| f.sync_all());
    drop(f);
    if let Err(e) = res {
        let _ = std::fs::remove_file(&tmp);
        return Err(format!("{tmp}: {e}"));
    }
    if let Err(e) = std::fs::rename(&tmp, p) {
        let _ = std::fs::remove_file(&tmp);
        return Err(format!("{p}: {e}"));
    }
    if let Ok(d) = std::fs::OpenOptions::new().read(true)
        .custom_flags(libc::O_DIRECTORY | libc::O_CLOEXEC).open(dir) { let _ = d.sync_all(); }
    Ok(())
}

/// True if `path` and every directory above it is owned by root and not
/// group/other-writable (a sticky world-writable dir like /tmp fails too),
/// and the file itself carries no setuid/setgid bit. Used before exec'ing a
/// third-party binary as root: a user-owned /opt/<tool>/ directory would
/// otherwise let the user swap the binary between the check and the exec.
pub fn trusted_path(path: &Path) -> bool {
    let Ok(real) = std::fs::canonicalize(path) else { return false };
    let Ok(md) = std::fs::metadata(&real) else { return false };
    if !md.is_file() || md.uid() != 0 || md.mode() & 0o6022 != 0 { return false; }
    let mut dir = real.parent();
    while let Some(d) = dir {
        match std::fs::metadata(d) {
            Ok(m) if m.is_dir() && m.uid() == 0 && m.mode() & 0o022 == 0 => {}
            _ => return false,
        }
        dir = d.parent();
    }
    true
}

/// Where a system tool is looked for, unless a caller has a reason for another order.
pub const TOOL_DIRS: &[&str] = &["/usr/sbin", "/sbin", "/usr/bin", "/bin"];

/// The first `dir`/`name` that passes [`trusted_path`].
pub fn trusted_bin(dirs: &[&str], name: &str) -> Option<std::path::PathBuf> {
    dirs.iter().map(|d| Path::new(d).join(name)).find(|p| trusted_path(p))
}

// ── kernel modules ─────────────────────────────────────────────────────────

/// True if the running kernel ships `module` (loadable or built in). Unknown
/// (no modules.dep) counts as present so that modprobe still gets its chance.
fn module_installed(module: &str) -> bool {
    let norm = |s: &str| s.replace('-', "_");
    let want = norm(module);
    let mut u: libc::utsname = unsafe { std::mem::zeroed() };
    if unsafe { libc::uname(&mut u) } != 0 { return true; }
    let rel = unsafe { std::ffi::CStr::from_ptr(u.release.as_ptr()) }.to_string_lossy().into_owned();
    let base = Path::new("/lib/modules").join(rel);
    let Ok(dep) = std::fs::read_to_string(base.join("modules.dep")) else { return true };
    let builtin = std::fs::read_to_string(base.join("modules.builtin")).unwrap_or_default();
    dep.lines().map(|l| l.split(':').next().unwrap_or("")).chain(builtin.lines()).any(|path| {
        let file = path.rsplit('/').next().unwrap_or("");
        file.find(".ko").is_some_and(|i| norm(&file[..i]) == want)
    })
}

/// SIGKILL + a bounded reap. A child stuck in D state (nvidia-smi on a dGPU that fell off the bus,
/// hdparm on a hung disk) ignores SIGKILL, and the plain `kill(); wait()` after a timeout then hung
/// the helper -- and the GUI or game hook waiting on it -- for good. Gives up after ~1 s (zombie
/// at worst, reaped when the short-lived helper exits).
pub fn kill_reap(child: &mut std::process::Child) {
    let _ = child.kill();
    for _ in 0..50 {
        if !matches!(child.try_wait(), Ok(None)) { return; }
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
}

/// Loads a kernel module at most once per process, and only when the running
/// kernel actually has it: a status poll on a machine without (say) acpi_call
/// no longer spawns a failing modprobe every time. Returns true if the module
/// is loaded afterwards (or was already).
pub fn modprobe(module: &str) -> bool {
    // Callers pass fixed names. Reject anything modprobe could treat as an option or a path.
    if module.is_empty() || module.len() > 64 || module.starts_with('-')
        || !module.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-')
    {
        return false;
    }
    static TRIED: std::sync::Mutex<Vec<String>> = std::sync::Mutex::new(Vec::new());
    let loaded = || Path::new("/sys/module").join(module.replace('-', "_")).exists();
    if loaded() { return true; }
    {
        let mut t = TRIED.lock().unwrap_or_else(|e| e.into_inner());
        if t.iter().any(|m| m == module) { return false; }
        t.push(module.to_owned());
    }
    if !module_installed(module) { return false; }
    for p in ["/sbin/modprobe", "/usr/sbin/modprobe", "/usr/bin/modprobe", "/bin/modprobe"] {
        if trusted_path(Path::new(p)) {
            let _ = std::process::Command::new(p).arg(module).env_clear()
                .env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin")
                .stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null())
                .stderr(std::process::Stdio::null()).status();
            return loaded();
        }
    }
    false
}

// ── game-session liveness (shared by tune-helper, centurion-gamemode) ─────────────

/// Start time of `pid` (clock ticks since boot, /proc/<pid>/stat field 22).
/// With the pid it identifies one process for its whole life: a recycled pid
/// has a different start time.
pub fn proc_start_time(pid: i32) -> Option<u64> {
    if pid <= 1 { return None; }
    let s = std::fs::read_to_string(format!("/proc/{pid}/stat")).ok()?;
    // comm (field 2) may contain spaces and ')' — fields after the last ')'.
    let rest = &s[s.rfind(')')? + 1..];
    rest.split_whitespace().nth(19)?.parse().ok()
}

/// True while the tracked process is still the one that was recorded.
pub fn session_alive(pid: Option<i64>, start: Option<u64>) -> bool {
    match (pid, start) {
        (Some(p), Some(t)) => i32::try_from(p).ok().and_then(proc_start_time) == Some(t),
        _ => true, // untracked session: only an explicit release ends it
    }
}

/// Live game sessions in tune-helper's state.json value (dead owners are not
/// counted even before root has pruned them). Old files: plain "refcount".
pub fn live_game_sessions(state: &Value) -> i64 {
    match state["sessions"].as_array() {
        Some(a) => a.iter().filter(|s| session_alive(s["pid"].as_i64(), s["start"].as_u64())).count() as i64,
        None => state["refcount"].as_i64().unwrap_or(0),
    }
}

/// Exclusive advisory lock on an already-open file, released on drop.
/// Serialises multi-step hardware transactions (MSR mailbox write → read,
/// acpi_call write → read) between our own helpers and the daemon, which
/// would otherwise be able to interleave and read each other's replies.
/// Borrows the file: it cannot be closed (and its number reused) while the lock is held.
pub struct FdLock<'a>(libc::c_int, std::marker::PhantomData<&'a ()>);
impl<'a> FdLock<'a> {
    pub fn exclusive<F: AsRawFd>(f: &'a F) -> io::Result<FdLock<'a>> {
        let fd = f.as_raw_fd();
        loop {
            if unsafe { libc::flock(fd, libc::LOCK_EX) } == 0 { return Ok(FdLock(fd, std::marker::PhantomData)); }
            let e = io::Error::last_os_error();
            if e.kind() != io::ErrorKind::Interrupted { return Err(e); }
        }
    }
}
impl Drop for FdLock<'_> {
    fn drop(&mut self) { unsafe { libc::flock(self.0, libc::LOCK_UN); } }
}

/// Serialises writes of one helper binary: `/run/centurion/<name>.lock`, held until the returned
/// File is dropped. Waits up to 30 s for another instance, then fails with a "busy" error.
pub fn helper_lock(name: &str) -> Result<std::fs::File, String> {
    secure_dir("/run/centurion")?;
    let path = format!("/run/centurion/{name}.lock");
    let f = std::fs::OpenOptions::new().create(true).read(true).write(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(&path)
        .map_err(|e| format!("{path}: {e}"))?;
    for _ in 0..300 {
        if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } == 0 { return Ok(f); }
        let e = io::Error::last_os_error();
        if !matches!(e.raw_os_error(), Some(libc::EWOULDBLOCK) | Some(libc::EINTR)) { return Err(format!("{path}: {e}")); }
        std::thread::sleep(std::time::Duration::from_millis(100));
    }
    Err(format!("another {name} operation is still running (waited 30 s)"))
}

/// Hard upper bound on a helper's run time. Once pkexec has started the helper as root the GUI
/// can no longer kill it on timeout; SIGALRM's default action ends it here instead of letting it
/// run on unobserved. Set well above the GUI's own timeout so legitimate operations finish.
pub fn watchdog(secs: u32) { unsafe { libc::alarm(secs); } }

/// The NVIDIA dGPU is on the bus, bound, not in runtime-PM error, and its driver has initialised
/// it (same test as the GUI's). Directory listing only: never wakes the GPU.
pub fn dgpu_usable() -> bool {
    let on_bus = dgpu::cards().iter().any(|p| {
        p.join("driver").exists() && std::fs::read_to_string(p.join("power/runtime_status")).map_or(true, |s| s.trim() != "error")
    });
    on_bus && std::fs::read_dir("/proc/driver/nvidia/gpus").is_ok_and(|mut d| d.next().is_some())
}

/// While centurion-calibrate measures (or waits to measure at boot), nothing else may change the power
/// profile, firmware limits, fan mode or curves under it: a scene switched by a charger event in the
/// middle of a session used to be measured as if it were the knob under test. The file is
/// world-readable ({"pid", "start", "why"}); a hold whose process is gone is no hold.
pub const CALIBRATION_HOLD: &str = "/run/centurion/calibrating.json";

/// The pid holding the calibration hold, if that process is alive.
pub fn calibration_hold() -> Option<i64> {
    let v: serde_json::Value = serde_json::from_str(&std::fs::read_to_string(CALIBRATION_HOLD).ok()?).ok()?;
    let pid = v["pid"].as_i64().filter(|p| *p > 1)?;
    match v["start"].as_u64() {
        Some(st) => session_alive(Some(pid), Some(st)).then_some(pid),
        None => Path::new(&format!("/proc/{pid}")).exists().then_some(pid),
    }
}

/// Hardware helpers refuse writes while another process holds the calibration hold. The holder
/// itself (centurion-calibrate runs the helpers directly as root) passes its own pid in
/// CENTURION_CALIBRATE_OWNER; pkexec clears the environment, so no user-run caller can.
pub fn refuse_during_calibration() -> Option<serde_json::Value> {
    let pid = calibration_hold()?;
    if std::env::var("CENTURION_CALIBRATE_OWNER").ok().and_then(|s| s.parse::<i64>().ok()) == Some(pid) { return None; }
    Some(serde_json::json!({"ok": false, "calibrating": true,
        "error": format!("centurion-calibrate (pid {pid}) is measuring: power profile, firmware limits, fan and curves stay as they are until it ends")}))
}

/// Firmware attributes that are shown but never written (fwattr-helper refuses them, the GUI's
/// FwattrTab marks them read-only): dgpu_enable runs the firmware's dGPU eject / bus-check path,
/// dgpu_didvid is an identifier, gpu_mode is firmware-computed. Scenes captured before that rule
/// can still name them; every scene writer skips them like an attribute that is not present.
pub const FW_READ_ONLY: [&str; 3] = ["dgpu_enable", "dgpu_didvid", "gpu_mode"];

/// CPU power limits the firmware keeps ordered, low to high: SPL (PL1, long) ≤ SPPT (PL2, short)
/// ≤ FPPT (PL3, peak) ≤ IPL (PL4, instantaneous; Intel boards). A write that would break the
/// order is dropped silently by the EC (lenovo-wmi-other does not check the WMI return value,
/// so sysfs reports success). The cross-loading (CPU+GPU load) limits form a second chain with
/// the same order; boards that expose them get the same treatment. Attributes a board lacks
/// simply never appear in the request.
const FW_PL_CHAINS: [&[&str]; 3] = [
    &["ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt", "ppt_pl4_ipl"],
    &["ppt_pl1_spl_cl", "ppt_pl2_sppt_cl", "ppt_pl3_fppt_cl", "ppt_pl4_ipl_cl"],
    // Dynamic Boost floor <= ceiling (legion_wmi boost_down / boost_up).
    &["gpu_nv_cpu_boost", "gpu_nv_ppab"],
];
/// Written after the chains: bounded by / recomputed from the limits above when those change,
/// so a value written before them was lost (alphabetical order put it first).
const FW_PL_AFTER: [&str; 1] = ["ppt_cpu_cl"];

/// Write order (indices into `items`) for firmware-attribute changes `(attr, current, target)`:
/// unrelated attributes first in request order; then per chain (normal limits, then
/// cross-loading) the raises top-down (IPL, FPPT, SPPT, SPL) followed by the lowers bottom-up
/// (SPL, SPPT, FPPT, IPL); then the CPU cross-loading limit. Every intermediate state keeps
/// each chain ordered when the start and the target both are.
pub fn fw_write_order(items: &[(&str, Option<i64>, i64)]) -> Vec<usize> {
    let mut idx: Vec<usize> = (0..items.len()).collect();
    idx.sort_by_key(|&i| {
        let (attr, cur, new) = items[i];
        let hit = FW_PL_CHAINS.iter().enumerate()
            .find_map(|(c, ch)| ch.iter().position(|a| *a == attr).map(|p| (c, p, ch.len())));
        match hit {
            Some((c, p, n)) if cur.is_some_and(|v| new > v) => (1 + 2 * c, n - 1 - p),
            Some((c, p, _)) => (2 + 2 * c, p),
            None if FW_PL_AFTER.contains(&attr) => (9, 0),
            None => (0, 0),
        }
    });
    idx
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn fw_order() {
        let (spl, sppt, fppt) = ("ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt");
        let names = |items: &[(&str, Option<i64>, i64)]| -> Vec<String> {
            fw_write_order(items).into_iter().map(|i| items[i].0.to_owned()).collect()
        };
        // Raise all (alphabetical request order): peak first, long-term last, cross-loading after.
        let up = [("cpu_temp", Some(90), 95), ("ppt_cpu_cl", Some(60), 90), (spl, Some(60), 120), (sppt, Some(80), 140), (fppt, Some(100), 160)];
        assert_eq!(names(&up), ["cpu_temp", fppt, sppt, spl, "ppt_cpu_cl"]);
        // Lower all: long-term first.
        let down = [(spl, Some(120), 60), (sppt, Some(140), 80), (fppt, Some(160), 100)];
        assert_eq!(names(&down), [spl, sppt, fppt]);
        // Mixed: SPL up past the old SPPT while FPPT drops — every step must keep the chain ordered.
        let mixed = [(spl, Some(60), 100), (sppt, Some(80), 120), (fppt, Some(200), 130)];
        let order = fw_write_order(&mixed);
        let mut v = [60, 80, 200];
        for i in order { v[i] = mixed[i].2; assert!(v[0] <= v[1] && v[1] <= v[2], "{v:?}"); }
        // Intel PL4 joins the chain; cross-loading chain comes after it, ppt_cpu_cl last.
        let ipl = "ppt_pl4_ipl";
        let (scl, fcl) = ("ppt_pl1_spl_cl", "ppt_pl3_fppt_cl");
        let intel = [("ppt_cpu_cl", Some(50), 70), (scl, Some(40), 90), (fcl, Some(80), 120), (ipl, Some(150), 200), (fppt, Some(140), 180)];
        assert_eq!(names(&intel), [ipl, fppt, fcl, scl, "ppt_cpu_cl"]);
        let low = [(ipl, Some(200), 100), (fppt, Some(180), 90), (scl, Some(90), 40), (fcl, Some(120), 60)];
        assert_eq!(names(&low), [fppt, ipl, scl, fcl]);
    }
    #[test]
    fn session_liveness() {
        let me = std::process::id() as i32;
        let start = proc_start_time(me).expect("own start time");
        assert!(session_alive(Some(me as i64), Some(start)));
        assert!(!session_alive(Some(me as i64), Some(start + 1)));   // pid reused by another process
        assert!(session_alive(None, None));                           // untracked: only release ends it
        let st = serde_json::json!({"sessions": [{"pid": me, "start": start}, {"pid": me, "start": start + 7},
                                                 {"pid": null, "start": null}], "refcount": 3});
        assert_eq!(live_game_sessions(&st), 2);
        assert_eq!(live_game_sessions(&serde_json::json!({"refcount": 2})), 2);  // old state file
    }
    #[test]
    fn module_lookup_is_quiet() {
        assert!(!modprobe("centurion_no_such_module_xyz"));
        assert!(!modprobe("centurion_no_such_module_xyz"));  // second call: no second spawn
        assert!(!modprobe("-c") && !modprobe("../acpi_call") && !modprobe("acpi call"));
    }
    #[test]
    fn an_atomic_write_sets_its_mode_and_replaces_a_link_and_a_leftover() {
        let dir = std::env::temp_dir().join(format!("centurion-rootfile-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir(&dir).unwrap();
        let (file, other) = (dir.join("f"), dir.join("other"));
        let p = file.to_str().unwrap();
        std::fs::write(&other, "untouched").unwrap();
        std::os::unix::fs::symlink(&other, &file).unwrap();
        std::fs::write(format!("{p}.{}.tmp", std::process::id()), "half").unwrap();
        for (mode, gid) in [(0o600, None), (0o640, Some(unsafe { libc::getegid() })), (0o644, None)] {
            write_root_file_mode(p, format!("{mode:o}").as_bytes(), mode, gid).unwrap();
            let m = std::fs::symlink_metadata(&file).unwrap();
            assert!(m.is_file(), "the link is replaced, not followed");
            assert_eq!((m.mode() & 0o7777, m.gid()), (mode, unsafe { libc::getegid() }));
            assert_eq!(std::fs::read_to_string(&file).unwrap(), format!("{mode:o}"));
        }
        assert_eq!(std::fs::read_to_string(&other).unwrap(), "untouched");
        assert_eq!(std::fs::read_dir(&dir).unwrap().count(), 2, "no temporary file is left");
        assert!(write_root_file(dir.join("missing/f").to_str().unwrap(), b"").is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }
    #[test]
    fn trusted_bin_takes_the_first_trusted_directory() {
        if !trusted_path(Path::new("/usr/bin/env")) { return; } // a build sandbox with its own owner of /usr
        assert_eq!(trusted_bin(&["/nonexistent", "/usr/bin", "/bin"], "env"), Some("/usr/bin/env".into()));
        assert_eq!(trusted_bin(TOOL_DIRS, "no-such-centurion-tool"), None);
    }
    #[test]
    fn trusted_path_rejects_tmp() {
        use std::os::unix::fs::PermissionsExt;
        // Do not assume /tmp is 1777: some build sandboxes ship a private root-owned temp.
        let base = std::env::temp_dir().join(format!("centurion-trustdir-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir(&base).unwrap();
        std::fs::set_permissions(&base, std::fs::Permissions::from_mode(0o1777)).unwrap();
        let p = base.join("x");
        std::fs::write(&p, b"x").unwrap();
        assert!(!trusted_path(&p), "a world-writable parent must never be trusted");
        std::fs::remove_dir_all(&base).unwrap();
        assert!(!trusted_path(Path::new("/nonexistent/centurion")));
    }
}

#[cfg(test)]
mod hardening_tests {
    /// Dynamic Boost floor/ceiling are not in FW_PL_CHAINS: raising both writes the
    /// floor first (request order), producing floor > ceiling in between.
    #[test]
    fn boost_interval_intermediate_order() {
        let (down, up) = ("gpu_nv_cpu_boost", "gpu_nv_ppab");
        for items in [[(down, Some(5), 15), (up, Some(10), 20)], [(down, Some(15), 5), (up, Some(20), 10)]] {
            let mut v = [items[0].1.unwrap(), items[1].1.unwrap()];
            for i in super::fw_write_order(&items) {
                v[i] = items[i].2;
                assert!(v[0] <= v[1], "intermediate floor {} > ceiling {} for {items:?}", v[0], v[1]);
            }
        }
    }
}
