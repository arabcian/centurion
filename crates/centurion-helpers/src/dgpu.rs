//! Safe hand-over of the NVIDIA dGPU around Lenovo's "iGPU mode".
//!
//! iGPU only (and Auto, on battery) makes the EC cut the dGPU's power and send
//! an ACPI eject for its slot. If the nvidia driver is still bound and something
//! holds /dev/nvidia* or the card's DRM node (compositor, nvidia-powerd, a game),
//! the kernel's remove path waits forever inside `nvidia` (os_delay) while it
//! holds the PCI rescan/remove lock: every later PCI rescan sits in D state and
//! only a reboot clears it.
//!
//! So: before the card is cut, unload the driver while it is still alive
//! (`release`); `restore` brings it back. Every step that touches the driver or
//! the PCI bus runs in a child with a deadline, so a hang can never take this
//! helper (or its pkexec caller) with it.

use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

const PCI: &str = "/sys/bus/pci/devices";
/// Unload order (dependants first).
const MODULES: &[&str] = &["nvidia_uvm", "nvidia_drm", "nvidia_modeset", "nvidia"];
/// Load order.
const LOAD: &[&str] = &["nvidia", "nvidia_modeset", "nvidia_uvm", "nvidia_drm"];
/// Daemons that keep the GPU open. Stopped by release, started again by restore.
const SERVICES: &[&str] = &["nvidia-powerd", "nvidia-persistenced"];
const MARK: &str = "/run/centurion/dgpu-stopped.json";

fn rd(p: &Path) -> Option<String> { std::fs::read_to_string(p).ok().map(|s| s.trim().to_owned()) }

/// The NVIDIA display adapters on the PCI bus. Directory listing only: never wakes the GPU.
pub fn cards() -> Vec<PathBuf> { cards_in(Path::new("/")) }

/// The same below another root, for the readers that are tested on a copied /sys.
pub fn cards_in(root: &Path) -> Vec<PathBuf> {
    std::fs::read_dir(root.join(&PCI[1..])).into_iter().flatten().flatten().map(|e| e.path())
        .filter(|d| rd(&d.join("vendor")).as_deref() == Some("0x10de") && rd(&d.join("class")).is_some_and(|c| c.starts_with("0x03")))
        .collect()
}

fn module_loaded(m: &str) -> bool { Path::new("/sys/module").join(m).exists() }

/// A process stuck in a PCI rescan/remove: the bus lock is held by a wedged remove.
/// Only a reboot clears it; more attempts just pile up more D-state processes.
pub fn wedged() -> bool {
    std::fs::read_dir("/proc").into_iter().flatten().flatten().any(|e| {
        e.file_name().to_string_lossy().bytes().all(|b| b.is_ascii_digit())
            && rd(&e.path().join("wchan")).is_some_and(|w| w.contains("rescan_store") || w.contains("remove_store") || w.contains("pci_lock_rescan_remove"))
    })
}

/// Processes with the NVIDIA GPU open: /dev/nvidia* and DRM nodes whose device is NVIDIA.
pub fn holders() -> Vec<Value> {
    let me = std::process::id();
    let nv_drm = |name: &str| rd(&Path::new("/sys/class/drm").join(name).join("device/vendor")).as_deref() == Some("0x10de");
    let mut out: Vec<Value> = Vec::new();
    for e in std::fs::read_dir("/proc").into_iter().flatten().flatten() {
        let Ok(pid) = e.file_name().to_string_lossy().parse::<u32>() else { continue };
        if pid == me { continue; }
        let mut what: Vec<String> = Vec::new();
        for fd in std::fs::read_dir(e.path().join("fd")).into_iter().flatten().flatten() {
            let Ok(t) = std::fs::read_link(fd.path()) else { continue };
            let t = t.to_string_lossy().into_owned();
            let hit = t.starts_with("/dev/nvidia")
                || t.strip_prefix("/dev/dri/").is_some_and(nv_drm);
            if hit && !what.contains(&t) { what.push(t); }
        }
        if what.is_empty() { continue; }
        // Names of other users' processes are not the caller's business (the pid stays: release
        // still has to say that something holds the GPU). Root and the caller are shown.
        let comm = {
            use std::os::unix::fs::MetadataExt;
            let owner = std::fs::metadata(e.path()).map(|m| m.uid()).ok();
            let caller = std::env::var("PKEXEC_UID").ok().and_then(|u| u.parse::<u32>().ok());
            if caller.is_none() || owner == Some(0) || owner == caller { rd(&e.path().join("comm")).unwrap_or_default() }
            else { "(another user's process)".to_owned() }
        };
        out.push(json!({"pid": pid, "comm": comm, "files": what}));
    }
    out
}

/// Vendor id of the first non-NVIDIA display controller (the iGPU).
fn igpu_vendor() -> Option<String> {
    std::fs::read_dir(PCI).into_iter().flatten().flatten().find_map(|e| {
        let d = e.path();
        let ven = rd(&d.join("vendor"))?;
        (rd(&d.join("class"))?.starts_with("0x03") && matches!(ven.as_str(), "0x1002" | "0x8086")).then_some(ven)
    })
}

/// What to change so the compositor stops opening the NVIDIA GPU, if one is among the holders.
/// KWIN_DRM_DEVICES is a colon-separated list, so /dev/dri/by-path names (they contain the
/// PCI address with colons) cannot be used: the script picks the iGPU's cardN at login.
fn compositor_hint(h: &[Value]) -> String {
    let has = |n: &str| h.iter().any(|x| x["comm"].as_str() == Some(n));
    let ven = igpu_vendor().unwrap_or_else(|| "0x1002".into());
    if has("kwin_wayland") || has("kwin_x11") {
        format!(" KDE: create ~/.config/plasma-workspace/env/centurion-igpu.sh containing \
`for c in /sys/class/drm/card?; do [ \"$(cat $c/device/vendor)\" = {ven} ] && export KWIN_DRM_DEVICES=/dev/dri/${{c##*/}} && break; done` and \
`export __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json` (check the file name in that directory), then log in again. \
Monitors wired to the NVIDIA GPU stay dark in that session.")
    } else if has("Xorg") {
        " Xorg: add Option \"AutoAddGPU\" \"false\" to the ServerFlags section and restart X.".into()
    } else if has("gnome-shell") || has("mutter") {
        " GNOME: start the session with only the iGPU's DRM device as primary (mutter has no simple switch for this); monitors on the NVIDIA GPU go dark.".into()
    } else { String::new() }
}

fn holders_text(h: &[Value]) -> String {
    h.iter().take(8).map(|x| format!("{} (pid {})", x["comm"].as_str().unwrap_or("?"), x["pid"])).collect::<Vec<_>>().join(", ")
}

pub fn status() -> Value {
    json!({"ok": true, "cards": cards().len(),
           "bound": cards().iter().any(|c| c.join("driver").exists()),
           "modules": MODULES.iter().filter(|m| module_loaded(m)).collect::<Vec<_>>(),
           "gpus_listed": std::fs::read_dir("/proc/driver/nvidia/gpus").map(|d| d.count()).unwrap_or(0),
           "holders": holders(), "wedged": wedged()})
}

/// Runs `f` in a forked child; Ok(exit code) or Err on timeout (child killed).
fn in_child(secs: u64, f: impl FnOnce() -> i32) -> Result<i32, String> {
    let pid = unsafe { libc::fork() };
    if pid < 0 { return Err(format!("fork: {}", std::io::Error::last_os_error())); }
    if pid == 0 { let code = f(); unsafe { libc::_exit(code & 0xFF) } }
    let end = Instant::now() + Duration::from_secs(secs);
    loop {
        let mut st = 0;
        let r = unsafe { libc::waitpid(pid, &mut st, libc::WNOHANG) };
        if r == pid { return if libc::WIFEXITED(st) { Ok(libc::WEXITSTATUS(st)) } else { Err("terminated abnormally".into()) }; }
        if r < 0 { return Err(format!("waitpid: {}", std::io::Error::last_os_error())); }
        if Instant::now() >= end { unsafe { libc::kill(pid, libc::SIGKILL) }; return Err(format!("timed out after {secs} s")); }
        std::thread::sleep(Duration::from_millis(25));
    }
}

/// delete_module(2) with O_NONBLOCK: refuses at once (EBUSY) instead of waiting for users.
fn unload(name: &str) -> Result<(), String> {
    if !module_loaded(name) { return Ok(()); }
    let c = std::ffi::CString::new(name).map_err(|_| "bad module name".to_string())?;
    let code = in_child(20, || {
        let r = unsafe { libc::syscall(libc::SYS_delete_module, c.as_ptr(), libc::O_NONBLOCK) };
        if r == 0 { 0 } else { unsafe { *libc::__errno_location() } }
    }).map_err(|e| format!("unloading {name}: {e} (the driver is stuck; reboot)"))?;
    match code {
        0 | libc::ENOENT => Ok(()),
        libc::EBUSY => Err(format!("{name} is in use")),
        e => Err(format!("unloading {name}: {}", std::io::Error::from_raw_os_error(e))),
    }
}

fn running(name: &str) -> bool {
    let short: String = name.chars().take(15).collect();  // comm is 15 chars
    std::fs::read_dir("/proc").into_iter().flatten().flatten()
        .any(|e| rd(&e.path().join("comm")).as_deref() == Some(short.as_str()))
}

/// Unloads the NVIDIA driver while the card is still alive. Err carries the full
/// JSON reply (with "busy" and the holders) for the GUI.
pub fn release() -> Result<Value, Value> {
    let fail = |msg: String, h: Vec<Value>| json!({"ok": false, "busy": !h.is_empty(), "holders": h, "error": msg});
    if wedged() {
        return Err(fail("a PCI rescan/remove is already stuck in the kernel (the NVIDIA driver is waiting for a dead GPU): only a reboot clears it. Nothing was changed.".into(), vec![]));
    }
    if !module_loaded("nvidia") { return Ok(json!({"released": false, "note": "nvidia driver not loaded"})); }
    let mut stopped: Vec<&str> = Vec::new();
    for s in SERVICES {
        if running(s) && crate::tune::service_ctl(s, "stop") { stopped.push(s); }
    }
    if !stopped.is_empty() {
        let _ = crate::secure_dir("/run/centurion");
        let _ = crate::write_root_file(MARK, json!({"services": stopped}).to_string().as_bytes());
    }
    // A refused release must not leave the daemons we stopped (nvidia-powerd = Dynamic Boost)
    // down: nothing was unloaded yet, so put them back and drop the marker.
    let resume = |stopped: &[&str]| {
        for s in stopped { let _ = crate::tune::service_ctl(s, "start"); }
        if !stopped.is_empty() { let _ = std::fs::remove_file(MARK); }
    };
    // Daemons can take a moment to close their handles.
    for _ in 0..20 { if holders().is_empty() { break; } std::thread::sleep(Duration::from_millis(100)); }
    let h = holders();
    if !h.is_empty() {
        resume(&stopped);
        return Err(fail(format!("{} hold the NVIDIA GPU open, so its driver cannot be unloaded. Close them first.{}", holders_text(&h), compositor_hint(&h)), h));
    }
    let mut removed = false;  // once a module is gone the state is partial: restore() finishes the job
    for m in MODULES {
        let was_loaded = module_loaded(m);
        let res = unload(m);
        if res.is_ok() { removed |= was_loaded; }
        if let Err(e) = res {
            if !removed { resume(&stopped); }
            let h = holders();
            let msg = if h.is_empty() { e } else { format!("{e}: {} still hold the GPU", holders_text(&h)) };
            return Err(fail(msg, h));
        }
    }
    Ok(json!({"released": true, "services_stopped": stopped}))
}

fn modprobe(m: &str) -> bool {
    let Some(bin) = crate::trusted_bin(&["/sbin", "/usr/sbin", "/usr/bin", "/bin"], "modprobe") else { return false };
    let Ok(cm) = std::ffi::CString::new(m) else { return false };
    let Ok(cb) = std::ffi::CString::new(bin.as_os_str().to_string_lossy().as_bytes()) else { return false };
    in_child(30, || unsafe {
        let devnull = libc::open(b"/dev/null\0".as_ptr() as *const libc::c_char, libc::O_RDWR);
        if devnull >= 0 { libc::dup2(devnull, 0); libc::dup2(devnull, 1); libc::dup2(devnull, 2); }
        let argv = [cb.as_ptr(), cm.as_ptr(), std::ptr::null()];
        libc::execv(cb.as_ptr(), argv.as_ptr());
        127
    }) == Ok(0)
}

/// Brings the dGPU back: rescan when it is missing from the bus, load the driver,
/// start the daemons release stopped.
pub fn restore() -> Value {
    if wedged() {
        return json!({"ok": false, "error": "a PCI rescan/remove is stuck in the kernel; only a reboot clears it. Nothing was changed."});
    }
    let mut note = Vec::<String>::new();
    if cards().is_empty() {
        // First ask the firmware: "dGPU in use" makes \_SB.GZFD.HTPL send a Bus Check to
        // the slot it cut off (see legion_wmi::notify_dgpu). No PCI lock is taken.
        if crate::legion_wmi::notify_dgpu(true).is_ok() {
            for _ in 0..30 { if !cards().is_empty() { break; } std::thread::sleep(Duration::from_millis(100)); }
            if !cards().is_empty() { note.push("the firmware re-attached the GPU (NotifyDGPUStatus)".into()); }
        }
    }
    if cards().is_empty() {
        let r = in_child(10, || match std::fs::write("/sys/bus/pci/rescan", "1") { Ok(()) => 0, Err(_) => 1 });
        match r {
            Ok(0) => {}
            Ok(_) => return json!({"ok": false, "error": "PCI rescan was refused"}),
            Err(e) => return json!({"ok": false, "error": format!("PCI rescan {e}: the bus is locked, reboot to recover")}),
        }
        for _ in 0..50 { if !cards().is_empty() { break; } std::thread::sleep(Duration::from_millis(100)); }
        if cards().is_empty() { return json!({"ok": false, "error": "the NVIDIA GPU did not reappear on the PCI bus (still cut off by the firmware? switch iGPU mode to Default and plug in AC)"}); }
        note.push("PCI rescan brought the GPU back".into());
    }
    let mut failed = Vec::new();
    for m in LOAD {
        if !module_loaded(m) && !modprobe(m) && *m == "nvidia" { failed.push(*m); break; }
    }
    if !failed.is_empty() { return json!({"ok": false, "error": "modprobe nvidia failed (see dmesg)"}); }
    if let Some(v) = crate::read_root_file(MARK, 4096).and_then(|s| serde_json::from_str::<Value>(&s).ok()) {
        for s in v["services"].as_array().into_iter().flatten().filter_map(Value::as_str) {
            if SERVICES.contains(&s) && !running(s) { let _ = crate::tune::service_ctl(s, "start"); }
        }
        let _ = std::fs::remove_file(MARK);
    }
    json!({"ok": true, "note": note.join("; "), "gpus_listed": std::fs::read_dir("/proc/driver/nvidia/gpus").map(|d| d.count()).unwrap_or(0)})
}

// ---- "Keep the dGPU awake" master switch ----------------------------------
//
// Workaround for a dGPU that drops into runtime D3cold and then cannot come
// back ("Unable to change power state from D3cold to D0, device inaccessible").
// While on: runtime PM is off (power/control = on) for every NVIDIA function
// and the upstream port, and d3cold_allowed = 0 on them, so the slot is never
// powered down. The choice persists in AWAKE_FLAG; the udev rule
// 90-centurion-dgpu.rules re-applies it whenever the card (re)appears, via
// `centurion-boot-guard dgpu-awake`. Off restores the kernel defaults (auto / 1).

pub const AWAKE_FLAG: &str = "/etc/centurion/dgpu-awake";

/// NVIDIA functions (display, audio, USB-C …) plus their upstream ports.
fn awake_targets() -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(PCI).into_iter().flatten().flatten().map(|e| e.path())
        .filter(|d| rd(&d.join("vendor")).as_deref() == Some("0x10de")).collect();
    let mut ports = Vec::new();
    for c in cards() {
        if let Some(p) = std::fs::canonicalize(&c).ok().and_then(|r| r.parent().map(Path::to_path_buf)) {
            if p.join("vendor").exists() && !ports.contains(&p) { ports.push(p); }
        }
    }
    v.extend(ports);
    v
}

fn put(p: &Path, val: &str) -> Result<(), String> {
    if !p.exists() { return Ok(()); }
    if rd(p).as_deref() == Some(val) { return Ok(()); }
    crate::wlog::log("sysfs", &format!("{} = {val} (dgpu_awake)", p.display()));
    std::fs::write(p, val).map_err(|e| format!("{}: {e}", p.display()))
}

/// Apply the switch to the hardware now (does not touch the flag).
fn awake_apply(on: bool) -> Result<usize, String> {
    let t = awake_targets();
    let mut errs = Vec::new();
    for d in &t {
        // Order matters when turning on: forbid D3cold first, then pin D0 (resumes the device).
        let (a, b) = if on { (("d3cold_allowed", "0"), ("power/control", "on")) } else { (("power/control", "auto"), ("d3cold_allowed", "1")) };
        for (f, val) in [a, b] { if let Err(e) = put(&d.join(f), val) { errs.push(e); } }
    }
    if errs.is_empty() { Ok(t.len()) } else { Err(errs.join("; ")) }
}

pub fn awake_enabled() -> bool { Path::new(AWAKE_FLAG).exists() }

/// Replay the current preference on device bind, serialized with GUI changes.
pub fn reapply_awake() -> Result<(), String> {
    let _lock = crate::helper_lock("dgpu-awake")?;
    if awake_enabled() { awake_apply(true)?; }
    Ok(())
}

/// Helper op `dgpu_awake`: {"on": bool} sets and applies; without "on" just reports.
pub fn awake_op(on: Option<bool>) -> Value {
    let Some(on) = on else { return json!({"ok": true, "on": awake_enabled()}) };
    let _lock = match crate::helper_lock("dgpu-awake") {
        Ok(lock) => lock,
        Err(e) => return json!({"ok": false, "error": e}),
    };
    let flag = if on {
        // Root-owned dir check + atomic, no-symlink write (like every other flag in /etc/centurion).
        crate::secure_dir("/etc/centurion").and_then(|_| crate::write_root_file(AWAKE_FLAG, b"1\n"))
            .map_err(std::io::Error::other)
    } else {
        match std::fs::remove_file(AWAKE_FLAG) { Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e), _ => Ok(()) }
    };
    if let Err(e) = flag { return json!({"ok": false, "error": format!("{AWAKE_FLAG}: {e}")}); }
    match awake_apply(on) {
        Ok(n) => json!({"ok": true, "on": on, "devices": n}),
        Err(e) => json!({"ok": false, "on": on, "error": e}),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_busy_gpu_names_who_holds_it_and_what_the_compositor_needs() {
        let held = |names: &[&str]| names.iter().zip(1..).map(|(n, pid)| json!({"pid": pid, "comm": n})).collect::<Vec<_>>();
        assert_eq!(holders_text(&held(&["kwin_wayland", "steam"])), "kwin_wayland (pid 1), steam (pid 2)");
        assert_eq!(holders_text(&[json!({"pid": 7})]), "? (pid 7)");
        assert_eq!(holders_text(&held(&["x"; 9])).matches("pid").count(), 8);
        for (comm, hint) in [("kwin_wayland", "KWIN_DRM_DEVICES"), ("Xorg", "AutoAddGPU"), ("gnome-shell", "GNOME"), ("mutter", "GNOME")] {
            assert!(compositor_hint(&held(&["steam", comm])).contains(hint), "{comm}");
        }
        assert_eq!(compositor_hint(&held(&["steam"])), "");
    }

    #[test]
    fn a_step_that_hangs_is_given_up_and_its_exit_code_is_kept() {
        assert_eq!(in_child(5, || 3), Ok(3));
        assert_eq!(in_child(0, || { std::thread::sleep(Duration::from_secs(20)); 0 }), Err("timed out after 0 s".into()));
    }
}
